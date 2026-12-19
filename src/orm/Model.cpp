#include "Model.h"
#include "NoteSequence.h"
#include "ClipSequence.h"
#include "Model_p.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>

#include <QEvent>
#include <QScopedValueRollback>

#include <opendspx/model.h>

#include <dini/engine.h>
#include <dini/transaction.h>

#include <dspxmodelCore/Document.h>
#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/AnchorNodeSequence.h>
#include <dspxmodelORM/AudioDSPList.h>
#include <dspxmodelORM/FreeValueDataArray.h>
#include <dspxmodelORM/OpenDSPXConversion.h>
#include <dspxmodelORM/Phoneme.h>
#include <dspxmodelORM/PhonemeSequence.h>
#include <dspxmodelORM/VibratoPointDataArray.h>
#include <dspxmodelORM/private/AnchorNode_p.h>
#include <dspxmodelORM/private/AnchorNodeSequence_p.h>
#include <dspxmodelORM/private/AudioDSPList_p.h>
#include <dspxmodelORM/private/AudioDSP_p.h>
#include <dspxmodelORM/private/ConversionUtils_p.h>
#include <dspxmodelORM/private/Clip_p.h>
#include <dspxmodelORM/private/FreeValueDataArray_p.h>
#include <dspxmodelORM/private/KeySignature_p.h>
#include <dspxmodelORM/private/KeySignatureSequence_p.h>
#include <dspxmodelORM/private/Label_p.h>
#include <dspxmodelORM/private/LabelSequence_p.h>
#include <dspxmodelORM/private/Note_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>
#include <dspxmodelORM/private/Parameter_p.h>
#include <dspxmodelORM/private/Phoneme_p.h>
#include <dspxmodelORM/private/PhonemeSequence_p.h>
#include <dspxmodelORM/private/Tempo_p.h>
#include <dspxmodelORM/private/TempoSequence_p.h>
#include <dspxmodelORM/private/TimeSignature_p.h>
#include <dspxmodelORM/private/TimeSignatureSequence_p.h>
#include <dspxmodelORM/private/Track_p.h>
#include <dspxmodelORM/private/TrackList_p.h>
#include <dspxmodelORM/private/VibratoPointDataArray_p.h>

namespace dspx {

    namespace {

        constexpr quint64 originalPhonemeHandleFlag = quint64 {1} << 63;

    }

    namespace orm {


    }

    namespace {

        Handle modelHandleFromDocument(Document *document) {
            if (!document || !document->engine()) {
                throw std::logic_error("Model requires a valid document");
            }
            const auto models = document->engine()->query(Schema::modelTable()).limit(1).toVector();
            if (models.empty()) {
                throw std::logic_error("document has no model row");
            }
            return orm::handleFromId(models.front().id);
        }

        const std::vector<orm::ColumnBinding<Model>> &modelColumnBindings() {
            static const std::vector<orm::ColumnBinding<Model>> bindings {
                orm::stringFieldWithSignal<Model, ModelPrivate>(Schema::modelProjectNameColumn(), &ModelPrivate::projectName, &Model::projectNameChanged),
                orm::stringFieldWithSignal<Model, ModelPrivate>(Schema::modelProjectAuthorColumn(), &ModelPrivate::projectAuthor, &Model::projectAuthorChanged),
                orm::intFieldWithSignal<Model, ModelPrivate>(Schema::modelGlobalCentShiftColumn(), &ModelPrivate::globalCentShift, &Model::globalCentShiftChanged),
                orm::boolFieldWithSignal<Model, ModelPrivate>(Schema::modelMultiChannelOutputColumn(), &ModelPrivate::multiChannelOutput, &Model::multiChannelOutputChanged),
                orm::doubleFieldWithSignal<Model, ModelPrivate>(Schema::modelGainColumn(), &ModelPrivate::gain, &Model::gainChanged),
                orm::doubleFieldWithSignal<Model, ModelPrivate>(Schema::modelPanColumn(), &ModelPrivate::pan, &Model::panChanged),
                orm::boolFieldWithSignal<Model, ModelPrivate>(Schema::modelMuteColumn(), &ModelPrivate::mute, &Model::muteChanged),
                orm::boolFieldWithSignal<Model, ModelPrivate>(Schema::modelLoopEnabledColumn(), &ModelPrivate::loopEnabled, &Model::loopEnabledChanged),
                orm::intFieldWithSignal<Model, ModelPrivate>(Schema::modelLoopStartColumn(), &ModelPrivate::loopStart, &Model::loopStartChanged),
                orm::intFieldWithSignal<Model, ModelPrivate>(Schema::modelLoopLengthColumn(), &ModelPrivate::loopLength, &Model::loopLengthChanged),
                orm::binaryField<Model, ModelPrivate>(Schema::modelWorkspaceColumn(), &ModelPrivate::workspaceData, nullptr),
            };
            return bindings;
        }

        void setSnapshotValue(dini::ItemSnapshot &snapshot, const dini::ColumnHandle &column, const dini::Value &value) {
            for (auto &columnValue : snapshot.values) {
                if (columnValue.column == column) {
                    columnValue.value = value;
                    return;
                }
            }
            snapshot.values.push_back({
                .column = column,
                .value = value,
            });
        }

        bool updatesListAssociation(const dini::ColumnUpdatedChange &change) {
            return change.oldListIndex.has_value() || change.associationOptions.targetIndex.has_value();
        }

        void applyListAssociation(dini::ItemSnapshot &snapshot, const dini::Value &value, std::optional<std::size_t> index) {
            if (value.isNull()) {
                snapshot.listAssociationValue.reset();
                snapshot.listIndex.reset();
                return;
            }
            snapshot.listAssociationValue = value;
            snapshot.listIndex = index;
        }

        std::optional<dini::ItemId> operationItemId(const dini::ChangeOperation &operation) {
            return std::visit(orm::Overloaded {
                                  [](const dini::ItemInsertedChange &change) -> std::optional<dini::ItemId> { return change.item.id; },
                                  [](const dini::ItemRemovedChange &change) -> std::optional<dini::ItemId> { return change.item.id; },
                                  [](const dini::CascadeRemovedChange &change) -> std::optional<dini::ItemId> { return change.item.id; },
                                  [](const dini::ColumnUpdatedChange &change) -> std::optional<dini::ItemId> { return change.itemId; },
                                  [](const dini::ComputedColumnUpdatedChange &change) -> std::optional<dini::ItemId> { return change.itemId; },
                                  [](const dini::ListInsertedChange &change) -> std::optional<dini::ItemId> { return change.item.id; },
                                  [](const dini::ListRemovedChange &change) -> std::optional<dini::ItemId> { return change.item.id; },
                                  [](const dini::ListRotatedChange &) -> std::optional<dini::ItemId> { return {}; },
                                   [](const dini::BinarySplicedChange &) -> std::optional<dini::ItemId> { return {}; },
                                   [](const dini::BinaryRotatedChange &) -> std::optional<dini::ItemId> { return {}; },
                              },
                              operation.payload());
        }

        std::vector<QHash<dini::ItemId, dini::ItemSnapshot>> buildEventSnapshotsAfterOperations(
            dini::DocumentEngine *engine,
            const dini::ChangeSet &changeSet) {
            const auto &operations = changeSet.operations();
            // A single-operation event is published after that operation has
            // been applied, so the engine already is its exact after-state.
            // Per-operation reconstruction is only needed to preserve the
            // intermediate states of multi-operation events.
            if (operations.size() < 2) {
                return {};
            }
            QHash<dini::ItemId, bool> affectedItems;
            for (const auto &operation : operations) {
                std::visit(orm::Overloaded {
                               [](const dini::ItemInsertedChange &) {},
                               [](const dini::ItemRemovedChange &) {},
                               [](const dini::CascadeRemovedChange &) {},
                               [&affectedItems](const dini::ColumnUpdatedChange &change) {
                                   affectedItems.insert(change.itemId, true);
                               },
                               [&affectedItems](const dini::ComputedColumnUpdatedChange &change) {
                                   affectedItems.insert(change.itemId, true);
                               },
                               [](const dini::ListInsertedChange &) {},
                               [](const dini::ListRemovedChange &) {},
                               [](const dini::ListRotatedChange &) {},
                                [](const dini::BinarySplicedChange &) {},
                                [](const dini::BinaryRotatedChange &) {},
                           },
                           operation.payload());
            }
            if (affectedItems.isEmpty()) {
                return {};
            }

            std::vector<QHash<dini::ItemId, dini::ItemSnapshot>> result(operations.size());

            QHash<dini::ItemId, dini::ItemSnapshot> state;
            for (auto it = affectedItems.cbegin(); it != affectedItems.cend(); ++it) {
                if (engine->contains(it.key())) {
                    state.insert(it.key(), engine->read(it.key()));
                }
            }

            for (std::size_t i = operations.size(); i > 0; --i) {
                const auto index = i - 1;
                if (const auto itemId = operationItemId(operations[index])) {
                    if (auto it = state.constFind(*itemId); it != state.cend()) {
                        result[index].insert(*itemId, it.value());
                    }
                }

                std::visit(orm::Overloaded {
                               [&state](const dini::ItemInsertedChange &change) {
                                   state.remove(change.item.id);
                               },
                               [&state, &affectedItems](const dini::ItemRemovedChange &change) {
                                   if (affectedItems.contains(change.item.id)) {
                                       state.insert(change.item.id, change.item);
                                   }
                               },
                               [&state, &affectedItems](const dini::CascadeRemovedChange &change) {
                                   if (affectedItems.contains(change.item.id)) {
                                       state.insert(change.item.id, change.item);
                                   }
                               },
                               [&state](const dini::ColumnUpdatedChange &change) {
                                   auto it = state.find(change.itemId);
                                   if (it == state.end()) {
                                       return;
                                   }
                                   setSnapshotValue(it.value(), change.column, change.oldValue);
                                   if (updatesListAssociation(change)) {
                                       applyListAssociation(it.value(), change.oldValue, change.oldListIndex);
                                   }
                               },
                               [&state](const dini::ComputedColumnUpdatedChange &change) {
                                   auto it = state.find(change.itemId);
                                   if (it != state.end()) {
                                       setSnapshotValue(it.value(), change.column, change.oldValue);
                                   }
                               },
                               [&state](const dini::ListInsertedChange &change) {
                                   state.remove(change.item.id);
                               },
                               [&state, &affectedItems](const dini::ListRemovedChange &change) {
                                   if (affectedItems.contains(change.item.id)) {
                                       state.insert(change.item.id, change.item);
                                   }
                               },
                               [](const dini::ListRotatedChange &) {},
                                [](const dini::BinarySplicedChange &) {},
                                [](const dini::BinaryRotatedChange &) {},
                           },
                           operations[index].payload());
            }
            return result;
        }

    }

    namespace orm {

        dini::DocumentEngine *getModelEngine(ModelPrivate &model) {
            return model.engine;
        }

        const dini::ItemSnapshot *currentEventSnapshot(ModelPrivate &model, dini::ItemId itemId) {
            if (!model.eventSnapshotOverridesActive) {
                return nullptr;
            }
            const auto it = model.eventSnapshotOverrides.constFind(itemId);
            return it == model.eventSnapshotOverrides.cend() ? nullptr : &it.value();
        }

        Handle resolveRoleRelation(ModelPrivate &model,
                                   Handle &cachedRelation,
                                   std::uint64_t &cachedRelationEpoch,
                                   dini::TableHandle relationTable,
                                   dini::RelationHandle parentRelation,
                                   Handle parentHandle,
                                   dini::ColumnHandle roleColumn,
                                   std::int64_t role) {
            if (cachedRelationEpoch == model.roleRelationCacheEpoch) {
                return cachedRelation;
            }

            if (cachedRelation) {
                const auto relationId = orm::idFromHandle(cachedRelation);
                if (model.engine->contains(relationId)) {
                    const auto currentParent = orm::handleFromValue(model.engine->read(relationId, parentRelation.column()));
                    const auto currentRole = model.engine->read(relationId, roleColumn);
                    if (currentParent == parentHandle &&
                        !currentRole.isNull() &&
                        currentRole.asInt64() == role) {
                        cachedRelationEpoch = model.roleRelationCacheEpoch;
                        return cachedRelation;
                    }
                }
                cachedRelation = {};
            }

            const auto query = dini::QuerySpec {
                .filter = dini::FilterExpression::all({
                    orm::parentFilter(parentRelation, parentHandle),
                    orm::equalFilter(dini::FieldRef::column(roleColumn), dini::Value(role)),
                }),
            };
            model.engine->query(relationTable, query).limit(1).forEach([&](const dini::ItemSnapshot &relation) {
                cachedRelation = orm::handleFromId(relation.id);
            });
            cachedRelationEpoch = model.roleRelationCacheEpoch;
            return cachedRelation;
        }

        const TableBinding &modelTableBinding() {
            static const TableBinding binding {
                .table = Schema::modelTable(),
                .columnUpdated = [](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                    if (orm::handleFromId(change.itemId) == model.modelHandle) {
                        model.applyModelColumn(change.column, change.newValue, true);
                    }
                },
            };
            return binding;
        }

    }

    class ModelPrivate::EntityGroup final : public QObject {
    public:
        explicit EntityGroup(ModelPrivate *model) : QObject(model->q_ptr), model(model) {
        }

        bool hasSpace() const {
            return children().size() < capacity;
        }

        void stopTracking() {
            model = nullptr;
        }

        bool available = true;

    protected:
        void childEvent(QChildEvent *event) override {
            // ChildRemoved arrives after QObject has removed the child from its list.
            if (event->removed() && model && !model->destroying && !available && hasSpace()) {
                model->availableEntityGroups.emplace_back(this);
                available = true;
            }
        }

    private:
        // QObject removes a child by searching its siblings during destruction.
        static constexpr qsizetype capacity = 512;
        ModelPrivate *model;
    };

    ModelPrivate::ModelPrivate(Model *q, Document *document)
        : q_ptr(q), document(document), engine(document ? document->engine() : nullptr), modelHandle(q ? q->handle() : Handle {}) {
    }

    ModelPrivate::~ModelPrivate() {
        subscription.disconnect();
    }

    QObject *ModelPrivate::entityParent() {
        while (!availableEntityGroups.empty()) {
            auto *group = availableEntityGroups.back().data();
            if (group && group->hasSpace()) {
                return group;
            }
            if (group) {
                group->available = false;
            }
            availableEntityGroups.pop_back();
        }
        auto *group = new EntityGroup(this);
        entityGroups.emplace_back(group);
        // Make room for every group to become available during deferred deletion.
        if (availableEntityGroups.capacity() < entityGroups.size()) {
            availableEntityGroups.reserve(entityGroups.capacity());
        }
        availableEntityGroups.emplace_back(group);
        return group;
    }

    void ModelPrivate::initialize() {
        Q_Q(Model);
        labels = LabelSequencePrivate::create(q);
        keySignatures = KeySignatureSequencePrivate::create(q);
        tempos = TempoSequencePrivate::create(q);
        timeSignatures = TimeSignatureSequencePrivate::create(q);
        tracks = TrackListPrivate::create(q);
        audioDSPs = AudioDSPListPrivate::create(q);
        tableBindings = {&orm::modelTableBinding(), &orm::anchorNodeTableBinding(), &orm::labelTableBinding(), &orm::keySignatureTableBinding(), &orm::tempoTableBinding(), &orm::timeSignatureTableBinding(), &orm::clipTableBinding(), &orm::dynamicMixingAnchorTableBinding(), &orm::noteTableBinding(), &orm::parameterTableBinding(), &orm::phonemeTableBinding(), &orm::sourcesTableBinding(), &orm::freeValueRelationTableBinding(), &orm::vibratoPointRelationTableBinding()};
        listBindings = {&orm::trackListBinding(), &orm::singerListBinding(), &orm::audioDSPListBinding()};

        syncModel(false);
        refreshContainers(false);

        subscription = engine->subscribe([this](const dini::EngineEvent &event) {
            handleEvent(event);
        });
    }

    void ModelPrivate::syncModel(bool notify) {
        Q_Q(Model);
        const auto snapshot = engine->read(orm::idFromHandle(modelHandle));
        orm::syncColumnBindings(modelColumnBindings(), q, snapshot, notify);
    }

    bool ModelPrivate::applyModelColumn(const dini::ColumnHandle &column, const dini::Value &value, bool notify) {
        return orm::applyColumnBinding(modelColumnBindings(), q_ptr, column, value, notify);
    }

    dini::ByteArray ModelPrivate::workspace() const {
        return workspaceData;
    }

    void ModelPrivate::setWorkspace(dini::ByteArray workspace) {
        update(modelHandle, Schema::modelWorkspaceColumn(), dini::Value(std::move(workspace)));
    }

    void ModelPrivate::refreshContainers(bool notify) {
        LabelSequencePrivate::get(labels)->refresh(notify);
        KeySignatureSequencePrivate::get(keySignatures)->refresh(notify);
        TempoSequencePrivate::get(tempos)->refresh(notify);
        TimeSignatureSequencePrivate::get(timeSignatures)->refresh(notify);
        TrackListPrivate::get(tracks)->refresh(notify, notify);
        AudioDSPListPrivate::get(audioDSPs)->refresh(notify, notify);
    }

    bool ModelPrivate::isModelValue(const dini::Value &value) const {
        return orm::handleFromValue(value) == modelHandle;
    }

    dini::Transaction *ModelPrivate::requireTransaction() const {
        auto *transaction = document ? document->transaction() : nullptr;
        if (!transaction || transaction->state() != dini::TransactionState::Active) {
            throw std::logic_error("ORM writes require an existing active document transaction");
        }
        return transaction;
    }

    dini::Transaction *ModelPrivate::requireImmediateTransaction() const {
        auto *transaction = requireTransaction();
        if (transaction->isBatching()) {
            throw dini::TransactionError("create detached ORM objects before opening a batch");
        }
        return transaction;
    }

    dini::Transaction *ModelPrivate::recordingTransaction() const {
        auto *transaction = document ? document->transaction() : nullptr;
        return transaction && transaction->isBatching() ? transaction : nullptr;
    }

    void ModelPrivate::restoreBinaryCaches(const dini::ChangeSet &changeSet) {
        QHash<dini::ItemId, const dini::ItemSnapshot *> inserted;
        QHash<dini::ItemId, dini::ContainerId> edited;
        for (const auto &operation : changeSet.operations()) {
            const auto &payload = operation.payload();
            if (const auto *change = std::get_if<dini::ItemInsertedChange>(&payload)) {
                inserted.insert(change->item.id, &change->item);
            } else if (const auto *change = std::get_if<dini::BinarySplicedChange>(&payload)) {
                edited.insert(change->itemId, change->column.containerId());
            } else if (const auto *change = std::get_if<dini::BinaryRotatedChange>(&payload)) {
                edited.insert(change->itemId, change->column.containerId());
            }
        }
        for (auto it = edited.cbegin(); it != edited.cend(); ++it) {
            if (const auto *binding = tableBinding(it.value()); binding && binding->restoreBinaryCache) {
                const auto id = it.key();
                binding->restoreBinaryCache(*this, id, engine->contains(id) ? nullptr : inserted.value(id));
            }
        }
    }

    void ModelPrivate::handleEvent(const dini::EngineEvent &event) {
        if (destroying) {
            return;
        }
        if (event.kind == dini::EventKind::TransactionFailed) {
            restoreBinaryCaches(event.changeSet);
            return;
        }
        if (event.kind != dini::EventKind::AfterApply && event.kind != dini::EventKind::Rollback) {
            return;
        }
        const auto &operations = event.changeSet.operations();
        std::optional<orm::GroupedRemovalScope> removalScope;
        QHash<NoteSequence *, QList<Note *>> removedNoteGroups;
        QHash<ClipSequence *, QList<Clip *>> removedClipGroups;
        if (event.groupedRemoval) {
            removalScope.emplace();
            for (const auto &operation : operations) {
                const dini::ItemSnapshot *item = nullptr;
                if (const auto *removed = std::get_if<dini::ItemRemovedChange>(&operation.payload())) item = &removed->item;
                if (const auto *removed = std::get_if<dini::CascadeRemovedChange>(&operation.payload())) item = &removed->item;
                if (!item) continue;
                if (orm::isContainer(*item, Schema::noteTable())) {
                    if (auto *note = find<Note>(orm::handleFromId(item->id)); note && note->noteSequence()) {
                        removedNoteGroups[note->noteSequence()].append(note);
                    }
                } else if (orm::isContainer(*item, Schema::clipTable())) {
                    if (auto *clip = find<Clip>(orm::handleFromId(item->id)); clip && clip->clipSequence()) {
                        removedClipGroups[clip->clipSequence()].append(clip);
                    }
                }
            }
            for (auto it = removedNoteGroups.cbegin(); it != removedNoteGroups.cend(); ++it) emit it.key()->itemsAboutToRemove(it.value());
            for (auto it = removedClipGroups.cbegin(); it != removedClipGroups.cend(); ++it) emit it.key()->itemsAboutToRemove(it.value());
        }
        if (event.coalesced) {
            orm::ColumnNotificationScope notifications;
            std::vector<dini::ColumnUpdatedChange> updates;
            updates.reserve(operations.size());
            for (const auto &operation : operations) {
                if (const auto *change = std::get_if<dini::ColumnUpdatedChange>(&operation.payload())) {
                    updates.push_back(*change);
                } else if (const auto *change = std::get_if<dini::ComputedColumnUpdatedChange>(&operation.payload())) {
                    updates.push_back({.itemId = change->itemId, .column = change->column,
                                       .oldValue = change->oldValue, .newValue = change->newValue});
                }
            }
            std::vector<bool> handled(updates.size(), false);
            for (const auto *binding : tableBindings) {
                if (!binding || !binding->columnUpdates) {
                    continue;
                }
                std::vector<dini::ColumnUpdatedChange> bindingUpdates;
                for (std::size_t i = 0; i < updates.size(); ++i) {
                    if (updates[i].column.containerId() == binding->table.containerId()) {
                        bindingUpdates.push_back(updates[i]);
                        handled[i] = true;
                    }
                }
                if (!bindingUpdates.empty()) {
                    binding->columnUpdates(*this, bindingUpdates);
                }
            }
            for (std::size_t i = 0; i < updates.size(); ++i) {
                if (!handled[i]) {
                    applyColumnUpdated(updates[i]);
                }
            }
            notifications.flush();
            return;
        }
        if (operations.size() == 1) {
            if (event.kind == dini::EventKind::AfterApply && event.origin == dini::EventOrigin::Normal &&
                !applyingArrayEvent && !eventSnapshotOverridesActive) {
                if (const auto *change = std::get_if<dini::ItemInsertedChange>(&operations.front().payload())) {
                    applyItemInserted(*change);
                    return;
                }
            }
            if (const auto *change = std::get_if<dini::ColumnUpdatedChange>(&operations.front().payload())) {
                applyColumnUpdated(*change);
                return;
            }
            if (const auto *change = std::get_if<dini::ComputedColumnUpdatedChange>(&operations.front().payload())) {
                applyComputedColumnUpdated(*change);
                return;
            }
        }
        if (operations.size() == 1 &&
            (operations.front().kind() == dini::ChangeOperationKind::BinarySpliced ||
             operations.front().kind() == dini::ChangeOperationKind::BinaryRotated)) {
            applyOperation(operations.front(), nullptr);
            return;
        }
        bool columnOnly = !operations.empty();
        for (const auto &operation : operations) {
            if (operation.kind() != dini::ChangeOperationKind::ColumnUpdated &&
                operation.kind() != dini::ChangeOperationKind::ComputedColumnUpdated) {
                columnOnly = false;
                break;
            }
        }
        const auto snapshotsAfterOperations = columnOnly
            ? std::vector<QHash<dini::ItemId, dini::ItemSnapshot>> {}
            : buildEventSnapshotsAfterOperations(engine, event.changeSet);
        const QScopedValueRollback eventScope(applyingArrayEvent, operations.size() > 1);
        const QScopedValueRollback insertedScope(arrayOwnersInsertedByEvent, QSet<Handle> {});
        const QScopedValueRollback loadedScope(arrayOwnersLoadedFromFinalState, QSet<Handle> {});
        QHash<dini::ItemId, const dini::ItemSnapshot *> removedArrayRelations;
        if (applyingArrayEvent) {
            for (const auto &operation : operations) {
                const auto &payload = operation.payload();
                if (const auto *inserted = std::get_if<dini::ItemInsertedChange>(&payload)) {
                    if (orm::isContainer(inserted->item, Schema::noteTable()) ||
                        orm::isContainer(inserted->item, Schema::parameterTable())) {
                        arrayOwnersInsertedByEvent.insert(orm::handleFromId(inserted->item.id));
                    }
                }
                const dini::ItemSnapshot *removed = nullptr;
                if (const auto *change = std::get_if<dini::ItemRemovedChange>(&payload)) {
                    removed = &change->item;
                } else if (const auto *change = std::get_if<dini::CascadeRemovedChange>(&payload)) {
                    removed = &change->item;
                }
                if (removed && (orm::isContainer(*removed, Schema::parameterFreeValueRelation()) ||
                                orm::isContainer(*removed, Schema::noteVibratoPointRelationTable()))) {
                    removedArrayRelations.insert(removed->id, removed);
                }
            }
        }
        std::vector<dini::ColumnUpdatedChange> pendingColumnUpdates;
        std::vector<std::size_t> pendingColumnUpdateIndexes;
        auto setEventSnapshotOverrides = [this](QHash<dini::ItemId, dini::ItemSnapshot> snapshots) {
            eventSnapshotOverrides = std::move(snapshots);
            eventSnapshotOverridesActive = true;
        };
        auto clearEventSnapshotOverrides = [this]() {
            eventSnapshotOverrides.clear();
            eventSnapshotOverridesActive = false;
        };
        auto flushColumnUpdates = [&]() {
            if (pendingColumnUpdates.empty()) {
                return;
            }

            QHash<dini::ItemId, dini::ItemSnapshot> snapshots;
            for (std::size_t i = 0; i < pendingColumnUpdates.size(); ++i) {
                const auto operationIndex = pendingColumnUpdateIndexes[i];
                const auto itemId = pendingColumnUpdates[i].itemId;
                if (operationIndex < snapshotsAfterOperations.size()) {
                    const auto it = snapshotsAfterOperations[operationIndex].constFind(itemId);
                    if (it != snapshotsAfterOperations[operationIndex].cend()) {
                        snapshots.insert(itemId, it.value());
                    }
                }
            }
            setEventSnapshotOverrides(std::move(snapshots));

            std::vector<bool> handled(pendingColumnUpdates.size(), false);
            for (const auto *binding : tableBindings) {
                if (!binding || !binding->columnUpdates) {
                    continue;
                }
                std::vector<dini::ColumnUpdatedChange> bindingUpdates;
                for (std::size_t i = 0; i < pendingColumnUpdates.size(); ++i) {
                    if (pendingColumnUpdates[i].column.containerId() == binding->table.containerId()) {
                        bindingUpdates.push_back(pendingColumnUpdates[i]);
                        handled[i] = true;
                    }
                }
                if (!bindingUpdates.empty()) {
                    binding->columnUpdates(*this, bindingUpdates);
                }
            }

            for (std::size_t i = 0; i < pendingColumnUpdates.size(); ++i) {
                if (!handled[i]) {
                    applyColumnUpdated(pendingColumnUpdates[i]);
                }
            }
            pendingColumnUpdates.clear();
            pendingColumnUpdateIndexes.clear();
            clearEventSnapshotOverrides();
        };

        for (std::size_t operationIndex = 0; operationIndex < operations.size(); ++operationIndex) {
            const auto &operation = operations[operationIndex];
            if (operation.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                pendingColumnUpdates.push_back(std::get<dini::ColumnUpdatedChange>(operation.payload()));
                pendingColumnUpdateIndexes.push_back(operationIndex);
                continue;
            }
            flushColumnUpdates();
            if (operationIndex < snapshotsAfterOperations.size()) {
                setEventSnapshotOverrides(snapshotsAfterOperations[operationIndex]);
            } else {
                setEventSnapshotOverrides({});
            }
            const auto &payload = operation.payload();
            const dini::ItemSnapshot *removed = nullptr;
            if (const auto *change = std::get_if<dini::BinarySplicedChange>(&payload)) {
                removed = removedArrayRelations.value(change->itemId);
            } else if (const auto *change = std::get_if<dini::BinaryRotatedChange>(&payload)) {
                removed = removedArrayRelations.value(change->itemId);
            }
            applyOperation(operation, removed);
            clearEventSnapshotOverrides();
        }
        flushColumnUpdates();
        clearEventSnapshotOverrides();
        removalScope.reset();
        for (auto it = removedNoteGroups.cbegin(); it != removedNoteGroups.cend(); ++it) emit it.key()->itemsRemoved(it.value());
        for (auto it = removedClipGroups.cbegin(); it != removedClipGroups.cend(); ++it) emit it.key()->itemsRemoved(it.value());
    }

    const orm::TableBinding *ModelPrivate::tableBinding(dini::ContainerId containerId) const {
        const auto it = std::find_if(tableBindings.begin(), tableBindings.end(), [containerId](const auto *binding) {
            return binding && binding->table.containerId() == containerId;
        });
        return it == tableBindings.end() ? nullptr : *it;
    }

    const orm::ListBinding *ModelPrivate::listBinding(dini::ContainerId containerId) const {
        const auto it = std::find_if(listBindings.begin(), listBindings.end(), [containerId](const auto *binding) {
            return binding && binding->list.containerId() == containerId;
        });
        return it == listBindings.end() ? nullptr : *it;
    }

    void ModelPrivate::invalidateRoleRelationCaches(dini::ContainerId containerId) {
        if (containerId != Schema::parameterFreeValueRelation().containerId() &&
            containerId != Schema::parameterAnchorNodeRelationTable().containerId() &&
            containerId != Schema::noteVibratoPointRelationTable().containerId()) {
            return;
        }
        if (++roleRelationCacheEpoch == 0) {
            roleRelationCacheEpoch = 1;
        }
    }

    void ModelPrivate::applyItemInserted(const dini::ItemInsertedChange &change) {
        if (change.item.containerKind == dini::ContainerKind::Table) {
            invalidateRoleRelationCaches(change.item.containerId);
            if (const auto *binding = tableBinding(change.item.containerId); binding && binding->itemInserted) {
                binding->itemInserted(*this, change);
            }
            return;
        }
        if (change.item.containerKind == dini::ContainerKind::List) {
            const auto *binding = listBinding(change.item.containerId);
            if (!binding) {
                return;
            }
            // Undoing a direct removal preserves list placement in ItemInserted.
            // Route it through the same owner/cache/notification path as ListInserted.
            if (change.item.listAssociationValue.has_value() &&
                change.item.listIndex.has_value() &&
                binding->listInserted) {
                binding->listInserted(*this, dini::ListInsertedChange {
                                                .list = binding->list,
                                                .associationValue = change.item.listAssociationValue.value(),
                                                .index = change.item.listIndex.value(),
                                                .item = change.item,
                                            });
                return;
            }
            if (binding->itemInserted) {
                binding->itemInserted(*this, change);
            }
        }
    }

    void ModelPrivate::applyItemRemoved(const dini::ItemSnapshot &snapshot, bool cascade) {
        if (snapshot.containerKind == dini::ContainerKind::Table) {
            invalidateRoleRelationCaches(snapshot.containerId);
            if (const auto *binding = tableBinding(snapshot.containerId); binding && binding->itemRemoved) {
                binding->itemRemoved(*this, snapshot, cascade);
            }
            return;
        }
        if (snapshot.containerKind == dini::ContainerKind::List) {
            if (const auto *binding = listBinding(snapshot.containerId); binding && binding->itemRemoved) {
                binding->itemRemoved(*this, snapshot, cascade);
            }
        }
    }

    void ModelPrivate::applyListInserted(const dini::ListInsertedChange &change) {
        if (const auto *binding = listBinding(change.list.containerId()); binding && binding->listInserted) {
            binding->listInserted(*this, change);
        }
    }

    void ModelPrivate::applyListRemoved(const dini::ListRemovedChange &change) {
        if (const auto *binding = listBinding(change.list.containerId()); binding && binding->listRemoved) {
            binding->listRemoved(*this, change);
        }
    }

    void ModelPrivate::applyColumnUpdated(const dini::ColumnUpdatedChange &change) {
        invalidateRoleRelationCaches(change.column.containerId());
        if (const auto *binding = tableBinding(change.column.containerId()); binding && binding->columnUpdated) {
            binding->columnUpdated(*this, change);
            return;
        }
        if (const auto *binding = listBinding(change.column.containerId()); binding && binding->columnUpdated) {
            binding->columnUpdated(*this, change);
        }
    }

    void ModelPrivate::applyComputedColumnUpdated(const dini::ComputedColumnUpdatedChange &change) {
        if (const auto *binding = tableBinding(change.column.containerId()); binding && binding->computedColumnUpdated) {
            binding->computedColumnUpdated(*this, change);
            return;
        }
        if (const auto *binding = listBinding(change.column.containerId()); binding && binding->computedColumnUpdated) {
            binding->computedColumnUpdated(*this, change);
        }
    }

    void ModelPrivate::applyListRotated(const dini::ListRotatedChange &change) {
        if (const auto *binding = listBinding(change.list.containerId()); binding && binding->listRotated) {
            binding->listRotated(*this, change);
        }
    }

    void ModelPrivate::applyOperation(const dini::ChangeOperation &operation, const dini::ItemSnapshot *removedArrayRelation) {
        std::visit(orm::Overloaded {
                       [this](const dini::ItemInsertedChange &change) { applyItemInserted(change); },
                       [this](const dini::ItemRemovedChange &change) { applyItemRemoved(change.item, change.cascade); },
                       [this](const dini::CascadeRemovedChange &change) { applyItemRemoved(change.item, true); },
                       [this](const dini::ColumnUpdatedChange &change) { applyColumnUpdated(change); },
                       [this](const dini::ComputedColumnUpdatedChange &change) { applyComputedColumnUpdated(change); },
                       [this](const dini::ListInsertedChange &change) { applyListInserted(change); },
                       [this](const dini::ListRemovedChange &change) { applyListRemoved(change); },
                       [this](const dini::ListRotatedChange &change) { applyListRotated(change); },
                       [this, removedArrayRelation](const dini::BinarySplicedChange &change) {
                           if (const auto *binding = tableBinding(change.column.containerId()); binding && binding->binarySpliced) {
                               binding->binarySpliced(*this, change, removedArrayRelation);
                           }
                       },
                       [this, removedArrayRelation](const dini::BinaryRotatedChange &change) {
                           if (const auto *binding = tableBinding(change.column.containerId()); binding && binding->binaryRotated) {
                               binding->binaryRotated(*this, change, removedArrayRelation);
                           }
                       },
                   },
                   operation.payload());
    }

    Model::Model(Document *document, QObject *parent)
        : EntityObject(modelHandleFromDocument(document), this, parent), d_ptr(new ModelPrivate(this, document)) {
        d_ptr->initialize();
    }

    Model::~Model() {
        Q_D(Model);
        d->destroying = true;
        d->subscription.disconnect();
        const auto clearNotePhonemes = [](const QObjectList &objects) {
            for (auto *child : objects) {
                if (auto *note = qobject_cast<Note *>(child)) {
                    PhonemeSequencePrivate::get(note->originalPhonemes())->clearOriginalItemsForModelDestruction();
                }
            }
        };
        clearNotePhonemes(children());
        for (const auto &group : d->entityGroups) {
            if (group) {
                group->stopTracking();
                clearNotePhonemes(group->children());
            }
        }
    }

    Document *Model::document() const {
        Q_D(const Model);
        return d->document;
    }

    QString Model::projectName() const {
        Q_D(const Model);
        return d->projectName;
    }

    void Model::setProjectName(const QString &projectName) {
        Q_D(Model);
        d->update(handle(), Schema::modelProjectNameColumn(), orm::valueFromString(projectName));
    }

    QString Model::projectAuthor() const {
        Q_D(const Model);
        return d->projectAuthor;
    }

    void Model::setProjectAuthor(const QString &projectAuthor) {
        Q_D(Model);
        d->update(handle(), Schema::modelProjectAuthorColumn(), orm::valueFromString(projectAuthor));
    }

    int Model::globalCentShift() const {
        Q_D(const Model);
        return d->globalCentShift;
    }

    void Model::setGlobalCentShift(int globalCentShift) {
        Q_D(Model);
        d->update(handle(), Schema::modelGlobalCentShiftColumn(), dini::Value(static_cast<std::int64_t>(globalCentShift)));
    }

    bool Model::multiChannelOutput() const {
        Q_D(const Model);
        return d->multiChannelOutput;
    }

    void Model::setMultiChannelOutput(bool multiChannelOutput) {
        Q_D(Model);
        d->update(handle(), Schema::modelMultiChannelOutputColumn(), dini::Value(multiChannelOutput));
    }

    double Model::gain() const {
        Q_D(const Model);
        return d->gain;
    }

    void Model::setGain(double gain) {
        Q_D(Model);
        d->update(handle(), Schema::modelGainColumn(), dini::Value(gain));
    }

    double Model::pan() const {
        Q_D(const Model);
        return d->pan;
    }

    void Model::setPan(double pan) {
        Q_D(Model);
        d->update(handle(), Schema::modelPanColumn(), dini::Value(pan));
    }

    bool Model::mute() const {
        Q_D(const Model);
        return d->mute;
    }

    void Model::setMute(bool mute) {
        Q_D(Model);
        d->update(handle(), Schema::modelMuteColumn(), dini::Value(mute));
    }

    bool Model::loopEnabled() const {
        Q_D(const Model);
        return d->loopEnabled;
    }

    void Model::setLoopEnabled(bool loopEnabled) {
        Q_D(Model);
        d->update(handle(), Schema::modelLoopEnabledColumn(), dini::Value(loopEnabled));
    }

    int Model::loopStart() const {
        Q_D(const Model);
        return d->loopStart;
    }

    void Model::setLoopStart(int loopStart) {
        Q_D(Model);
        d->update(handle(), Schema::modelLoopStartColumn(), dini::Value(static_cast<std::int64_t>(loopStart)));
    }

    int Model::loopLength() const {
        Q_D(const Model);
        return d->loopLength;
    }

    void Model::setLoopLength(int loopLength) {
        Q_D(Model);
        d->update(handle(), Schema::modelLoopLengthColumn(), dini::Value(static_cast<std::int64_t>(loopLength)));
    }

    LabelSequence *Model::labels() const {
        Q_D(const Model);
        return d->labels;
    }

    KeySignatureSequence *Model::keySignatures() const {
        Q_D(const Model);
        return d->keySignatures;
    }

    TempoSequence *Model::tempos() const {
        Q_D(const Model);
        return d->tempos;
    }

    TimeSignatureSequence *Model::timeSignatures() const {
        Q_D(const Model);
        return d->timeSignatures;
    }

    TrackList *Model::tracks() const {
        Q_D(const Model);
        return d->tracks;
    }

    AudioDSPList *Model::audioDSPs() const {
        Q_D(const Model);
        return d->audioDSPs;
    }

    opendspx::Model Model::toOpenDSPX() const {
        Q_D(const Model);
        auto target = opendspx::Model{
            .content = {
                .global = {
                    .author = projectAuthor().toStdString(),
                    .name = projectName().toStdString(),
                    .centShift = globalCentShift(),
                },
                .master = {
                    .control = {
                        .gain = conv::toDecibel(gain()),
                        .pan = pan(),
                        .mute = mute(),
                    }
                },
                .timeline = {
                    .labels = labels()->toOpenDSPX(),
                    .tempos = tempos()->toOpenDSPX(),
                    .timeSignatures = timeSignatures()->toOpenDSPX(),
                },
                .tracks = tracks()->toOpenDSPX(),
            }
        };
        target.content.workspace = conv::deserializeWorkspace(d->workspace());
        auto &diffscope = target.content.workspace["diffscope"];
        stdc::json::Object loop;
        loop["enabled"] = loopEnabled();
        loop["start"] = loopStart();
        loop["length"] = loopLength();
        diffscope["loop"] = std::move(loop);
        stdc::json::Object master;
        master["multiChannelOutput"] = multiChannelOutput();
        diffscope["master"] = std::move(master);
        diffscope["keySignatures"] = keySignatures()->toOpenDSPX();
        diffscope["audioDSP"] = audioDSPs()->toOpenDSPX();
        OpenDSPXConversion::convertModelToOpenDSPX(this, target);
        return target;

    }

    void Model::fromOpenDSPX(const opendspx::Model &model) {
        if (ModelPrivate::get(this)->deferMutation(this, &Model::fromOpenDSPX, model)) {
            return;
        }
        Q_D(Model);
        d->setWorkspace(conv::serializeWorkspace(model.content.workspace));
        setProjectAuthor(QString::fromStdString(model.content.global.author));
        setProjectName(QString::fromStdString(model.content.global.name));
        setGlobalCentShift(model.content.global.centShift);
        setGain(conv::fromDecibel(model.content.master.control.gain));
        setPan(model.content.master.control.pan);
        setMute(model.content.master.control.mute);
        labels()->fromOpenDSPX(model.content.timeline.labels);
        tempos()->fromOpenDSPX(model.content.timeline.tempos);
        timeSignatures()->fromOpenDSPX(model.content.timeline.timeSignatures);
        tracks()->fromOpenDSPX(model.content.tracks);
        if (auto it = model.content.workspace.find("diffscope"); it != model.content.workspace.end()) {
            const auto &workspace = it->second;
            if (auto v = conv::optionalChain(workspace, "loop", "enabled"); v.isBool()) {
                setLoopEnabled(v.toBool());
            }
            if (auto v = conv::optionalChain(workspace, "loop", "start"); v.isInt() && v.toInt() >= 0) {
                setLoopStart(static_cast<int>(v.toInt()));
            }
            if (auto v = conv::optionalChain(workspace, "loop", "length"); v.isInt() && v.toInt() > 0) {
                setLoopLength(static_cast<int>(v.toInt()));
            }
            if (auto v = conv::optionalChain(workspace, "master", "multiChannelOutput"); v.isBool()) {
                setMultiChannelOutput(v.toBool());
            }
            if (auto v = conv::optionalChain(workspace, "keySignatures"); v.isArray()) {
                keySignatures()->fromOpenDSPX(v);
            }
            if (auto v = conv::optionalChain(workspace, "audioDSP"); v.isArray()) {
                audioDSPs()->fromOpenDSPX(v.toArray());
            }
        }
        OpenDSPXConversion::convertModelFromOpenDSPX(this, model);
    }

    Label *Model::createLabel() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::labelTable(), {
            dini::ColumnValue {.column = Schema::labelParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<Label>(orm::handleFromId(id));
    }

    KeySignature *Model::createKeySignature() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::keySignatureTable(), {
            dini::ColumnValue {.column = Schema::keySignatureParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<KeySignature>(orm::handleFromId(id));
    }

    Tempo *Model::createTempo() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::tempoTable(), {
            dini::ColumnValue {.column = Schema::tempoParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<Tempo>(orm::handleFromId(id));
    }

    TimeSignature *Model::createTimeSignature() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::timeSignatureTable(), {
            dini::ColumnValue {.column = Schema::timeSignatureParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<TimeSignature>(orm::handleFromId(id));
    }

    Track *Model::createTrack() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::trackList(), dini::Value::null(), 0, {{}}).front();
        return d->ensure<Track>(orm::handleFromId(id));
    }

    AudioClip *Model::createAudioClip() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::clipTable(), {
            dini::ColumnValue {.column = Schema::clipParent().column(), .value = dini::Value::null()},
        }, Schema::audioClipVariant());
        return d->ensure<AudioClip>(orm::handleFromId(id));
    }

    AudioDSP *Model::createAudioDSP() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::audioDSPList(), dini::Value::null(), 0, {{}}).front();
        return d->ensure<AudioDSP>(orm::handleFromId(id));
    }

    SingingClip *Model::createSingingClip() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::clipTable(), {
            dini::ColumnValue {.column = Schema::clipParent().column(), .value = dini::Value::null()},
        }, Schema::singingClipVariant());
        return d->ensure<SingingClip>(orm::handleFromId(id));
    }

    Note *Model::createNote() {
        Q_D(Model);
        auto *transaction = d->requireImmediateTransaction();
        d->creatingNote = true;
        dini::ItemId id = 0;
        try {
            id = transaction->insert(Schema::noteTable(), {
                dini::ColumnValue {.column = Schema::noteParent().column(), .value = dini::Value::null()},
            });
        } catch (...) {
            d->creatingNote = false;
            throw;
        }
        d->creatingNote = false;
        auto *note = d->ensure<Note>(orm::handleFromId(id));
        return note;
    }

    Phoneme *Model::createPhoneme() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::phonemeTable(), {
            dini::ColumnValue {.column = Schema::phonemeParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<Phoneme>(orm::handleFromId(id));
    }

    Phoneme *Model::createOriginalPhoneme() {
        Q_D(Model);
        if (d->recordingTransaction()) {
            throw dini::TransactionError("create detached ORM objects before opening a batch");
        }
        Handle handle;
        do {
            handle = Handle {originalPhonemeHandleFlag | d->nextOriginalPhonemeHandleId++};
        } while (d->phonemeObjects.contains(handle) || d->engine->contains(orm::idFromHandle(handle)));

        auto *phoneme = PhonemePrivate::create(handle, this, Phoneme::Original);
        d->phonemeObjects.insert(handle, phoneme);
        return phoneme;
    }

    Parameter *Model::createParameter() {
        Q_D(Model);
        auto *transaction = d->requireImmediateTransaction();
        d->creatingParameterRelations = true;
        dini::ItemId id = 0;
        try {
            id = transaction->insert(Schema::parameterTable(), {
                dini::ColumnValue {.column = Schema::parameterParent().column(), .value = dini::Value::null()},
                dini::ColumnValue {.column = Schema::parameterKeyColumn(), .value = dini::Value::null()},
            });
        } catch (...) {
            d->creatingParameterRelations = false;
            throw;
        }
        d->creatingParameterRelations = false;
        const auto parameterValue = dini::Value(static_cast<std::uint64_t>(id));
        const auto freeTransformRelationId = transaction->insert(Schema::parameterFreeValueRelation(), {
            dini::ColumnValue {.column = Schema::freeValueRelationParent().column(), .value = parameterValue},
            dini::ColumnValue {.column = Schema::freeValueRelationRoleColumn(), .value = dini::Value(static_cast<std::int64_t>(FreeValueDataArray::Transform))},
        });
        const auto freeEditedRelationId = transaction->insert(Schema::parameterFreeValueRelation(), {
            dini::ColumnValue {.column = Schema::freeValueRelationParent().column(), .value = parameterValue},
            dini::ColumnValue {.column = Schema::freeValueRelationRoleColumn(), .value = dini::Value(static_cast<std::int64_t>(FreeValueDataArray::Edited))},
        });
        const auto anchorTransformRelationId = transaction->insert(Schema::parameterAnchorNodeRelationTable(), {
            dini::ColumnValue {.column = Schema::parameterAnchorNodeRelationParent().column(), .value = parameterValue},
            dini::ColumnValue {.column = Schema::parameterAnchorNodeRelationRoleColumn(), .value = dini::Value(static_cast<std::int64_t>(AnchorNodeSequence::Transform))},
        });
        const auto anchorEditedRelationId = transaction->insert(Schema::parameterAnchorNodeRelationTable(), {
            dini::ColumnValue {.column = Schema::parameterAnchorNodeRelationParent().column(), .value = parameterValue},
            dini::ColumnValue {.column = Schema::parameterAnchorNodeRelationRoleColumn(), .value = dini::Value(static_cast<std::int64_t>(AnchorNodeSequence::Edited))},
        });
        auto *parameter = d->ensure<Parameter>(orm::handleFromId(id));
        auto *freeTransform = FreeValueDataArrayPrivate::get(parameter->freeTransform());
        freeTransform->cachedRelationHandle = orm::handleFromId(freeTransformRelationId);
        freeTransform->cachedRelationEpoch = d->roleRelationCacheEpoch;
        auto *freeEdited = FreeValueDataArrayPrivate::get(parameter->freeEdited());
        freeEdited->cachedRelationHandle = orm::handleFromId(freeEditedRelationId);
        freeEdited->cachedRelationEpoch = d->roleRelationCacheEpoch;
        auto *anchorTransform = AnchorNodeSequencePrivate::get(parameter->anchorTransform());
        anchorTransform->cachedRelationHandle = orm::handleFromId(anchorTransformRelationId);
        anchorTransform->cachedRelationEpoch = d->roleRelationCacheEpoch;
        auto *anchorEdited = AnchorNodeSequencePrivate::get(parameter->anchorEdited());
        anchorEdited->cachedRelationHandle = orm::handleFromId(anchorEditedRelationId);
        anchorEdited->cachedRelationEpoch = d->roleRelationCacheEpoch;
        return parameter;
    }

    AnchorNode *Model::createAnchorNode() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::anchorNodeTable(), {
            dini::ColumnValue {.column = Schema::anchorNodeParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<AnchorNode>(orm::handleFromId(id));
    }

    Sources *Model::createSources() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::sourcesTable(), {
            dini::ColumnValue {.column = Schema::sourcesParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<Sources>(orm::handleFromId(id));
    }

    SingleSinger *Model::createSingleSinger() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::singerList(),
                                                        dini::Value::null(),
                                                        0,
                                                        {{.variant = Schema::singleSingerVariant()}}).front();
        return d->ensure<SingleSinger>(orm::handleFromId(id));
    }

    MixedSinger *Model::createMixedSinger() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::singerList(),
                                                        dini::Value::null(),
                                                        0,
                                                        {{.variant = Schema::mixedSingerVariant()}}).front();
        return d->ensure<MixedSinger>(orm::handleFromId(id));
    }

    DynamicMixingAnchor *Model::createDynamicMixingAnchor() {
        Q_D(Model);
        const auto id = d->requireImmediateTransaction()->insert(Schema::dynamicMixingAnchorTable(), {
            dini::ColumnValue {.column = Schema::dynamicMixingAnchorParent().column(), .value = dini::Value::null()},
        });
        return d->ensure<DynamicMixingAnchor>(orm::handleFromId(id));
    }

    bool Model::destroyItem(EntityObject *item) {
        Q_D(Model);
        if (d->deferMutation(this, &Model::destroyItem, item)) {
            return true;
        }
        if (!item || item->model() != this || !item->handle()) {
            return false;
        }
        if (auto *phoneme = qobject_cast<Phoneme *>(item); phoneme && phoneme->role() == Phoneme::Original) {
            if (d->phonemeObjects.value(phoneme->handle()) != phoneme) {
                return false;
            }
            if (auto *sequence = phoneme->phonemeSequence()) {
                sequence->removeItem(phoneme);
            }
            d->phonemeObjects.remove(phoneme->handle());
            phoneme->deleteLater();
            return true;
        }
        d->requireTransaction()->remove(orm::idFromHandle(item->handle()));
        return true;
    }

    bool Model::destroyItems(const QList<EntityObject *> &items) {
        Q_D(Model);
        std::vector<dini::ItemId> ids;
        ids.reserve(items.size());
        for (auto *item : items) {
            if (!item || item->model() != this || !item->handle()) return false;
            if (auto *phoneme = qobject_cast<Phoneme *>(item); phoneme && phoneme->role() == Phoneme::Original) return false;
            ids.push_back(orm::idFromHandle(item->handle()));
        }
        d->requireTransaction()->removeMany(std::move(ids));
        return true;
    }

    QObject *Model::find(const QMetaObject &t, Handle handle) {
        Q_D(Model);
        if (!handle) {
            return nullptr;
        }
        if (&t == &Model::staticMetaObject) {
            return handle == this->handle() ? const_cast<Model *>(this) : nullptr;
        } else if (&t == &EntityObject::staticMetaObject && handle == this->handle()) {
            return const_cast<Model *>(this);
        }

        const auto matches = [&t](const QMetaObject &type, const QMetaObject *base = nullptr) {
            return &t == &EntityObject::staticMetaObject || &t == &type || (base && &t == base);
        };

        if (matches(Label::staticMetaObject)) {
            if (auto *object = d->ensure<Label>(handle)) {
                return object;
            }
        }
        if (matches(AnchorNode::staticMetaObject)) {
            if (auto *object = d->ensure<AnchorNode>(handle)) {
                return object;
            }
        }
        if (matches(Note::staticMetaObject)) {
            if (auto *object = d->ensure<Note>(handle)) {
                return object;
            }
        }
        if (matches(DynamicMixingAnchor::staticMetaObject)) {
            if (auto *object = d->ensure<DynamicMixingAnchor>(handle)) {
                return object;
            }
        }
        if (matches(Parameter::staticMetaObject)) {
            if (auto *object = d->ensure<Parameter>(handle)) {
                return object;
            }
        }
        if (matches(Phoneme::staticMetaObject)) {
            if (auto *object = d->find<Phoneme>(handle)) {
                return object;
            }
            if (auto *object = d->ensure<Phoneme>(handle)) {
                return object;
            }
        }
        if (matches(SingleSinger::staticMetaObject, &Singer::staticMetaObject)) {
            if (auto *object = d->ensure<SingleSinger>(handle)) {
                return object;
            }
        }
        if (matches(MixedSinger::staticMetaObject, &Singer::staticMetaObject)) {
            if (auto *object = d->ensure<MixedSinger>(handle)) {
                return object;
            }
        }
        if (matches(KeySignature::staticMetaObject)) {
            if (auto *object = d->ensure<KeySignature>(handle)) {
                return object;
            }
        }
        if (matches(Tempo::staticMetaObject)) {
            if (auto *object = d->ensure<Tempo>(handle)) {
                return object;
            }
        }
        if (matches(TimeSignature::staticMetaObject)) {
            if (auto *object = d->ensure<TimeSignature>(handle)) {
                return object;
            }
        }
        if (matches(Track::staticMetaObject)) {
            if (auto *object = d->ensure<Track>(handle)) {
                return object;
            }
        }
        if (matches(AudioClip::staticMetaObject, &Clip::staticMetaObject)) {
            if (auto *object = d->ensure<AudioClip>(handle)) {
                return object;
            }
        }
        if (matches(AudioDSP::staticMetaObject)) {
            if (auto *object = d->ensure<AudioDSP>(handle)) {
                return object;
            }
        }
        if (matches(SingingClip::staticMetaObject, &Clip::staticMetaObject)) {
            if (auto *object = d->ensure<SingingClip>(handle)) {
                return object;
            }
        }
        if (matches(Sources::staticMetaObject)) {
            if (auto *object = d->ensure<Sources>(handle)) {
                return object;
            }
        }

        if (&t == &Singer::staticMetaObject || &t == &EntityObject::staticMetaObject) {
            if (auto *object = d->ensure<Singer>(handle)) {
                return object;
            }
        }
        if (&t == &Clip::staticMetaObject || &t == &EntityObject::staticMetaObject) {
            if (auto *object = d->ensure<Clip>(handle)) {
                return object;
            }
        }
        if (&t == &EntityObject::staticMetaObject) {
            return nullptr;
        }
        return nullptr;
    }

}


#include "moc_Model.cpp"
