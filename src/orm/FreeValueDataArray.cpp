#include "FreeValueDataArray.h"
#include "FreeValueDataArray_p.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include <QMetaType>

#include <QScopedValueRollback>

#include <dini/engine.h>
#include <dini/transaction.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Parameter.h>
#include <dspxmodelORM/private/DenseArray_p.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        using namespace orm;
        constexpr std::size_t recordSize = 5;

        dini::ByteArray encode(const QList<QVariant> &values) {
            dini::ByteArray bytes(byteOffset(static_cast<int>(values.size()), recordSize));
            for (qsizetype i = 0; i < values.size(); ++i) {
                auto *out = bytes.data() + i * recordSize;
                const auto &value = values[i];
                out[0] = value.typeId() == QMetaType::Int;
                // splice() has already validated that every present value is an int.
                const auto sample = out[0] ? *static_cast<const int *>(value.constData()) : 0;
                writeLittleEndian(out + 1, static_cast<std::uint32_t>(sample));
            }
            return bytes;
        }

        QList<QVariant> decode(const dini::ByteArray &bytes) {
            QList<QVariant> result;
            result.reserve(recordIndex(bytes.size(), recordSize));
            for (std::size_t i = 0; i < bytes.size(); i += recordSize) {
                const auto *in = bytes.data() + i;
                const auto value = std::bit_cast<std::int32_t>(readLittleEndian<std::uint32_t>(in + 1));
                result.append(in[0] ? QVariant(static_cast<int>(value)) : QVariant());
            }
            return result;
        }

        FreeValueDataArray *arrayForRelation(ModelPrivate &model, dini::ItemId id, const dini::ItemSnapshot *snapshot, bool inserting = false) {
            if (!snapshot && !model.engine->contains(id)) {
                return nullptr;
            }
            const auto parent = Schema::freeValueRelationParent().column();
            const auto roleColumn = Schema::freeValueRelationRoleColumn();
            const auto parentHandle = handleFromValue(snapshot ? snapshotValue(*snapshot, parent)
                                                               : model.engine->read(id, parent));
            if (model.arrayOwnersLoadedFromFinalState.contains(parentHandle)) {
                return nullptr;
            }
            auto *owner = model.find<Parameter>(parentHandle);
            if (!owner && inserting && model.arrayOwnersInsertedByEvent.contains(parentHandle)) {
                owner = model.ensure<Parameter>(parentHandle);
            }
            if (!owner) {
                return nullptr;
            }
            const auto role = (snapshot ? snapshotValue(*snapshot, roleColumn)
                                        : model.engine->read(id, roleColumn)).asInt64();
            if (role == FreeValueDataArray::Transform) {
                return owner->freeTransform();
            }
            return role == FreeValueDataArray::Edited ? owner->freeEdited() : nullptr;
        }

    }

    namespace orm {

        const TableBinding &freeValueRelationTableBinding() {
            static const TableBinding binding {
                .table = Schema::parameterFreeValueRelation(),
                .itemInserted = [](ModelPrivate &model, const dini::ItemInsertedChange &change) {
                    if (auto *array = arrayForRelation(model, change.item.id, &change.item, true)) {
                        const auto values = decode(snapshotValue(change.item, Schema::freeValueRelationDataColumn()).asBinary());
                        if (!values.isEmpty() || array->size() != 0) {
                            applyDenseSplice<FreeValueDataArrayPrivate>(array, 0, array->size(), values);
                        }
                    }
                },
                .itemRemoved = [](ModelPrivate &model, const dini::ItemSnapshot &snapshot, bool cascade) {
                    if (!cascade) {
                        if (auto *array = arrayForRelation(model, snapshot.id, &snapshot); array && array->size() != 0) {
                            applyDenseSplice<FreeValueDataArrayPrivate>(array, 0, array->size(), QList<QVariant> {});
                        }
                    }
                },
                .columnUpdated = [](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                    if (change.column == Schema::freeValueRelationDataColumn()) {
                        if (auto *array = arrayForRelation(model, change.itemId, currentEventSnapshot(model, change.itemId))) {
                            applyDenseSplice<FreeValueDataArrayPrivate>(array, 0, array->size(), decode(change.newValue.asBinary()));
                        }
                    }
                },
                .binarySpliced = [](ModelPrivate &model, const dini::BinarySplicedChange &change, const dini::ItemSnapshot *snapshot) {
                    if (change.column == Schema::freeValueRelationDataColumn()) {
                        if (auto *array = arrayForRelation(model, change.itemId, snapshot);
                            array && !FreeValueDataArrayPrivate::get(array)->suppressNotifications) {
                            applyDenseSplice<FreeValueDataArrayPrivate>(array, recordIndex(change.offset, recordSize),
                                                           recordIndex(change.removed.size(), recordSize), decode(change.inserted));
                        }
                    }
                },
                .binaryRotated = [](ModelPrivate &model, const dini::BinaryRotatedChange &change, const dini::ItemSnapshot *snapshot) {
                    if (change.column == Schema::freeValueRelationDataColumn()) {
                        if (auto *array = arrayForRelation(model, change.itemId, snapshot)) {
                            applyDenseRotation<FreeValueDataArrayPrivate>(array, recordIndex(change.first, recordSize),
                                                             recordIndex(change.middle, recordSize), recordIndex(change.last, recordSize));
                        }
                    }
                },
                .restoreBinaryCache = [](ModelPrivate &model, dini::ItemId id, const dini::ItemSnapshot *inserted) {
                    if (auto *array = arrayForRelation(model, id, inserted)) {
                        auto *d = FreeValueDataArrayPrivate::get(array);
                        const QScopedValueRollback suppression(d->suppressNotifications, false);
                        const auto bytes = inserted ? dini::ByteArray {}
                                                    : model.engine->read(id, Schema::freeValueRelationDataColumn()).asBinary();
                        applyDenseSplice<FreeValueDataArrayPrivate>(array, 0, array->size(), decode(bytes));
                    }
                },
            };
            return binding;
        }

    }

    FreeValueDataArrayPrivate::FreeValueDataArrayPrivate(FreeValueDataArray *q, Parameter *parameter, FreeValueDataArray::FreeValueRole role)
        : q_ptr(q), parameter(parameter), role(role), jsIterable(new JSIterable(q, JSIterable::DataArray)) {
    }

    Handle FreeValueDataArrayPrivate::relationHandle() const {
        if (role == FreeValueDataArray::Original) {
            return {};
        }
        auto *modelData = ModelPrivate::get(parameter->model());
        return orm::resolveRoleRelation(*modelData,
                                        cachedRelationHandle,
                                        cachedRelationEpoch,
                                        Schema::parameterFreeValueRelation(),
                                        Schema::freeValueRelationParent(),
                                        parameter->handle(),
                                        Schema::freeValueRelationRoleColumn(),
                                        static_cast<std::int64_t>(role));
    }

    void FreeValueDataArrayPrivate::refresh() {
        const auto relation = relationHandle();
        if (relation) {
            auto *modelData = ModelPrivate::get(parameter->model());
            items = decode(modelData->engine->read(orm::idFromHandle(relation), Schema::freeValueRelationDataColumn()).asBinary());
            size = static_cast<int>(items.size());
        }
    }

    void FreeValueDataArrayPrivate::applySplice(int index, int length, const QList<QVariant> &values, bool notify) {
        Q_Q(FreeValueDataArray);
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

    void FreeValueDataArrayPrivate::applyRotate(int leftIndex, int middleIndex, int rightIndex, bool notify) {
        Q_Q(FreeValueDataArray);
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

    FreeValueDataArray::FreeValueDataArray(Parameter *parameter, FreeValueRole role)
        : QObject(parameter), d_ptr(new FreeValueDataArrayPrivate(this, parameter, role)) {
    }

    FreeValueDataArray::~FreeValueDataArray() = default;

    int FreeValueDataArray::size() const {
        Q_D(const FreeValueDataArray);
        return d->size;
    }

    QList<QVariant> FreeValueDataArray::items() const {
        Q_D(const FreeValueDataArray);
        return d->items;
    }

    QList<QVariant> FreeValueDataArray::slice(int index, int length) const {
        if (index < 0 || length < 0) {
            return {};
        }
        Q_D(const FreeValueDataArray);
        return d->items.mid(index, length);
    }

    bool FreeValueDataArray::splice(int index, int length, const QList<QVariant> &values) {
        Q_D(FreeValueDataArray);
        auto *modelData = ModelPrivate::get(parameter()->model());
        if (auto *transaction = modelData->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && d->role != Original &&
            index >= 0 && length >= 0 && values.size() <= std::numeric_limits<int>::max() &&
            std::all_of(values.cbegin(), values.cend(), [](const auto &value) {
                return value.typeId() == QMetaType::UnknownType || value.typeId() == QMetaType::Int;
            })) {
            if (const auto relation = d->relationHandle()) {
                transaction->spliceBinary(orm::idFromHandle(relation), Schema::freeValueRelationDataColumn(),
                    orm::byteOffset(index, recordSize), orm::byteOffset(length, recordSize), encode(values),
                    orm::maxDenseByteLength(recordSize));
                return true;
            }
        }
        if (ModelPrivate::get(parameter()->model())->deferMutation(this, &FreeValueDataArray::splice, index, length, values)) {
            return true;
        }
        if (index < 0 || length < 0 || index > d->size || length > d->size - index ||
            values.size() > std::numeric_limits<int>::max() - (d->size - length)) {
            return false;
        }
        for (const auto &value : values) {
            const auto type = value.typeId();
            if (type != QMetaType::UnknownType && type != QMetaType::Int) {
                return false;
            }
        }
        if (d->role == Original) {
            orm::applyDenseSplice<FreeValueDataArrayPrivate>(this, index, length, values);
            return true;
        }
        auto *transaction = modelData->requireTransaction();
        const auto relation = d->relationHandle();
        if (!relation) {
            return false;
        }
        emit aboutToSplice(index, length, values);
        if (length != 0 || !values.isEmpty()) {
            const QScopedValueRollback suppression(d->suppressNotifications, true);
            transaction->spliceBinary(orm::idFromHandle(relation), Schema::freeValueRelationDataColumn(),
                                      orm::byteOffset(index, recordSize), orm::byteOffset(length, recordSize),
                                      encode(values));
        }
        d->applySplice(index, length, values, true);
        emit spliced(index, length, values);
        return true;
    }

    bool FreeValueDataArray::rotate(int first, int middle, int last) {
        Q_D(FreeValueDataArray);
        auto *modelData = ModelPrivate::get(parameter()->model());
        if (auto *transaction = modelData->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && d->role != Original &&
            first >= 0 && middle >= first && last >= middle) {
            if (const auto relation = d->relationHandle()) {
                transaction->rotateBinary(orm::idFromHandle(relation), Schema::freeValueRelationDataColumn(),
                    orm::byteOffset(first, recordSize), orm::byteOffset(middle, recordSize), orm::byteOffset(last, recordSize));
                return true;
            }
        }
        if (ModelPrivate::get(parameter()->model())->deferMutation(this, &FreeValueDataArray::rotate, first, middle, last)) {
            return true;
        }
        if (first < 0 || middle < first || last < middle || last > d->size) {
            return false;
        }
        if (d->role == Original) {
            orm::applyDenseRotation<FreeValueDataArrayPrivate>(this, first, middle, last);
            return true;
        }
        auto *transaction = ModelPrivate::get(parameter()->model())->requireTransaction();
        const auto relation = d->relationHandle();
        emit aboutToRotate(first, middle, last);
        if (relation) {
            const QScopedValueRollback suppression(d->suppressNotifications, true);
            transaction->rotateBinary(orm::idFromHandle(relation), Schema::freeValueRelationDataColumn(),
                                      orm::byteOffset(first, recordSize), orm::byteOffset(middle, recordSize),
                                      orm::byteOffset(last, recordSize));
        }
        d->applyRotate(first, middle, last, true);
        emit rotated(first, middle, last);
        return true;
    }

    FreeValueDataArray::FreeValueRole FreeValueDataArray::role() const {
        Q_D(const FreeValueDataArray);
        return d->role;
    }

    Parameter *FreeValueDataArray::parameter() const {
        Q_D(const FreeValueDataArray);
        return d->parameter;
    }

}


#include "moc_FreeValueDataArray.cpp"
