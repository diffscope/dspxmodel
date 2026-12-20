#ifndef DSPXMODEL_MODEL_P_H
#define DSPXMODEL_MODEL_P_H

#include <dspxmodelORM/Model.h>

#include <cstdint>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <QHash>
#include <QPointer>
#include <QSet>

#include <dini/types.h>
#include <dini/event.h>
#include <dini/engine.h>
#include <dini/errors.h>
#include <dini/transaction.h>

#include <dspxmodelORM/private/ORMUtils_p.h>
#include <dspxmodelORM/private/AnchorNode_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/AudioClip_p.h>
#include <dspxmodelORM/private/AudioDSP_p.h>
#include <dspxmodelORM/private/Clip_p.h>
#include <dspxmodelORM/private/DynamicMixingAnchor_p.h>
#include <dspxmodelORM/private/Label_p.h>
#include <dspxmodelORM/private/KeySignature_p.h>
#include <dspxmodelORM/private/Note_p.h>
#include <dspxmodelORM/private/Parameter_p.h>
#include <dspxmodelORM/private/Phoneme_p.h>
#include <dspxmodelORM/private/Singer_p.h>
#include <dspxmodelORM/private/SingleSinger_p.h>
#include <dspxmodelORM/private/SingingClip_p.h>
#include <dspxmodelORM/private/Sources_p.h>
#include <dspxmodelORM/private/MixedSinger_p.h>
#include <dspxmodelORM/private/Tempo_p.h>
#include <dspxmodelORM/private/TimeSignature_p.h>
#include <dspxmodelORM/private/Track_p.h>
#include <dspxmodelCore/Schema.h>

namespace dini {
    class DocumentEngine;
}

namespace dspx {

    namespace orm {
        struct ListBinding;
        struct TableBinding;
    }

    class ModelPrivate {
        Q_DECLARE_PUBLIC(Model)
    public:
        class EntityGroup;

        ModelPrivate(Model *q, Document *document);
        ~ModelPrivate();

        DSPXMODEL_DECLARE_GET(Model)

        void initialize();
        void syncModel(bool notify);
        bool applyModelColumn(const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void refreshContainers(bool notify);
        void handleEvent(const dini::EngineEvent &event);
        void restoreBinaryCaches(const dini::ChangeSet &changeSet);
        void applyOperation(const dini::ChangeOperation &operation, const dini::ItemSnapshot *removedArrayRelation);
        void applyItemInserted(const dini::ItemInsertedChange &change);
        void applyItemRemoved(const dini::ItemSnapshot &snapshot, bool cascade);
        void applyListInserted(const dini::ListInsertedChange &change);
        void applyListRemoved(const dini::ListRemovedChange &change);
        void applyColumnUpdated(const dini::ColumnUpdatedChange &change);
        void applyComputedColumnUpdated(const dini::ComputedColumnUpdatedChange &change);
        void applyListRotated(const dini::ListRotatedChange &change);
        dini::ByteArray workspace() const;
        void setWorkspace(dini::ByteArray workspace);

        bool isModelValue(const dini::Value &value) const;
        dini::Transaction *requireTransaction() const;
        dini::Transaction *requireImmediateTransaction() const;
        dini::Transaction *recordingTransaction() const;
        QObject *entityParent();

        bool recordAssociation(EntityObject *item, const dini::ColumnHandle &column,
                               dini::Value expected, dini::Value value) {
            auto *transaction = recordingTransaction();
            if (!transaction || transaction->batchMode() != dini::Transaction::BatchMode::Coalesced ||
                !item || item->model() != q_ptr) {
                return false;
            }
            transaction->updateAssociation(orm::idFromHandle(item->handle()), column,
                                           std::move(expected), std::move(value));
            return true;
        }

        bool recordListInsertion(dini::ListHandle list, dini::Value association, int index, EntityObject *item) {
            auto *transaction = recordingTransaction();
            if (!transaction || transaction->batchMode() != dini::Transaction::BatchMode::Coalesced ||
                association.isNull() || index < 0 || !item || item->model() != q_ptr) return false;
            transaction->attachListItem(std::move(list), std::move(association), static_cast<std::size_t>(index),
                                        orm::idFromHandle(item->handle()));
            return true;
        }

        bool recordListRemoval(dini::ListHandle list, dini::Value association, int index) {
            auto *transaction = recordingTransaction();
            if (!transaction || transaction->batchMode() != dini::Transaction::BatchMode::Coalesced ||
                association.isNull() || index < 0) return false;
            transaction->detachListItem(std::move(list), std::move(association), static_cast<std::size_t>(index));
            return true;
        }

        bool recordListRotation(dini::ListHandle list, dini::Value association, int first, int middle, int last) {
            auto *transaction = recordingTransaction();
            if (!transaction || transaction->batchMode() != dini::Transaction::BatchMode::Coalesced ||
                association.isNull() || first < 0 || middle < first || last < middle) return false;
            transaction->rotate(std::move(list), std::move(association),
                {.startIndex = static_cast<std::size_t>(first), .count = static_cast<std::size_t>(last - first),
                 .offset = static_cast<std::ptrdiff_t>(middle - first)});
            return true;
        }

        template <typename Callback>
        void applyBatch(Callback callback) {
            auto *transaction = requireTransaction();
            if (transaction->isApplyingBatch()) {
                // A deferred fromOpenDSPX adapter is already being applied.
                // Its writes must execute before the adapter returns.
                callback();
                return;
            }
            transaction->beginBatch();
            try {
                callback();
                transaction->applyBatch();
            } catch (...) {
                if (transaction->state() == dini::TransactionState::Active && transaction->isBatching()) {
                    transaction->discardBatch();
                }
                throw;
            }
        }

        template <typename Sequence>
        void clearAssociatedSequence(Sequence *sequence) {
            const auto range = sequence->asRange();
            const QList<decltype(sequence->firstItem())> items(range.begin(), range.end());
            applyBatch([&] {
                for (auto *item : items) sequence->removeItem(item);
            });
        }

        template <typename Sequence, typename Item>
        void insertAssociatedItems(Sequence *sequence, const QList<Item *> &items) {
            applyBatch([&] {
                for (auto *item : items) sequence->insertItem(item);
            });
        }

        template <typename Object, typename Result, typename... Args, typename... Values>
        bool deferMutation(Object *object, Result (Object::*method)(Args...), Values &&...values) {
            auto *transaction = recordingTransaction();
            if (!transaction) {
                return false;
            }
            transaction->deferBatchOperation(
                [object = QPointer<Object>(object), method,
                 arguments = std::make_tuple(captureMutationArgument(std::forward<Values>(values))...)](dini::Transaction &) {
                    if (!object) {
                        throw dini::TransactionError("batched ORM mutation target no longer exists");
                    }
                    std::apply([&](const auto &...args) {
                        if constexpr (std::is_void_v<Result>) {
                            ((*object).*method)(args()...);
                        } else if (!((*object).*method)(args()...)) {
                            throw dini::ConstraintError("batched ORM mutation was rejected");
                        }
                    }, arguments);
                });
            return true;
        }

        template <typename T>
        static auto captureMutationArgument(T &&value) {
            using Value = std::decay_t<T>;
            if constexpr (std::is_pointer_v<Value>) {
                return [object = QPointer<std::remove_pointer_t<Value>>(value), nonnull = value != nullptr]() -> Value {
                    if (nonnull && !object) {
                        throw dini::TransactionError("batched ORM mutation argument no longer exists");
                    }
                    return object.data();
                };
            } else {
                return [argument = std::forward<T>(value)]() -> const Value & { return argument; };
            }
        }

        const orm::TableBinding *tableBinding(dini::ContainerId containerId) const;
        const orm::ListBinding *listBinding(dini::ContainerId containerId) const;
        void invalidateRoleRelationCaches(dini::ContainerId containerId);

        template <typename T>
        QHash<Handle, T *> &objectMap() {
            if constexpr (std::is_same_v<T, Label>) {
                return labelObjects;
            } else if constexpr (std::is_same_v<T, AnchorNode>) {
                return anchorNodeObjects;
            } else if constexpr (std::is_same_v<T, Note>) {
                return noteObjects;
            } else if constexpr (std::is_same_v<T, DynamicMixingAnchor>) {
                return dynamicMixingAnchorObjects;
            } else if constexpr (std::is_same_v<T, Parameter>) {
                return parameterObjects;
            } else if constexpr (std::is_same_v<T, Phoneme>) {
                return phonemeObjects;
            } else if constexpr (std::is_same_v<T, Singer>) {
                return singerObjects;
            } else if constexpr (std::is_same_v<T, SingleSinger>) {
                return singleSingerObjects;
            } else if constexpr (std::is_same_v<T, MixedSinger>) {
                return mixedSingerObjects;
            } else if constexpr (std::is_same_v<T, KeySignature>) {
                return keySignatureObjects;
            } else if constexpr (std::is_same_v<T, Tempo>) {
                return tempoObjects;
            } else if constexpr (std::is_same_v<T, TimeSignature>) {
                return timeSignatureObjects;
            } else if constexpr (std::is_same_v<T, Track>) {
                return trackObjects;
            } else if constexpr (std::is_same_v<T, Clip>) {
                return clipObjects;
            } else if constexpr (std::is_same_v<T, AudioClip>) {
                return audioClipObjects;
            } else if constexpr (std::is_same_v<T, AudioDSP>) {
                return audioDSPObjects;
            } else if constexpr (std::is_same_v<T, SingingClip>) {
                return singingClipObjects;
            } else if constexpr (std::is_same_v<T, Sources>) {
                return sourcesObjects;
            } else {
                static_assert(std::is_same_v<T, void>);
                return {};
            }
        }

        template <typename T>
        const QHash<Handle, T *> &objectMap() const {
            return const_cast<ModelPrivate *>(this)->objectMap<T>();
        }

        template <typename T>
        static T *createObject(Handle handle, Model *model) {
            if constexpr (std::is_same_v<T, Label>) {
                return LabelPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, AnchorNode>) {
                return AnchorNodePrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, Note>) {
                return NotePrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, DynamicMixingAnchor>) {
                return DynamicMixingAnchorPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, Parameter>) {
                return ParameterPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, Phoneme>) {
                return PhonemePrivate::create(handle, model, Phoneme::Edited);
            } else if constexpr (std::is_same_v<T, SingleSinger>) {
                return SingleSingerPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, MixedSinger>) {
                return MixedSingerPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, KeySignature>) {
                return KeySignaturePrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, Tempo>) {
                return TempoPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, TimeSignature>) {
                return TimeSignaturePrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, Track>) {
                return TrackPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, AudioClip>) {
                return AudioClipPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, AudioDSP>) {
                return AudioDSPPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, SingingClip>) {
                return SingingClipPrivate::create(handle, model);
            } else if constexpr (std::is_same_v<T, Sources>) {
                return SourcesPrivate::create(handle, model);
            } else {
                static_assert(std::is_same_v<T, void>);
                return nullptr;
            }
        }

        template <typename T>
        T *ensure(Handle handle) {
            if (!handle) {
                return nullptr;
            }
            if (auto it = objectMap<T>().find(handle); it != objectMap<T>().end()) {
                return it.value();
            }
            if (!engine->contains(orm::idFromHandle(handle))) {
                return nullptr;
            }
            return ensure<T>(engine->read(orm::idFromHandle(handle)));
        }

        template <typename T>
        T *ensure(const dini::ItemSnapshot &snapshot) {
            Q_Q(Model);
            if constexpr (std::is_same_v<T, Label>) {
                if (!orm::isContainer(snapshot, Schema::labelTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, AnchorNode>) {
                if (!orm::isContainer(snapshot, Schema::anchorNodeTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Note>) {
                if (!orm::isContainer(snapshot, Schema::noteTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, DynamicMixingAnchor>) {
                if (!orm::isContainer(snapshot, Schema::dynamicMixingAnchorTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Parameter>) {
                if (!orm::isContainer(snapshot, Schema::parameterTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Phoneme>) {
                if (!orm::isContainer(snapshot, Schema::phonemeTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Singer>) {
                if (!orm::isContainer(snapshot, Schema::singerList())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, SingleSinger>) {
                if (!orm::isContainer(snapshot, Schema::singerList()) || !snapshot.variant.has_value() ||
                    snapshot.variant.value() != Schema::singleSingerVariant()) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, MixedSinger>) {
                if (!orm::isContainer(snapshot, Schema::singerList()) || !snapshot.variant.has_value() ||
                    snapshot.variant.value() != Schema::mixedSingerVariant()) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, KeySignature>) {
                if (!orm::isContainer(snapshot, Schema::keySignatureTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Tempo>) {
                if (!orm::isContainer(snapshot, Schema::tempoTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, TimeSignature>) {
                if (!orm::isContainer(snapshot, Schema::timeSignatureTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Track>) {
                if (!orm::isContainer(snapshot, Schema::trackList())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, AudioDSP>) {
                if (!orm::isContainer(snapshot, Schema::audioDSPList())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Clip>) {
                if (!orm::isContainer(snapshot, Schema::clipTable())) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, AudioClip>) {
                if (!orm::isContainer(snapshot, Schema::clipTable()) || !snapshot.variant.has_value() ||
                    snapshot.variant.value() != Schema::audioClipVariant()) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, SingingClip>) {
                if (!orm::isContainer(snapshot, Schema::clipTable()) || !snapshot.variant.has_value() ||
                    snapshot.variant.value() != Schema::singingClipVariant()) {
                    return nullptr;
                }
            } else if constexpr (std::is_same_v<T, Sources>) {
                if (!orm::isContainer(snapshot, Schema::sourcesTable())) {
                    return nullptr;
                }
            } else {
                static_assert(std::is_same_v<T, void>);
            }
            const auto handle = orm::handleFromId(snapshot.id);
            if (auto it = objectMap<T>().find(handle); it != objectMap<T>().end()) {
                return it.value();
            }
            if constexpr (std::is_same_v<T, Clip>) {
                Clip *object = nullptr;
                if (snapshot.variant.has_value() && snapshot.variant.value() == Schema::audioClipVariant()) {
                    object = AudioClipPrivate::create(handle, q);
                    audioClipObjects.insert(handle, static_cast<AudioClip *>(object));
                } else if (snapshot.variant.has_value() && snapshot.variant.value() == Schema::singingClipVariant()) {
                    object = SingingClipPrivate::create(handle, q);
                    singingClipObjects.insert(handle, static_cast<SingingClip *>(object));
                }
                if (!object) {
                    return nullptr;
                }
                clipObjects.insert(handle, object);
                orm::syncClipColumns(object, snapshot, false);
                return object;
            } else if constexpr (std::is_same_v<T, Singer>) {
                Singer *object = nullptr;
                if (snapshot.variant.has_value() && snapshot.variant.value() == Schema::singleSingerVariant()) {
                    object = SingleSingerPrivate::create(handle, q);
                    singleSingerObjects.insert(handle, static_cast<SingleSinger *>(object));
                } else if (snapshot.variant.has_value() && snapshot.variant.value() == Schema::mixedSingerVariant()) {
                    object = MixedSingerPrivate::create(handle, q);
                    mixedSingerObjects.insert(handle, static_cast<MixedSinger *>(object));
                }
                if (!object) {
                    return nullptr;
                }
                singerObjects.insert(handle, object);
                orm::syncSingerColumns(object, snapshot, false);
                return object;
            } else {
                if constexpr (std::is_same_v<T, AudioClip> || std::is_same_v<T, SingingClip>) {
                    if (auto it = clipObjects.find(handle); it != clipObjects.end()) {
                        if (auto *object = qobject_cast<T *>(it.value())) {
                            objectMap<T>().insert(handle, object);
                            return object;
                        }
                        return nullptr;
                    }
                }
                if constexpr (std::is_same_v<T, SingleSinger> || std::is_same_v<T, MixedSinger>) {
                    if (auto it = singerObjects.find(handle); it != singerObjects.end()) {
                        if (auto *object = qobject_cast<T *>(it.value())) {
                            objectMap<T>().insert(handle, object);
                            return object;
                        }
                        return nullptr;
                    }
                }
                auto *object = createObject<T>(handle, q);
                objectMap<T>().insert(handle, object);
                if constexpr (std::is_same_v<T, AudioClip> || std::is_same_v<T, SingingClip>) {
                    clipObjects.insert(handle, object);
                }
                if constexpr (std::is_same_v<T, SingleSinger> || std::is_same_v<T, MixedSinger>) {
                    singerObjects.insert(handle, object);
                }
                if constexpr (std::is_same_v<T, Label>) {
                    orm::syncLabelColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, AnchorNode>) {
                    orm::syncAnchorNodeColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, Note>) {
                    orm::syncNoteColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, DynamicMixingAnchor>) {
                    orm::syncDynamicMixingAnchorColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, Parameter>) {
                    orm::syncParameterColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, Phoneme>) {
                    orm::syncPhonemeColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, SingleSinger> || std::is_same_v<T, MixedSinger>) {
                    orm::syncSingerColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, KeySignature>) {
                    orm::syncKeySignatureColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, Tempo>) {
                    orm::syncTempoColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, TimeSignature>) {
                    orm::syncTimeSignatureColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, Track>) {
                    orm::syncTrackColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, AudioDSP>) {
                    orm::syncAudioDSPColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, AudioClip> || std::is_same_v<T, SingingClip>) {
                    orm::syncClipColumns(object, snapshot, false);
                } else if constexpr (std::is_same_v<T, Sources>) {
                    orm::syncSourcesColumns(object, snapshot, false);
                }
                return object;
            }
        }

        template <typename T>
        T *find(Handle handle) const {
            const auto it = objectMap<T>().find(handle);
            return it == objectMap<T>().end() ? nullptr : it.value();
        }

        void update(Handle handle, dini::ColumnHandle column, const dini::Value &value, const dini::AssociationUpdateOptions &options = {}) {
            requireTransaction()->update(orm::idFromHandle(handle), column, value, options);
        }

        void update(Handle handle, std::vector<dini::ColumnValue> values) {
            requireTransaction()->update(orm::idFromHandle(handle), std::move(values));
        }

        void updateIfChanged(Handle handle, dini::ColumnHandle column, dini::Value value) {
            const auto id = orm::idFromHandle(handle);
            if (auto *transaction = recordingTransaction()) {
                if (transaction->batchMode() == dini::Transaction::BatchMode::Coalesced) {
                    transaction->update(id, std::move(column), std::move(value));
                } else {
                    transaction->deferBatchOperation([engine = engine, id, column = std::move(column), value = std::move(value)]
                                                       (dini::Transaction &applying) {
                        if (engine->read(id, column) != value) applying.update(id, column, value);
                    });
                }
            } else if (engine->read(id, column) != value) {
                requireTransaction()->update(id, std::move(column), std::move(value));
            }
        }

        void rotate(dini::ListHandle list, const dini::Value &associationValue, int leftIndex, int middleIndex, int rightIndex) {
            requireTransaction()->rotate(list, associationValue, dini::ListRotation {
                .startIndex = static_cast<std::size_t>(leftIndex),
                .count = static_cast<std::size_t>(rightIndex - leftIndex),
                .offset = static_cast<std::ptrdiff_t>(middleIndex - leftIndex),
            });
        }

        Model *q_ptr = nullptr;
        Document *document = nullptr;
        dini::DocumentEngine *engine = nullptr;
        Handle modelHandle;
        dini::Subscription subscription;
        bool destroying = false;
        bool creatingNote = false;
        bool applyingArrayEvent = false;
        QSet<Handle> arrayOwnersInsertedByEvent;
        QSet<Handle> arrayOwnersLoadedFromFinalState;

        bool loadStoredArrays(Handle owner) {
            if (arrayOwnersInsertedByEvent.contains(owner)) {
                return false;
            }
            if (applyingArrayEvent) {
                arrayOwnersLoadedFromFinalState.insert(owner);
            }
            return true;
        }
        bool creatingParameterRelations = false;
        std::uint64_t roleRelationCacheEpoch = 1;

        LabelSequence *labels = nullptr;
        KeySignatureSequence *keySignatures = nullptr;
        TempoSequence *tempos = nullptr;
        TimeSignatureSequence *timeSignatures = nullptr;
        TrackList *tracks = nullptr;
        AudioDSPList *audioDSPs = nullptr;

        std::vector<QPointer<EntityGroup>> entityGroups;
        std::vector<QPointer<EntityGroup>> availableEntityGroups;

        std::vector<const orm::TableBinding *> tableBindings;
        std::vector<const orm::ListBinding *> listBindings;
        bool eventSnapshotOverridesActive = false;
        QHash<dini::ItemId, dini::ItemSnapshot> eventSnapshotOverrides;

        QHash<Handle, Label *> labelObjects;
        QHash<Handle, AnchorNode *> anchorNodeObjects;
        QHash<Handle, Note *> noteObjects;
        QHash<Handle, DynamicMixingAnchor *> dynamicMixingAnchorObjects;
        QHash<Handle, Parameter *> parameterObjects;
        QHash<Handle, Phoneme *> phonemeObjects;
        quint64 nextOriginalPhonemeHandleId = 1;
        QHash<Handle, Singer *> singerObjects;
        QHash<Handle, SingleSinger *> singleSingerObjects;
        QHash<Handle, MixedSinger *> mixedSingerObjects;
        QHash<Handle, KeySignature *> keySignatureObjects;
        QHash<Handle, Tempo *> tempoObjects;
        QHash<Handle, TimeSignature *> timeSignatureObjects;
        QHash<Handle, Track *> trackObjects;
        QHash<Handle, Clip *> clipObjects;
        QHash<Handle, AudioClip *> audioClipObjects;
        QHash<Handle, AudioDSP *> audioDSPObjects;
        QHash<Handle, SingingClip *> singingClipObjects;
        QHash<Handle, Sources *> sourcesObjects;

        QString projectName;
        QString projectAuthor;
        int globalCentShift = 0;
        bool multiChannelOutput = false;
        double gain = 1.0;
        double pan = 0.0;
        bool mute = false;
        bool loopEnabled = false;
        int loopStart = 0;
        int loopLength = 1920;
        dini::ByteArray workspaceData;
    };

    namespace orm {

        template <typename Related, typename Object>
        Related *resolvePreviousNextObject(Object *object, Handle handle) {
            return ModelPrivate::get(object->model())->template find<Related>(handle);
        }

    }

}

#endif // DSPXMODEL_MODEL_P_H
