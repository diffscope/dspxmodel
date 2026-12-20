#include "VibratoPointDataArray.h"
#include "VibratoPointDataArray_p.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include <QScopedValueRollback>

#include <dini/engine.h>
#include <dini/transaction.h>
#include <opendspx/controlpoint.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/private/DenseArray_p.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        using namespace orm;
        constexpr std::size_t recordSize = 16;

        dini::ByteArray encode(const QList<QPointF> &values) {
            dini::ByteArray bytes(byteOffset(static_cast<int>(values.size()), recordSize));
            for (qsizetype i = 0; i < values.size(); ++i) {
                auto *out = bytes.data() + i * recordSize;
                writeLittleEndian(out, std::bit_cast<std::uint64_t>(static_cast<double>(values[i].x())));
                writeLittleEndian(out + 8, std::bit_cast<std::uint64_t>(static_cast<double>(values[i].y())));
            }
            return bytes;
        }

        QList<QPointF> decode(const dini::ByteArray &bytes) {
            QList<QPointF> result;
            result.reserve(recordIndex(bytes.size(), recordSize));
            for (std::size_t i = 0; i < bytes.size(); i += recordSize) {
                const auto *in = bytes.data() + i;
                const auto x = std::bit_cast<double>(readLittleEndian<std::uint64_t>(in));
                const auto y = std::bit_cast<double>(readLittleEndian<std::uint64_t>(in + 8));
                result.append(QPointF(x, y));
            }
            return result;
        }

        VibratoPointDataArray *arrayForRelation(ModelPrivate &model, dini::ItemId id, const dini::ItemSnapshot *snapshot, bool inserting = false) {
            if (!snapshot && !model.engine->contains(id)) {
                return nullptr;
            }
            const auto parent = Schema::noteVibratoPointRelationParent().column();
            const auto roleColumn = Schema::noteVibratoPointRelationRoleColumn();
            const auto parentHandle = handleFromValue(snapshot ? snapshotValue(*snapshot, parent)
                                                               : model.engine->read(id, parent));
            if (model.arrayOwnersLoadedFromFinalState.contains(parentHandle)) {
                return nullptr;
            }
            auto *owner = model.find<Note>(parentHandle);
            if (!owner && inserting && model.arrayOwnersInsertedByEvent.contains(parentHandle)) {
                owner = model.ensure<Note>(parentHandle);
            }
            if (!owner) {
                return nullptr;
            }
            const auto role = (snapshot ? snapshotValue(*snapshot, roleColumn)
                                        : model.engine->read(id, roleColumn)).asInt64();
            if (role == VibratoPointDataArray::Amplitude) {
                return owner->vibratoAmplitudeControlPoints();
            }
            return role == VibratoPointDataArray::Frequency ? owner->vibratoFrequencyControlPoints() : nullptr;
        }

    }

    namespace orm {

        const TableBinding &vibratoPointRelationTableBinding() {
            static const TableBinding binding {
                .table = Schema::noteVibratoPointRelationTable(),
                .itemInserted = [](ModelPrivate &model, const dini::ItemInsertedChange &change) {
                    if (auto *array = arrayForRelation(model, change.item.id, &change.item, true)) {
                        const auto values = decode(snapshotValue(change.item, Schema::noteVibratoPointDataColumn()).asBinary());
                        if (!values.isEmpty() || array->size() != 0) {
                            applyDenseSplice<VibratoPointDataArrayPrivate>(array, 0, array->size(), values);
                        }
                    }
                },
                .itemRemoved = [](ModelPrivate &model, const dini::ItemSnapshot &snapshot, bool cascade) {
                    if (!cascade) {
                        if (auto *array = arrayForRelation(model, snapshot.id, &snapshot); array && array->size() != 0) {
                            applyDenseSplice<VibratoPointDataArrayPrivate>(array, 0, array->size(), QList<QPointF> {});
                        }
                    }
                },
                .columnUpdated = [](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                    if (change.column == Schema::noteVibratoPointDataColumn()) {
                        if (auto *array = arrayForRelation(model, change.itemId, currentEventSnapshot(model, change.itemId))) {
                            applyDenseSplice<VibratoPointDataArrayPrivate>(array, 0, array->size(), decode(change.newValue.asBinary()));
                        }
                    }
                },
                .binarySpliced = [](ModelPrivate &model, const dini::BinarySplicedChange &change, const dini::ItemSnapshot *snapshot) {
                    if (change.column == Schema::noteVibratoPointDataColumn()) {
                        if (auto *array = arrayForRelation(model, change.itemId, snapshot);
                            array && !VibratoPointDataArrayPrivate::get(array)->suppressNotifications) {
                            applyDenseSplice<VibratoPointDataArrayPrivate>(array, recordIndex(change.offset, recordSize),
                                                           recordIndex(change.removed.size(), recordSize), decode(change.inserted));
                        }
                    }
                },
                .binaryRotated = [](ModelPrivate &model, const dini::BinaryRotatedChange &change, const dini::ItemSnapshot *snapshot) {
                    if (change.column == Schema::noteVibratoPointDataColumn()) {
                        if (auto *array = arrayForRelation(model, change.itemId, snapshot)) {
                            applyDenseRotation<VibratoPointDataArrayPrivate>(array, recordIndex(change.first, recordSize),
                                                             recordIndex(change.middle, recordSize), recordIndex(change.last, recordSize));
                        }
                    }
                },
                .restoreBinaryCache = [](ModelPrivate &model, dini::ItemId id, const dini::ItemSnapshot *inserted) {
                    if (auto *array = arrayForRelation(model, id, inserted)) {
                        auto *d = VibratoPointDataArrayPrivate::get(array);
                        const QScopedValueRollback suppression(d->suppressNotifications, false);
                        const auto bytes = inserted ? dini::ByteArray {}
                                                    : model.engine->read(id, Schema::noteVibratoPointDataColumn()).asBinary();
                        applyDenseSplice<VibratoPointDataArrayPrivate>(array, 0, array->size(), decode(bytes));
                    }
                },
            };
            return binding;
        }

    }

    VibratoPointDataArrayPrivate::VibratoPointDataArrayPrivate(VibratoPointDataArray *q,
                                                               Note *note,
                                                               VibratoPointDataArray::VibratoPointRole role)
        : q_ptr(q), note(note), role(role), jsIterable(new JSIterable(q, JSIterable::DataArray)) {
    }

    Handle VibratoPointDataArrayPrivate::relationHandle() const {
        auto *modelData = ModelPrivate::get(note->model());
        return orm::resolveRoleRelation(*modelData,
                                        cachedRelationHandle,
                                        cachedRelationEpoch,
                                        Schema::noteVibratoPointRelationTable(),
                                        Schema::noteVibratoPointRelationParent(),
                                        note->handle(),
                                        Schema::noteVibratoPointRelationRoleColumn(),
                                        static_cast<std::int64_t>(role));
    }

    Handle VibratoPointDataArrayPrivate::ensureRelation(dini::Transaction &transaction) {
        if (const auto current = relationHandle()) {
            return current;
        }
        const auto id = transaction.insert(Schema::noteVibratoPointRelationTable(), {
            {Schema::noteVibratoPointRelationParent().column(), orm::valueFromHandle(note->handle())},
            {Schema::noteVibratoPointRelationRoleColumn(), dini::Value(static_cast<std::int64_t>(role))},
        });
        cachedRelationHandle = orm::handleFromId(id);
        cachedRelationEpoch = ModelPrivate::get(note->model())->roleRelationCacheEpoch;
        return cachedRelationHandle;
    }

    void VibratoPointDataArrayPrivate::refresh() {
        const auto relation = relationHandle();
        if (relation) {
            auto *modelData = ModelPrivate::get(note->model());
            items = decode(modelData->engine->read(orm::idFromHandle(relation), Schema::noteVibratoPointDataColumn()).asBinary());
            size = static_cast<int>(items.size());
        }
    }

    void VibratoPointDataArrayPrivate::applySplice(int index, int length, const QList<QPointF> &values, bool notify) {
        Q_Q(VibratoPointDataArray);
        if (index < 0 || length < 0 || index > items.size() || length > items.size() - index) {
            return;
        }
        const auto insertedCount = static_cast<int>(values.size());
        if (insertedCount < length) {
            items.remove(index + insertedCount, length - insertedCount);
        } else if (insertedCount > length) {
            const auto oldSize = items.size();
            items.resize(oldSize + insertedCount - length);
            std::ranges::move_backward(items.begin() + index + length,
                                       items.begin() + oldSize,
                                       items.end());
        }
        if (insertedCount > 0) {
            std::ranges::copy_n(values.cbegin(), insertedCount, items.begin() + index);
        }
        const auto newSize = static_cast<int>(items.size());
        const bool sizeChanged = size != newSize;
        size = newSize;
        if (!notify) {
            return;
        }
        if (sizeChanged) {
            emit q->sizeChanged(size);
        }
        emit q->itemsChanged();
    }

    void VibratoPointDataArrayPrivate::applyRotate(int leftIndex, int middleIndex, int rightIndex, bool notify) {
        Q_Q(VibratoPointDataArray);
        if (leftIndex < 0 || middleIndex < leftIndex || rightIndex < middleIndex || rightIndex > items.size()) {
            return;
        }
        std::rotate(items.begin() + leftIndex,
                    items.begin() + middleIndex,
                    items.begin() + rightIndex);
        if (notify) {
            emit q->itemsChanged();
        }
    }

    VibratoPointDataArray::VibratoPointDataArray(Note *note, VibratoPointRole role)
        : QObject(note), d_ptr(new VibratoPointDataArrayPrivate(this, note, role)) {
    }

    VibratoPointDataArray::~VibratoPointDataArray() = default;

    int VibratoPointDataArray::size() const {
        Q_D(const VibratoPointDataArray);
        return d->size;
    }

    QList<QPointF> VibratoPointDataArray::items() const {
        Q_D(const VibratoPointDataArray);
        return d->items;
    }

    QList<QPointF> VibratoPointDataArray::slice(int index, int length) const {
        if (index < 0 || length < 0) {
            return {};
        }
        Q_D(const VibratoPointDataArray);
        return d->items.mid(index, length);
    }

    bool VibratoPointDataArray::splice(int index, int length, const QList<QPointF> &values) {
        Q_D(VibratoPointDataArray);
        auto *modelData = ModelPrivate::get(note()->model());
        if (auto *transaction = modelData->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && index >= 0 && length >= 0 &&
            values.size() <= std::numeric_limits<int>::max()) {
            if (const auto relation = d->relationHandle()) {
                transaction->spliceBinary(orm::idFromHandle(relation), Schema::noteVibratoPointDataColumn(),
                    orm::byteOffset(index, recordSize), orm::byteOffset(length, recordSize), encode(values),
                    orm::maxDenseByteLength(recordSize));
                return true;
            }
        }
        if (ModelPrivate::get(note()->model())->deferMutation(this, &VibratoPointDataArray::splice, index, length, values)) {
            return true;
        }
        if (index < 0 || length < 0 || index > d->size || length > d->size - index ||
            values.size() > std::numeric_limits<int>::max() - (d->size - length)) {
            return false;
        }
        auto *transaction = modelData->requireTransaction();
        const auto relation = values.isEmpty() ? d->relationHandle() : d->ensureRelation(*transaction);
        emit aboutToSplice(index, length, values);
        if (length != 0 || !values.isEmpty()) {
            const QScopedValueRollback suppression(d->suppressNotifications, true);
            transaction->spliceBinary(orm::idFromHandle(relation), Schema::noteVibratoPointDataColumn(),
                                      orm::byteOffset(index, recordSize), orm::byteOffset(length, recordSize),
                                      encode(values));
        }
        d->applySplice(index, length, values, true);
        emit spliced(index, length, values);
        return true;
    }

    bool VibratoPointDataArray::rotate(int first, int middle, int last) {
        Q_D(VibratoPointDataArray);
        auto *modelData = ModelPrivate::get(note()->model());
        if (auto *transaction = modelData->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && first >= 0 &&
            middle >= first && last >= middle) {
            if (const auto relation = d->relationHandle()) {
                transaction->rotateBinary(orm::idFromHandle(relation), Schema::noteVibratoPointDataColumn(),
                    orm::byteOffset(first, recordSize), orm::byteOffset(middle, recordSize), orm::byteOffset(last, recordSize));
                return true;
            }
        }
        if (ModelPrivate::get(note()->model())->deferMutation(this, &VibratoPointDataArray::rotate, first, middle, last)) {
            return true;
        }
        if (first < 0 || middle < first || last < middle || last > d->size) {
            return false;
        }
        auto *transaction = modelData->requireTransaction();
        const auto relation = d->ensureRelation(*transaction);
        emit aboutToRotate(first, middle, last);
        if (relation) {
            const QScopedValueRollback suppression(d->suppressNotifications, true);
            transaction->rotateBinary(orm::idFromHandle(relation), Schema::noteVibratoPointDataColumn(),
                                      orm::byteOffset(first, recordSize), orm::byteOffset(middle, recordSize),
                                      orm::byteOffset(last, recordSize));
        }
        d->applyRotate(first, middle, last, true);
        emit rotated(first, middle, last);
        return true;
    }

    VibratoPointDataArray::VibratoPointRole VibratoPointDataArray::role() const {
        Q_D(const VibratoPointDataArray);
        return d->role;
    }

    Note *VibratoPointDataArray::note() const {
        Q_D(const VibratoPointDataArray);
        return d->note;
    }

    std::vector<opendspx::ControlPoint> VibratoPointDataArray::toOpenDSPX() const {
        std::vector<opendspx::ControlPoint> result;
        const auto source = items();
        result.reserve(static_cast<std::size_t>(source.size()));
        for (const auto &point : source) {
            result.push_back(opendspx::ControlPoint {
                .x = point.x(),
                .y = point.y(),
            });
        }
        return result;
    }

    void VibratoPointDataArray::fromOpenDSPX(const std::vector<opendspx::ControlPoint> &points) {
        if (ModelPrivate::get(note()->model())->deferMutation(this, &VibratoPointDataArray::fromOpenDSPX, points)) {
            return;
        }
        QList<QPointF> target;
        target.reserve(static_cast<qsizetype>(points.size()));
        for (const auto &point : points) {
            target.append(QPointF(point.x, point.y));
        }
        splice(0, size(), target);
    }

}


#include "moc_VibratoPointDataArray.cpp"
