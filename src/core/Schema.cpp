#include "Schema.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include <dini/engine.h>
#include <dini/errors.h>
#include <dini/schema.h>
#include <dini/transaction.h>

namespace dspx {

    namespace {

        dini::Value itemValue(const dini::ItemSnapshot &item, const dini::ColumnHandle &column) {
            for (const auto &columnValue : item.values) {
                if (columnValue.column == column) {
                    return columnValue.value;
                }
            }
            return dini::Value::null();
        }

        bool hasItemValue(const dini::ItemSnapshot &item, const dini::ColumnHandle &column) {
            return std::any_of(item.values.begin(), item.values.end(), [&](const auto &columnValue) {
                return columnValue.column == column;
            });
        }

        void setItemValue(dini::ItemSnapshot &item, const dini::ColumnHandle &column, dini::Value value) {
            for (auto &columnValue : item.values) {
                if (columnValue.column == column) {
                    columnValue.value = std::move(value);
                    return;
                }
            }
            item.values.push_back({
                .column = column,
                .value = std::move(value),
            });
        }

        bool checkRatioBinary(const dini::Value &value) {
            const auto &bytes = value.asBinary();
            if (bytes.size() % sizeof(double) != 0) {
                return false;
            }

            double sum = 0.0;
            for (std::size_t i = 0; i < bytes.size(); i += sizeof(double)) {
                double item = 0.0;
                std::memcpy(&item, bytes.data() + i, sizeof(double));
                if (!std::isfinite(item) || item < 0.0 || item > 1.0) {
                    return false;
                }
                sum += item;
                if (sum > 1.0) {
                    return false;
                }
            }
            return true;
        }

        dini::Value intervalEndValue(const std::vector<dini::Value> &values) {
            const auto itemStart = values[0].asInt64();
            const auto itemLength = values[1].asInt64();
            if (itemLength > std::numeric_limits<std::int64_t>::max() - itemStart) {
                return dini::Value(std::numeric_limits<std::int64_t>::max());
            }
            return dini::Value(itemStart + itemLength);
        }

        dini::ItemSnapshot querySingle(dini::TransactionContext &ctx, const dini::TableHandle &table, quint64 id, const char *message) {
            if (!ctx.engine().contains(id)) {
                throw dini::ConstraintError(message);
            }
            auto snapshot = ctx.engine().read(id);
            if (snapshot.containerKind != dini::ContainerKind::Table ||
                snapshot.containerId != table.containerId()) {
                throw dini::ConstraintError(message);
            }
            return snapshot;
        }

        dini::ItemSnapshot querySingle(dini::TransactionContext &ctx, const dini::ListHandle &list, quint64 id, const char *message) {
            if (!ctx.engine().contains(id)) {
                throw dini::ConstraintError(message);
            }
            auto snapshot = ctx.engine().read(id);
            if (snapshot.containerKind != dini::ContainerKind::List ||
                snapshot.containerId != list.containerId()) {
                throw dini::ConstraintError(message);
            }
            return snapshot;
        }

        struct ParentVariantCheckHook {

            explicit ParentVariantCheckHook(dini::TableHandle parentTable, dini::RelationHandle parentRelation, dini::VariantHandle variant)
                : parentTable(std::move(parentTable)), parentRelation(std::move(parentRelation)), variant(std::move(variant)) {

            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                std::set<dini::ItemId> parents;
                const auto collectParent = [&](const dini::Value &parent) {
                    if (!parent.isNull()) parents.insert(parent.asUInt64());
                };
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        collectParent(itemValue(inserted.item, parentRelation.column()));
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == parentRelation.column()) collectParent(updated.newValue);
                    } else if (change.kind() == dini::ChangeOperationKind::ListInserted) {
                        const auto &inserted = std::get<dini::ListInsertedChange>(change.payload());
                        collectParent(itemValue(inserted.item, parentRelation.column()));
                    }
                }
                for (const auto parent : parents) queryAndCheck(ctx, parent);
            }

            void coalesced(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                (*this)(ctx, changeSet);
            }

        private:
            void queryAndCheck(dini::TransactionContext &ctx, quint64 id) const {
                const auto item = querySingle(ctx, parentTable, id, "parent variant item does not exist");
                if (item.variant != variant) {
                    throw dini::ConstraintError("parent variant does not match");
                }
            }

            dini::TableHandle parentTable;
            dini::RelationHandle parentRelation;
            dini::VariantHandle variant;
        };

        struct SourcesAssociationCheckHook {
            explicit SourcesAssociationCheckHook(dini::TableHandle clipTable, dini::TableHandle sourcesTable,
                                                 dini::RelationHandle sourcesParent, dini::VariantHandle singingClipVariant)
                : clipTable(std::move(clipTable)), sourcesTable(std::move(sourcesTable)),
                  sourcesParent(std::move(sourcesParent)), singingClipVariant(std::move(singingClipVariant)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        validate(ctx, inserted.item.id, parentValue(inserted.item));
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == sourcesParent.column()) {
                            validate(ctx, updated.itemId, updated.newValue);
                        }
                    }
                }
            }

        private:
            dini::Value parentValue(const dini::ItemSnapshot &item) const {
                if (item.parentId.has_value()) {
                    return item.parentId.value();
                }
                return itemValue(item, sourcesParent.column());
            }

            void validate(dini::TransactionContext &ctx, quint64 itemId, const dini::Value &parent) const {
                if (parent.isNull()) {
                    return;
                }

                const auto singingClipId = parent.asUInt64();
                const auto clip = querySingle(ctx, clipTable, singingClipId, "sources singing clip does not exist");
                if (!clip.variant.has_value() || clip.variant.value() != singingClipVariant) {
                    throw dini::ConstraintError("sources parent variant does not match");
                }

                auto result = ctx.engine().query(sourcesTable, {
                    .filter = dini::FilterExpression(dini::Filter(dini::FieldRef::parent(sourcesParent),
                                                                  dini::ComparisonOperator::Equal,
                                                                  singingClipId))
                }).toVector();
                for (const auto &source : result) {
                    if (source.id != itemId) {
                        throw dini::ConstraintError("singing clip sources must be unique");
                    }
                }
            }

            dini::TableHandle clipTable;
            dini::TableHandle sourcesTable;
            dini::RelationHandle sourcesParent;
            dini::VariantHandle singingClipVariant;
        };

        struct MixableAssociationCheckHook {
            explicit MixableAssociationCheckHook(dini::TableHandle sourcesTable, dini::TableHandle mixableTable,
                                                 dini::ListHandle singerList, dini::ColumnHandle sourcesColumn,
                                                 dini::ColumnHandle mixedSingerColumn,
                                                 dini::VariantHandle mixedSingerVariant)
                : sourcesTable(std::move(sourcesTable)), mixableTable(std::move(mixableTable)),
                  singerList(std::move(singerList)), sourcesColumn(std::move(sourcesColumn)),
                  mixedSingerColumn(std::move(mixedSingerColumn)), mixedSingerVariant(std::move(mixedSingerVariant)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                std::vector<dini::ItemSnapshot> updatedItems;
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        validate(ctx, inserted.item);
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == sourcesColumn || updated.column == mixedSingerColumn) {
                            setItemValue(itemForUpdate(ctx, updatedItems, updated.itemId),
                                         updated.column,
                                         updated.newValue);
                        }
                    }
                }
                for (const auto &item : updatedItems) {
                    validate(ctx, item);
                }
            }

        private:
            dini::ItemSnapshot &itemForUpdate(dini::TransactionContext &ctx,
                                              std::vector<dini::ItemSnapshot> &items,
                                              quint64 id) const {
                auto it = std::find_if(items.begin(), items.end(), [id](const auto &item) {
                    return item.id == id;
                });
                if (it != items.end()) {
                    return *it;
                }
                items.push_back(querySingle(ctx, mixableTable, id, "mixable item does not exist"));
                return items.back();
            }

            void validate(dini::TransactionContext &ctx, const dini::ItemSnapshot &item) const {
                const auto sources = itemValue(item, sourcesColumn);
                const auto mixedSinger = itemValue(item, mixedSingerColumn);
                const bool hasSources = !sources.isNull();
                const bool hasMixedSinger = !mixedSinger.isNull();
                if (hasSources == hasMixedSinger) {
                    throw dini::ConstraintError("mixable must reference exactly one virtual parent");
                }

                if (hasSources) {
                    querySingle(ctx, sourcesTable, sources.asUInt64(), "mixable sources does not exist");
                    ensureUnique(ctx, item.id, sourcesColumn, sources);
                } else {
                    const auto singer = querySingle(ctx, singerList, mixedSinger.asUInt64(), "mixable mixed singer does not exist");
                    if (!singer.variant.has_value() || singer.variant.value() != mixedSingerVariant) {
                        throw dini::ConstraintError("mixable mixed singer variant does not match");
                    }
                    ensureUnique(ctx, item.id, mixedSingerColumn, mixedSinger);
                }
            }

            void ensureUnique(dini::TransactionContext &ctx, quint64 itemId, const dini::ColumnHandle &column,
                              const dini::Value &value) const {
                auto result = ctx.engine().query(mixableTable, {
                    .filter = dini::FilterExpression(dini::Filter(dini::FieldRef::column(column),
                                                                  dini::ComparisonOperator::Equal,
                                                                  value))
                }).toVector();
                for (const auto &mixable : result) {
                    if (mixable.id != itemId) {
                        throw dini::ConstraintError("mixable virtual parent must be unique");
                    }
                }
            }

            dini::TableHandle sourcesTable;
            dini::TableHandle mixableTable;
            dini::ListHandle singerList;
            dini::ColumnHandle sourcesColumn;
            dini::ColumnHandle mixedSingerColumn;
            dini::VariantHandle mixedSingerVariant;
        };

        struct AudioDSPParentAssociationCheckHook {
            AudioDSPParentAssociationCheckHook(dini::TableHandle modelTable, dini::ListHandle trackList,
                                               dini::TableHandle audioDSPParentTable,
                                               dini::ColumnHandle modelColumn,
                                               dini::ColumnHandle trackColumn)
                : modelTable(std::move(modelTable)), trackList(std::move(trackList)),
                  audioDSPParentTable(std::move(audioDSPParentTable)),
                  modelColumn(std::move(modelColumn)), trackColumn(std::move(trackColumn)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                std::vector<dini::ItemSnapshot> updatedItems;
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        validate(ctx, inserted.item);
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == modelColumn || updated.column == trackColumn) {
                            setItemValue(itemForUpdate(ctx, updatedItems, updated.itemId),
                                         updated.column,
                                         updated.newValue);
                        }
                    }
                }
                for (const auto &item : updatedItems) {
                    validate(ctx, item);
                }
            }

        private:
            dini::ItemSnapshot &itemForUpdate(dini::TransactionContext &ctx,
                                              std::vector<dini::ItemSnapshot> &items,
                                              quint64 id) const {
                auto it = std::find_if(items.begin(), items.end(), [id](const auto &item) {
                    return item.id == id;
                });
                if (it != items.end()) {
                    return *it;
                }
                items.push_back(querySingle(ctx, audioDSPParentTable, id, "audio DSP parent does not exist"));
                return items.back();
            }

            void validate(dini::TransactionContext &ctx, const dini::ItemSnapshot &item) const {
                const auto model = itemValue(item, modelColumn);
                const auto track = itemValue(item, trackColumn);
                const bool hasModel = !model.isNull();
                const bool hasTrack = !track.isNull();
                if (hasModel == hasTrack) {
                    throw dini::ConstraintError("audio DSP parent must reference exactly one parent");
                }

                if (hasModel) {
                    querySingle(ctx, modelTable, model.asUInt64(), "audio DSP parent model does not exist");
                    ensureUnique(ctx, item.id, modelColumn, model);
                } else {
                    querySingle(ctx, trackList, track.asUInt64(), "audio DSP parent track does not exist");
                    ensureUnique(ctx, item.id, trackColumn, track);
                }
            }

            void ensureUnique(dini::TransactionContext &ctx, quint64 itemId,
                              const dini::ColumnHandle &column, const dini::Value &value) const {
                auto result = ctx.engine().query(audioDSPParentTable, {
                    .filter = dini::FilterExpression(dini::Filter(dini::FieldRef::column(column),
                                                                  dini::ComparisonOperator::Equal,
                                                                  value))
                }).toVector();
                for (const auto &parent : result) {
                    if (parent.id != itemId) {
                        throw dini::ConstraintError("audio DSP virtual parent must be unique");
                    }
                }
            }

            dini::TableHandle modelTable;
            dini::ListHandle trackList;
            dini::TableHandle audioDSPParentTable;
            dini::ColumnHandle modelColumn;
            dini::ColumnHandle trackColumn;
        };

        struct AudioDSPParentCascadeDeleteHook {
            AudioDSPParentCascadeDeleteHook(dini::TableHandle audioDSPParentTable,
                                            dini::ColumnHandle virtualParentColumn)
                : audioDSPParentTable(std::move(audioDSPParentTable)),
                  virtualParentColumn(std::move(virtualParentColumn)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemRemoved) {
                        const auto &removed = std::get<dini::ItemRemovedChange>(change.payload());
                        removeParents(ctx, removed.item.id);
                    } else if (change.kind() == dini::ChangeOperationKind::CascadeRemoved) {
                        const auto &removed = std::get<dini::CascadeRemovedChange>(change.payload());
                        removeParents(ctx, removed.item.id);
                    } else if (change.kind() == dini::ChangeOperationKind::ListRemoved) {
                        const auto &removed = std::get<dini::ListRemovedChange>(change.payload());
                        removeParents(ctx, removed.item.id);
                    }
                }
            }

        private:
            void removeParents(dini::TransactionContext &ctx, quint64 parentId) const {
                auto result = ctx.engine().query(audioDSPParentTable, {
                    .filter = dini::FilterExpression(dini::Filter(dini::FieldRef::column(virtualParentColumn),
                                                                  dini::ComparisonOperator::Equal,
                                                                  dini::Value(static_cast<std::uint64_t>(parentId))))
                }).toVector();
                for (const auto &parent : result) {
                    ctx.remove(parent.id);
                }
            }

            dini::TableHandle audioDSPParentTable;
            dini::ColumnHandle virtualParentColumn;
        };

        struct PairedAssociationColumnCheckHook {
            PairedAssociationColumnCheckHook(dini::TableHandle table,
                                             dini::RelationHandle association,
                                             dini::ColumnHandle valueColumn,
                                             const char *pairName)
                : table(std::move(table)),
                  association(std::move(association)),
                  valueColumn(std::move(valueColumn)),
                  pairName(pairName) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                std::vector<UpdatedItem> updatedItems;
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        if (isTargetItem(inserted.item)) {
                            validate(inserted.item);
                        }
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == association.column() || updated.column == valueColumn) {
                            auto &item = itemForUpdate(ctx, updatedItems, updated.itemId);
                            setItemValue(item.snapshot, updated.column, updated.newValue);
                            if (updated.column == association.column()) {
                                item.associationUpdated = true;
                            } else {
                                item.valueUpdated = true;
                            }
                        }
                    }
                }
                for (const auto &item : updatedItems) {
                    if (item.associationUpdated != item.valueUpdated) {
                        throw dini::ConstraintError("paired association column must be updated together");
                    }
                    validate(item.snapshot);
                }
            }

        private:
            struct UpdatedItem {
                dini::ItemSnapshot snapshot;
                bool associationUpdated = false;
                bool valueUpdated = false;
            };

            bool isTargetItem(const dini::ItemSnapshot &item) const {
                return item.containerKind == dini::ContainerKind::Table &&
                       item.containerId == table.containerId();
            }

            UpdatedItem &itemForUpdate(dini::TransactionContext &ctx,
                                       std::vector<UpdatedItem> &items,
                                       dini::ItemId itemId) const {
                auto it = std::find_if(items.begin(), items.end(), [itemId](const auto &item) {
                    return item.snapshot.id == itemId;
                });
                if (it != items.end()) {
                    return *it;
                }
                auto snapshot = querySingle(ctx, table, itemId, "paired association item does not exist");
                items.push_back({
                    .snapshot = std::move(snapshot),
                });
                return items.back();
            }

            void validate(const dini::ItemSnapshot &item) const {
                validate(itemValue(item, association.column()), itemValue(item, valueColumn));
            }

            void validate(const dini::Value &associationValue, const dini::Value &value) const {
                const bool hasAssociation = !associationValue.isNull();
                const bool hasValue = !value.isNull();
                if (hasAssociation != hasValue) {
                    throw dini::ConstraintError(std::string(pairName) + " and association must both be null or both be non-null");
                }
            }

            dini::TableHandle table;
            dini::RelationHandle association;
            dini::ColumnHandle valueColumn;
            const char *pairName = "value";
        };

        struct RequiredRoleRowsHook {
            RequiredRoleRowsHook(dini::TableHandle parentTable,
                                 dini::TableHandle relationTable,
                                 dini::RelationHandle parentRelation,
                                 dini::ColumnHandle roleColumn,
                                 int roleCount,
                                 int firstRole = 0)
                : parentTable(std::move(parentTable)),
                  relationTable(std::move(relationTable)),
                  parentRelation(std::move(parentRelation)),
                  roleColumn(std::move(roleColumn)),
                  roleCount(roleCount),
                  firstRole(firstRole) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                std::set<dini::ItemId> parentIds;
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        collectFromSnapshot(parentIds, inserted.item);
                    } else if (change.kind() == dini::ChangeOperationKind::ItemRemoved) {
                        const auto &removed = std::get<dini::ItemRemovedChange>(change.payload());
                        collectFromSnapshot(parentIds, removed.item);
                    } else if (change.kind() == dini::ChangeOperationKind::CascadeRemoved) {
                        const auto &removed = std::get<dini::CascadeRemovedChange>(change.payload());
                        collectFromSnapshot(parentIds, removed.item);
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        collectFromColumnUpdate(ctx, parentIds, updated);
                    }
                }

                for (const auto parentId : parentIds) {
                    validateParent(ctx, parentId);
                }
            }

        private:
            bool isParentItem(const dini::ItemSnapshot &item) const {
                return item.containerKind == dini::ContainerKind::Table &&
                       item.containerId == parentTable.containerId();
            }

            bool isRelationItem(const dini::ItemSnapshot &item) const {
                return item.containerKind == dini::ContainerKind::Table &&
                       item.containerId == relationTable.containerId();
            }

            void collectParentValue(std::set<dini::ItemId> &parentIds, const dini::Value &value) const {
                if (value.isNull()) {
                    return;
                }
                if (value.type() == dini::ValueType::UInt64) {
                    parentIds.insert(static_cast<dini::ItemId>(value.asUInt64()));
                } else if (value.type() == dini::ValueType::Int64 && value.asInt64() >= 0) {
                    parentIds.insert(static_cast<dini::ItemId>(value.asInt64()));
                }
            }

            void collectFromSnapshot(std::set<dini::ItemId> &parentIds, const dini::ItemSnapshot &item) const {
                if (isParentItem(item)) {
                    parentIds.insert(item.id);
                } else if (isRelationItem(item)) {
                    collectParentValue(parentIds, itemValue(item, parentRelation.column()));
                }
            }

            void collectFromColumnUpdate(dini::TransactionContext &ctx,
                                         std::set<dini::ItemId> &parentIds,
                                         const dini::ColumnUpdatedChange &updated) const {
                if (updated.column.containerId() == parentTable.containerId()) {
                    parentIds.insert(updated.itemId);
                    return;
                }
                if (updated.column.containerId() != relationTable.containerId()) {
                    return;
                }
                if (updated.column == parentRelation.column()) {
                    collectParentValue(parentIds, updated.oldValue);
                    collectParentValue(parentIds, updated.newValue);
                    return;
                }
                if (updated.column == roleColumn && ctx.engine().contains(updated.itemId)) {
                    collectParentValue(parentIds, itemValue(ctx.engine().read(updated.itemId), parentRelation.column()));
                }
            }

            void validateParent(dini::TransactionContext &ctx, dini::ItemId parentId) const {
                if (!ctx.engine().contains(parentId)) {
                    return;
                }
                querySingle(ctx, parentTable, parentId, "role parent item does not exist");
                const auto rows = ctx.engine().query(relationTable, {
                    .filter = dini::FilterExpression(dini::Filter(dini::FieldRef::parent(parentRelation),
                                                                  dini::ComparisonOperator::Equal,
                                                                  dini::Value(static_cast<std::uint64_t>(parentId))))
                }).toVector();
                if (static_cast<int>(rows.size()) != roleCount) {
                    throw dini::ConstraintError("role relation rows are incomplete");
                }

                std::vector<bool> seen(static_cast<std::size_t>(roleCount), false);
                for (const auto &row : rows) {
                    const auto role = static_cast<int>(itemValue(row, roleColumn).asInt64());
                    const auto roleIndex = role - firstRole;
                    if (roleIndex < 0 || roleIndex >= roleCount || seen[static_cast<std::size_t>(roleIndex)]) {
                        throw dini::ConstraintError("role relation rows are invalid");
                    }
                    seen[static_cast<std::size_t>(roleIndex)] = true;
                }
            }

            dini::TableHandle parentTable;
            dini::TableHandle relationTable;
            dini::RelationHandle parentRelation;
            dini::ColumnHandle roleColumn;
            int roleCount = 0;
            int firstRole = 0;
        };

        struct VirtualCascadeDeleteHook {
            enum class Mode {
                Sources,
                MixedSinger,
            };

            explicit VirtualCascadeDeleteHook(Mode mode, dini::TableHandle mixableTable,
                                              dini::ColumnHandle virtualParentColumn,
                                              dini::VariantHandle mixedSingerVariant = {})
                : mode(mode), mixableTable(std::move(mixableTable)),
                  virtualParentColumn(std::move(virtualParentColumn)),
                  mixedSingerVariant(std::move(mixedSingerVariant)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                for (const auto &change : changeSet.operations()) {
                    if (mode == Mode::Sources) {
                        if (change.kind() == dini::ChangeOperationKind::ItemRemoved) {
                            const auto &removed = std::get<dini::ItemRemovedChange>(change.payload());
                            removeMixables(ctx, removed.item.id);
                        } else if (change.kind() == dini::ChangeOperationKind::CascadeRemoved) {
                            const auto &removed = std::get<dini::CascadeRemovedChange>(change.payload());
                            removeMixables(ctx, removed.item.id);
                        }
                    } else {
                        removeForMixedSingerChange(ctx, change);
                    }
                }
            }

        private:
            void removeForMixedSingerChange(dini::TransactionContext &ctx, const dini::ChangeOperation &change) const {
                if (change.kind() == dini::ChangeOperationKind::ItemRemoved) {
                    const auto &removed = std::get<dini::ItemRemovedChange>(change.payload());
                    removeMixablesForSinger(ctx, removed.item);
                } else if (change.kind() == dini::ChangeOperationKind::CascadeRemoved) {
                    const auto &removed = std::get<dini::CascadeRemovedChange>(change.payload());
                    removeMixablesForSinger(ctx, removed.item, removed.ancestorId);
                } else if (change.kind() == dini::ChangeOperationKind::ListRemoved) {
                    const auto &removed = std::get<dini::ListRemovedChange>(change.payload());
                    removeMixablesForSinger(ctx, removed.item);
                }
            }

            void removeMixablesForSinger(dini::TransactionContext &ctx, const dini::ItemSnapshot &item,
                                         std::optional<quint64> skipMixableId = {}) const {
                if (!item.variant.has_value() || item.variant.value() != mixedSingerVariant) {
                    return;
                }
                removeMixables(ctx, item.id, skipMixableId);
            }

            void removeMixables(dini::TransactionContext &ctx, quint64 parentId,
                                std::optional<quint64> skipMixableId = {}) const {
                auto result = ctx.engine().query(mixableTable, {
                    .filter = dini::FilterExpression(dini::Filter(dini::FieldRef::column(virtualParentColumn),
                                                                  dini::ComparisonOperator::Equal,
                                                                  dini::Value(static_cast<std::uint64_t>(parentId))))
                }).toVector();
                for (const auto &mixable : result) {
                    if (skipMixableId.has_value() && mixable.id == skipMixableId.value()) {
                        continue;
                    }
                    ctx.remove(mixable.id);
                }
            }

            Mode mode;
            dini::TableHandle mixableTable;
            dini::ColumnHandle virtualParentColumn;
            dini::VariantHandle mixedSingerVariant;
        };

        int compareValue(const dini::Value &lhs, const dini::Value &rhs) {
            if (lhs.storage() == rhs.storage()) {
                return 0;
            }
            if (lhs.type() != rhs.type()) {
                return static_cast<int>(lhs.type()) < static_cast<int>(rhs.type()) ? -1 : 1;
            }
            switch (lhs.type()) {
                case dini::ValueType::Bool:
                    return lhs.asBool() < rhs.asBool() ? -1 : 1;
                case dini::ValueType::Int64:
                    return lhs.asInt64() < rhs.asInt64() ? -1 : 1;
                case dini::ValueType::UInt64:
                    return lhs.asUInt64() < rhs.asUInt64() ? -1 : 1;
                case dini::ValueType::Double:
                    return lhs.asDouble() < rhs.asDouble() ? -1 : 1;
                case dini::ValueType::String:
                    return lhs.asString() < rhs.asString() ? -1 : 1;
                default:
                    return 0;
            }
        }

        dini::Value itemIdValue(std::optional<dini::ItemId> id) {
            return id.has_value() ? dini::Value(static_cast<std::uint64_t>(*id)) : dini::Value::null();
        }

        dini::Value itemIdValue(dini::ItemId id) {
            return id ? dini::Value(static_cast<std::uint64_t>(id)) : dini::Value::null();
        }

        thread_local int orderedLinkUpdateDepth = 0;

        struct ScopedOrderedLinkUpdate {
            ScopedOrderedLinkUpdate() {
                ++orderedLinkUpdateDepth;
            }

            ~ScopedOrderedLinkUpdate() {
                --orderedLinkUpdateDepth;
            }
        };

        bool orderedLinkUpdateAllowed() {
            return orderedLinkUpdateDepth > 0;
        }

        struct OrderedLinkColumns {
            dini::ColumnHandle previous;
            dini::ColumnHandle next;
        };

        OrderedLinkColumns addOrderedLinkColumns(dini::TableBuilder &builder) {
            return {
                .previous = builder.addColumn({
                    .debugName = "previousItem",
                    .type = dini::ValueType::UInt64,
                    .nullable = true,
                }),
                .next = builder.addColumn({
                    .debugName = "nextItem",
                    .type = dini::ValueType::UInt64,
                    .nullable = true,
                }),
            };
        }

        bool sequenceOwnerIsRemoved(const dini::CascadeRemovedChange &change, const dini::ColumnHandle &parentColumn) {
            // Cascade members have their immediate composition parent in the same removal.
            // An entire sequence disappears when that parent is also its owner.
            return change.item.parentId && itemValue(change.item, parentColumn) == itemIdValue(change.item.parentId);
        }

        std::set<dini::ItemId> removedItemsInSurvivingSequences(const dini::ChangeSet &changeSet,
                                                               const dini::ColumnHandle &parentColumn) {
            std::set<dini::ItemId> removedIds;
            for (const auto &change : changeSet.operations()) {
                if (const auto *removed = std::get_if<dini::ItemRemovedChange>(&change.payload())) {
                    removedIds.insert(removed->item.id);
                } else if (const auto *cascade = std::get_if<dini::CascadeRemovedChange>(&change.payload());
                           cascade && !sequenceOwnerIsRemoved(*cascade, parentColumn)) {
                    removedIds.insert(cascade->item.id);
                }
            }
            return removedIds;
        }

        const dini::ColumnUpdatedChange *singlePrimaryUpdate(const dini::ChangeSet &changeSet) {
            const auto &operations = changeSet.operations();
            if (operations.empty()) {
                return nullptr;
            }
            const auto *primary = std::get_if<dini::ColumnUpdatedChange>(&operations.front().payload());
            if (!primary) {
                return nullptr;
            }
            const bool onlyComputed = std::all_of(operations.begin() + 1, operations.end(), [&](const auto &operation) {
                const auto *computed = std::get_if<dini::ComputedColumnUpdatedChange>(&operation.payload());
                return computed && computed->itemId == primary->itemId;
            });
            return onlyComputed ? primary : nullptr;
        }

        struct OrderedLinkHook {
            struct PlacementChange {
                dini::ItemSnapshot oldItem;
                dini::ItemSnapshot newItem;
            };

            explicit OrderedLinkHook(dini::TableHandle table,
                                     dini::RelationHandle parent,
                                     std::vector<dini::ColumnHandle> orderColumns,
                                     dini::ColumnHandle previousColumn,
                                     dini::ColumnHandle nextColumn,
                                     std::optional<dini::ColumnHandle> roleColumn = {},
                                     std::optional<dini::OrderedIndexHandle> orderedIndex = {})
                : table(std::move(table)),
                  parent(std::move(parent)),
                  roleColumn(std::move(roleColumn)),
                  orderColumns(std::move(orderColumns)),
                  previousColumn(std::move(previousColumn)),
                  nextColumn(std::move(nextColumn)),
                  orderedIndex(std::move(orderedIndex)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }

                if (changeSet.operations().size() == 1) {
                    const auto &payload = changeSet.operations().front().payload();
                    if (const auto *inserted = std::get_if<dini::ItemInsertedChange>(&payload)) {
                        rejectDirectInsertedLinks(inserted->item);
                        attach(ctx, inserted->item, {}, true);
                        return;
                    }
                }
                if (const auto *updated = singlePrimaryUpdate(changeSet)) {
                    if (isLinkColumn(updated->column)) {
                        if (!orderedLinkUpdateAllowed()) {
                            throw dini::ConstraintError("ordered link columns are derived");
                        }
                        return;
                    }
                    if (!affectsPlacement(updated->column)) {
                        return;
                    }
                    if (updated->column != parent.column() && !ctx.engine().contains(updated->itemId)) {
                        return;
                    }
                    auto oldItem = querySingle(ctx, table, updated->itemId, "ordered item does not exist");
                    if (updated->column != parent.column() && itemValue(oldItem, parent.column()).isNull()) {
                        return;
                    }
                    auto newItem = oldItem;
                    setItemValue(oldItem, updated->column, updated->oldValue);
                    setItemValue(newItem, updated->column, updated->newValue);
                    if ((itemValue(oldItem, parent.column()).isNull() && itemValue(newItem, parent.column()).isNull()) ||
                        samePlacement(oldItem, newItem)) {
                        return;
                    }
                    std::set<dini::ItemId> excluded {oldItem.id};
                    detach(ctx, oldItem, excluded);
                    attach(ctx, newItem, excluded);
                    return;
                }

                const auto removedIds = removedItemsInSurvivingSequences(changeSet, parent.column());

                if (changeSet.operations().size() > 1 && std::all_of(changeSet.operations().begin(), changeSet.operations().end(), [](const auto &operation) {
                        return operation.kind() == dini::ChangeOperationKind::ItemRemoved ||
                               operation.kind() == dini::ChangeOperationKind::CascadeRemoved;
                    })) {
                    std::set<dini::ItemId> boundaries;
                    for (const auto &operation : changeSet.operations()) {
                        const auto *removed = std::get_if<dini::ItemRemovedChange>(&operation.payload());
                        const auto &item = removed ? removed->item : std::get<dini::CascadeRemovedChange>(operation.payload()).item;
                        if (!removedIds.contains(item.id)) continue;
                        for (const auto &column : {previousColumn, nextColumn}) {
                            const auto value = itemValue(item, column);
                            if (!value.isNull() && !removedIds.contains(value.asUInt64())) boundaries.insert(value.asUInt64());
                        }
                    }
                    for (const auto id : boundaries) {
                        if (!ctx.engine().contains(id)) continue;
                        const auto item = ctx.engine().read(id);
                        const auto adjacency = neighbors(ctx, item, removedIds);
                        updateLink(ctx, id, previousColumn, itemIdValue(adjacency.previous));
                        updateLink(ctx, id, nextColumn, itemIdValue(adjacency.next));
                    }
                    return;
                }

                std::vector<PlacementChange> placementChanges;
                std::vector<dini::ItemId> parentUpdateIds;
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == parent.column()) {
                            parentUpdateIds.push_back(updated.itemId);
                        }
                    }
                }
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        rejectDirectInsertedLinks(inserted.item);
                        attach(ctx, inserted.item, {}, true);
                    } else if (change.kind() == dini::ChangeOperationKind::ItemRemoved) {
                        const auto &removed = std::get<dini::ItemRemovedChange>(change.payload());
                        detach(ctx, removed.item, removedIds);
                    } else if (change.kind() == dini::ChangeOperationKind::CascadeRemoved) {
                        const auto &removed = std::get<dini::CascadeRemovedChange>(change.payload());
                        if (removedIds.contains(removed.item.id)) {
                            detach(ctx, removed.item, removedIds);
                        }
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (isLinkColumn(updated.column)) {
                            if (!orderedLinkUpdateAllowed()) {
                                throw dini::ConstraintError("ordered link columns are derived");
                            }
                            continue;
                        }
                        if (!affectsPlacement(updated.column)) {
                            continue;
                        }
                        if (updated.column != parent.column() &&
                            std::find(parentUpdateIds.begin(), parentUpdateIds.end(), updated.itemId) == parentUpdateIds.end()) {
                            if (!ctx.engine().contains(updated.itemId) ||
                                itemValue(ctx.engine().read(updated.itemId), parent.column()).isNull()) {
                                continue;
                            }
                        }
                        applyPlacementUpdate(ctx, placementChanges, updated);
                    }
                }

                for (const auto &placementChange : placementChanges) {
                    if (itemValue(placementChange.oldItem, parent.column()).isNull() &&
                        itemValue(placementChange.newItem, parent.column()).isNull()) {
                        continue;
                    }
                    if (samePlacement(placementChange.oldItem, placementChange.newItem)) {
                        continue;
                    }
                    std::set<dini::ItemId> excluded {placementChange.oldItem.id};
                    detach(ctx, placementChange.oldItem, excluded);
                    attach(ctx, placementChange.newItem, excluded);
                }
            }

            void coalesced(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                std::set<dini::ItemId> changed;
                for (const auto &operation : changeSet.operations()) {
                    if (const auto *inserted = std::get_if<dini::ItemInsertedChange>(&operation.payload())) {
                        rejectDirectInsertedLinks(inserted->item);
                        changed.insert(inserted->item.id);
                    } else if (const auto *update = std::get_if<dini::ColumnUpdatedChange>(&operation.payload())) {
                        if (isLinkColumn(update->column) && !orderedLinkUpdateAllowed()) {
                            throw dini::ConstraintError("ordered link columns are derived");
                        }
                        if (affectsPlacement(update->column) && update->oldValue != update->newValue) {
                            changed.insert(update->itemId);
                        }
                    }
                }
                // The old links are still stored in the rows. Include both the
                // old and the new neighbors of every changed row; all other
                // adjacencies necessarily remain unchanged.
                auto affected = changed;
                std::unordered_map<dini::ItemId, dini::OrderedNeighbors> finalNeighbors;
                finalNeighbors.reserve(changed.size());
                for (const auto id : changed) {
                    if (!ctx.engine().contains(id)) {
                        continue;
                    }
                    const auto item = ctx.engine().read(id);
                    for (const auto &column : {previousColumn, nextColumn}) {
                        const auto value = itemValue(item, column);
                        if (!value.isNull()) {
                            affected.insert(value.asUInt64());
                        }
                    }
                    const auto adjacency = hasSequenceKey(item) ? neighbors(ctx, item, {}) : dini::OrderedNeighbors {};
                    finalNeighbors.emplace(id, adjacency);
                    if (adjacency.previous) affected.insert(adjacency.previous);
                    if (adjacency.next) affected.insert(adjacency.next);
                }
                for (const auto id : affected) {
                    if (!ctx.engine().contains(id)) {
                        continue;
                    }
                    auto position = finalNeighbors.find(id);
                    if (position == finalNeighbors.end()) {
                        const auto item = ctx.engine().read(id);
                        position = finalNeighbors.emplace(id, hasSequenceKey(item) ? neighbors(ctx, item, {})
                                                                                   : dini::OrderedNeighbors {}).first;
                    }
                    const auto adjacency = position->second;
                    updateLink(ctx, id, previousColumn, itemIdValue(adjacency.previous));
                    updateLink(ctx, id, nextColumn, itemIdValue(adjacency.next));
                }
            }

        private:
            PlacementChange &placementChangeForUpdate(dini::TransactionContext &ctx,
                                                      std::vector<PlacementChange> &changes,
                                                      quint64 id) const {
                auto it = std::find_if(changes.begin(), changes.end(), [id](const auto &change) {
                    return change.oldItem.id == id;
                });
                if (it != changes.end()) {
                    return *it;
                }
                auto item = querySingle(ctx, table, id, "ordered item does not exist");
                changes.push_back({
                    .oldItem = item,
                    .newItem = std::move(item),
                });
                return changes.back();
            }

            void applyPlacementUpdate(dini::TransactionContext &ctx,
                                      std::vector<PlacementChange> &changes,
                                      const dini::ColumnUpdatedChange &updated) const {
                auto &change = placementChangeForUpdate(ctx, changes, updated.itemId);
                setItemValue(change.oldItem, updated.column, updated.oldValue);
                setItemValue(change.newItem, updated.column, updated.newValue);
            }

            bool isLinkColumn(const dini::ColumnHandle &column) const {
                return column == previousColumn || column == nextColumn;
            }

            bool affectsPlacement(const dini::ColumnHandle &column) const {
                if (column == parent.column()) {
                    return true;
                }
                if (roleColumn.has_value() && column == *roleColumn) {
                    return true;
                }
                return std::any_of(orderColumns.begin(), orderColumns.end(), [&](const auto &orderColumn) {
                    return column == orderColumn;
                });
            }

            bool hasSequenceKey(const dini::ItemSnapshot &item) const {
                if (itemValue(item, parent.column()).isNull()) {
                    return false;
                }
                return !roleColumn.has_value() || !itemValue(item, *roleColumn).isNull();
            }

            bool samePlacement(const dini::ItemSnapshot &lhs, const dini::ItemSnapshot &rhs) const {
                if (itemValue(lhs, parent.column()) != itemValue(rhs, parent.column())) {
                    return false;
                }
                if (roleColumn.has_value() && itemValue(lhs, *roleColumn) != itemValue(rhs, *roleColumn)) {
                    return false;
                }
                for (const auto &column : orderColumns) {
                    if (itemValue(lhs, column) != itemValue(rhs, column)) {
                        return false;
                    }
                }
                return true;
            }

            int compareOrder(const dini::ItemSnapshot &lhs, const dini::ItemSnapshot &rhs) const {
                for (const auto &column : orderColumns) {
                    const auto comparison = compareValue(itemValue(lhs, column), itemValue(rhs, column));
                    if (comparison != 0) {
                        return comparison;
                    }
                }
                if (lhs.id == rhs.id) {
                    return 0;
                }
                return lhs.id < rhs.id ? -1 : 1;
            }

            dini::FilterExpression filterExpression(std::vector<dini::FilterExpression> filters) const {
                if (filters.empty()) {
                    return {};
                }
                if (filters.size() == 1) {
                    return filters.front();
                }
                return dini::FilterExpression::all(std::move(filters));
            }

            std::vector<dini::FilterExpression> groupFilters(const dini::ItemSnapshot &item) const {
                std::vector<dini::FilterExpression> filters {
                    dini::FilterExpression(dini::Filter(dini::FieldRef::parent(parent),
                                                        dini::ComparisonOperator::Equal,
                                                        itemValue(item, parent.column()))),
                };
                if (roleColumn.has_value()) {
                    filters.push_back(dini::FilterExpression(dini::Filter(dini::FieldRef::column(*roleColumn),
                                                                          dini::ComparisonOperator::Equal,
                                                                          itemValue(item, *roleColumn))));
                }
                return filters;
            }

            bool isExcluded(dini::ItemId id, const std::set<dini::ItemId> &excludedIds) const {
                return excludedIds.find(id) != excludedIds.end();
            }

            std::vector<dini::SortKey> fullSort(bool descending = false) const {
                std::vector<dini::SortKey> keys;
                keys.reserve(orderColumns.size() + 1);
                const auto direction = descending ? dini::SortDirection::Descending : dini::SortDirection::Ascending;
                for (const auto &column : orderColumns) {
                    keys.push_back({.field = dini::FieldRef::column(column), .direction = direction});
                }
                keys.push_back({.field = dini::FieldRef::id(), .direction = direction});
                return keys;
            }

            std::vector<dini::SortKey> primarySort(bool descending = false) const {
                return {{
                    .field = dini::FieldRef::column(orderColumns.front()),
                    .direction = descending ? dini::SortDirection::Descending : dini::SortDirection::Ascending,
                }};
            }

            std::vector<dini::ItemSnapshot> queryExactPrimary(dini::TransactionContext &ctx,
                                                              const dini::ItemSnapshot &item,
                                                              const dini::Value &primaryValue,
                                                              const std::set<dini::ItemId> &excludedIds) const {
                auto filters = groupFilters(item);
                filters.push_back(dini::FilterExpression(dini::Filter(dini::FieldRef::column(orderColumns.front()),
                                                                      dini::ComparisonOperator::Equal,
                                                                      primaryValue)));
                auto result = ctx.engine().query(table, {
                    .filter = filterExpression(std::move(filters)),
                    .sortKeys = fullSort(),
                }).toVector();
                result.erase(std::remove_if(result.begin(), result.end(), [&](const auto &candidate) {
                    return isExcluded(candidate.id, excludedIds);
                }), result.end());
                return result;
            }

            std::optional<dini::ItemSnapshot> queryDifferentPrimary(dini::TransactionContext &ctx,
                                                                    const dini::ItemSnapshot &item,
                                                                    dini::ComparisonOperator op,
                                                                    bool descending,
                                                                    const std::set<dini::ItemId> &excludedIds) const {
                auto filters = groupFilters(item);
                filters.push_back(dini::FilterExpression(dini::Filter(dini::FieldRef::column(orderColumns.front()),
                                                                      op,
                                                                      itemValue(item, orderColumns.front()))));
                auto result = ctx.engine().query(table, {
                    .filter = filterExpression(std::move(filters)),
                    .sortKeys = primarySort(descending),
                }).limit(excludedIds.size() + 1).toVector();

                const dini::ItemSnapshot *firstIncluded = nullptr;
                for (const auto &candidate : result) {
                    if (!isExcluded(candidate.id, excludedIds)) {
                        firstIncluded = &candidate;
                        break;
                    }
                }
                if (!firstIncluded) {
                    return {};
                }

                const auto primaryValue = itemValue(*firstIncluded, orderColumns.front());
                auto bucket = queryExactPrimary(ctx, item, primaryValue, excludedIds);
                if (bucket.empty()) {
                    return {};
                }
                return descending ? std::optional<dini::ItemSnapshot>(bucket.back()) : std::optional<dini::ItemSnapshot>(bucket.front());
            }

            std::optional<dini::ItemSnapshot> previous(dini::TransactionContext &ctx,
                                                       const dini::ItemSnapshot &item,
                                                       const std::set<dini::ItemId> &excludedIds) const {
                auto bucket = queryExactPrimary(ctx, item, itemValue(item, orderColumns.front()), excludedIds);
                std::optional<dini::ItemSnapshot> result;
                for (const auto &candidate : bucket) {
                    if (compareOrder(candidate, item) < 0) {
                        result = candidate;
                    } else {
                        break;
                    }
                }
                if (result.has_value()) {
                    return result;
                }
                return queryDifferentPrimary(ctx, item, dini::ComparisonOperator::Less, true, excludedIds);
            }

            std::optional<dini::ItemSnapshot> next(dini::TransactionContext &ctx,
                                                   const dini::ItemSnapshot &item,
                                                   const std::set<dini::ItemId> &excludedIds) const {
                auto bucket = queryExactPrimary(ctx, item, itemValue(item, orderColumns.front()), excludedIds);
                for (const auto &candidate : bucket) {
                    if (compareOrder(candidate, item) > 0) {
                        return candidate;
                    }
                }
                return queryDifferentPrimary(ctx, item, dini::ComparisonOperator::Greater, false, excludedIds);
            }

            dini::OrderedNeighbors neighbors(dini::TransactionContext &ctx,
                                              const dini::ItemSnapshot &item,
                                              const std::set<dini::ItemId> &excludedIds) const {
                if (orderedIndex) {
                    return ctx.engine().orderedNeighbors(*orderedIndex, item, excludedIds);
                }
                const auto before = previous(ctx, item, excludedIds);
                const auto after = next(ctx, item, excludedIds);
                return {before ? before->id : 0, after ? after->id : 0};
            }

            void updateLink(dini::TransactionContext &ctx,
                            dini::ItemId itemId,
                            const dini::ColumnHandle &column,
                            dini::Value value) const {
                if (itemId == 0) {
                    return;
                }
                if (ctx.engine().contains(itemId) && ctx.engine().read(itemId, column) == value) {
                    return;
                }
                ScopedOrderedLinkUpdate allowed;
                ctx.update(itemId, column, std::move(value));
            }

            void attach(dini::TransactionContext &ctx,
                        const dini::ItemSnapshot &item,
                        const std::set<dini::ItemId> &excludedIds,
                        bool inserting = false) const {
                if (!hasSequenceKey(item)) {
                    if (!inserting) {
                        updateLink(ctx, item.id, previousColumn, dini::Value::null());
                        updateLink(ctx, item.id, nextColumn, dini::Value::null());
                    }
                    return;
                }

                const auto [before, after] = neighbors(ctx, item, excludedIds);
                if (before || !inserting) {
                    updateLink(ctx, item.id, previousColumn, itemIdValue(before));
                }
                if (after || !inserting) {
                    updateLink(ctx, item.id, nextColumn, itemIdValue(after));
                }
                if (before) {
                    updateLink(ctx, before, nextColumn, itemIdValue(item.id));
                }
                if (after) {
                    updateLink(ctx, after, previousColumn, itemIdValue(item.id));
                }
            }

            void detach(dini::TransactionContext &ctx,
                        const dini::ItemSnapshot &item,
                        const std::set<dini::ItemId> &excludedIds) const {
                if (!hasSequenceKey(item)) {
                    return;
                }

                const auto [before, after] = neighbors(ctx, item, excludedIds);
                if (before) {
                    updateLink(ctx, before, nextColumn, itemIdValue(after));
                }
                if (after) {
                    updateLink(ctx, after, previousColumn, itemIdValue(before));
                }
            }

            void rejectDirectInsertedLinks(const dini::ItemSnapshot &item) const {
                if (hasItemValue(item, previousColumn) || hasItemValue(item, nextColumn)) {
                    throw dini::ConstraintError("ordered link columns are derived");
                }
            }

            dini::TableHandle table;
            dini::RelationHandle parent;
            std::optional<dini::ColumnHandle> roleColumn;
            std::vector<dini::ColumnHandle> orderColumns;
            dini::ColumnHandle previousColumn;
            dini::ColumnHandle nextColumn;
            std::optional<dini::OrderedIndexHandle> orderedIndex;
        };

        thread_local int overlapCountUpdateDepth = 0;

        struct ScopedOverlapCountUpdate {
            ScopedOverlapCountUpdate() {
                ++overlapCountUpdateDepth;
            }

            ~ScopedOverlapCountUpdate() {
                --overlapCountUpdateDepth;
            }
        };

        bool overlapCountUpdateAllowed() {
            return overlapCountUpdateDepth > 0;
        }

        struct OverlapCountHook {
            struct OverlapChange {
                dini::ItemSnapshot oldItem;
                dini::ItemSnapshot newItem;
            };

            explicit OverlapCountHook(dini::TableHandle table,
                                      dini::RelationHandle parent,
                                      dini::ColumnHandle positionColumn,
                                      dini::ColumnHandle lengthColumn,
                                      dini::ColumnHandle endColumn,
                                      dini::ColumnHandle overlapCountColumn,
                                      std::optional<dini::IntervalIndexHandle> intervalIndex = {})
                : table(std::move(table)),
                  parent(std::move(parent)),
                  positionColumn(std::move(positionColumn)),
                  lengthColumn(std::move(lengthColumn)),
                  endColumn(std::move(endColumn)),
                  overlapCountColumn(std::move(overlapCountColumn)),
                  intervalIndex(std::move(intervalIndex)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }

                if (const auto *updated = singlePrimaryUpdate(changeSet)) {
                    if (updated->column == overlapCountColumn && !overlapCountUpdateAllowed()) {
                        throw dini::ConstraintError("overlap count column is derived");
                    }
                    if (!affectsOverlap(updated->column)) {
                        return;
                    }
                    if (updated->column != parent.column() && !ctx.engine().contains(updated->itemId)) {
                        return;
                    }
                    auto oldItem = querySingle(ctx, table, updated->itemId, "overlap item does not exist");
                    if (updated->column != parent.column() && itemValue(oldItem, parent.column()).isNull()) {
                        return;
                    }
                    OverlapChange change {oldItem, std::move(oldItem)};
                    setItemValue(change.oldItem, updated->column, updated->oldValue);
                    setItemValue(change.newItem, updated->column, updated->newValue);
                    if (affectsIntervalEnd(updated->column)) {
                        refreshEnd(change.newItem);
                    }
                    if ((itemValue(change.oldItem, parent.column()).isNull() &&
                         itemValue(change.newItem, parent.column()).isNull()) ||
                        sameOverlapPlacement(change.oldItem, change.newItem)) {
                        return;
                    }
                    refreshUpdatedItem(ctx, change, {});
                    return;
                }

                const auto removedIds = removedItemsInSurvivingSequences(changeSet, parent.column());

                std::vector<OverlapChange> overlapChanges;
                if (changeSet.operations().size() > 1 && std::all_of(changeSet.operations().begin(), changeSet.operations().end(), [](const auto &operation) {
                        return operation.kind() == dini::ChangeOperationKind::ItemRemoved ||
                               operation.kind() == dini::ChangeOperationKind::CascadeRemoved;
                    })) {
                    std::map<dini::ItemId, std::vector<const dini::ItemSnapshot *>> groups;
                    for (const auto &operation : changeSet.operations()) {
                        const auto *removed = std::get_if<dini::ItemRemovedChange>(&operation.payload());
                        const auto &item = removed ? removed->item : std::get<dini::CascadeRemovedChange>(operation.payload()).item;
                        const auto parentValue = itemValue(item, parent.column());
                        if (removedIds.contains(item.id) && !parentValue.isNull()) groups[parentValue.asUInt64()].push_back(&item);
                    }
                    for (const auto &[id, group] : groups) {
                        auto view = ctx.engine().query(table, {.filter = dini::FilterExpression(dini::Filter(
                            dini::FieldRef::parent(parent), dini::ComparisonOperator::Equal, itemIdValue(id)))});
                        const auto count = view.count();
                        if (group.size() >= count) continue;
                        if (intervalIndex && group.size() >= (count + 3) / 4) {
                            auto remaining = view.toVector();
                            std::erase_if(remaining, [&](const auto &item) { return removedIds.contains(item.id); });
                            refreshCountsForItems(ctx, remaining);
                        } else {
                            std::map<dini::ItemId, std::int64_t> deltas;
                            for (const auto *item : group) {
                                for (const auto &candidate : queryOverlapCandidates(ctx, *item, {}, removedIds)) {
                                    --deltas[candidate.id];
                                }
                            }
                            for (const auto &[affected, delta] : deltas) adjustCount(ctx, affected, delta);
                        }
                    }
                    return;
                }
                std::vector<dini::ItemId> parentUpdateIds;
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == parent.column()) {
                            parentUpdateIds.push_back(updated.itemId);
                        }
                    }
                }
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &inserted = std::get<dini::ItemInsertedChange>(change.payload());
                        refreshInsertedItem(ctx, inserted.item, removedIds);
                    } else if (change.kind() == dini::ChangeOperationKind::ItemRemoved) {
                        const auto &removed = std::get<dini::ItemRemovedChange>(change.payload());
                        refreshRemovedItem(ctx, removed.item, removedIds);
                    } else if (change.kind() == dini::ChangeOperationKind::CascadeRemoved) {
                        const auto &removed = std::get<dini::CascadeRemovedChange>(change.payload());
                        if (removedIds.contains(removed.item.id)) {
                            refreshRemovedItem(ctx, removed.item, removedIds);
                        }
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column == overlapCountColumn) {
                            if (!overlapCountUpdateAllowed()) {
                                throw dini::ConstraintError("overlap count column is derived");
                            }
                            continue;
                        }
                        if (!affectsOverlap(updated.column)) {
                            continue;
                        }
                        if (updated.column != parent.column() &&
                            std::find(parentUpdateIds.begin(), parentUpdateIds.end(), updated.itemId) == parentUpdateIds.end()) {
                            if (!ctx.engine().contains(updated.itemId) ||
                                itemValue(ctx.engine().read(updated.itemId), parent.column()).isNull()) {
                                continue;
                            }
                        }

                        applyOverlapUpdate(ctx, overlapChanges, updated);
                    }
                }

                for (const auto &overlapChange : overlapChanges) {
                    if (itemValue(overlapChange.oldItem, parent.column()).isNull() &&
                        itemValue(overlapChange.newItem, parent.column()).isNull()) {
                        continue;
                    }
                    if (sameOverlapPlacement(overlapChange.oldItem, overlapChange.newItem)) {
                        continue;
                    }

                    refreshUpdatedItem(ctx, overlapChange, removedIds);
                }
            }

            void coalesced(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                std::map<dini::ItemId, OverlapChange> changes;
                for (const auto &operation : changeSet.operations()) {
                    if (const auto *inserted = std::get_if<dini::ItemInsertedChange>(&operation.payload())) {
                        auto finalItem = ctx.engine().read(inserted->item.id);
                        auto oldItem = finalItem;
                        setItemValue(oldItem, parent.column(), dini::Value::null());
                        changes.emplace(finalItem.id, OverlapChange {std::move(oldItem), std::move(finalItem)});
                        continue;
                    }
                    const auto *update = std::get_if<dini::ColumnUpdatedChange>(&operation.payload());
                    if (!update) continue;
                    if (update->column == overlapCountColumn && !overlapCountUpdateAllowed()) {
                        throw dini::ConstraintError("overlap count column is derived");
                    }
                    if (!affectsOverlap(update->column) || update->oldValue == update->newValue ||
                        !ctx.engine().contains(update->itemId)) {
                        continue;
                    }
                    auto it = changes.find(update->itemId);
                    if (it == changes.end()) {
                        auto item = ctx.engine().read(update->itemId);
                        it = changes.emplace(update->itemId, OverlapChange {item, std::move(item)}).first;
                    }
                    setItemValue(it->second.oldItem, update->column, update->oldValue);
                }
                std::map<dini::ItemId, std::vector<const OverlapChange *>> groups;
                for (auto &[id, change] : changes) {
                    refreshEnd(change.oldItem);
                    const auto oldParent = itemValue(change.oldItem, parent.column());
                    const auto newParent = itemValue(change.newItem, parent.column());
                    if (!oldParent.isNull()) groups[oldParent.asUInt64()].push_back(&change);
                    if (!newParent.isNull() && newParent != oldParent) groups[newParent.asUInt64()].push_back(&change);
                    if (newParent.isNull()) updateCount(ctx, id, 0);
                }
                for (const auto &[parentId, group] : groups) {
                    const auto parentValue = itemIdValue(parentId);
                    const auto view = ctx.engine().query(table, {.filter = dini::FilterExpression(dini::Filter(
                        dini::FieldRef::parent(parent), dini::ComparisonOperator::Equal, parentValue))});
                    const auto count = view.count();
                    std::set<dini::ItemId> affected;
                    bool dense = intervalIndex && group.size() >= (count + 3) / 4;
                    if (!dense) {
                        for (const auto *change : group) {
                            for (const auto *item : {&change->oldItem, &change->newItem}) {
                                if (itemValue(*item, parent.column()) != parentValue) continue;
                                for (const auto &candidate : queryOverlapCandidates(ctx, *item, {}, {})) {
                                    affected.insert(candidate.id);
                                }
                            }
                            if (itemValue(change->newItem, parent.column()) == parentValue) {
                                affected.insert(change->newItem.id);
                            }
                            if (intervalIndex && affected.size() >= (count + 3) / 4) {
                                dense = true;
                                break;
                            }
                        }
                    }
                    if (dense) {
                        refreshCountsForItems(ctx, view.toVector());
                    } else {
                        for (const auto id : affected) {
                            const auto item = ctx.engine().read(id);
                            updateCount(ctx, id, static_cast<std::int64_t>(queryOverlapCandidates(ctx, item, {}, {}).size()));
                        }
                    }
                }
            }

        private:
            void refreshCountsForItems(dini::TransactionContext &ctx, const std::vector<dini::ItemSnapshot> &items) const {
                // The interval index excludes empty intervals. For a nonempty
                // interval, starts before its end minus ends at/before its
                // start counts all intersecting intervals, including itself.
                std::vector<std::int64_t> starts, ends;
                starts.reserve(items.size());
                ends.reserve(items.size());
                for (const auto &item : items) {
                    if (start(item) < end(item)) {
                        starts.push_back(start(item));
                        ends.push_back(end(item));
                    }
                }
                std::sort(starts.begin(), starts.end());
                std::sort(ends.begin(), ends.end());
                for (const auto &item : items) {
                    std::int64_t result = 0;
                    if (start(item) < end(item)) {
                        result = (std::lower_bound(starts.begin(), starts.end(), end(item)) - starts.begin()) -
                                 (std::upper_bound(ends.begin(), ends.end(), start(item)) - ends.begin()) - 1;
                    }
                    updateCount(ctx, item.id, result);
                }
            }

            OverlapChange &overlapChangeForUpdate(dini::TransactionContext &ctx,
                                                  std::vector<OverlapChange> &changes,
                                                  quint64 id) const {
                auto it = std::find_if(changes.begin(), changes.end(), [id](const auto &change) {
                    return change.oldItem.id == id;
                });
                if (it != changes.end()) {
                    return *it;
                }
                auto item = querySingle(ctx, table, id, "overlap item does not exist");
                changes.push_back({
                    .oldItem = item,
                    .newItem = std::move(item),
                });
                return changes.back();
            }

            void applyOverlapUpdate(dini::TransactionContext &ctx,
                                    std::vector<OverlapChange> &changes,
                                    const dini::ColumnUpdatedChange &updated) const {
                auto &change = overlapChangeForUpdate(ctx, changes, updated.itemId);
                setItemValue(change.oldItem, updated.column, updated.oldValue);
                setItemValue(change.newItem, updated.column, updated.newValue);
                if (affectsIntervalEnd(updated.column)) {
                    refreshEnd(change.newItem);
                }
            }

            bool affectsOverlap(const dini::ColumnHandle &column) const {
                return column == parent.column() || column == positionColumn || column == lengthColumn;
            }

            bool affectsIntervalEnd(const dini::ColumnHandle &column) const {
                return column == positionColumn || column == lengthColumn;
            }

            bool sameOverlapPlacement(const dini::ItemSnapshot &lhs, const dini::ItemSnapshot &rhs) const {
                return itemValue(lhs, parent.column()) == itemValue(rhs, parent.column()) &&
                       itemValue(lhs, positionColumn) == itemValue(rhs, positionColumn) &&
                       itemValue(lhs, lengthColumn) == itemValue(rhs, lengthColumn);
            }

            std::int64_t start(const dini::ItemSnapshot &item) const {
                return itemValue(item, positionColumn).asInt64();
            }

            std::int64_t end(const dini::ItemSnapshot &item) const {
                const auto itemStart = start(item);
                const auto itemLength = itemValue(item, lengthColumn).asInt64();
                if (itemLength > std::numeric_limits<std::int64_t>::max() - itemStart) {
                    return std::numeric_limits<std::int64_t>::max();
                }
                return itemStart + itemLength;
            }

            void refreshEnd(dini::ItemSnapshot &item) const {
                setItemValue(item, endColumn, dini::Value(end(item)));
            }

            bool overlaps(const dini::ItemSnapshot &lhs, const dini::ItemSnapshot &rhs) const {
                return lhs.id != rhs.id && start(lhs) < end(rhs) && start(rhs) < end(lhs);
            }

            const dini::ItemSnapshot *virtualItemById(const std::vector<dini::ItemSnapshot> &virtualItems,
                                                      dini::ItemId id) const {
                auto it = std::find_if(virtualItems.begin(), virtualItems.end(), [&](const auto &item) {
                    return item.id == id;
                });
                return it == virtualItems.end() ? nullptr : &*it;
            }

            std::vector<dini::ItemSnapshot> queryOverlapCandidates(dini::TransactionContext &ctx,
                                                                   const dini::ItemSnapshot &probe,
                                                                   const std::vector<dini::ItemSnapshot> &virtualItems,
                                                                   const std::set<dini::ItemId> &excludedIds) const {
                const auto parentValue = itemValue(probe, parent.column());
                if (parentValue.isNull()) {
                    return {};
                }

                auto existingItems = intervalIndex.has_value()
                    ? ctx.engine().overlapping(*intervalIndex, probe, excludedIds)
                    : ctx.engine().query(table, {
                          .filter = dini::FilterExpression::all({
                              dini::FilterExpression(dini::Filter(dini::FieldRef::parent(parent),
                                                                  dini::ComparisonOperator::Equal,
                                                                  parentValue)),
                              dini::FilterExpression(dini::Filter(dini::FieldRef::column(positionColumn),
                                                                  dini::ComparisonOperator::Less,
                                                                  dini::Value(end(probe)))),
                              dini::FilterExpression(dini::Filter(dini::FieldRef::column(endColumn),
                                                                  dini::ComparisonOperator::Greater,
                                                                  dini::Value(start(probe)))),
                          }),
                      }).toVector();
                std::vector<dini::ItemSnapshot> items;
                items.reserve(existingItems.size() + virtualItems.size());
                for (auto &item : existingItems) {
                    if (excludedIds.find(item.id) != excludedIds.end() || virtualItemById(virtualItems, item.id)) {
                        continue;
                    }
                    if (overlaps(probe, item)) {
                        items.push_back(std::move(item));
                    }
                }
                for (const auto &item : virtualItems) {
                    if (itemValue(item, parent.column()) == parentValue &&
                        overlaps(probe, item)) {
                        items.push_back(item);
                    }
                }
                return items;
            }

            void updateCount(dini::TransactionContext &ctx, dini::ItemId itemId, std::int64_t count) const {
                const auto value = dini::Value(count);
                if (ctx.engine().contains(itemId) && ctx.engine().read(itemId, overlapCountColumn) == value) {
                    return;
                }
                ScopedOverlapCountUpdate allowed;
                ctx.update(itemId, overlapCountColumn, value);
            }

            void adjustCount(dini::TransactionContext &ctx, dini::ItemId itemId, std::int64_t delta) const {
                const auto count = ctx.engine().read(itemId, overlapCountColumn).asInt64();
                ScopedOverlapCountUpdate allowed;
                ctx.update(itemId, overlapCountColumn, dini::Value(count + delta));
            }

            std::set<dini::ItemId> candidateIds(const std::vector<dini::ItemSnapshot> &items) const {
                std::set<dini::ItemId> result;
                for (const auto &item : items) {
                    result.insert(item.id);
                }
                return result;
            }

            void refreshInsertedItem(dini::TransactionContext &ctx,
                                     const dini::ItemSnapshot &item,
                                     const std::set<dini::ItemId> &excludedIds) const {
                const std::vector<dini::ItemSnapshot> virtualItems {item};
                const auto overlappingItems = queryOverlapCandidates(ctx, item, virtualItems, excludedIds);
                updateCount(ctx, item.id, static_cast<std::int64_t>(overlappingItems.size()));
                for (const auto &overlappingItem : overlappingItems) {
                    adjustCount(ctx, overlappingItem.id, 1);
                }
            }

            void refreshRemovedItem(dini::TransactionContext &ctx,
                                    const dini::ItemSnapshot &item,
                                    const std::set<dini::ItemId> &excludedIds) const {
                for (const auto &overlappingItem : queryOverlapCandidates(ctx, item, {}, excludedIds)) {
                    adjustCount(ctx, overlappingItem.id, -1);
                }
            }

            void refreshUpdatedItem(dini::TransactionContext &ctx,
                                    const OverlapChange &change,
                                    const std::set<dini::ItemId> &removedIds) const {
                auto excludedIds = removedIds;
                excludedIds.insert(change.oldItem.id);
                const auto &oldItem = change.oldItem;
                const auto &newItem = change.newItem;
                const auto oldStart = start(oldItem);
                const auto oldEnd = end(oldItem);
                const auto newStart = start(newItem);
                const auto newEnd = end(newItem);
                const auto parentValue = itemValue(oldItem, parent.column());
                if (intervalIndex && !parentValue.isNull() && parentValue == itemValue(newItem, parent.column()) &&
                    oldStart < oldEnd && newStart < newEnd && oldStart <= newEnd && newStart <= oldEnd) {
                    // Both overlap sets refer to the same index state. Query their
                    // union once and retain the original order of derived writes.
                    auto probe = oldItem;
                    setItemValue(probe, positionColumn, dini::Value(std::min(oldStart, newStart)));
                    setItemValue(probe, endColumn, dini::Value(std::max(oldEnd, newEnd)));
                    const auto candidates = ctx.engine().overlapping(*intervalIndex, probe, excludedIds);
                    std::vector<dini::ItemId> removed;
                    std::vector<dini::ItemId> added;
                    std::int64_t newCount = 0;
                    for (const auto &candidate : candidates) {
                        const bool wasOverlapping = overlaps(oldItem, candidate);
                        const bool isOverlapping = overlaps(newItem, candidate);
                        newCount += isOverlapping;
                        if (wasOverlapping && !isOverlapping) {
                            removed.push_back(candidate.id);
                        } else if (!wasOverlapping && isOverlapping) {
                            added.push_back(candidate.id);
                        }
                    }
                    updateCount(ctx, newItem.id, newCount);
                    for (const auto id : removed) {
                        adjustCount(ctx, id, -1);
                    }
                    for (const auto id : added) {
                        adjustCount(ctx, id, 1);
                    }
                    return;
                }
                const std::vector<dini::ItemSnapshot> virtualItems {change.newItem};
                const auto oldOverlaps = candidateIds(queryOverlapCandidates(ctx, change.oldItem, {}, excludedIds));
                const auto newOverlaps = candidateIds(queryOverlapCandidates(ctx, change.newItem, virtualItems, excludedIds));
                updateCount(ctx, change.newItem.id, static_cast<std::int64_t>(newOverlaps.size()));
                for (const auto itemId : oldOverlaps) {
                    if (newOverlaps.find(itemId) == newOverlaps.end()) {
                        adjustCount(ctx, itemId, -1);
                    }
                }
                for (const auto itemId : newOverlaps) {
                    if (oldOverlaps.find(itemId) == oldOverlaps.end()) {
                        adjustCount(ctx, itemId, 1);
                    }
                }
            }

            dini::TableHandle table;
            dini::RelationHandle parent;
            dini::ColumnHandle positionColumn;
            dini::ColumnHandle lengthColumn;
            dini::ColumnHandle endColumn;
            dini::ColumnHandle overlapCountColumn;
            std::optional<dini::IntervalIndexHandle> intervalIndex;
        };

        thread_local int clipCountUpdateDepth = 0;

        struct ScopedClipCountUpdate {
            ScopedClipCountUpdate() {
                ++clipCountUpdateDepth;
            }

            ~ScopedClipCountUpdate() {
                --clipCountUpdateDepth;
            }
        };

        bool clipCountUpdateAllowed() {
            return clipCountUpdateDepth > 0;
        }

        struct ClipCountColumnGuardHook {
            ClipCountColumnGuardHook(dini::ColumnHandle audioClipCountColumn,
                                     dini::ColumnHandle singingClipCountColumn)
                : audioClipCountColumn(std::move(audioClipCountColumn)),
                  singingClipCountColumn(std::move(singingClipCountColumn)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if ((updated.column == audioClipCountColumn || updated.column == singingClipCountColumn) &&
                            !clipCountUpdateAllowed()) {
                            throw dini::ConstraintError("clip count columns are derived");
                        }
                    } else if (change.kind() == dini::ChangeOperationKind::ListInserted) {
                        validateInitialCounts(std::get<dini::ListInsertedChange>(change.payload()).item);
                    } else if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        validateInitialCounts(std::get<dini::ItemInsertedChange>(change.payload()).item);
                    }
                }
            }

        private:
            void validateInitialCounts(const dini::ItemSnapshot &item) const {
                const auto audio = itemValue(item, audioClipCountColumn);
                const auto singing = itemValue(item, singingClipCountColumn);
                if ((!audio.isNull() && audio.asInt64() != 0) ||
                    (!singing.isNull() && singing.asInt64() != 0)) {
                    throw dini::ConstraintError("clip count columns are derived");
                }
            }

            dini::ColumnHandle audioClipCountColumn;
            dini::ColumnHandle singingClipCountColumn;
        };

        struct ClipCountHook {
            struct TrackDelta {
                dini::ItemId trackId = 0;
                std::int64_t audio = 0;
                std::int64_t singing = 0;
            };

            ClipCountHook(dini::TableHandle clipTable,
                          dini::RelationHandle clipParent,
                          dini::VariantHandle audioClipVariant,
                          dini::VariantHandle singingClipVariant,
                          dini::ColumnHandle audioClipCountColumn,
                          dini::ColumnHandle singingClipCountColumn)
                : clipTable(std::move(clipTable)),
                  clipParent(std::move(clipParent)),
                  audioClipVariant(std::move(audioClipVariant)),
                  singingClipVariant(std::move(singingClipVariant)),
                  audioClipCountColumn(std::move(audioClipCountColumn)),
                  singingClipCountColumn(std::move(singingClipCountColumn)) {
            }

            void operator()(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                if (ctx.origin() != dini::EventOrigin::Normal) {
                    return;
                }

                std::vector<TrackDelta> deltas;
                for (const auto &change : changeSet.operations()) {
                    if (change.kind() == dini::ChangeOperationKind::ItemInserted) {
                        const auto &item = std::get<dini::ItemInsertedChange>(change.payload()).item;
                        if (isClip(item)) {
                            addDelta(deltas, item, itemValue(item, clipParent.column()), 1);
                        }
                    } else if (change.kind() == dini::ChangeOperationKind::ItemRemoved) {
                        const auto &item = std::get<dini::ItemRemovedChange>(change.payload()).item;
                        if (isClip(item)) {
                            addDelta(deltas, item, itemValue(item, clipParent.column()), -1);
                        }
                    } else if (change.kind() == dini::ChangeOperationKind::CascadeRemoved) {
                        const auto &removed = std::get<dini::CascadeRemovedChange>(change.payload());
                        const auto &item = removed.item;
                        // The Track snapshot already contains its counts. Preserve them when the
                        // Track (or one of its ancestors) is removed so undo can restore it exactly.
                        if (isClip(item) && !parentIsRemovedByCascade(ctx,
                                                                    itemValue(item, clipParent.column()),
                                                                    removed.ancestorId)) {
                            addDelta(deltas, item, itemValue(item, clipParent.column()), -1);
                        }
                    } else if (change.kind() == dini::ChangeOperationKind::ColumnUpdated) {
                        const auto &updated = std::get<dini::ColumnUpdatedChange>(change.payload());
                        if (updated.column != clipParent.column()) {
                            continue;
                        }
                        const auto item = ctx.engine().read(updated.itemId);
                        addDelta(deltas, item, updated.oldValue, -1);
                        addDelta(deltas, item, updated.newValue, 1);
                    }
                }

                for (const auto &delta : deltas) {
                    if (!ctx.engine().contains(delta.trackId)) {
                        continue;
                    }
                    std::vector<dini::ColumnValue> values;
                    appendUpdatedCount(ctx, values, delta.trackId, audioClipCountColumn, delta.audio);
                    appendUpdatedCount(ctx, values, delta.trackId, singingClipCountColumn, delta.singing);
                    if (!values.empty()) {
                        ScopedClipCountUpdate allowed;
                        ctx.update(delta.trackId, std::move(values));
                    }
                }
            }

            void coalesced(dini::TransactionContext &ctx, const dini::ChangeSet &changeSet) const {
                (*this)(ctx, changeSet);
            }

        private:
            bool isClip(const dini::ItemSnapshot &item) const {
                return item.containerKind == dini::ContainerKind::Table &&
                       item.containerId == clipTable.containerId();
            }

            static std::optional<dini::ItemId> itemIdFromValue(const dini::Value &value) {
                if (value.isNull()) {
                    return std::nullopt;
                }
                if (value.type() == dini::ValueType::UInt64) {
                    return static_cast<dini::ItemId>(value.asUInt64());
                }
                if (value.type() == dini::ValueType::Int64 && value.asInt64() >= 0) {
                    return static_cast<dini::ItemId>(value.asInt64());
                }
                throw dini::ConstraintError("clip parent value is invalid");
            }

            static bool parentIsRemovedByCascade(dini::TransactionContext &ctx,
                                                 const dini::Value &parentValue,
                                                 dini::ItemId ancestorId) {
                auto current = itemIdFromValue(parentValue);
                while (current.has_value()) {
                    if (*current == ancestorId) {
                        return true;
                    }
                    if (!ctx.engine().contains(*current)) {
                        return false;
                    }
                    current = ctx.engine().read(*current).parentId;
                }
                return false;
            }

            static TrackDelta &deltaFor(std::vector<TrackDelta> &deltas, dini::ItemId trackId) {
                auto it = std::find_if(deltas.begin(), deltas.end(), [trackId](const auto &delta) {
                    return delta.trackId == trackId;
                });
                if (it != deltas.end()) {
                    return *it;
                }
                deltas.push_back({.trackId = trackId});
                return deltas.back();
            }

            void addDelta(std::vector<TrackDelta> &deltas,
                          const dini::ItemSnapshot &item,
                          const dini::Value &parentValue,
                          std::int64_t amount) const {
                const auto trackId = itemIdFromValue(parentValue);
                if (!trackId.has_value() || !item.variant.has_value()) {
                    return;
                }
                auto &delta = deltaFor(deltas, *trackId);
                if (item.variant.value() == audioClipVariant) {
                    delta.audio += amount;
                } else if (item.variant.value() == singingClipVariant) {
                    delta.singing += amount;
                } else {
                    throw dini::ConstraintError("unsupported clip variant");
                }
            }

            static void appendUpdatedCount(dini::TransactionContext &ctx,
                                           std::vector<dini::ColumnValue> &values,
                                           dini::ItemId trackId,
                                           const dini::ColumnHandle &column,
                                           std::int64_t delta) {
                if (delta == 0) {
                    return;
                }
                const auto current = ctx.engine().read(trackId, column).asInt64();
                if (current < 0 ||
                    (delta > 0 && current > std::numeric_limits<std::int64_t>::max() - delta) ||
                    (delta < 0 && delta < -current)) {
                    throw dini::ConstraintError("clip count is out of range");
                }
                values.push_back({
                    .column = column,
                    .value = dini::Value(current + delta),
                });
            }

            dini::TableHandle clipTable;
            dini::RelationHandle clipParent;
            dini::VariantHandle audioClipVariant;
            dini::VariantHandle singingClipVariant;
            dini::ColumnHandle audioClipCountColumn;
            dini::ColumnHandle singingClipCountColumn;
        };

        template <typename Builder, typename Callback>
        void addHook(Builder &builder, dini::HookStage stage, Callback &&callback) {
            dini::HookDefinition definition;
            definition.stage = stage;
            definition.callback = std::forward<Callback>(callback);
            builder.addHook(definition);
        }

        template <typename Builder, typename Callback>
        void addBeforeApplyHook(Builder &builder, Callback &&callback) {
            addHook(builder, dini::HookStage::BeforeApply, std::forward<Callback>(callback));
        }

        template <typename Builder, typename Callback>
        void addCoalescedBeforeApplyHook(Builder &builder, Callback callback) {
            builder.addHook({.stage = dini::HookStage::BeforeApply,
                             .callback = callback,
                             .coalescedCallback = [callback = std::move(callback)](dini::TransactionContext &ctx,
                                                                                  const dini::ChangeSet &changes) {
                                 callback.coalesced(ctx, changes);
                             },
                             .coalescedInsertions = true});
        }

        template <typename Builder, typename Callback>
        void addBeforeCommitHook(Builder &builder, Callback &&callback) {
            addHook(builder, dini::HookStage::BeforeCommit, std::forward<Callback>(callback));
        }

        struct g {

            g() {
                auto modelTableBuilder = buildModelTable();
                buildKeySignatureTable();
                buildLabelTable();
                buildTempoTable();
                buildTimeSignatureTable();
                auto trackListBuilder = buildTrackList();
                buildAudioDSPList(modelTableBuilder, trackListBuilder);
                buildClipTable();
                buildSourcesMixableAndDynamicMixingAnchorTablesAndSingerList();
                buildNoteTable();
                buildPhonemeTable();
                buildParameterTable();
                buildAnchorNodeTable();
            }

            dini::TableBuilder buildModelTable() {
                auto modelTableBuilder = schemaBuilder.createTable("Model");
                modelTable = modelTableBuilder.handle();
                modelProjectNameColumn = modelTableBuilder.addColumn({
                    .debugName = "projectName",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                modelProjectAuthorColumn = modelTableBuilder.addColumn({
                    .debugName = "projectAuthor",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                modelGlobalCentShiftColumn = modelTableBuilder.addColumn({
                    .debugName = "globalCentShift",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= -50 && v <= 50; }
                });
                modelMultiChannelOutputColumn = modelTableBuilder.addColumn({
                    .debugName = "multiChannelOutput",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                modelGainColumn = modelTableBuilder.addColumn({
                    .debugName = "gain",
                    .type = dini::ValueType::Double,
                    .defaultValue = 1.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 0.0; }
                });
                modelPanColumn = modelTableBuilder.addColumn({
                    .debugName = "pan",
                    .type = dini::ValueType::Double,
                    .defaultValue = 0.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= -1.0 && v <= 1.0; }
                });
                modelMuteColumn = modelTableBuilder.addColumn({
                    .debugName = "mute",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                modelLoopEnabledColumn = modelTableBuilder.addColumn({
                    .debugName = "loopEnabled",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                modelLoopStartColumn = modelTableBuilder.addColumn({
                    .debugName = "loopStart",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                modelLoopLengthColumn = modelTableBuilder.addColumn({
                    .debugName = "loopLength",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(1920),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v > 0; }
                });
                modelWorkspaceColumn = modelTableBuilder.addColumn({
                    .debugName = "workspace",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                return modelTableBuilder;
            }

            void buildKeySignatureTable() {
                auto keySignatureTableBuilder = schemaBuilder.createTable("KeySignature");
                keySignatureTable = keySignatureTableBuilder.handle();
                keySignatureParent = keySignatureTableBuilder.addAssociation({
                    .debugName = "model",
                    .target = modelTable,
                });
                keySignaturePositionColumn = keySignatureTableBuilder.addColumn({
                    .debugName = "position",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                keySignatureModeColumn = keySignatureTableBuilder.addColumn({
                    .debugName = "mode",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0 && v < 4096; }
                });
                keySignatureTonalityColumn = keySignatureTableBuilder.addColumn({
                    .debugName = "tonality",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0 && v < 12; }
                });
                keySignatureAccidentalTypeColumn = keySignatureTableBuilder.addColumn({
                    .debugName = "accidentalType",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0 && v < 2; }
                });
                auto links = addOrderedLinkColumns(keySignatureTableBuilder);
                keySignaturePreviousItemColumn = links.previous;
                keySignatureNextItemColumn = links.next;
                auto keySignatureOrderIndex = keySignatureTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {keySignatureParent.column()},
                    .orderBy = {keySignaturePositionColumn},
                });
                addCoalescedBeforeApplyHook(keySignatureTableBuilder, OrderedLinkHook(keySignatureTable,
                                                                             keySignatureParent,
                                                                             {keySignaturePositionColumn},
                                                                             keySignaturePreviousItemColumn,
                                                                             keySignatureNextItemColumn,
                                                                             {},
                                                                             keySignatureOrderIndex));
            }

            void buildLabelTable() {
                auto labelTableBuilder = schemaBuilder.createTable("Label");
                labelTable = labelTableBuilder.handle();
                labelParent = labelTableBuilder.addAssociation({
                    .debugName = "model",
                    .target = modelTable,
                });
                labelPositionColumn = labelTableBuilder.addColumn({
                    .debugName = "position",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                labelTextColumn = labelTableBuilder.addColumn({
                    .debugName = "text",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                auto links = addOrderedLinkColumns(labelTableBuilder);
                labelPreviousItemColumn = links.previous;
                labelNextItemColumn = links.next;
                auto labelOrderIndex = labelTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {labelParent.column()},
                    .orderBy = {labelPositionColumn},
                });
                addCoalescedBeforeApplyHook(labelTableBuilder, OrderedLinkHook(labelTable,
                                                                      labelParent,
                                                                      {labelPositionColumn},
                                                                      labelPreviousItemColumn,
                                                                      labelNextItemColumn,
                                                                      {},
                                                                      labelOrderIndex));
            }

            void buildTempoTable() {
                auto tempoTableBuilder = schemaBuilder.createTable("Tempo");
                tempoTable = tempoTableBuilder.handle();
                tempoParent = tempoTableBuilder.addAssociation({
                    .debugName = "model",
                    .target = modelTable,
                });
                tempoPositionColumn = tempoTableBuilder.addColumn({
                    .debugName = "position",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                tempoValueColumn = tempoTableBuilder.addColumn({
                    .debugName = "value",
                    .type = dini::ValueType::Double,
                    .defaultValue = 120.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 10.0 && v <= 1000.0; }
                });
                auto links = addOrderedLinkColumns(tempoTableBuilder);
                tempoPreviousItemColumn = links.previous;
                tempoNextItemColumn = links.next;
                auto tempoOrderIndex = tempoTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {tempoParent.column()},
                    .orderBy = {tempoPositionColumn},
                });
                addCoalescedBeforeApplyHook(tempoTableBuilder, OrderedLinkHook(tempoTable,
                                                                      tempoParent,
                                                                      {tempoPositionColumn},
                                                                      tempoPreviousItemColumn,
                                                                      tempoNextItemColumn,
                                                                      {},
                                                                      tempoOrderIndex));
            }

            void buildTimeSignatureTable() {
                auto timeSignatureTableBuilder = schemaBuilder.createTable("TimeSignature");
                timeSignatureTable = timeSignatureTableBuilder.handle();
                timeSignatureParent = timeSignatureTableBuilder.addAssociation({
                    .debugName = "model",
                    .target = modelTable,
                });
                timeSignatureIndexColumn = timeSignatureTableBuilder.addColumn({
                    .debugName = "index",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                timeSignatureNumeratorColumn = timeSignatureTableBuilder.addColumn({
                    .debugName = "numerator",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(4),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v > 0; }
                });
                timeSignatureDenominatorColumn = timeSignatureTableBuilder.addColumn({
                    .debugName = "denominator",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(4),
                    .nullable = false,
                    .check = [](const dini::Value &value) {
                        const auto v = value.asInt64();
                        return v == 1 || v == 2 || v == 4 || v == 8 || v == 16 || v == 32 || v == 64 || v == 128;
                    }
                });
                auto links = addOrderedLinkColumns(timeSignatureTableBuilder);
                timeSignaturePreviousItemColumn = links.previous;
                timeSignatureNextItemColumn = links.next;
                auto timeSignatureOrderIndex = timeSignatureTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {timeSignatureParent.column()},
                    .orderBy = {timeSignatureIndexColumn},
                });
                addCoalescedBeforeApplyHook(timeSignatureTableBuilder, OrderedLinkHook(timeSignatureTable,
                                                                              timeSignatureParent,
                                                                              {timeSignatureIndexColumn},
                                                                              timeSignaturePreviousItemColumn,
                                                                              timeSignatureNextItemColumn,
                                                                              {},
                                                                              timeSignatureOrderIndex));
            }

            dini::ListBuilder buildTrackList() {
                auto trackListBuilder = schemaBuilder.createList("Track");
                trackList = trackListBuilder.handle();
                trackParent = trackListBuilder.setAssociation({
                    .debugName = "model",
                    .target = modelTable,
                });
                trackColorIdColumn = trackListBuilder.addColumn({
                    .debugName = "colorId",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                });
                trackHeightColumn = trackListBuilder.addColumn({
                    .debugName = "height",
                    .type = dini::ValueType::Double,
                    .defaultValue = 80.0,
                    .nullable = false,
                });
                trackNameColumn = trackListBuilder.addColumn({
                    .debugName = "name",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                trackGainColumn = trackListBuilder.addColumn({
                    .debugName = "gain",
                    .type = dini::ValueType::Double,
                    .defaultValue = 1.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 0.0; }
                });
                trackPanColumn = trackListBuilder.addColumn({
                    .debugName = "pan",
                    .type = dini::ValueType::Double,
                    .defaultValue = 0.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= -1.0 && v <= 1.0; }
                });
                trackMuteColumn = trackListBuilder.addColumn({
                    .debugName = "mute",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                trackSoloColumn = trackListBuilder.addColumn({
                    .debugName = "solo",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                trackAudioClipCountColumn = trackListBuilder.addColumn({
                    .debugName = "audioClipCount",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { return value.asInt64() >= 0; },
                });
                trackSingingClipCountColumn = trackListBuilder.addColumn({
                    .debugName = "singingClipCount",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { return value.asInt64() >= 0; },
                });
                trackWorkspaceColumn = trackListBuilder.addColumn({
                    .debugName = "workspace",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                addBeforeApplyHook(trackListBuilder,
                                   ClipCountColumnGuardHook(trackAudioClipCountColumn,
                                                            trackSingingClipCountColumn));
                return trackListBuilder;
            }

            void buildAudioDSPList(dini::TableBuilder &modelTableBuilder,
                                   dini::ListBuilder &trackListBuilder) {
                auto audioDSPParentTableBuilder = schemaBuilder.createTable("AudioDSPParent");
                audioDSPParentTable = audioDSPParentTableBuilder.handle();
                audioDSPParentModelColumn = audioDSPParentTableBuilder.addColumn({
                    .debugName = "model",
                    .type = dini::ValueType::UInt64,
                    .index = dini::IndexKind::Unique,
                    .nullable = true,
                });
                audioDSPParentTrackColumn = audioDSPParentTableBuilder.addColumn({
                    .debugName = "track",
                    .type = dini::ValueType::UInt64,
                    .index = dini::IndexKind::Unique,
                    .nullable = true,
                });

                auto audioDSPListBuilder = schemaBuilder.createList("AudioDSP");
                audioDSPList = audioDSPListBuilder.handle();
                audioDSPParent = audioDSPListBuilder.setAssociation({
                    .debugName = "parent",
                    .target = audioDSPParentTable,
                });
                audioDSPIdColumn = audioDSPListBuilder.addColumn({
                    .debugName = "id",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                audioDSPDataColumn = audioDSPListBuilder.addColumn({
                    .debugName = "data",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                audioDSPEnabledColumn = audioDSPListBuilder.addColumn({
                    .debugName = "enabled",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                addBeforeApplyHook(audioDSPParentTableBuilder,
                                   AudioDSPParentAssociationCheckHook(modelTable,
                                                                      trackList,
                                                                      audioDSPParentTable,
                                                                      audioDSPParentModelColumn,
                                                                      audioDSPParentTrackColumn));
                addBeforeApplyHook(modelTableBuilder,
                                   AudioDSPParentCascadeDeleteHook(audioDSPParentTable,
                                                                   audioDSPParentModelColumn));
                addBeforeApplyHook(trackListBuilder,
                                   AudioDSPParentCascadeDeleteHook(audioDSPParentTable,
                                                                   audioDSPParentTrackColumn));
            }

            void buildClipTable() {
                auto clipTableBuilder = schemaBuilder.createTable("Clip");
                clipTable = clipTableBuilder.handle();
                clipParent = clipTableBuilder.addAssociation({
                    .debugName = "track",
                    .target = trackList,
                });
                audioClipVariant = clipTableBuilder.addVariant("AudioClip");
                singingClipVariant = clipTableBuilder.addVariant("SingingClip");
                clipNameColumn = clipTableBuilder.addColumn({
                    .debugName = "name",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                clipGainColumn = clipTableBuilder.addColumn({
                    .debugName = "gain",
                    .type = dini::ValueType::Double,
                    .defaultValue = 1.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 0.0; }
                });
                clipPanColumn = clipTableBuilder.addColumn({
                    .debugName = "pan",
                    .type = dini::ValueType::Double,
                    .defaultValue = 0.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= -1.0 && v <= 1.0; }
                });
                clipMuteColumn = clipTableBuilder.addColumn({
                    .debugName = "mute",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                clipPositionColumn = clipTableBuilder.addColumn({
                    .debugName = "position",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                clipLengthColumn = clipTableBuilder.addColumn({
                    .debugName = "length",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                clipClipStartColumn = clipTableBuilder.addColumn({
                    .debugName = "clipStart",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                clipClipLengthColumn = clipTableBuilder.addColumn({
                    .debugName = "clipLength",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                clipEndColumn = clipTableBuilder.addComputedColumn({
                    .debugName = "end",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .nullable = false,
                    .dependsOn = {clipPositionColumn, clipClipLengthColumn},
                    .compute = intervalEndValue,
                });
                auto links = addOrderedLinkColumns(clipTableBuilder);
                clipPreviousItemColumn = links.previous;
                clipNextItemColumn = links.next;
                clipOverlappedCountColumn = clipTableBuilder.addColumn({
                    .debugName = "overlappedCount",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                clipWorkspaceColumn = clipTableBuilder.addColumn({
                    .debugName = "workspace",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                audioClipPathColumn = clipTableBuilder.addVariantColumn({
                    .debugName = "path",
                    .variant = audioClipVariant,
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                singingClipDefaultLanguageColumn = clipTableBuilder.addVariantColumn({
                    .debugName = "defaultLanguage",
                    .variant = singingClipVariant,
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                auto clipOrderIndex = clipTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {clipParent.column()},
                    .orderBy = {clipPositionColumn, clipClipLengthColumn},
                });
                auto clipOverlapIndex = clipTableBuilder.addIntervalIndex({
                    .debugName = "overlap",
                    .groupBy = {clipParent.column()},
                    .start = clipPositionColumn,
                    .end = clipEndColumn,
                });
                addCoalescedBeforeApplyHook(clipTableBuilder, ClipCountHook(clipTable,
                                                                   clipParent,
                                                                   audioClipVariant,
                                                                   singingClipVariant,
                                                                   trackAudioClipCountColumn,
                                                                   trackSingingClipCountColumn));
                addCoalescedBeforeApplyHook(clipTableBuilder, OrderedLinkHook(clipTable,
                                                                     clipParent,
                                                                     {clipPositionColumn, clipClipLengthColumn},
                                                                     clipPreviousItemColumn,
                                                                     clipNextItemColumn,
                                                                     {},
                                                                     clipOrderIndex));
                addCoalescedBeforeApplyHook(clipTableBuilder, OverlapCountHook(clipTable,
                                                                      clipParent,
                                                                      clipPositionColumn,
                                                                      clipClipLengthColumn,
                                                                      clipEndColumn,
                                                                      clipOverlappedCountColumn,
                                                                      clipOverlapIndex));
            }

            void buildSourcesMixableAndDynamicMixingAnchorTablesAndSingerList() {
                auto sourcesTableBuilder = schemaBuilder.createTable("Sources");
                sourcesTable = sourcesTableBuilder.handle();
                sourcesParent = sourcesTableBuilder.addAssociation({
                    .debugName = "singingClip",
                    .target = clipTable,
                });
                sourcesCategoryColumn = sourcesTableBuilder.addColumn({
                    .debugName = "category",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });

                auto mixableTableBuilder = schemaBuilder.createTable("Mixable");
                mixableTable = mixableTableBuilder.handle();
                mixableSourcesColumn = mixableTableBuilder.addColumn({
                    .debugName = "sources",
                    .type = dini::ValueType::UInt64,
                    .index = dini::IndexKind::Unique,
                    .nullable = true,
                });
                mixableMixedSingerColumn = mixableTableBuilder.addColumn({
                    .debugName = "mixedSinger",
                    .type = dini::ValueType::UInt64,
                    .index = dini::IndexKind::Unique,
                    .nullable = true,
                });

                auto singerListBuilder = schemaBuilder.createList("Singer");
                singerList = singerListBuilder.handle();
                singerParent = singerListBuilder.setAssociation({
                    .debugName = "mixable",
                    .target = mixableTable,
                });
                singleSingerVariant = singerListBuilder.addVariant("SingleSinger");
                mixedSingerVariant = singerListBuilder.addVariant("MixedSinger");
                singerExtraColumn = singerListBuilder.addColumn({
                    .debugName = "extra",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                singerWorkspaceColumn = singerListBuilder.addColumn({
                    .debugName = "workspace",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                singleSingerIdColumn = singerListBuilder.addVariantColumn({
                    .debugName = "id",
                    .variant = singleSingerVariant,
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                mixedSingerRatioColumn = singerListBuilder.addVariantColumn({
                    .debugName = "ratio",
                    .variant = mixedSingerVariant,
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                    .check = checkRatioBinary,
                });

                auto dynamicMixingAnchorTableBuilder = schemaBuilder.createTable("DynamicMixingAnchor");
                dynamicMixingAnchorTable = dynamicMixingAnchorTableBuilder.handle();
                dynamicMixingAnchorParent = dynamicMixingAnchorTableBuilder.addAssociation({
                    .debugName = "sources",
                    .target = sourcesTable,
                });
                dynamicMixingAnchorPositionColumn = dynamicMixingAnchorTableBuilder.addColumn({
                    .debugName = "position",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                dynamicMixingAnchorRatioColumn = dynamicMixingAnchorTableBuilder.addColumn({
                    .debugName = "ratio",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                    .check = checkRatioBinary,
                });
                auto dynamicMixingAnchorLinks = addOrderedLinkColumns(dynamicMixingAnchorTableBuilder);
                dynamicMixingAnchorPreviousItemColumn = dynamicMixingAnchorLinks.previous;
                dynamicMixingAnchorNextItemColumn = dynamicMixingAnchorLinks.next;
                auto dynamicMixingAnchorOrderIndex = dynamicMixingAnchorTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {dynamicMixingAnchorParent.column()},
                    .orderBy = {dynamicMixingAnchorPositionColumn},
                });
                addCoalescedBeforeApplyHook(dynamicMixingAnchorTableBuilder, OrderedLinkHook(dynamicMixingAnchorTable,
                                                                                   dynamicMixingAnchorParent,
                                                                                   {dynamicMixingAnchorPositionColumn},
                                                                                   dynamicMixingAnchorPreviousItemColumn,
                                                                                   dynamicMixingAnchorNextItemColumn,
                                                                                   {},
                                                                                   dynamicMixingAnchorOrderIndex));
                addBeforeApplyHook(sourcesTableBuilder,
                                   SourcesAssociationCheckHook(clipTable, sourcesTable, sourcesParent, singingClipVariant));
                addBeforeApplyHook(sourcesTableBuilder, VirtualCascadeDeleteHook(VirtualCascadeDeleteHook::Mode::Sources,
                                                                                 mixableTable,
                                                                                 mixableSourcesColumn));
                addBeforeApplyHook(mixableTableBuilder, MixableAssociationCheckHook(sourcesTable,
                                                                                    mixableTable,
                                                                                    singerList,
                                                                                    mixableSourcesColumn,
                                                                                    mixableMixedSingerColumn,
                                                                                    mixedSingerVariant));
                addBeforeApplyHook(singerListBuilder, VirtualCascadeDeleteHook(VirtualCascadeDeleteHook::Mode::MixedSinger,
                                                                               mixableTable,
                                                                               mixableMixedSingerColumn,
                                                                               mixedSingerVariant));
            }

            void buildNoteTable() {
                auto noteTableBuilder = schemaBuilder.createTable("Note");
                noteTable = noteTableBuilder.handle();
                noteParent = noteTableBuilder.addAssociation({
                    .debugName = "singingClip",
                    .target = clipTable,
                });
                noteCentShiftColumn = noteTableBuilder.addColumn({
                    .debugName = "centShift",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= -50 && v <= 50; }
                });
                noteKeyNumberColumn = noteTableBuilder.addColumn({
                    .debugName = "keyNumber",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .defaultValue = INT64_C(60),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0 && v < 128; }
                });
                noteLanguageColumn = noteTableBuilder.addColumn({
                    .debugName = "language",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                noteLengthColumn = noteTableBuilder.addColumn({
                    .debugName = "length",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                noteLyricColumn = noteTableBuilder.addColumn({
                    .debugName = "lyric",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                notePositionColumn = noteTableBuilder.addColumn({
                    .debugName = "position",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                noteEndColumn = noteTableBuilder.addComputedColumn({
                    .debugName = "end",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .nullable = false,
                    .dependsOn = {notePositionColumn, noteLengthColumn},
                    .compute = intervalEndValue,
                });
                noteEditedPronunciationColumn = noteTableBuilder.addColumn({
                    .debugName = "editedPronunciation",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                noteVibratoAmplitudeColumn = noteTableBuilder.addColumn({
                    .debugName = "vibratoAmplitude",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                noteVibratoEndColumn = noteTableBuilder.addColumn({
                    .debugName = "vibratoEnd",
                    .type = dini::ValueType::Double,
                    .defaultValue = 0.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 0.0 && v <= 1.0; }
                });
                noteVibratoFrequencyColumn = noteTableBuilder.addColumn({
                    .debugName = "vibratoFrequency",
                    .type = dini::ValueType::Double,
                    .defaultValue = 0.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 0.0; }
                });
                noteVibratoOffsetColumn = noteTableBuilder.addColumn({
                    .debugName = "vibratoOffset",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                });
                noteVibratoPhaseColumn = noteTableBuilder.addColumn({
                    .debugName = "vibratoPhase",
                    .type = dini::ValueType::Double,
                    .defaultValue = 0.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 0.0 && v <= 1.0; }
                });
                noteVibratoStartColumn = noteTableBuilder.addColumn({
                    .debugName = "vibratoStart",
                    .type = dini::ValueType::Double,
                    .defaultValue = 0.0,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asDouble(); return v >= 0.0 && v <= 1.0; }
                });
                auto links = addOrderedLinkColumns(noteTableBuilder);
                notePreviousItemColumn = links.previous;
                noteNextItemColumn = links.next;
                noteOverlappedCountColumn = noteTableBuilder.addColumn({
                    .debugName = "overlappedCount",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                noteWorkspaceColumn = noteTableBuilder.addColumn({
                    .debugName = "workspace",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                noteOrderIndex = noteTableBuilder.addOrderedIndex({
                    .debugName = "noteOrder",
                    .groupBy = {noteParent.column()},
                    .orderBy = {notePositionColumn, noteLengthColumn, noteKeyNumberColumn},
                    .tieBreakById = true,
                });
                auto noteOverlapIndex = noteTableBuilder.addIntervalIndex({
                    .debugName = "noteOverlap",
                    .groupBy = {noteParent.column()},
                    .start = notePositionColumn,
                    .end = noteEndColumn,
                });
                addCoalescedBeforeApplyHook(noteTableBuilder, ParentVariantCheckHook(clipTable, noteParent, singingClipVariant));
                addCoalescedBeforeApplyHook(noteTableBuilder, OrderedLinkHook(noteTable,
                                                                     noteParent,
                                                                     {notePositionColumn, noteLengthColumn, noteKeyNumberColumn},
                                                                     notePreviousItemColumn,
                                                                     noteNextItemColumn,
                                                                     {},
                                                                     noteOrderIndex));
                addCoalescedBeforeApplyHook(noteTableBuilder, OverlapCountHook(noteTable,
                                                                      noteParent,
                                                                      notePositionColumn,
                                                                      noteLengthColumn,
                                                                      noteEndColumn,
                                                                      noteOverlappedCountColumn,
                                                                      noteOverlapIndex));
                buildNoteVibratoPointRelationTable();
            }

            void buildNoteVibratoPointRelationTable() {
                auto relationTableBuilder = schemaBuilder.createTable("NoteVibratoPointRelation");
                noteVibratoPointRelationTable = relationTableBuilder.handle();
                noteVibratoPointRelationParent = relationTableBuilder.addAssociation({
                    .debugName = "note",
                    .target = noteTable,
                    .nullable = false,
                });
                noteVibratoPointRelationRoleColumn = relationTableBuilder.addColumn({
                    .debugName = "role",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0 && v < 2; }
                });
                noteVibratoPointDataColumn = relationTableBuilder.addColumn({
                    .debugName = "data",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
            }

            void buildPhonemeTable() {
                auto phonemeTableBuilder = schemaBuilder.createTable("Phoneme");
                phonemeTable = phonemeTableBuilder.handle();
                phonemeParent = phonemeTableBuilder.addAssociation({
                    .debugName = "note",
                    .target = noteTable,
                });
                phonemeLanguageColumn = phonemeTableBuilder.addColumn({
                    .debugName = "language",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                phonemeStartColumn = phonemeTableBuilder.addColumn({
                    .debugName = "start",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Normal,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                });
                phonemeTokenColumn = phonemeTableBuilder.addColumn({
                    .debugName = "token",
                    .type = dini::ValueType::String,
                    .defaultValue = "",
                    .nullable = false,
                });
                phonemeOnsetColumn = phonemeTableBuilder.addColumn({
                    .debugName = "onset",
                    .type = dini::ValueType::Bool,
                    .defaultValue = false,
                    .nullable = false,
                });
                auto links = addOrderedLinkColumns(phonemeTableBuilder);
                phonemePreviousItemColumn = links.previous;
                phonemeNextItemColumn = links.next;
                auto phonemeOrderIndex = phonemeTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {phonemeParent.column()},
                    .orderBy = {phonemeStartColumn},
                });
                addCoalescedBeforeApplyHook(phonemeTableBuilder, OrderedLinkHook(phonemeTable,
                                                                        phonemeParent,
                                                                        {phonemeStartColumn},
                                                                        phonemePreviousItemColumn,
                                                                        phonemeNextItemColumn,
                                                                        {},
                                                                        phonemeOrderIndex));
            }

            void buildParameterTable() {
                auto parameterTableBuilder = schemaBuilder.createTable("Parameter");
                parameterTable = parameterTableBuilder.handle();
                parameterParent = parameterTableBuilder.addAssociation({
                    .debugName = "singingClip",
                    .target = clipTable,
                });
                parameterKeyColumn = parameterTableBuilder.addColumn({
                    .debugName = "key",
                    .type = dini::ValueType::String,
                    .index = dini::IndexKind::Unique,
                    .nullable = true,
                });
                addCoalescedBeforeApplyHook(parameterTableBuilder, ParentVariantCheckHook(clipTable, parameterParent, singingClipVariant));
                addBeforeApplyHook(parameterTableBuilder, PairedAssociationColumnCheckHook(parameterTable,
                                                                                          parameterParent,
                                                                                          parameterKeyColumn,
                                                                                          "key"));
                buildParameterFreeValueRelation(parameterTableBuilder);
                buildParameterAnchorNodeRelation(parameterTableBuilder);
            }

            void buildParameterFreeValueRelation(dini::TableBuilder &parameterTableBuilder) {
                auto relationTableBuilder = schemaBuilder.createTable("FreeValueRelation");
                parameterFreeValueRelation = relationTableBuilder.handle();
                freeValueRelationParent = relationTableBuilder.addAssociation({
                    .debugName = "parameter",
                    .target = parameterTable,
                    .nullable = false,
                });
                freeValueRelationRoleColumn = relationTableBuilder.addColumn({
                    .debugName = "role",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v > 0 && v < 3; }
                });
                freeValueRelationDataColumn = relationTableBuilder.addColumn({
                    .debugName = "data",
                    .type = dini::ValueType::Binary,
                    .defaultValue = dini::Value(dini::ByteArray {}),
                    .nullable = false,
                });
                addBeforeCommitHook(relationTableBuilder, RequiredRoleRowsHook(parameterTable,
                                                                               parameterFreeValueRelation,
                                                                               freeValueRelationParent,
                                                                               freeValueRelationRoleColumn,
                                                                               2,
                                                                               1));
                addBeforeCommitHook(parameterTableBuilder, RequiredRoleRowsHook(parameterTable,
                                                                               parameterFreeValueRelation,
                                                                               freeValueRelationParent,
                                                                               freeValueRelationRoleColumn,
                                                                               2,
                                                                               1));
            }

            void buildParameterAnchorNodeRelation(dini::TableBuilder &parameterTableBuilder) {
                auto relationTableBuilder = schemaBuilder.createTable("ParameterAnchorNodeRelation");
                parameterAnchorNodeRelationTable = relationTableBuilder.handle();
                parameterAnchorNodeRelationParent = relationTableBuilder.addAssociation({
                    .debugName = "parameter",
                    .target = parameterTable,
                    .nullable = false,
                });
                parameterAnchorNodeRelationRoleColumn = relationTableBuilder.addColumn({
                    .debugName = "role",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0 && v < 2; }
                });
                addBeforeCommitHook(relationTableBuilder, RequiredRoleRowsHook(parameterTable,
                                                                               parameterAnchorNodeRelationTable,
                                                                               parameterAnchorNodeRelationParent,
                                                                               parameterAnchorNodeRelationRoleColumn,
                                                                               2));
                addBeforeCommitHook(parameterTableBuilder, RequiredRoleRowsHook(parameterTable,
                                                                               parameterAnchorNodeRelationTable,
                                                                               parameterAnchorNodeRelationParent,
                                                                               parameterAnchorNodeRelationRoleColumn,
                                                                               2));
            }

            void buildAnchorNodeTable() {
                auto anchorNodeTableBuilder = schemaBuilder.createTable("AnchorNode");
                anchorNodeTable = anchorNodeTableBuilder.handle();
                anchorNodeParent = anchorNodeTableBuilder.addAssociation({
                    .debugName = "parameterAnchorNodeRelation",
                    .target = parameterAnchorNodeRelationTable,
                });
                anchorNodeInterpolationModeColumn = anchorNodeTableBuilder.addColumn({
                    .debugName = "interpolationMode",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0 && v < 3; }
                });
                anchorNodeXColumn = anchorNodeTableBuilder.addColumn({
                    .debugName = "x",
                    .type = dini::ValueType::Int64,
                    .index = dini::IndexKind::Unique,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                    .check = [](const dini::Value &value) { const auto v = value.asInt64(); return v >= 0; }
                });
                anchorNodeYColumn = anchorNodeTableBuilder.addColumn({
                    .debugName = "y",
                    .type = dini::ValueType::Int64,
                    .defaultValue = INT64_C(0),
                    .nullable = false,
                });
                auto links = addOrderedLinkColumns(anchorNodeTableBuilder);
                anchorNodePreviousItemColumn = links.previous;
                anchorNodeNextItemColumn = links.next;
                anchorNodeOrderIndex = anchorNodeTableBuilder.addOrderedIndex({
                    .debugName = "order",
                    .groupBy = {anchorNodeParent.column()},
                    .orderBy = {anchorNodeXColumn},
                });
                addCoalescedBeforeApplyHook(anchorNodeTableBuilder, OrderedLinkHook(anchorNodeTable,
                                                                           anchorNodeParent,
                                                                           {anchorNodeXColumn},
                                                                           anchorNodePreviousItemColumn,
                                                                           anchorNodeNextItemColumn,
                                                                           {},
                                                                           anchorNodeOrderIndex));
            }

            dini::SchemaBuilder schemaBuilder;

            dini::TableHandle clipTable;
            dini::TableHandle dynamicMixingAnchorTable;
            dini::TableHandle keySignatureTable;
            dini::TableHandle labelTable;
            dini::TableHandle mixableTable;
            dini::TableHandle modelTable;
            dini::TableHandle audioDSPParentTable;
            dini::TableHandle noteVibratoPointRelationTable;
            dini::TableHandle noteTable;
            dini::TableHandle phonemeTable;
            dini::TableHandle parameterAnchorNodeRelationTable;
            dini::TableHandle parameterFreeValueRelation;
            dini::TableHandle parameterTable;
            dini::TableHandle sourcesTable;
            dini::TableHandle tempoTable;
            dini::TableHandle timeSignatureTable;
            dini::TableHandle anchorNodeTable;

            dini::ListHandle singerList;
            dini::ListHandle trackList;
            dini::ListHandle audioDSPList;

            dini::RelationHandle clipParent;
            dini::RelationHandle dynamicMixingAnchorParent;
            dini::RelationHandle anchorNodeParent;
            dini::RelationHandle freeValueRelationParent;
            dini::RelationHandle keySignatureParent;
            dini::RelationHandle labelParent;
            dini::RelationHandle noteParent;
            dini::RelationHandle noteVibratoPointRelationParent;
            dini::RelationHandle parameterAnchorNodeRelationParent;
            dini::RelationHandle phonemeParent;
            dini::RelationHandle parameterParent;
            dini::RelationHandle singerParent;
            dini::RelationHandle sourcesParent;
            dini::RelationHandle tempoParent;
            dini::RelationHandle timeSignatureParent;
            dini::RelationHandle trackParent;
            dini::RelationHandle audioDSPParent;

            dini::VariantHandle audioClipVariant;
            dini::VariantHandle singingClipVariant;
            dini::VariantHandle singleSingerVariant;
            dini::VariantHandle mixedSingerVariant;

            dini::ColumnHandle noteVibratoPointRelationRoleColumn;
            dini::ColumnHandle noteVibratoPointDataColumn;

            dini::ColumnHandle clipNameColumn;
            dini::ColumnHandle clipGainColumn;
            dini::ColumnHandle clipPanColumn;
            dini::ColumnHandle clipMuteColumn;
            dini::ColumnHandle clipPositionColumn;
            dini::ColumnHandle clipEndColumn;
            dini::ColumnHandle clipLengthColumn;
            dini::ColumnHandle clipClipStartColumn;
            dini::ColumnHandle clipClipLengthColumn;
            dini::ColumnHandle clipPreviousItemColumn;
            dini::ColumnHandle clipNextItemColumn;
            dini::ColumnHandle clipOverlappedCountColumn;
            dini::ColumnHandle clipWorkspaceColumn;
            dini::ColumnHandle audioClipPathColumn;
            dini::ColumnHandle singingClipDefaultLanguageColumn;

            dini::ColumnHandle labelPositionColumn;
            dini::ColumnHandle labelTextColumn;
            dini::ColumnHandle labelPreviousItemColumn;
            dini::ColumnHandle labelNextItemColumn;

            dini::ColumnHandle keySignaturePositionColumn;
            dini::ColumnHandle keySignatureModeColumn;
            dini::ColumnHandle keySignatureTonalityColumn;
            dini::ColumnHandle keySignatureAccidentalTypeColumn;
            dini::ColumnHandle keySignaturePreviousItemColumn;
            dini::ColumnHandle keySignatureNextItemColumn;

            dini::ColumnHandle modelProjectNameColumn;
            dini::ColumnHandle modelProjectAuthorColumn;
            dini::ColumnHandle modelGlobalCentShiftColumn;
            dini::ColumnHandle modelMultiChannelOutputColumn;
            dini::ColumnHandle modelGainColumn;
            dini::ColumnHandle modelPanColumn;
            dini::ColumnHandle modelMuteColumn;
            dini::ColumnHandle modelLoopEnabledColumn;
            dini::ColumnHandle modelLoopStartColumn;
            dini::ColumnHandle modelLoopLengthColumn;
            dini::ColumnHandle modelWorkspaceColumn;

            dini::ColumnHandle mixableSourcesColumn;
            dini::ColumnHandle mixableMixedSingerColumn;
            dini::ColumnHandle audioDSPParentModelColumn;
            dini::ColumnHandle audioDSPParentTrackColumn;

            dini::ColumnHandle noteCentShiftColumn;
            dini::ColumnHandle noteKeyNumberColumn;
            dini::ColumnHandle noteLanguageColumn;
            dini::ColumnHandle noteLengthColumn;
            dini::ColumnHandle noteLyricColumn;
            dini::ColumnHandle notePositionColumn;
            dini::ColumnHandle noteEndColumn;
            dini::ColumnHandle noteEditedPronunciationColumn;
            dini::ColumnHandle noteVibratoAmplitudeColumn;
            dini::ColumnHandle noteVibratoEndColumn;
            dini::ColumnHandle noteVibratoFrequencyColumn;
            dini::ColumnHandle noteVibratoOffsetColumn;
            dini::ColumnHandle noteVibratoPhaseColumn;
            dini::ColumnHandle noteVibratoStartColumn;
            dini::ColumnHandle notePreviousItemColumn;
            dini::ColumnHandle noteNextItemColumn;
            dini::ColumnHandle noteOverlappedCountColumn;
            dini::ColumnHandle noteWorkspaceColumn;

            dini::ColumnHandle phonemeLanguageColumn;
            dini::ColumnHandle phonemeStartColumn;
            dini::ColumnHandle phonemeTokenColumn;
            dini::ColumnHandle phonemeOnsetColumn;
            dini::ColumnHandle phonemePreviousItemColumn;
            dini::ColumnHandle phonemeNextItemColumn;

            dini::ColumnHandle dynamicMixingAnchorPositionColumn;
            dini::ColumnHandle dynamicMixingAnchorRatioColumn;
            dini::ColumnHandle dynamicMixingAnchorPreviousItemColumn;
            dini::ColumnHandle dynamicMixingAnchorNextItemColumn;

            dini::ColumnHandle freeValueRelationRoleColumn;
            dini::ColumnHandle freeValueRelationDataColumn;

            dini::ColumnHandle parameterAnchorNodeRelationRoleColumn;
            dini::ColumnHandle parameterKeyColumn;

            dini::ColumnHandle singerExtraColumn;
            dini::ColumnHandle singerWorkspaceColumn;
            dini::ColumnHandle singleSingerIdColumn;
            dini::ColumnHandle mixedSingerRatioColumn;

            dini::ColumnHandle sourcesCategoryColumn;

            dini::ColumnHandle tempoPositionColumn;
            dini::ColumnHandle tempoValueColumn;
            dini::ColumnHandle tempoPreviousItemColumn;
            dini::ColumnHandle tempoNextItemColumn;

            dini::ColumnHandle timeSignatureIndexColumn;
            dini::ColumnHandle timeSignatureNumeratorColumn;
            dini::ColumnHandle timeSignatureDenominatorColumn;
            dini::ColumnHandle timeSignaturePreviousItemColumn;
            dini::ColumnHandle timeSignatureNextItemColumn;

            dini::ColumnHandle trackColorIdColumn;
            dini::ColumnHandle trackHeightColumn;
            dini::ColumnHandle trackNameColumn;
            dini::ColumnHandle trackGainColumn;
            dini::ColumnHandle trackPanColumn;
            dini::ColumnHandle trackMuteColumn;
            dini::ColumnHandle trackSoloColumn;
            dini::ColumnHandle trackAudioClipCountColumn;
            dini::ColumnHandle trackSingingClipCountColumn;
            dini::ColumnHandle trackWorkspaceColumn;
            dini::ColumnHandle audioDSPIdColumn;
            dini::ColumnHandle audioDSPDataColumn;
            dini::ColumnHandle audioDSPEnabledColumn;

            dini::ColumnHandle anchorNodeInterpolationModeColumn;
            dini::ColumnHandle anchorNodeXColumn;
            dini::ColumnHandle anchorNodeYColumn;
            dini::ColumnHandle anchorNodePreviousItemColumn;
            dini::ColumnHandle anchorNodeNextItemColumn;
            dini::OrderedIndexHandle anchorNodeOrderIndex;
            dini::OrderedIndexHandle noteOrderIndex;
        } g;

    }



    dini::SchemaBuilder *Schema::schemaBuilder() {
        return &g.schemaBuilder;
    }

    dini::TableHandle Schema::clipTable() {
        return g.clipTable;
    }

    dini::TableHandle Schema::dynamicMixingAnchorTable() {
        return g.dynamicMixingAnchorTable;
    }

    dini::TableHandle Schema::keySignatureTable() {
        return g.keySignatureTable;
    }

    dini::TableHandle Schema::labelTable() {
        return g.labelTable;
    }

    dini::TableHandle Schema::mixableTable() {
        return g.mixableTable;
    }

    dini::TableHandle Schema::modelTable() {
        return g.modelTable;
    }

    dini::TableHandle Schema::audioDSPParentTable() {
        return g.audioDSPParentTable;
    }

    dini::TableHandle Schema::noteVibratoPointRelationTable() {
        return g.noteVibratoPointRelationTable;
    }

    dini::TableHandle Schema::noteTable() {
        return g.noteTable;
    }

    dini::TableHandle Schema::phonemeTable() {
        return g.phonemeTable;
    }

    dini::TableHandle Schema::parameterAnchorNodeRelationTable() {
        return g.parameterAnchorNodeRelationTable;
    }

    dini::TableHandle Schema::parameterFreeValueRelation() {
        return g.parameterFreeValueRelation;
    }

    dini::TableHandle Schema::parameterTable() {
        return g.parameterTable;
    }

    dini::TableHandle Schema::sourcesTable() {
        return g.sourcesTable;
    }

    dini::TableHandle Schema::tempoTable() {
        return g.tempoTable;
    }

    dini::TableHandle Schema::timeSignatureTable() {
        return g.timeSignatureTable;
    }

    dini::TableHandle Schema::anchorNodeTable() {
        return g.anchorNodeTable;
    }

    dini::ListHandle Schema::singerList() {
        return g.singerList;
    }

    dini::ListHandle Schema::trackList() {
        return g.trackList;
    }

    dini::ListHandle Schema::audioDSPList() {
        return g.audioDSPList;
    }

    dini::RelationHandle Schema::anchorNodeParent() {
        return g.anchorNodeParent;
    }

    dini::RelationHandle Schema::clipParent() {
        return g.clipParent;
    }

    dini::RelationHandle Schema::dynamicMixingAnchorParent() {
        return g.dynamicMixingAnchorParent;
    }

    dini::RelationHandle Schema::freeValueRelationParent() {
        return g.freeValueRelationParent;
    }

    dini::RelationHandle Schema::keySignatureParent() {
        return g.keySignatureParent;
    }

    dini::RelationHandle Schema::labelParent() {
        return g.labelParent;
    }

    dini::RelationHandle Schema::noteParent() {
        return g.noteParent;
    }

    dini::RelationHandle Schema::noteVibratoPointRelationParent() {
        return g.noteVibratoPointRelationParent;
    }

    dini::RelationHandle Schema::parameterAnchorNodeRelationParent() {
        return g.parameterAnchorNodeRelationParent;
    }

    dini::RelationHandle Schema::phonemeParent() {
        return g.phonemeParent;
    }

    dini::RelationHandle Schema::parameterParent() {
        return g.parameterParent;
    }

    dini::RelationHandle Schema::singerParent() {
        return g.singerParent;
    }

    dini::RelationHandle Schema::sourcesParent() {
        return g.sourcesParent;
    }

    dini::RelationHandle Schema::tempoParent() {
        return g.tempoParent;
    }

    dini::RelationHandle Schema::timeSignatureParent() {
        return g.timeSignatureParent;
    }

    dini::RelationHandle Schema::trackParent() {
        return g.trackParent;
    }

    dini::RelationHandle Schema::audioDSPParent() {
        return g.audioDSPParent;
    }

    dini::VariantHandle Schema::audioClipVariant() {
        return g.audioClipVariant;
    }

    dini::VariantHandle Schema::singingClipVariant() {
        return g.singingClipVariant;
    }

    dini::VariantHandle Schema::singleSingerVariant() {
        return g.singleSingerVariant;
    }

    dini::VariantHandle Schema::mixedSingerVariant() {
        return g.mixedSingerVariant;
    }

    dini::ColumnHandle Schema::noteVibratoPointRelationRoleColumn() {
        return g.noteVibratoPointRelationRoleColumn;
    }


    dini::ColumnHandle Schema::noteVibratoPointDataColumn() {
        return g.noteVibratoPointDataColumn;
    }

    dini::ColumnHandle Schema::clipNameColumn() {
        return g.clipNameColumn;
    }

    dini::ColumnHandle Schema::clipGainColumn() {
        return g.clipGainColumn;
    }

    dini::ColumnHandle Schema::clipPanColumn() {
        return g.clipPanColumn;
    }

    dini::ColumnHandle Schema::clipMuteColumn() {
        return g.clipMuteColumn;
    }

    dini::ColumnHandle Schema::clipPositionColumn() {
        return g.clipPositionColumn;
    }

    dini::ColumnHandle Schema::clipEndColumn() {
        return g.clipEndColumn;
    }

    dini::ColumnHandle Schema::clipLengthColumn() {
        return g.clipLengthColumn;
    }

    dini::ColumnHandle Schema::clipClipStartColumn() {
        return g.clipClipStartColumn;
    }

    dini::ColumnHandle Schema::clipClipLengthColumn() {
        return g.clipClipLengthColumn;
    }

    dini::ColumnHandle Schema::clipPreviousItemColumn() {
        return g.clipPreviousItemColumn;
    }

    dini::ColumnHandle Schema::clipNextItemColumn() {
        return g.clipNextItemColumn;
    }

    dini::ColumnHandle Schema::clipOverlappedCountColumn() {
        return g.clipOverlappedCountColumn;
    }

    dini::ColumnHandle Schema::clipWorkspaceColumn() {
        return g.clipWorkspaceColumn;
    }

    dini::ColumnHandle Schema::audioClipPathColumn() {
        return g.audioClipPathColumn;
    }

    dini::ColumnHandle Schema::singingClipDefaultLanguageColumn() {
        return g.singingClipDefaultLanguageColumn;
    }

    dini::ColumnHandle Schema::dynamicMixingAnchorPositionColumn() {
        return g.dynamicMixingAnchorPositionColumn;
    }

    dini::ColumnHandle Schema::dynamicMixingAnchorRatioColumn() {
        return g.dynamicMixingAnchorRatioColumn;
    }

    dini::ColumnHandle Schema::dynamicMixingAnchorPreviousItemColumn() {
        return g.dynamicMixingAnchorPreviousItemColumn;
    }

    dini::ColumnHandle Schema::dynamicMixingAnchorNextItemColumn() {
        return g.dynamicMixingAnchorNextItemColumn;
    }

    dini::ColumnHandle Schema::freeValueRelationRoleColumn() {
        return g.freeValueRelationRoleColumn;
    }

    dini::ColumnHandle Schema::freeValueRelationDataColumn() {
        return g.freeValueRelationDataColumn;
    }

    dini::ColumnHandle Schema::labelPositionColumn() {
        return g.labelPositionColumn;
    }

    dini::ColumnHandle Schema::labelTextColumn() {
        return g.labelTextColumn;
    }

    dini::ColumnHandle Schema::labelPreviousItemColumn() {
        return g.labelPreviousItemColumn;
    }

    dini::ColumnHandle Schema::labelNextItemColumn() {
        return g.labelNextItemColumn;
    }

    dini::ColumnHandle Schema::keySignaturePositionColumn() {
        return g.keySignaturePositionColumn;
    }

    dini::ColumnHandle Schema::keySignatureModeColumn() {
        return g.keySignatureModeColumn;
    }

    dini::ColumnHandle Schema::keySignatureTonalityColumn() {
        return g.keySignatureTonalityColumn;
    }

    dini::ColumnHandle Schema::keySignatureAccidentalTypeColumn() {
        return g.keySignatureAccidentalTypeColumn;
    }

    dini::ColumnHandle Schema::keySignaturePreviousItemColumn() {
        return g.keySignaturePreviousItemColumn;
    }

    dini::ColumnHandle Schema::keySignatureNextItemColumn() {
        return g.keySignatureNextItemColumn;
    }

    dini::ColumnHandle Schema::modelProjectNameColumn() {
        return g.modelProjectNameColumn;
    }

    dini::ColumnHandle Schema::modelProjectAuthorColumn() {
        return g.modelProjectAuthorColumn;
    }

    dini::ColumnHandle Schema::modelGlobalCentShiftColumn() {
        return g.modelGlobalCentShiftColumn;
    }

    dini::ColumnHandle Schema::modelMultiChannelOutputColumn() {
        return g.modelMultiChannelOutputColumn;
    }

    dini::ColumnHandle Schema::modelGainColumn() {
        return g.modelGainColumn;
    }

    dini::ColumnHandle Schema::modelPanColumn() {
        return g.modelPanColumn;
    }

    dini::ColumnHandle Schema::modelMuteColumn() {
        return g.modelMuteColumn;
    }

    dini::ColumnHandle Schema::modelLoopEnabledColumn() {
        return g.modelLoopEnabledColumn;
    }

    dini::ColumnHandle Schema::modelLoopStartColumn() {
        return g.modelLoopStartColumn;
    }

    dini::ColumnHandle Schema::modelLoopLengthColumn() {
        return g.modelLoopLengthColumn;
    }

    dini::ColumnHandle Schema::modelWorkspaceColumn() {
        return g.modelWorkspaceColumn;
    }

    dini::ColumnHandle Schema::mixableSourcesColumn() {
        return g.mixableSourcesColumn;
    }

    dini::ColumnHandle Schema::mixableMixedSingerColumn() {
        return g.mixableMixedSingerColumn;
    }

    dini::ColumnHandle Schema::audioDSPParentModelColumn() {
        return g.audioDSPParentModelColumn;
    }

    dini::ColumnHandle Schema::audioDSPParentTrackColumn() {
        return g.audioDSPParentTrackColumn;
    }

    dini::ColumnHandle Schema::noteCentShiftColumn() {
        return g.noteCentShiftColumn;
    }

    dini::ColumnHandle Schema::noteKeyNumberColumn() {
        return g.noteKeyNumberColumn;
    }

    dini::ColumnHandle Schema::noteLanguageColumn() {
        return g.noteLanguageColumn;
    }

    dini::ColumnHandle Schema::noteLengthColumn() {
        return g.noteLengthColumn;
    }

    dini::ColumnHandle Schema::noteLyricColumn() {
        return g.noteLyricColumn;
    }

    dini::ColumnHandle Schema::notePositionColumn() {
        return g.notePositionColumn;
    }

    dini::ColumnHandle Schema::noteEndColumn() {
        return g.noteEndColumn;
    }

    dini::ColumnHandle Schema::noteEditedPronunciationColumn() {
        return g.noteEditedPronunciationColumn;
    }

    dini::ColumnHandle Schema::noteVibratoAmplitudeColumn() {
        return g.noteVibratoAmplitudeColumn;
    }

    dini::ColumnHandle Schema::noteVibratoEndColumn() {
        return g.noteVibratoEndColumn;
    }

    dini::ColumnHandle Schema::noteVibratoFrequencyColumn() {
        return g.noteVibratoFrequencyColumn;
    }

    dini::ColumnHandle Schema::noteVibratoOffsetColumn() {
        return g.noteVibratoOffsetColumn;
    }

    dini::ColumnHandle Schema::noteVibratoPhaseColumn() {
        return g.noteVibratoPhaseColumn;
    }

    dini::ColumnHandle Schema::noteVibratoStartColumn() {
        return g.noteVibratoStartColumn;
    }

    dini::ColumnHandle Schema::notePreviousItemColumn() {
        return g.notePreviousItemColumn;
    }

    dini::ColumnHandle Schema::noteNextItemColumn() {
        return g.noteNextItemColumn;
    }

    dini::ColumnHandle Schema::noteOverlappedCountColumn() {
        return g.noteOverlappedCountColumn;
    }

    dini::ColumnHandle Schema::noteWorkspaceColumn() {
        return g.noteWorkspaceColumn;
    }

    dini::ColumnHandle Schema::phonemeLanguageColumn() {
        return g.phonemeLanguageColumn;
    }

    dini::ColumnHandle Schema::phonemeStartColumn() {
        return g.phonemeStartColumn;
    }

    dini::ColumnHandle Schema::phonemeTokenColumn() {
        return g.phonemeTokenColumn;
    }

    dini::ColumnHandle Schema::phonemeOnsetColumn() {
        return g.phonemeOnsetColumn;
    }

    dini::ColumnHandle Schema::phonemePreviousItemColumn() {
        return g.phonemePreviousItemColumn;
    }

    dini::ColumnHandle Schema::phonemeNextItemColumn() {
        return g.phonemeNextItemColumn;
    }

    dini::ColumnHandle Schema::parameterAnchorNodeRelationRoleColumn() {
        return g.parameterAnchorNodeRelationRoleColumn;
    }

    dini::ColumnHandle Schema::parameterKeyColumn() {
        return g.parameterKeyColumn;
    }

    dini::ColumnHandle Schema::singerExtraColumn() {
        return g.singerExtraColumn;
    }

    dini::ColumnHandle Schema::singerWorkspaceColumn() {
        return g.singerWorkspaceColumn;
    }

    dini::ColumnHandle Schema::singleSingerIdColumn() {
        return g.singleSingerIdColumn;
    }

    dini::ColumnHandle Schema::mixedSingerRatioColumn() {
        return g.mixedSingerRatioColumn;
    }

    dini::ColumnHandle Schema::sourcesCategoryColumn() {
        return g.sourcesCategoryColumn;
    }

    dini::ColumnHandle Schema::tempoPositionColumn() {
        return g.tempoPositionColumn;
    }

    dini::ColumnHandle Schema::tempoValueColumn() {
        return g.tempoValueColumn;
    }

    dini::ColumnHandle Schema::tempoPreviousItemColumn() {
        return g.tempoPreviousItemColumn;
    }

    dini::ColumnHandle Schema::tempoNextItemColumn() {
        return g.tempoNextItemColumn;
    }

    dini::ColumnHandle Schema::timeSignatureIndexColumn() {
        return g.timeSignatureIndexColumn;
    }

    dini::ColumnHandle Schema::timeSignatureNumeratorColumn() {
        return g.timeSignatureNumeratorColumn;
    }

    dini::ColumnHandle Schema::timeSignatureDenominatorColumn() {
        return g.timeSignatureDenominatorColumn;
    }

    dini::ColumnHandle Schema::timeSignaturePreviousItemColumn() {
        return g.timeSignaturePreviousItemColumn;
    }

    dini::ColumnHandle Schema::timeSignatureNextItemColumn() {
        return g.timeSignatureNextItemColumn;
    }

    dini::ColumnHandle Schema::trackColorIdColumn() {
        return g.trackColorIdColumn;
    }

    dini::ColumnHandle Schema::trackHeightColumn() {
        return g.trackHeightColumn;
    }

    dini::ColumnHandle Schema::trackNameColumn() {
        return g.trackNameColumn;
    }

    dini::ColumnHandle Schema::trackGainColumn() {
        return g.trackGainColumn;
    }

    dini::ColumnHandle Schema::trackPanColumn() {
        return g.trackPanColumn;
    }

    dini::ColumnHandle Schema::trackMuteColumn() {
        return g.trackMuteColumn;
    }

    dini::ColumnHandle Schema::trackSoloColumn() {
        return g.trackSoloColumn;
    }

    dini::ColumnHandle Schema::trackAudioClipCountColumn() {
        return g.trackAudioClipCountColumn;
    }

    dini::ColumnHandle Schema::trackSingingClipCountColumn() {
        return g.trackSingingClipCountColumn;
    }

    dini::ColumnHandle Schema::trackWorkspaceColumn() {
        return g.trackWorkspaceColumn;
    }

    dini::ColumnHandle Schema::audioDSPIdColumn() {
        return g.audioDSPIdColumn;
    }

    dini::ColumnHandle Schema::audioDSPDataColumn() {
        return g.audioDSPDataColumn;
    }

    dini::ColumnHandle Schema::audioDSPEnabledColumn() {
        return g.audioDSPEnabledColumn;
    }

    dini::ColumnHandle Schema::anchorNodeInterpolationModeColumn() {
        return g.anchorNodeInterpolationModeColumn;
    }

    dini::ColumnHandle Schema::anchorNodeXColumn() {
        return g.anchorNodeXColumn;
    }

    dini::ColumnHandle Schema::anchorNodeYColumn() {
        return g.anchorNodeYColumn;
    }

    dini::ColumnHandle Schema::anchorNodePreviousItemColumn() {
        return g.anchorNodePreviousItemColumn;
    }

    dini::ColumnHandle Schema::anchorNodeNextItemColumn() {
        return g.anchorNodeNextItemColumn;
    }

    dini::OrderedIndexHandle Schema::anchorNodeOrderIndex() {
        return g.anchorNodeOrderIndex;
    }

    dini::OrderedIndexHandle Schema::noteOrderIndex() {
        return g.noteOrderIndex;
    }

}
