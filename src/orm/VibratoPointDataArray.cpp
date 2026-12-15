#include "VibratoPointDataArray.h"
#include "VibratoPointDataArray_p.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <utility>
#include <variant>
#include <vector>

#include <dini/engine.h>
#include <dini/transaction.h>
#include <opendspx/controlpoint.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        dini::QuerySpec vibratoPointQuery(Handle relationHandle) {
            return dini::QuerySpec {
                .filter = orm::parentFilter(Schema::vibratoPointParent(), relationHandle),
            };
        }

        QPointF pointFromSnapshot(const dini::ItemSnapshot &snapshot) {
            return QPointF(orm::snapshotValue(snapshot, Schema::vibratoPointXColumn()).asDouble(),
                           orm::snapshotValue(snapshot, Schema::vibratoPointYColumn()).asDouble());
        }

        QList<QPointF> pointsFromView(const dini::View &view) {
            QList<QPointF> result;
            for (const auto &snapshot : view.toVector()) {
                result.append(pointFromSnapshot(snapshot));
            }
            return result;
        }

        dini::ColumnValueList pointValues(const QPointF &point) {
            dini::ColumnValueList values;
            values.reserve(3);
            values.push_back({.column = Schema::vibratoPointXColumn(), .value = dini::Value(point.x())});
            values.push_back({.column = Schema::vibratoPointYColumn(), .value = dini::Value(point.y())});
            return values;
        }

        void writeU64(dini::ByteArray &bytes, std::size_t offset, std::uint64_t value) {
            for (int i = 0; i < 8; ++i) {
                bytes[offset + static_cast<std::size_t>(i)] =
                    static_cast<std::uint8_t>((value >> (i * 8)) & 0xffU);
            }
        }

        std::uint64_t readU64(const dini::ByteArray &bytes, std::size_t offset) {
            std::uint64_t value = 0;
            for (int i = 0; i < 8; ++i) {
                value |= static_cast<std::uint64_t>(bytes[offset + static_cast<std::size_t>(i)]) << (i * 8);
            }
            return value;
        }

        dini::ByteArray encodePoints(const QList<QPointF> &values) {
            const auto count = static_cast<std::size_t>(values.size());
            dini::ByteArray bytes(8U + count * 16U, 0);
            writeU64(bytes, 0, static_cast<std::uint64_t>(count));
            for (std::size_t i = 0; i < count; ++i) {
                const auto &point = values[static_cast<qsizetype>(i)];
                writeU64(bytes, 8U + i * 16U, std::bit_cast<std::uint64_t>(static_cast<double>(point.x())));
                writeU64(bytes, 8U + i * 16U + 8U, std::bit_cast<std::uint64_t>(static_cast<double>(point.y())));
            }
            return bytes;
        }

        QList<QPointF> decodePoints(const dini::Value &value) {
            if (value.isNull() || value.type() != dini::ValueType::Binary) {
                return {};
            }
            const auto &bytes = value.asBinary();
            if (bytes.size() < 8U) {
                return {};
            }
            const auto count = readU64(bytes, 0);
            if (count > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
                bytes.size() != 8U + static_cast<std::size_t>(count) * 16U) {
                return {};
            }
            QList<QPointF> result;
            result.reserve(static_cast<qsizetype>(count));
            for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
                const auto x = std::bit_cast<double>(readU64(bytes, 8U + i * 16U));
                const auto y = std::bit_cast<double>(readU64(bytes, 8U + i * 16U + 8U));
                result.append(QPointF(x, y));
            }
            return result;
        }

        QList<QPointF> pointsFromSnapshot(const dini::ItemSnapshot &snapshot) {
            return decodePoints(orm::snapshotValue(snapshot, Schema::noteVibratoPointRelationDataColumn()));
        }

        dini::ColumnHandle vibratoDataColumn(VibratoPointDataArray::VibratoPointRole role) {
            return role == VibratoPointDataArray::Amplitude
                ? Schema::noteVibratoAmplitudeDataColumn()
                : Schema::noteVibratoFrequencyDataColumn();
        }

        void applyStoredPoints(VibratoPointDataArray *owner, const QList<QPointF> &newItems) {
            auto *ownerData = VibratoPointDataArrayPrivate::get(owner);
            const auto &oldItems = ownerData->items;
            std::size_t prefix = 0;
            const auto oldCount = static_cast<std::size_t>(oldItems.size());
            const auto newCount = static_cast<std::size_t>(newItems.size());
            while (prefix < oldCount && prefix < newCount &&
                   oldItems[static_cast<qsizetype>(prefix)] == newItems[static_cast<qsizetype>(prefix)]) {
                ++prefix;
            }
            std::size_t suffix = 0;
            while (suffix < oldCount - prefix && suffix < newCount - prefix &&
                   oldItems[static_cast<qsizetype>(oldCount - suffix - 1)] ==
                       newItems[static_cast<qsizetype>(newCount - suffix - 1)]) {
                ++suffix;
            }
            const auto removedCount = oldCount - prefix - suffix;
            QList<QPointF> insertedValues;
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

        VibratoPointDataArray *vibratoPointOwnerFromAssociationValue(ModelPrivate &model,
                                                                     const dini::Value &value,
                                                                     bool createIfMissing = true) {
            const auto relationHandle = orm::handleFromValue(value);
            if (!relationHandle || !model.engine->contains(orm::idFromHandle(relationHandle))) {
                return nullptr;
            }
            const auto relation = model.engine->read(orm::idFromHandle(relationHandle));
            if (!orm::isContainer(relation, Schema::noteVibratoPointRelationTable())) {
                return nullptr;
            }
            const auto noteHandle = orm::handleFromValue(orm::snapshotValue(relation, Schema::noteVibratoPointRelationParent().column()));
            const auto roleValue = orm::snapshotValue(relation, Schema::noteVibratoPointRelationRoleColumn());
            if (!noteHandle || roleValue.isNull()) {
                return nullptr;
            }
            auto *note = createIfMissing ? model.ensure<Note>(noteHandle)
                                         : model.find<Note>(noteHandle);
            if (!note) {
                return nullptr;
            }
            const auto role = static_cast<VibratoPointDataArray::VibratoPointRole>(roleValue.asInt64());
            if (role == VibratoPointDataArray::Amplitude) {
                return note->vibratoAmplitudeControlPoints();
            }
            if (role == VibratoPointDataArray::Frequency) {
                return note->vibratoFrequencyControlPoints();
            }
            return nullptr;
        }

    }

    namespace orm {

        void applyVibratoPointDataColumn(Note *note,
                                         const dini::ColumnHandle &column,
                                         const dini::Value &value,
                                         bool notify) {
            if (!note) {
                return;
            }
            const bool amplitude = column == Schema::noteVibratoAmplitudeDataColumn();
            const bool frequency = column == Schema::noteVibratoFrequencyDataColumn();
            if (!amplitude && !frequency) {
                return;
            }
            auto *owner = amplitude ? note->vibratoAmplitudeControlPoints()
                                    : note->vibratoFrequencyControlPoints();
            if (!owner || !notify || VibratoPointDataArrayPrivate::get(owner)->suppressNotifications) {
                return;
            }
            applyStoredPoints(owner, decodePoints(value));
        }

        const TableBinding &vibratoPointRelationTableBinding() {
            static const TableBinding binding {
                .table = Schema::noteVibratoPointRelationTable(),
                .columnUpdated = [](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                    if (change.column != Schema::noteVibratoPointRelationDataColumn()) {
                        return;
                    }
                    const auto *eventSnapshot = currentEventSnapshot(model, change.itemId);
                    if (!eventSnapshot && !getModelEngine(model)->contains(change.itemId)) {
                        return;
                    }
                    const auto snapshot = eventSnapshot ? *eventSnapshot
                                                        : getModelEngine(model)->read(change.itemId);
                    const auto associationValue = orm::valueFromHandle(orm::handleFromId(change.itemId));
                    auto *owner = vibratoPointOwnerFromAssociationValue(model, associationValue);
                    if (!owner || VibratoPointDataArrayPrivate::get(owner)->suppressNotifications) {
                        return;
                    }
                    applyStoredPoints(owner, pointsFromSnapshot(snapshot));
                },
            };
            return binding;
        }

        const ListBinding &vibratoPointDataArrayBinding() {
            static const ListBinding binding = makeDataArrayListBinding<VibratoPointDataArray, QPointF>({
                .list = Schema::vibratoPointList(),
                .associationColumn = Schema::vibratoPointParent().column(),
                .ownerForAssociationValue = [](ModelPrivate &model, const dini::Value &value) {
                    return vibratoPointOwnerFromAssociationValue(model, value);
                },
                .applySplice = [](VibratoPointDataArray *owner, int index, int length, const QList<QPointF> &values, bool notify) {
                    VibratoPointDataArrayPrivate::get(owner)->applySplice(index, length, values, notify);
                },
                .applyRotate = [](VibratoPointDataArray *owner, int leftIndex, int middleIndex, int rightIndex, bool notify) {
                    VibratoPointDataArrayPrivate::get(owner)->applyRotate(leftIndex, middleIndex, rightIndex, notify);
                },
                .decodeItem = [](const dini::ItemSnapshot &snapshot) {
                    return pointFromSnapshot(snapshot);
                },
                .notificationsSuppressed = [](VibratoPointDataArray *owner) {
                    return VibratoPointDataArrayPrivate::get(owner)->suppressNotifications;
                },
                .aboutToSplice = [](VibratoPointDataArray *owner, int index, int length, const QList<QPointF> &values) {
                    emit owner->aboutToSplice(index, length, values);
                },
                .spliced = [](VibratoPointDataArray *owner, int index, int length, const QList<QPointF> &values) {
                    emit owner->spliced(index, length, values);
                },
                .aboutToRotate = [](VibratoPointDataArray *owner, int left, int middle, int right) {
                    emit owner->aboutToRotate(left, middle, right);
                },
                .rotated = [](VibratoPointDataArray *owner, int left, int middle, int right) {
                    emit owner->rotated(left, middle, right);
                },
            });
            return binding;
        }

        void collectVibratoPointDataArrayChanges(ModelPrivate &model,
                                                 const dini::ChangeSet &changeSet,
                                                 std::vector<bool> &handledOperations,
                                                 std::vector<std::function<void()>> &notifications) {
            const auto list = Schema::vibratoPointList();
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

                auto *owner = vibratoPointOwnerFromAssociationValue(model, group.associationValue, false);
                if (!owner) {
                    continue;
                }
                auto newItems = model.engine->query(list, vibratoPointQuery(orm::handleFromValue(group.associationValue))).toVector();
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
                QList<QPointF> insertedValues;
                const auto insertedEnd = newItems.size() - suffix;
                for (auto i = prefix; i < insertedEnd; ++i) {
                    insertedValues.append(pointFromSnapshot(newItems[i]));
                }
                if (removedCount == 0 && insertedValues.isEmpty()) {
                    continue;
                }

                const auto signalIndex = static_cast<int>(prefix);
                const auto signalLength = static_cast<int>(removedCount);
                notifications[group.operationIndexes.front()] = [owner, signalIndex, signalLength, insertedValues] {
                    auto *ownerData = VibratoPointDataArrayPrivate::get(owner);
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

    dini::Value VibratoPointDataArrayPrivate::associationValue() const {
        return orm::valueFromHandle(relationHandle());
    }

    // Full rebuild from the engine. Initialization only; all change paths must
    // update the cache incrementally via applySplice()/applyRotate().
    void VibratoPointDataArrayPrivate::refresh(bool notify, bool itemsChanged) {
        Q_Q(VibratoPointDataArray);
        auto *modelData = ModelPrivate::get(note->model());
        if (modelData->engine->contains(orm::idFromHandle(note->handle()))) {
            items = decodePoints(orm::snapshotValue(modelData->engine->read(orm::idFromHandle(note->handle())),
                                                    vibratoDataColumn(role)));
        } else {
            items = {};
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
        if (index < 0 || length < 0 || index > d->size || length > d->size - index) {
            return false;
        }
        auto *modelData = ModelPrivate::get(note()->model());
        modelData->requireTransaction();
        emit aboutToSplice(index, length, values);
        QList<QPointF> newItems = d->items;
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
        auto encoded = encodePoints(newItems);
        d->suppressNotifications = true;
        if (!(length == 0 && values.isEmpty())) {
            try {
                modelData->update(note()->handle(),
                                  vibratoDataColumn(d->role),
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

    bool VibratoPointDataArray::rotate(int leftIndex, int middleIndex, int rightIndex) {
        Q_D(VibratoPointDataArray);
        if (leftIndex < 0 || middleIndex < leftIndex || rightIndex < middleIndex || rightIndex > d->size) {
            return false;
        }
        auto *modelData = ModelPrivate::get(note()->model());
        modelData->requireTransaction();
        QList<QPointF> newItems = d->items;
        std::rotate(newItems.begin() + leftIndex,
                    newItems.begin() + middleIndex,
                    newItems.begin() + rightIndex);
        auto encoded = encodePoints(newItems);
        d->suppressNotifications = true;
        try {
            modelData->update(note()->handle(),
                              vibratoDataColumn(d->role),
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
        QList<QPointF> target;
        target.reserve(static_cast<qsizetype>(points.size()));
        for (const auto &point : points) {
            target.append(QPointF(point.x, point.y));
        }
        splice(0, size(), target);
    }

}


#include "moc_VibratoPointDataArray.cpp"
