#include "FreeValueDataArray.h"
#include "FreeValueDataArray_p.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <utility>
#include <variant>
#include <vector>

#include <QMetaType>

#include <dini/engine.h>
#include <dini/transaction.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Parameter.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        dini::QuerySpec freeValueQuery(Handle relationHandle) {
            return dini::QuerySpec {
                .filter = orm::parentFilter(Schema::freeValueParent(), relationHandle),
            };
        }

        QVariant variantFromSnapshot(const dini::ItemSnapshot &snapshot) {
            const auto &value = orm::snapshotValue(snapshot, Schema::freeValueValueColumn());
            return value.isNull() ? QVariant() : QVariant(static_cast<int>(value.asInt64()));
        }

        QList<QVariant> variantsFromView(const dini::View &view) {
            QList<QVariant> result;
            for (const auto &snapshot : view.toVector()) {
                result.append(variantFromSnapshot(snapshot));
            }
            return result;
        }

        bool isValidFreeValue(const QVariant &value) {
            const auto typeId = value.typeId();
            return typeId == QMetaType::UnknownType || typeId == QMetaType::Int;
        }

        dini::Value valueFromVariant(const QVariant &value) {
            return value.isValid() ? dini::Value(static_cast<std::int64_t>(value.toInt())) : dini::Value::null();
        }

        dini::ColumnValueList freeValueValues(const QVariant &value) {
            dini::ColumnValueList values;
            values.reserve(2);
            values.push_back({.column = Schema::freeValueValueColumn(), .value = valueFromVariant(value)});
            return values;
        }

        void writeU32(dini::ByteArray &bytes, std::size_t offset, std::uint32_t value) {
            bytes[offset] = static_cast<std::uint8_t>(value & 0xffU);
            bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
            bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
            bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
        }

        std::uint32_t readU32(const dini::ByteArray &bytes, std::size_t offset) {
            return static_cast<std::uint32_t>(bytes[offset]) |
                   (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
                   (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
                   (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
        }

        dini::ByteArray encodeFreeValues(const QList<QVariant> &values) {
            const auto count = static_cast<std::size_t>(values.size());
            const auto maskBytes = (count + 7U) / 8U;
            dini::ByteArray bytes(8U + count * 4U + maskBytes, 0);
            const auto encodedCount = static_cast<std::uint64_t>(count);
            for (int i = 0; i < 8; ++i) {
                bytes[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((encodedCount >> (i * 8)) & 0xffU);
            }
            for (std::size_t i = 0; i < count; ++i) {
                const auto &value = values[static_cast<qsizetype>(i)];
                const auto typeId = value.typeId();
                const bool isNull = typeId == QMetaType::UnknownType;
                const int encodedValue = isNull
                    ? 0
                    : typeId == QMetaType::Int
                        ? *static_cast<const int *>(value.constData())
                        : value.toInt();
                writeU32(bytes, 8U + i * 4U, static_cast<std::uint32_t>(encodedValue));
                if (isNull) {
                    bytes[8U + count * 4U + i / 8U] |= static_cast<std::uint8_t>(1U << (i % 8U));
                }
            }
            return bytes;
        }

        QList<QVariant> decodeFreeValues(const dini::Value &value) {
            if (value.isNull() || value.type() != dini::ValueType::Binary) {
                return {};
            }
            const auto &bytes = value.asBinary();
            if (bytes.size() < 8U) {
                return {};
            }
            std::uint64_t count = 0;
            for (int i = 0; i < 8; ++i) {
                count |= static_cast<std::uint64_t>(bytes[static_cast<std::size_t>(i)]) << (i * 8);
            }
            const auto maskBytes = (count + 7U) / 8U;
            if (count > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
                bytes.size() != 8U + static_cast<std::size_t>(count) * 4U + maskBytes) {
                return {};
            }
            QList<QVariant> result;
            result.reserve(static_cast<qsizetype>(count));
            for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
                const bool isNull = (bytes[8U + static_cast<std::size_t>(count) * 4U + i / 8U] &
                                     static_cast<std::uint8_t>(1U << (i % 8U))) != 0;
                result.append(isNull ? QVariant()
                                     : QVariant(static_cast<int>(readU32(bytes, 8U + i * 4U))));
            }
            return result;
        }

        QList<QVariant> freeValuesFromSnapshot(const dini::ItemSnapshot &snapshot) {
            return decodeFreeValues(orm::snapshotValue(snapshot, Schema::freeValueRelationDataColumn()));
        }

        void applyStoredFreeValues(FreeValueDataArray *owner, const QList<QVariant> &newItems) {
            auto *ownerData = FreeValueDataArrayPrivate::get(owner);
            const auto &oldItems = ownerData->items;
            std::size_t prefix = 0;
            while (prefix < static_cast<std::size_t>(oldItems.size()) &&
                   prefix < static_cast<std::size_t>(newItems.size()) &&
                   oldItems[static_cast<qsizetype>(prefix)] == newItems[static_cast<qsizetype>(prefix)]) {
                ++prefix;
            }
            std::size_t suffix = 0;
            const auto oldCount = static_cast<std::size_t>(oldItems.size());
            const auto newCount = static_cast<std::size_t>(newItems.size());
            while (suffix < oldCount - prefix && suffix < newCount - prefix &&
                   oldItems[static_cast<qsizetype>(oldCount - suffix - 1)] ==
                       newItems[static_cast<qsizetype>(newCount - suffix - 1)]) {
                ++suffix;
            }
            const auto removedCount = oldCount - prefix - suffix;
            QList<QVariant> insertedValues;
            for (std::size_t i = prefix; i < newCount - suffix; ++i) {
                insertedValues.append(newItems[static_cast<qsizetype>(i)]);
            }
            if (removedCount == 0 && insertedValues.isEmpty()) {
                return;
            }
            const auto right = static_cast<std::size_t>(newCount - suffix);
            if (removedCount == insertedValues.size() && removedCount > 1) {
                for (std::size_t shift = 1; shift < removedCount; ++shift) {
                    bool matches = true;
                    for (std::size_t i = 0; i < removedCount; ++i) {
                        const auto sourceIndex = prefix + (i + shift) % removedCount;
                        if (oldItems[static_cast<qsizetype>(sourceIndex)] !=
                            newItems[static_cast<qsizetype>(prefix + i)]) {
                            matches = false;
                            break;
                        }
                    }
                    if (matches) {
                        const auto leftIndex = static_cast<int>(prefix);
                        const auto middleIndex = static_cast<int>(prefix + shift);
                        const auto rightIndex = static_cast<int>(right);
                        emit owner->aboutToRotate(leftIndex, middleIndex, rightIndex);
                        ownerData->applyRotate(leftIndex, middleIndex, rightIndex, true);
                        emit owner->rotated(leftIndex, middleIndex, rightIndex);
                        return;
                    }
                }
            }
            const auto index = static_cast<int>(prefix);
            const auto removed = static_cast<int>(removedCount);
            emit owner->aboutToSplice(index, removed, insertedValues);
            ownerData->applySplice(index, removed, insertedValues, true);
            emit owner->spliced(index, removed, insertedValues);
        }

        struct DataArrayChangeGroup {
            dini::Value associationValue;
            std::vector<std::size_t> operationIndexes;
            bool hasSplice = false;
        };

        void reverseRotation(std::vector<dini::ItemSnapshot> &items, const dini::ListRotation &rotation) {
            if (rotation.count == 0 || rotation.startIndex + rotation.count > items.size()) {
                return;
            }
            const auto count = static_cast<std::ptrdiff_t>(rotation.count);
            const auto normalized = ((rotation.offset % count) + count) % count;
            const auto inverse = normalized == 0 ? 0 : count - normalized;
            auto first = items.begin() + static_cast<std::ptrdiff_t>(rotation.startIndex);
            std::rotate(first, first + inverse, first + count);
        }

        void reverseDataArrayChanges(std::vector<dini::ItemSnapshot> &items,
                                     const dini::ChangeSet &changeSet,
                                     const DataArrayChangeGroup &group) {
            const auto &operations = changeSet.operations();
            auto eraseInsertedItem = [&items](const dini::ItemSnapshot &snapshot, std::size_t index) {
                auto item = items.end();
                if (index < items.size() && items[index].id == snapshot.id) {
                    item = items.begin() + static_cast<std::ptrdiff_t>(index);
                } else {
                    item = std::find_if(items.begin(), items.end(), [&snapshot](const dini::ItemSnapshot &candidate) {
                        return candidate.id == snapshot.id;
                    });
                }
                if (item != items.end()) {
                    items.erase(item);
                }
            };
            for (auto it = group.operationIndexes.rbegin(); it != group.operationIndexes.rend(); ++it) {
                const auto &payload = operations[*it].payload();
                if (const auto *change = std::get_if<dini::ListInsertedChange>(&payload)) {
                    eraseInsertedItem(change->item, change->index);
                } else if (const auto *change = std::get_if<dini::ItemInsertedChange>(&payload)) {
                    eraseInsertedItem(change->item, change->item.listIndex.value_or(items.size()));
                } else if (const auto *change = std::get_if<dini::ListRemovedChange>(&payload)) {
                    const auto index = std::min(change->index, items.size());
                    items.insert(items.begin() + static_cast<std::ptrdiff_t>(index), change->item);
                } else if (const auto *change = std::get_if<dini::ListRotatedChange>(&payload)) {
                    reverseRotation(items, change->rotation);
                }
            }
        }

        FreeValueDataArray *freeValueOwnerFromAssociationValue(ModelPrivate &model,
                                                                const dini::Value &value,
                                                                bool createIfMissing = true) {
            const auto relationHandle = orm::handleFromValue(value);
            if (!relationHandle || !model.engine->contains(orm::idFromHandle(relationHandle))) {
                return nullptr;
            }
            const auto relation = model.engine->read(orm::idFromHandle(relationHandle));
            if (!orm::isContainer(relation, Schema::parameterFreeValueRelation())) {
                return nullptr;
            }
            const auto parameterHandle = orm::handleFromValue(orm::snapshotValue(relation, Schema::freeValueRelationParent().column()));
            const auto roleValue = orm::snapshotValue(relation, Schema::freeValueRelationRoleColumn());
            if (!parameterHandle || roleValue.isNull()) {
                return nullptr;
            }
            auto *parameter = createIfMissing ? model.ensure<Parameter>(parameterHandle)
                                              : model.find<Parameter>(parameterHandle);
            if (!parameter) {
                return nullptr;
            }
            const auto role = static_cast<FreeValueDataArray::FreeValueRole>(roleValue.asInt64());
            if (role == FreeValueDataArray::Transform) {
                return parameter->freeTransform();
            }
            if (role == FreeValueDataArray::Edited) {
                return parameter->freeEdited();
            }
            return nullptr;
        }

    }

    namespace orm {

        const TableBinding &freeValueRelationTableBinding() {
            static const TableBinding binding {
                .table = Schema::parameterFreeValueRelation(),
                .columnUpdated = [](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                    if (change.column != Schema::freeValueRelationDataColumn()) {
                        return;
                    }
                    const auto *eventSnapshot = currentEventSnapshot(model, change.itemId);
                    if (!eventSnapshot && !getModelEngine(model)->contains(change.itemId)) {
                        return;
                    }
                    const auto snapshot = eventSnapshot ? *eventSnapshot
                                                        : getModelEngine(model)->read(change.itemId);
                    const auto associationValue = orm::valueFromHandle(orm::handleFromId(change.itemId));
                    auto *owner = freeValueOwnerFromAssociationValue(model, associationValue);
                    if (!owner || FreeValueDataArrayPrivate::get(owner)->suppressNotifications) {
                        return;
                    }
                    applyStoredFreeValues(owner, freeValuesFromSnapshot(snapshot));
                },
            };
            return binding;
        }

        const ListBinding &freeValueDataArrayBinding() {
            static const ListBinding binding = makeDataArrayListBinding<FreeValueDataArray, QVariant>({
                .list = Schema::freeValueList(),
                .associationColumn = Schema::freeValueParent().column(),
                .ownerForAssociationValue = [](ModelPrivate &model, const dini::Value &value) {
                    return freeValueOwnerFromAssociationValue(model, value);
                },
                .applySplice = [](FreeValueDataArray *owner, int index, int length, const QList<QVariant> &values, bool notify) {
                    FreeValueDataArrayPrivate::get(owner)->applySplice(index, length, values, notify);
                },
                .applyRotate = [](FreeValueDataArray *owner, int leftIndex, int middleIndex, int rightIndex, bool notify) {
                    FreeValueDataArrayPrivate::get(owner)->applyRotate(leftIndex, middleIndex, rightIndex, notify);
                },
                .decodeItem = [](const dini::ItemSnapshot &snapshot) {
                    return variantFromSnapshot(snapshot);
                },
                .notificationsSuppressed = [](FreeValueDataArray *owner) {
                    return FreeValueDataArrayPrivate::get(owner)->suppressNotifications;
                },
                .aboutToSplice = [](FreeValueDataArray *owner, int index, int length, const QList<QVariant> &values) {
                    emit owner->aboutToSplice(index, length, values);
                },
                .spliced = [](FreeValueDataArray *owner, int index, int length, const QList<QVariant> &values) {
                    emit owner->spliced(index, length, values);
                },
                .aboutToRotate = [](FreeValueDataArray *owner, int left, int middle, int right) {
                    emit owner->aboutToRotate(left, middle, right);
                },
                .rotated = [](FreeValueDataArray *owner, int left, int middle, int right) {
                    emit owner->rotated(left, middle, right);
                },
            });
            return binding;
        }

        void collectFreeValueDataArrayChanges(ModelPrivate &model,
                                              const dini::ChangeSet &changeSet,
                                              std::vector<bool> &handledOperations,
                                              std::vector<std::function<void()>> &notifications) {
            const auto list = Schema::freeValueList();
            const auto &operations = changeSet.operations();
            std::vector<DataArrayChangeGroup> groups;
            auto appendOperation = [&groups](const dini::Value &associationValue, std::size_t index, bool isSplice) {
                auto group = std::find_if(groups.begin(), groups.end(), [&associationValue](const DataArrayChangeGroup &candidate) {
                    return candidate.associationValue == associationValue;
                });
                if (group == groups.end()) {
                    groups.push_back(DataArrayChangeGroup {
                        .associationValue = associationValue,
                        .operationIndexes = {index},
                        .hasSplice = isSplice,
                    });
                    return;
                }
                group->operationIndexes.push_back(index);
                group->hasSplice = group->hasSplice || isSplice;
            };

            for (std::size_t i = 0; i < operations.size(); ++i) {
                const auto &payload = operations[i].payload();
                if (const auto *change = std::get_if<dini::ListInsertedChange>(&payload);
                    change && change->list == list) {
                    appendOperation(change->associationValue, i, true);
                } else if (const auto *change = std::get_if<dini::ListRemovedChange>(&payload);
                           change && change->list == list) {
                    appendOperation(change->associationValue, i, true);
                } else if (const auto *change = std::get_if<dini::ListRotatedChange>(&payload);
                           change && change->list == list) {
                    appendOperation(change->associationValue, i, false);
                } else if (const auto *change = std::get_if<dini::ItemInsertedChange>(&payload);
                           change && orm::isContainer(change->item, list)
                           && change->item.listAssociationValue.has_value()) {
                    appendOperation(change->item.listAssociationValue.value(), i, true);
                }
            }

            for (const auto &group : groups) {
                if (!group.hasSplice) {
                    continue;
                }
                for (const auto operationIndex : group.operationIndexes) {
                    handledOperations[operationIndex] = true;
                }

                auto *owner = freeValueOwnerFromAssociationValue(model, group.associationValue, false);
                if (!owner) {
                    continue;
                }
                auto newItems = model.engine->query(list, freeValueQuery(orm::handleFromValue(group.associationValue))).toVector();
                auto oldItems = newItems;
                reverseDataArrayChanges(oldItems, changeSet, group);

                std::size_t prefix = 0;
                while (prefix < oldItems.size() && prefix < newItems.size() &&
                       oldItems[prefix].id == newItems[prefix].id) {
                    ++prefix;
                }
                std::size_t suffix = 0;
                while (suffix < oldItems.size() - prefix && suffix < newItems.size() - prefix &&
                       oldItems[oldItems.size() - suffix - 1].id == newItems[newItems.size() - suffix - 1].id) {
                    ++suffix;
                }

                const auto removedCount = oldItems.size() - prefix - suffix;
                QList<QVariant> insertedValues;
                const auto insertedEnd = newItems.size() - suffix;
                for (auto i = prefix; i < insertedEnd; ++i) {
                    insertedValues.append(variantFromSnapshot(newItems[i]));
                }
                if (removedCount == 0 && insertedValues.isEmpty()) {
                    continue;
                }

                const auto signalIndex = static_cast<int>(prefix);
                const auto signalLength = static_cast<int>(removedCount);
                notifications[group.operationIndexes.front()] = [owner, signalIndex, signalLength, insertedValues] {
                    auto *ownerData = FreeValueDataArrayPrivate::get(owner);
                    if (ownerData->suppressNotifications) {
                        return;
                    }
                    emit owner->aboutToSplice(signalIndex, signalLength, insertedValues);
                    ownerData->applySplice(signalIndex, signalLength, insertedValues, true);
                    emit owner->spliced(signalIndex, signalLength, insertedValues);
                };
            }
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

    dini::Value FreeValueDataArrayPrivate::associationValue() const {
        return orm::valueFromHandle(relationHandle());
    }

    // Full rebuild from the engine. Initialization only; all change paths must
    // update the cache incrementally via applySplice()/applyRotate().
    void FreeValueDataArrayPrivate::refresh(bool notify, bool itemsChanged) {
        Q_Q(FreeValueDataArray);
        if (role != FreeValueDataArray::Original) {
            const auto relation = relationHandle();
            auto *modelData = ModelPrivate::get(parameter->model());
            if (relation && modelData->engine->contains(orm::idFromHandle(relation))) {
                items = freeValuesFromSnapshot(modelData->engine->read(orm::idFromHandle(relation)));
            } else {
                items = {};
            }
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
        if (itemsChanged || sizeChanged) {
            emit q->itemsChanged();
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
        if (index < 0 || length < 0 || index > d->size || length > d->size - index) {
            return false;
        }
        for (const auto &value : values) {
            if (!isValidFreeValue(value)) {
                return false;
            }
        }
        if (d->role == Original) {
            emit aboutToSplice(index, length, values);
            d->applySplice(index, length, values, true);
            emit spliced(index, length, values);
            return true;
        }
        const auto associationValue = d->associationValue();
        if (associationValue.isNull()) {
            return false;
        }

        ModelPrivate::get(parameter()->model())->requireTransaction();
        emit aboutToSplice(index, length, values);
        QList<QVariant> newItems = d->items;
        const auto insertedCount = values.size();
        if (insertedCount < length) {
            newItems.remove(index + insertedCount, length - insertedCount);
        } else if (insertedCount > length) {
            const auto oldSize = newItems.size();
            newItems.resize(oldSize + insertedCount - length);
            std::ranges::move_backward(newItems.begin() + index + length,
                                       newItems.begin() + oldSize,
                                       newItems.end());
        }
        if (insertedCount > 0) {
            std::ranges::copy_n(values.cbegin(), insertedCount, newItems.begin() + index);
        }
        auto encoded = encodeFreeValues(newItems);
        auto *modelData = ModelPrivate::get(parameter()->model());
        const auto relationId = orm::idFromHandle(orm::handleFromValue(associationValue));
        d->suppressNotifications = true;
        if (!(length == 0 && values.isEmpty())) {
            try {
                modelData->update(orm::handleFromId(relationId),
                                  Schema::freeValueRelationDataColumn(),
                                  dini::Value(std::move(encoded)));
            } catch (...) {
                d->suppressNotifications = false;
                throw;
            }
        }
        d->suppressNotifications = false;
        const auto oldSize = d->size;
        d->items = std::move(newItems);
        d->size = d->items.size();
        if (oldSize != d->size) {
            emit sizeChanged(d->size);
        }
        emit itemsChanged();
        emit spliced(index, length, values);
        return true;
    }

    bool FreeValueDataArray::rotate(int leftIndex, int middleIndex, int rightIndex) {
        Q_D(FreeValueDataArray);
        if (leftIndex < 0 || middleIndex < leftIndex || rightIndex < middleIndex || rightIndex > d->size) {
            return false;
        }
        if (d->role == Original) {
            emit aboutToRotate(leftIndex, middleIndex, rightIndex);
            d->applyRotate(leftIndex, middleIndex, rightIndex, true);
            emit rotated(leftIndex, middleIndex, rightIndex);
            return true;
        }
        const auto associationValue = d->associationValue();
        if (associationValue.isNull()) {
            return false;
        }
        auto *modelData = ModelPrivate::get(parameter()->model());
        modelData->requireTransaction();
        QList<QVariant> newItems = d->items;
        std::rotate(newItems.begin() + leftIndex,
                    newItems.begin() + middleIndex,
                    newItems.begin() + rightIndex);
        auto encoded = encodeFreeValues(newItems);
        const auto relationId = orm::idFromHandle(orm::handleFromValue(associationValue));
        d->suppressNotifications = true;
        try {
            modelData->update(orm::handleFromId(relationId),
                              Schema::freeValueRelationDataColumn(),
                              dini::Value(std::move(encoded)));
        } catch (...) {
            d->suppressNotifications = false;
            throw;
        }
        d->suppressNotifications = false;
        emit aboutToRotate(leftIndex, middleIndex, rightIndex);
        d->items = std::move(newItems);
        emit itemsChanged();
        emit rotated(leftIndex, middleIndex, rightIndex);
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
