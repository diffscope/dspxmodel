#ifndef DSPXMODEL_ORMBINDING_P_H
#define DSPXMODEL_ORMBINDING_P_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <dini/change.h>
#include <dini/query.h>
#include <dini/schema.h>
#include <dini/types.h>
#include <dini/value.h>

#include <dspxmodelORM/private/ORMUtils_p.h>

namespace opendspx {
    struct AnchorNode;
    struct Note;
    struct Phoneme;
}

namespace dspx {

    class Model;
    class ModelPrivate;
    class AnchorNode;
    class AnchorNodeSequence;
    class AudioClip;
    class AudioDSP;
    class Clip;
    class DynamicMixingAnchor;
    class FreeValueDataArray;
    class KeySignature;
    class Label;
    class Note;
    class Parameter;
    class ParameterMap;
    class Phoneme;
    class Singer;
    class SingingClip;
    class Sources;
    class Tempo;
    class TimeSignature;
    class Track;
    class VibratoPointDataArray;

    namespace orm {

        // A coalesced property event installs all ORM caches before notifying
        // listeners. The callbacks use the final values and retain no entities.
        class ColumnNotificationScope {
        public:
            ColumnNotificationScope() : previous(active) { active = this; }
            ~ColumnNotificationScope() { active = previous; }
            ColumnNotificationScope(const ColumnNotificationScope &) = delete;
            ColumnNotificationScope &operator=(const ColumnNotificationScope &) = delete;

            static bool isActive() { return active != nullptr; }

            template <typename Object, typename Notify>
            static void notify(Object *object, Notify callback) {
                if (!active) {
                    callback(object);
                    return;
                }
                active->pending.emplace_back([object = QPointer<Object>(object), callback = std::move(callback)] {
                    if (object) {
                        callback(object.data());
                    }
                });
            }

            void flush() {
                active = previous;
                for (const auto &callback : std::as_const(pending)) {
                    callback();
                }
                pending.clear();
            }

        private:
            inline static thread_local ColumnNotificationScope *active = nullptr;
            ColumnNotificationScope *previous;
            std::vector<std::function<void()>> pending;
        };

        class GroupedRemovalScope {
        public:
            GroupedRemovalScope() : previous(active) { active = this; }
            ~GroupedRemovalScope() { active = previous; }
            GroupedRemovalScope(const GroupedRemovalScope &) = delete;
            GroupedRemovalScope &operator=(const GroupedRemovalScope &) = delete;
            static bool isActive() { return active != nullptr; }
            static bool needsRefresh(QObject *owner) {
                return !active || active->refreshed.insert(owner).second;
            }
            static void registerListGroup(QObject *owner) {
                if (active) active->listGroups.insert(owner);
            }
            static bool isListGroup(QObject *owner) {
                return active && active->listGroups.contains(owner);
            }
            static int listRemovalIndex(QObject *owner, int originalIndex) {
                if (!active || !owner) return originalIndex;
                auto &removed = active->removedIndexes[owner];
                const auto before = std::distance(removed.begin(), removed.lower_bound(originalIndex));
                removed.insert(originalIndex);
                return originalIndex - static_cast<int>(before);
            }
        private:
            inline static thread_local GroupedRemovalScope *active = nullptr;
            GroupedRemovalScope *previous;
            std::unordered_set<QObject *> refreshed;
            std::unordered_set<QObject *> listGroups;
            std::unordered_map<QObject *, std::set<int>> removedIndexes;
        };

        dini::DocumentEngine *getModelEngine(ModelPrivate &model);
        void insertAnchorNodesFromOpenDSPX(AnchorNodeSequence *sequence, std::span<const opendspx::AnchorNode> sources,
                                           std::unordered_set<int> &insertedX);
        Note *createNoteFromOpenDSPX(Model *model, const opendspx::Note &source);
        void insertPhonemesFromOpenDSPX(Note *note, const std::vector<opendspx::Phoneme> &phonemes);
        const dini::ItemSnapshot *currentEventSnapshot(ModelPrivate &model, dini::ItemId itemId);
        Handle resolveRoleRelation(ModelPrivate &model,
                                   Handle &cachedRelation,
                                   std::uint64_t &cachedRelationEpoch,
                                   dini::TableHandle relationTable,
                                   dini::RelationHandle parentRelation,
                                   Handle parentHandle,
                                   dini::ColumnHandle roleColumn,
                                   std::int64_t role);

        struct OrderSpec {
            std::vector<dini::ColumnHandle> columns;
            bool tieBreakById = false;
        };

        inline std::vector<dini::SortKey> sortKeys(const OrderSpec &spec, dini::SortDirection direction = dini::SortDirection::Ascending) {
            std::vector<dini::SortKey> result;
            result.reserve(spec.columns.size() + (spec.tieBreakById ? 1 : 0));
            for (const auto &column : spec.columns) {
                result.push_back(dini::SortKey {.field = dini::FieldRef::column(column), .direction = direction});
            }
            if (spec.tieBreakById) {
                result.push_back(dini::SortKey {.field = dini::FieldRef::id(), .direction = direction});
            }
            return result;
        }

        template <typename Object>
        struct ColumnBinding {
            dini::ColumnHandle column;
            std::function<bool(Object *, const dini::Value &)> apply;
            std::function<void(Object *)> notify;
        };

        template <typename Related, typename Object>
        Related *resolvePreviousNextObject(Object *object, Handle handle);

        template <typename Object>
        bool applyColumnBinding(const std::vector<ColumnBinding<Object>> &bindings, Object *object, const dini::ColumnHandle &column, const dini::Value &value, bool notify) {
            for (const auto &binding : bindings) {
                if (binding.column == column) {
                    const bool changed = binding.apply(object, value);
                    if (notify && changed && binding.notify) {
                        ColumnNotificationScope::notify(object, [&binding](Object *item) { binding.notify(item); });
                    }
                    return true;
                }
            }
            return false;
        }

        template <typename Object>
        void syncColumnBindings(const std::vector<ColumnBinding<Object>> &bindings, Object *object, const dini::ItemSnapshot &snapshot, bool notify) {
            std::vector<const ColumnBinding<Object> *> changedBindings;
            if (notify) {
                changedBindings.reserve(bindings.size());
            }
            for (const auto &binding : bindings) {
                const bool changed = binding.apply(object, snapshotValue(snapshot, binding.column));
                if (notify && changed && binding.notify) {
                    changedBindings.push_back(&binding);
                }
            }
            for (const auto *binding : changedBindings) {
                ColumnNotificationScope::notify(object, [binding](Object *item) { binding->notify(item); });
            }
        }

        template <typename Object, typename Private, typename Member, typename Decode, typename Notify>
        ColumnBinding<Object> field(dini::ColumnHandle column, Member Private::*member, Decode decode, Notify notify) {
            return ColumnBinding<Object> {
                .column = std::move(column),
                .apply = [member, decode = std::move(decode)](Object *object, const dini::Value &value) {
                    auto *d = Private::get(object);
                    const auto newValue = decode(value);
                    const bool changed = d->*member != newValue;
                    d->*member = newValue;
                    return changed;
                },
                .notify = std::move(notify),
            };
        }

        template <typename Object, typename Private, typename Member, typename Notify>
            requires (!std::is_member_function_pointer_v<std::decay_t<Notify>>)
        ColumnBinding<Object> intField(dini::ColumnHandle column, Member Private::*member, Notify notify) {
            return field<Object, Private>(std::move(column), member, [](const dini::Value &value) { return static_cast<Member>(value.asInt64()); }, std::move(notify));
        }

        template <typename Object, typename Private, typename Member, typename Signal>
            requires std::is_member_function_pointer_v<std::decay_t<Signal>>
        ColumnBinding<Object> intFieldWithSignal(dini::ColumnHandle column, Member Private::*member, Signal notify) {
            return intField<Object, Private>(std::move(column), member, [member, notify](Object *object) {
                (object->*notify)(Private::get(object)->*member);
            });
        }

        template <typename Object, typename Private, typename Notify>
            requires (!std::is_member_function_pointer_v<std::decay_t<Notify>>)
        ColumnBinding<Object> doubleField(dini::ColumnHandle column, double Private::*member, Notify notify) {
            return field<Object, Private>(std::move(column), member, [](const dini::Value &value) { return value.asDouble(); }, std::move(notify));
        }

        template <typename Object, typename Private, typename Signal>
            requires std::is_member_function_pointer_v<std::decay_t<Signal>>
        ColumnBinding<Object> doubleFieldWithSignal(dini::ColumnHandle column, double Private::*member, Signal notify) {
            return doubleField<Object, Private>(std::move(column), member, [member, notify](Object *object) {
                (object->*notify)(Private::get(object)->*member);
            });
        }

        template <typename Object, typename Private, typename Notify>
            requires (!std::is_member_function_pointer_v<std::decay_t<Notify>>)
        ColumnBinding<Object> boolField(dini::ColumnHandle column, bool Private::*member, Notify notify) {
            return field<Object, Private>(std::move(column), member, [](const dini::Value &value) { return value.asBool(); }, std::move(notify));
        }

        template <typename Object, typename Private, typename Signal>
            requires std::is_member_function_pointer_v<std::decay_t<Signal>>
        ColumnBinding<Object> boolFieldWithSignal(dini::ColumnHandle column, bool Private::*member, Signal notify) {
            return boolField<Object, Private>(std::move(column), member, [member, notify](Object *object) {
                (object->*notify)(Private::get(object)->*member);
            });
        }

        template <typename Object, typename Private, typename Notify>
            requires (!std::is_member_function_pointer_v<std::decay_t<Notify>>)
        ColumnBinding<Object> stringField(dini::ColumnHandle column, QString Private::*member, Notify notify) {
            return field<Object, Private>(std::move(column), member, [](const dini::Value &value) { return stringFromValue(value); }, std::move(notify));
        }

        template <typename Object, typename Private, typename Signal>
            requires std::is_member_function_pointer_v<std::decay_t<Signal>>
        ColumnBinding<Object> stringFieldWithSignal(dini::ColumnHandle column, QString Private::*member, Signal notify) {
            return stringField<Object, Private>(std::move(column), member, [member, notify](Object *object) {
                (object->*notify)(Private::get(object)->*member);
            });
        }

        template <typename Object, typename Private, typename Notify>
            requires (!std::is_member_function_pointer_v<std::decay_t<Notify>>)
        ColumnBinding<Object> binaryField(dini::ColumnHandle column, dini::ByteArray Private::*member, Notify notify) {
            return field<Object, Private>(std::move(column), member, [](const dini::Value &value) { return binaryFromValue(value); }, std::move(notify));
        }

        template <typename Enum, typename Object, typename Private, typename Notify>
            requires (!std::is_member_function_pointer_v<std::decay_t<Notify>>)
        ColumnBinding<Object> enumField(dini::ColumnHandle column, Enum Private::*member, Notify notify) {
            return field<Object, Private>(std::move(column), member, [](const dini::Value &value) { return static_cast<Enum>(value.asInt64()); }, std::move(notify));
        }

        template <typename Enum, typename Object, typename Private, typename Signal>
            requires std::is_member_function_pointer_v<std::decay_t<Signal>>
        ColumnBinding<Object> enumFieldWithSignal(dini::ColumnHandle column, Enum Private::*member, Signal notify) {
            return enumField<Enum, Object, Private>(std::move(column), member, [member, notify](Object *object) {
                (object->*notify)(Private::get(object)->*member);
            });
        }

        template <typename Object, typename Private, typename Related, typename Notify>
            requires (!std::is_member_function_pointer_v<std::decay_t<Notify>>)
        ColumnBinding<Object> previousNextField(dini::ColumnHandle column, Handle Private::*handleMember, Related *Private::*objectMember, Notify notify) {
            return ColumnBinding<Object> {
                .column = std::move(column),
                .apply = [handleMember, objectMember](Object *object, const dini::Value &value) {
                    auto *d = Private::get(object);
                    const auto newHandle = handleFromValue(value);
                    auto *newObject = resolvePreviousNextObject<Related>(object, newHandle);
                    const bool changed = d->*handleMember != newHandle || d->*objectMember != newObject;
                    d->*handleMember = newHandle;
                    d->*objectMember = newObject;
                    return changed;
                },
                .notify = std::move(notify),
            };
        }

        template <typename Object, typename Private, typename Related, typename Signal>
            requires std::is_member_function_pointer_v<std::decay_t<Signal>>
        ColumnBinding<Object> previousNextFieldWithSignal(dini::ColumnHandle column, Handle Private::*handleMember, Related *Private::*objectMember, Signal notify) {
            return previousNextField<Object, Private, Related>(std::move(column), handleMember, objectMember, [objectMember, notify](Object *object) {
                (object->*notify)(Private::get(object)->*objectMember);
            });
        }

        struct TableBinding {
            dini::TableHandle table;
            std::function<void(ModelPrivate &, const dini::ItemInsertedChange &)> itemInserted;
            std::function<void(ModelPrivate &, const dini::ItemSnapshot &, bool)> itemRemoved;
            std::function<void(ModelPrivate &, const dini::ColumnUpdatedChange &)> columnUpdated;
            std::function<void(ModelPrivate &, const std::vector<dini::ColumnUpdatedChange> &)> columnUpdates;
            std::function<void(ModelPrivate &, const dini::ComputedColumnUpdatedChange &)> computedColumnUpdated;
            std::function<void(ModelPrivate &, const std::vector<const dini::ItemSnapshot *> &,
                               std::vector<std::function<void()>> &)> prepareGroupedRemoval;
            std::function<void(ModelPrivate &, const dini::BinarySplicedChange &, const dini::ItemSnapshot *)> binarySpliced;
            std::function<void(ModelPrivate &, const dini::BinaryRotatedChange &, const dini::ItemSnapshot *)> binaryRotated;
            std::function<void(ModelPrivate &, const std::vector<const dini::ItemSnapshot *> &)> groupedInsertions;
            std::function<void(ModelPrivate &, dini::ItemId, const dini::ItemSnapshot *)> restoreBinaryCache;
        };

        struct ListBinding {
            dini::ListHandle list;
            std::function<void(ModelPrivate &, const dini::ItemInsertedChange &)> itemInserted;
            std::function<void(ModelPrivate &, const dini::ItemSnapshot &, bool)> itemRemoved;
            std::function<void(ModelPrivate &, const dini::ListInsertedChange &)> listInserted;
            std::function<void(ModelPrivate &, const dini::ListRemovedChange &)> listRemoved;
            std::function<void(ModelPrivate &, const dini::ColumnUpdatedChange &)> columnUpdated;
            std::function<void(ModelPrivate &, const dini::ComputedColumnUpdatedChange &)> computedColumnUpdated;
            std::function<void(ModelPrivate &, const dini::ListRotatedChange &)> listRotated;
            std::function<void(ModelPrivate &, const std::vector<dini::ColumnUpdatedChange> &)> columnUpdates;
            std::function<void(ModelPrivate &, const std::vector<const dini::ItemSnapshot *> &,
                               std::vector<std::function<void()>> &)> prepareGroupedRemoval;
        };

        template <typename Owner, typename Signal, typename Item, typename Other, typename... Keys>
        void emitMembership(Signal signal, Owner *owner, const Item &item, const Other &other, const Keys &...keys) {
            if constexpr (std::is_invocable_v<Signal, Owner *, Keys..., Item, Other>) {
                (owner->*signal)(keys..., item, other);
            } else {
                (owner->*signal)(keys..., item);
            }
        }

        template <typename Object, typename Owner, typename Spec, typename IsMembershipOrLink>
        void notifyUpdatedItems(const Spec &spec, ModelPrivate &model,
                                const std::vector<dini::ColumnUpdatedChange> &changes,
                                IsMembershipOrLink excluded) {
            if constexpr (requires(Owner *owner, const QList<Object *> &items) { owner->itemsUpdated(items); }) {
                std::map<Owner *, QList<Object *>> updated;
                std::unordered_set<Object *> seen;
                for (const auto &change : changes) {
                    if (change.oldValue == change.newValue || excluded(change.column)) {
                        continue;
                    }
                    if (auto *item = spec.find(model, handleFromId(change.itemId))) {
                        if (auto *owner = spec.ownerForObject(item); owner && seen.insert(item).second) {
                            updated[owner].append(item);
                        }
                    }
                }
                for (const auto &[owner, items] : updated) {
                    ColumnNotificationScope::notify(owner, [items](Owner *target) { emit target->itemsUpdated(items); });
                }
            }
        }

        template <typename Object, typename Owner>
        struct TableMembershipGroup {
            static constexpr bool keyed = std::is_invocable_v<decltype(&Owner::itemInserted), Owner *, QString, Object *, Owner *>;
            QList<Object *> items;
            QList<Owner *> otherOwners;
            QStringList keys;

            void append(Object *item, Owner *other, const QString &key) {
                items.append(item);
                otherOwners.append(other);
                if constexpr (keyed) {
                    keys.append(key);
                }
            }

            template <typename Signal>
            void notify(Signal signal, Owner *owner) const {
                if (items.isEmpty()) {
                    return;
                }
                if constexpr (keyed) {
                    emitMembership(signal, owner, items, otherOwners, keys);
                } else {
                    emitMembership(signal, owner, items, otherOwners);
                }
            }

            template <typename Signal>
            void notifyEach(Signal signal, Owner *owner) const {
                for (qsizetype i = 0; i < items.size(); ++i) {
                    if constexpr (keyed) {
                        emitMembership(signal, owner, items.at(i), otherOwners.at(i), keys.at(i));
                    } else {
                        emitMembership(signal, owner, items.at(i), otherOwners.at(i));
                    }
                }
            }
        };

        template <typename Object, typename Owner>
        struct AssociatedTableBindingSpec {
            dini::TableHandle table;
            std::vector<dini::ColumnHandle> membershipColumns;
            std::vector<dini::ColumnHandle> orderColumns;
            std::vector<dini::ColumnHandle> linkColumns;

            std::function<Object *(ModelPrivate &, const dini::ItemSnapshot &)> ensure;
            std::function<Object *(ModelPrivate &, Handle)> find;
            std::function<void(ModelPrivate &, Handle)> removeObject;
            std::function<void(Object *, const dini::ItemSnapshot &, bool)> sync;
            std::function<bool(Object *, const dini::ColumnHandle &, const dini::Value &, bool)> applyColumn;

            std::function<Owner *(ModelPrivate &, const dini::ItemSnapshot &)> ownerForSnapshot;
            std::function<QString(const dini::ItemSnapshot &)> keyForSnapshot;
            std::function<void(Object *, Owner *, bool)> setOwner;
            std::function<void(Owner *, bool)> refreshOwner;
            std::function<Owner *(Object *)> ownerForObject;
        };

        template <typename T, typename Refresh>
        void refreshUniqueOwner(T *first, T *second, Refresh refresh, bool notify) {
            if (first) {
                refresh(first, notify);
            }
            if (second && second != first) {
                refresh(second, notify);
            }
        }

        template <typename Object, typename Owner>
        TableBinding makeAssociatedTableBinding(AssociatedTableBindingSpec<Object, Owner> spec) {
            using MembershipGroup = TableMembershipGroup<Object, Owner>;
            struct Placement {
                Owner *owner = nullptr;
                QString key;
                bool operator==(const Placement &) const = default;
            };
            struct UpdateGroup {
                dini::ItemId itemId;
                dini::ItemSnapshot oldSnapshot;
                dini::ItemSnapshot newSnapshot;
                std::vector<dini::ColumnHandle> columns;
                bool placement = false;
                bool order = false;
            };
            struct OwnerChanges {
                MembershipGroup inserted;
                MembershipGroup removed;
            };

            const auto placement = [spec](ModelPrivate &model, const dini::ItemSnapshot &snapshot) {
                return Placement {spec.ownerForSnapshot(model, snapshot), spec.keyForSnapshot ? spec.keyForSnapshot(snapshot) : QString()};
            };
            const auto containsColumn = [](const auto &columns, const auto &column) {
                return std::find(columns.begin(), columns.end(), column) != columns.end();
            };
            const auto prepareInsertion = [spec](Object *item) {
                for (const auto &column : spec.membershipColumns) {
                    spec.applyColumn(item, column, dini::Value::null(), false);
                }
                for (const auto &column : spec.linkColumns) {
                    spec.applyColumn(item, column, dini::Value::null(), false);
                }
            };
            const auto setValue = [](dini::ItemSnapshot &snapshot, const dini::ColumnHandle &column, const dini::Value &value) {
                for (auto &entry : snapshot.values) {
                    if (entry.column == column) {
                        entry.value = value;
                        return;
                    }
                }
                snapshot.values.push_back({.column = column, .value = value});
            };
            const auto aboutTo = [](Owner *owner, const OwnerChanges &changes, bool individual) {
                changes.removed.notify(&Owner::itemsAboutToRemove, owner);
                changes.inserted.notify(&Owner::itemsAboutToInsert, owner);
                if (individual) {
                    changes.removed.notifyEach(&Owner::itemAboutToRemove, owner);
                    changes.inserted.notifyEach(&Owner::itemAboutToInsert, owner);
                }
            };
            const auto completed = [](Owner *owner, const OwnerChanges &changes) {
                ColumnNotificationScope::notify(owner, [changes](Owner *target) {
                    changes.removed.notify(&Owner::itemsRemoved, target);
                    changes.inserted.notify(&Owner::itemsInserted, target);
                    changes.removed.notifyEach(&Owner::itemRemoved, target);
                    changes.inserted.notifyEach(&Owner::itemInserted, target);
                });
            };
            const auto addMembership = [](std::map<Owner *, OwnerChanges> &owners, Object *item,
                                          const Placement &oldPlacement, const Placement &newPlacement) {
                if (oldPlacement == newPlacement) {
                    return;
                }
                if (oldPlacement.owner) {
                    owners[oldPlacement.owner].removed.append(item, newPlacement.owner, oldPlacement.key);
                }
                if (newPlacement.owner) {
                    owners[newPlacement.owner].inserted.append(item, oldPlacement.owner, newPlacement.key);
                }
            };

            const auto process = [spec, placement, containsColumn, setValue, aboutTo, completed, addMembership](
                                     ModelPrivate &model, const std::vector<dini::ColumnUpdatedChange> &changes) {
                const auto notifyUpdates = [&] {
                    notifyUpdatedItems<Object, Owner>(spec, model, changes, [&](const dini::ColumnHandle &column) {
                        return containsColumn(spec.membershipColumns, column) || containsColumn(spec.linkColumns, column);
                    });
                };
                if (std::none_of(changes.begin(), changes.end(), [&](const auto &change) {
                        return containsColumn(spec.membershipColumns, change.column) || containsColumn(spec.orderColumns, change.column);
                    })) {
                    for (const auto &change : changes) {
                        if (auto *item = spec.find(model, handleFromId(change.itemId))) {
                            spec.applyColumn(item, change.column, change.newValue, true);
                        }
                    }
                    notifyUpdates();
                    return;
                }

                std::vector<UpdateGroup> groups;
                std::unordered_map<dini::ItemId, std::size_t> indexes;
                for (const auto &change : changes) {
                    auto it = indexes.find(change.itemId);
                    if (it == indexes.end()) {
                        const auto *snapshot = currentEventSnapshot(model, change.itemId);
                        if (!snapshot && !getModelEngine(model)->contains(change.itemId)) {
                            continue;
                        }
                        auto finalSnapshot = snapshot ? *snapshot : getModelEngine(model)->read(change.itemId);
                        it = indexes.emplace(change.itemId, groups.size()).first;
                        groups.push_back({change.itemId, finalSnapshot, std::move(finalSnapshot)});
                    }
                    auto &group = groups[it->second];
                    if (!containsColumn(group.columns, change.column)) {
                        group.columns.push_back(change.column);
                        setValue(group.oldSnapshot, change.column, change.oldValue);
                    }
                    setValue(group.newSnapshot, change.column, change.newValue);
                    group.placement |= containsColumn(spec.membershipColumns, change.column);
                    group.order |= containsColumn(spec.orderColumns, change.column);
                }

                const auto processGroups = [&](std::span<const UpdateGroup> updates, bool coalesced) {
                    std::map<Owner *, OwnerChanges> owners;
                    std::vector<Owner *> ownerOrder;
                    const auto addOwner = [&](Owner *owner) {
                        if (owner && owners.try_emplace(owner).second) {
                            ownerOrder.push_back(owner);
                        }
                    };
                    for (const auto &group : updates) {
                        if (!group.placement && !group.order) {
                            continue;
                        }
                        const auto oldPlacement = placement(model, group.oldSnapshot);
                        const auto newPlacement = placement(model, group.newSnapshot);
                        addOwner(oldPlacement.owner);
                        addOwner(newPlacement.owner);
                        if (auto *item = spec.find(model, handleFromId(group.itemId)); item && group.placement) {
                            addMembership(owners, item, oldPlacement, newPlacement);
                        }
                    }
                    for (auto *owner : ownerOrder) {
                        aboutTo(owner, owners.at(owner), !coalesced);
                    }
                    for (const auto &group : updates) {
                        if (auto *item = spec.find(model, handleFromId(group.itemId))) {
                            spec.sync(item, group.newSnapshot, true);
                        }
                    }
                    for (auto *owner : ownerOrder) {
                        spec.refreshOwner(owner, true);
                    }
                    for (auto *owner : ownerOrder) {
                        completed(owner, owners.at(owner));
                    }
                };
                const bool coalesced = ColumnNotificationScope::isActive();
                if (coalesced || std::none_of(groups.begin(), groups.end(), [](const auto &group) { return group.placement; })) {
                    processGroups(groups, coalesced);
                } else {
                    for (const auto &group : groups) {
                        processGroups(std::span(&group, 1), false);
                    }
                }
                notifyUpdates();
            };

            return TableBinding {
                .table = spec.table,
                .itemInserted = [spec, placement, prepareInsertion, aboutTo, completed](ModelPrivate &model, const dini::ItemInsertedChange &change) {
                    auto *item = spec.ensure(model, change.item);
                    const auto destination = placement(model, change.item);
                    if (!item || !destination.owner) {
                        return;
                    }
                    prepareInsertion(item);
                    OwnerChanges changes;
                    changes.inserted.append(item, nullptr, destination.key);
                    aboutTo(destination.owner, changes, true);
                    spec.sync(item, change.item, true);
                    spec.refreshOwner(destination.owner, true);
                    completed(destination.owner, changes);
                },
                .itemRemoved = [spec, placement, aboutTo, completed](ModelPrivate &model, const dini::ItemSnapshot &snapshot, bool) {
                    auto *item = spec.ensure(model, snapshot);
                    if (!item) {
                        return;
                    }
                    const auto source = placement(model, snapshot);
                    const bool grouped = GroupedRemovalScope::isActive();
                    OwnerChanges changes;
                    changes.removed.append(item, nullptr, source.key);
                    if (source.owner) {
                        if (grouped) {
                            changes.removed.notifyEach(&Owner::itemAboutToRemove, source.owner);
                        } else {
                            aboutTo(source.owner, changes, true);
                        }
                    }
                    spec.setOwner(item, nullptr, true);
                    spec.removeObject(model, handleFromId(snapshot.id));
                    if (source.owner && GroupedRemovalScope::needsRefresh(source.owner)) {
                        spec.refreshOwner(source.owner, true);
                    }
                    if (source.owner) {
                        if (grouped) {
                            changes.removed.notifyEach(&Owner::itemRemoved, source.owner);
                        } else {
                            completed(source.owner, changes);
                        }
                    }
                    item->deleteLater();
                },
                .columnUpdated = [process](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                    process(model, {change});
                },
                .columnUpdates = process,
                .computedColumnUpdated = [process](ModelPrivate &model, const dini::ComputedColumnUpdatedChange &change) {
                    process(model, {{.itemId = change.itemId, .column = change.column, .oldValue = change.oldValue, .newValue = change.newValue}});
                },
                .prepareGroupedRemoval = [spec, aboutTo](ModelPrivate &model, const std::vector<const dini::ItemSnapshot *> &snapshots,
                                                                   std::vector<std::function<void()>> &completion) {
                    std::map<Owner *, OwnerChanges> owners;
                    for (const auto *snapshot : snapshots) {
                        if (auto *item = spec.find(model, handleFromId(snapshot->id))) {
                            if (auto *owner = spec.ownerForObject(item)) {
                                owners[owner].removed.append(item, nullptr, spec.keyForSnapshot ? spec.keyForSnapshot(*snapshot) : QString());
                            }
                        }
                    }
                    for (const auto &[owner, changes] : owners) {
                        aboutTo(owner, changes, false);
                        completion.emplace_back([owner = QPointer<Owner>(owner), changes] {
                            if (owner) {
                                changes.removed.notify(&Owner::itemsRemoved, owner.data());
                            }
                        });
                    }
                },
                .groupedInsertions = [spec, placement, prepareInsertion, aboutTo, completed](ModelPrivate &model, const std::vector<const dini::ItemSnapshot *> &snapshots) {
                    std::map<Owner *, OwnerChanges> owners;
                    std::vector<std::pair<Object *, const dini::ItemSnapshot *>> attached;
                    for (const auto *snapshot : snapshots) {
                        if (auto *item = spec.ensure(model, *snapshot)) {
                            const auto destination = placement(model, *snapshot);
                            if (destination.owner) {
                                prepareInsertion(item);
                                owners[destination.owner].inserted.append(item, nullptr, destination.key);
                                attached.emplace_back(item, snapshot);
                            }
                        }
                    }
                    for (const auto &[owner, changes] : owners) {
                        aboutTo(owner, changes, false);
                    }
                    for (const auto &[item, snapshot] : attached) {
                        spec.sync(item, *snapshot, true);
                    }
                    for (const auto &[owner, changes] : owners) {
                        spec.refreshOwner(owner, true);
                        completed(owner, changes);
                    }
                },
            };
        }

        template <typename Object, typename Owner>
        struct IndexedListBindingSpec {
            dini::ListHandle list;
            dini::ColumnHandle associationColumn;

            std::function<Object *(ModelPrivate &, const dini::ItemSnapshot &)> ensure;
            std::function<Object *(ModelPrivate &, Handle)> find;
            std::function<void(ModelPrivate &, Handle)> removeObject;
            std::function<void(Object *, const dini::ItemSnapshot &, bool)> sync;
            std::function<bool(Object *, const dini::ColumnHandle &, const dini::Value &, bool)> applyColumn;

            std::function<Owner *(ModelPrivate &, const dini::Value &)> ownerForAssociationValue;
            std::function<Owner *(ModelPrivate &, const dini::ItemSnapshot &)> ownerForSnapshot;
            std::function<void(Object *, Owner *, bool)> setOwner;
            std::function<void(Owner *, bool, bool)> refreshOwner;

            std::function<Owner *(Object *)> ownerForObject;
        };

        template <typename Object, typename Owner>
        ListBinding makeIndexedListBinding(IndexedListBindingSpec<Object, Owner> spec) {
            const auto notifyUpdates = [spec](ModelPrivate &model, const std::vector<dini::ColumnUpdatedChange> &changes) {
                notifyUpdatedItems<Object, Owner>(spec, model, changes, [&](const dini::ColumnHandle &column) {
                    return column == spec.associationColumn;
                });
            };
            const auto processColumnUpdate = [spec](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                auto *item = spec.find(model, handleFromId(change.itemId));
                if (change.column != spec.associationColumn) {
                    if (item) {
                        spec.applyColumn(item, change.column, change.newValue, true);
                    }
                    return;
                }

                auto *oldOwner = spec.ownerForAssociationValue(model, change.oldValue);
                auto *newOwner = spec.ownerForAssociationValue(model, change.newValue);
                if (!item) {
                    if (spec.refreshOwner) {
                        refreshUniqueOwner(oldOwner, newOwner, [spec](Owner *owner, bool notify) {
                            spec.refreshOwner(owner, notify, true);
                        }, true);
                    }
                    return;
                }

                const int oldIndex = static_cast<int>(change.oldListIndex.value_or(0));
                const int newIndex = static_cast<int>(change.associationOptions.targetIndex.value_or(0));
                if (oldOwner) {
                    emitMembership(&Owner::itemsAboutToRemove, oldOwner, QList<Object *>{item}, QList<Owner *>{newOwner}, oldIndex);
                    emitMembership(&Owner::itemAboutToRemove, oldOwner, item, newOwner, oldIndex);
                }
                if (newOwner) {
                    emitMembership(&Owner::itemsAboutToInsert, newOwner, QList<Object *>{item}, QList<Owner *>{oldOwner}, newIndex);
                    emitMembership(&Owner::itemAboutToInsert, newOwner, item, oldOwner, newIndex);
                }

                spec.applyColumn(item, change.column, change.newValue, true);
                refreshUniqueOwner(oldOwner, newOwner, [spec](Owner *owner, bool notify) {
                    spec.refreshOwner(owner, notify, true);
                }, true);

                if (oldOwner) {
                    emitMembership(&Owner::itemRemoved, oldOwner, item, newOwner, oldIndex);
                    emitMembership(&Owner::itemsRemoved, oldOwner, QList<Object *>{item}, QList<Owner *>{newOwner}, oldIndex);
                }
                if (newOwner) {
                    emitMembership(&Owner::itemInserted, newOwner, item, oldOwner, newIndex);
                    emitMembership(&Owner::itemsInserted, newOwner, QList<Object *>{item}, QList<Owner *>{oldOwner}, newIndex);
                }
            };
            return ListBinding {
                .list = spec.list,
                .itemInserted = [spec](ModelPrivate &model, const dini::ItemInsertedChange &change) {
                    if (auto *item = spec.ensure(model, change.item)) {
                        spec.sync(item, change.item, true);
                    }
                },
                .itemRemoved = [spec](ModelPrivate &model, const dini::ItemSnapshot &snapshot, bool) {
                    auto *item = spec.ensure(model, snapshot);
                    if (!item) {
                        return;
                    }
                    auto *owner = spec.ownerForSnapshot(model, snapshot);
                    const auto index = GroupedRemovalScope::listRemovalIndex(owner, static_cast<int>(snapshot.listIndex.value_or(0)));
                    const bool grouped = GroupedRemovalScope::isListGroup(owner);
                    if (owner && !grouped) {
                        emitMembership(&Owner::itemsAboutToRemove, owner, QList<Object *>{item}, QList<Owner *>{nullptr}, index);
                    }
                    if (owner) {
                        emitMembership(&Owner::itemAboutToRemove, owner, item, static_cast<Owner *>(nullptr), index);
                    }
                    spec.setOwner(item, nullptr, true);
                    spec.removeObject(model, handleFromId(snapshot.id));
                    if (owner && (!grouped || GroupedRemovalScope::needsRefresh(owner))) {
                        spec.refreshOwner(owner, true, true);
                    }
                    if (owner) {
                        emitMembership(&Owner::itemRemoved, owner, item, static_cast<Owner *>(nullptr), index);
                    }
                    if (owner && !grouped) {
                        emitMembership(&Owner::itemsRemoved, owner, QList<Object *>{item}, QList<Owner *>{nullptr}, index);
                    }
                    item->deleteLater();
                },
                .listInserted = [spec](ModelPrivate &model, const dini::ListInsertedChange &change) {
                    auto *owner = spec.ownerForAssociationValue(model, change.associationValue);
                    auto *item = spec.ensure(model, change.item);
                    if (!owner || !item) {
                        return;
                    }
                    const auto index = static_cast<int>(change.index);
                    emitMembership(&Owner::itemsAboutToInsert, owner, QList<Object *>{item}, QList<Owner *>{nullptr}, index);
                    emitMembership(&Owner::itemAboutToInsert, owner, item, static_cast<Owner *>(nullptr), index);
                    spec.sync(item, change.item, true);
                    spec.refreshOwner(owner, true, true);
                    emitMembership(&Owner::itemInserted, owner, item, static_cast<Owner *>(nullptr), index);
                    emitMembership(&Owner::itemsInserted, owner, QList<Object *>{item}, QList<Owner *>{nullptr}, index);
                },
                .listRemoved = [spec](ModelPrivate &model, const dini::ListRemovedChange &change) {
                    auto *owner = spec.ownerForAssociationValue(model, change.associationValue);
                    auto *item = spec.ensure(model, change.item);
                    if (!item) {
                        return;
                    }
                    const auto index = static_cast<int>(change.index);
                    if (owner) {
                        emitMembership(&Owner::itemsAboutToRemove, owner, QList<Object *>{item}, QList<Owner *>{nullptr}, index);
                    }
                    if (owner) {
                        emitMembership(&Owner::itemAboutToRemove, owner, item, static_cast<Owner *>(nullptr), index);
                    }
                    spec.setOwner(item, nullptr, true);
                    spec.removeObject(model, handleFromId(change.item.id));
                    if (owner) {
                        spec.refreshOwner(owner, true, true);
                    }
                    if (owner) {
                        emitMembership(&Owner::itemRemoved, owner, item, static_cast<Owner *>(nullptr), index);
                    }
                    if (owner) {
                        emitMembership(&Owner::itemsRemoved, owner, QList<Object *>{item}, QList<Owner *>{nullptr}, index);
                    }
                    item->deleteLater();
                },
                .columnUpdated = [processColumnUpdate, notifyUpdates](ModelPrivate &model, const dini::ColumnUpdatedChange &change) {
                    processColumnUpdate(model, change);
                    notifyUpdates(model, {change});
                },
                .computedColumnUpdated = [processColumnUpdate, notifyUpdates](ModelPrivate &model, const dini::ComputedColumnUpdatedChange &change) {
                    const dini::ColumnUpdatedChange update {.itemId = change.itemId, .column = change.column,
                        .oldValue = change.oldValue, .newValue = change.newValue};
                    processColumnUpdate(model, update);
                    notifyUpdates(model, {update});
                },
                .listRotated = [spec](ModelPrivate &model, const dini::ListRotatedChange &change) {
                    auto *owner = spec.ownerForAssociationValue(model, change.associationValue);
                    if (!owner) {
                        return;
                    }
                    const auto normalized = change.rotation.count == 0 ? 0 : ((change.rotation.offset % static_cast<std::ptrdiff_t>(change.rotation.count)) + static_cast<std::ptrdiff_t>(change.rotation.count)) % static_cast<std::ptrdiff_t>(change.rotation.count);
                    const auto left = static_cast<int>(change.rotation.startIndex);
                    const auto middle = static_cast<int>(change.rotation.startIndex + static_cast<std::size_t>(normalized));
                    const auto right = static_cast<int>(change.rotation.startIndex + change.rotation.count);
                    emit owner->aboutToRotate(left, middle, right);
                    spec.refreshOwner(owner, true, true);
                    emit owner->rotated(left, middle, right);
                },
                .columnUpdates = [spec, processColumnUpdate, notifyUpdates](ModelPrivate &model, const std::vector<dini::ColumnUpdatedChange> &changes) {
                    struct Membership {
                        const dini::ColumnUpdatedChange *change;
                        Object *item;
                        int index;
                    };
                    std::vector<Membership> members;
                    Owner *owner = nullptr;
                    bool attaching = false;
                    bool compatible = ColumnNotificationScope::isActive();
                    for (const auto &change : changes) {
                        if (change.column != spec.associationColumn) continue;
                        auto *oldOwner = spec.ownerForAssociationValue(model, change.oldValue);
                        auto *newOwner = spec.ownerForAssociationValue(model, change.newValue);
                        auto *item = spec.find(model, handleFromId(change.itemId));
                        if (!item || (oldOwner == nullptr) == (newOwner == nullptr)) {
                            compatible = false;
                            break;
                        }
                        auto *currentOwner = newOwner ? newOwner : oldOwner;
                        if (owner && (owner != currentOwner || attaching != bool(newOwner))) {
                            compatible = false;
                            break;
                        }
                        owner = currentOwner;
                        attaching = newOwner != nullptr;
                        const auto index = attaching ? change.associationOptions.targetIndex.value_or(0) : change.oldListIndex.value_or(0);
                        members.push_back({&change, item, static_cast<int>(index)});
                    }
                    bool descending = false;
                    if (compatible && members.size() > 1) {
                        descending = !attaching && members[1].index < members[0].index;
                        for (std::size_t i = 1; i < members.size(); ++i) {
                            const auto difference = members[i].index - members[i - 1].index;
                            if (difference != (attaching ? 1 : descending ? -1 : 0)) {
                                compatible = false;
                                break;
                            }
                        }
                    }
                    if (!compatible || members.empty()) {
                        for (const auto &change : changes) processColumnUpdate(model, change);
                        notifyUpdates(model, changes);
                        return;
                    }
                    QList<Object *> items;
                    items.reserve(static_cast<qsizetype>(members.size()));
                    for (const auto &member : members) items.append(member.item);
                    if (descending) std::reverse(items.begin(), items.end());
                    const auto start = descending ? members.back().index : members.front().index;
                    const QList<Owner *> otherOwners(items.size(), nullptr);
                    const auto aboutTo = attaching ? &Owner::itemsAboutToInsert : &Owner::itemsAboutToRemove;
                    emitMembership(aboutTo, owner, items, otherOwners, start);
                    for (const auto &change : changes) {
                        if (change.column != spec.associationColumn) processColumnUpdate(model, change);
                    }
                    for (const auto &member : members) spec.applyColumn(member.item, member.change->column, member.change->newValue, true);
                    if (spec.refreshOwner) spec.refreshOwner(owner, true, true);
                    const auto completion = attaching ? &Owner::itemsInserted : &Owner::itemsRemoved;
                    ColumnNotificationScope::notify(owner, [completion, start, items, otherOwners](Owner *target) {
                        emitMembership(completion, target, items, otherOwners, start);
                    });
                    for (const auto &member : members) {
                        const auto notification = attaching ? &Owner::itemInserted : &Owner::itemRemoved;
                        ColumnNotificationScope::notify(owner, [notification, index = member.index,
                                item = QPointer<Object>(member.item)](Owner *target) {
                            if (item) {
                                emitMembership(notification, target, item.data(), static_cast<Owner *>(nullptr), index);
                            }
                        });
                    }
                    notifyUpdates(model, changes);
                },
                .prepareGroupedRemoval = [spec](ModelPrivate &model, const std::vector<const dini::ItemSnapshot *> &snapshots,
                                                 std::vector<std::function<void()>> &completion) {
                    std::map<Owner *, std::vector<std::pair<int, Object *>>> groups;
                    for (const auto *snapshot : snapshots) {
                        if (!snapshot->listIndex) continue;
                        auto *owner = spec.ownerForSnapshot(model, *snapshot);
                        auto *item = spec.find(model, handleFromId(snapshot->id));
                        if (owner && item) groups[owner].emplace_back(static_cast<int>(*snapshot->listIndex), item);
                    }
                    for (auto &[owner, entries] : groups) {
                        std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
                        if (entries.size() < 2 || entries.back().first - entries.front().first != static_cast<int>(entries.size() - 1)) continue;
                        QList<Object *> items;
                        for (const auto &[index, item] : entries) items.append(item);
                        const auto start = entries.front().first;
                        GroupedRemovalScope::registerListGroup(owner);
                        const QList<Owner *> otherOwners(items.size(), nullptr);
                        emitMembership(&Owner::itemsAboutToRemove, owner, items, otherOwners, start);
                        completion.emplace_back([owner = QPointer<Owner>(owner), items, otherOwners, start] {
                            if (owner) emitMembership(&Owner::itemsRemoved, owner.data(), items, otherOwners, start);
                        });
                    }
                },
            };
        }

        template <typename Factory>
        TableBinding makePolymorphicTableBinding(Factory factory) {
            return factory();
        }

        template <typename Factory>
        ListBinding makePolymorphicListBinding(Factory factory) {
            return factory();
        }

        const TableBinding &modelTableBinding();
        const TableBinding &anchorNodeTableBinding();
        const TableBinding &labelTableBinding();
        const TableBinding &keySignatureTableBinding();
        const TableBinding &tempoTableBinding();
        const TableBinding &timeSignatureTableBinding();
        const TableBinding &clipTableBinding();
        const TableBinding &dynamicMixingAnchorTableBinding();
        const TableBinding &noteTableBinding();
        const TableBinding &parameterTableBinding();
        const TableBinding &phonemeTableBinding();
        const TableBinding &sourcesTableBinding();
        const ListBinding &trackListBinding();
        const TableBinding &freeValueRelationTableBinding();
        const ListBinding &singerListBinding();
        const TableBinding &vibratoPointRelationTableBinding();
        const ListBinding &audioDSPListBinding();

        void syncAudioDSPColumns(AudioDSP *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyAudioDSPColumn(AudioDSP *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncAnchorNodeColumns(AnchorNode *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyAnchorNodeColumn(AnchorNode *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncAudioClipColumns(AudioClip *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyAudioClipColumn(AudioClip *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncSingingClipColumns(SingingClip *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applySingingClipColumn(SingingClip *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncClipColumns(Clip *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyClipColumn(Clip *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncDynamicMixingAnchorColumns(DynamicMixingAnchor *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyDynamicMixingAnchorColumn(DynamicMixingAnchor *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncLabelColumns(Label *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyLabelColumn(Label *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncNoteColumns(Note *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyNoteColumn(Note *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncParameterColumns(Parameter *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyParameterColumn(Parameter *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncPhonemeColumns(Phoneme *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyPhonemeColumn(Phoneme *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncSingerColumns(Singer *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applySingerColumn(Singer *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncSourcesColumns(Sources *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applySourcesColumn(Sources *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncKeySignatureColumns(KeySignature *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyKeySignatureColumn(KeySignature *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncTempoColumns(Tempo *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyTempoColumn(Tempo *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncTimeSignatureColumns(TimeSignature *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyTimeSignatureColumn(TimeSignature *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);
        void syncTrackColumns(Track *item, const dini::ItemSnapshot &snapshot, bool notify);
        bool applyTrackColumn(Track *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify);

        const OrderSpec &labelOrderSpec();
        const OrderSpec &anchorNodeOrderSpec();
        const OrderSpec &keySignatureOrderSpec();
        const OrderSpec &tempoOrderSpec();
        const OrderSpec &timeSignatureOrderSpec();
        const OrderSpec &clipOrderSpec();
        const OrderSpec &dynamicMixingAnchorOrderSpec();
        const OrderSpec &noteOrderSpec();
        const OrderSpec &phonemeOrderSpec();

    }

}

#endif // DSPXMODEL_ORMBINDING_P_H
