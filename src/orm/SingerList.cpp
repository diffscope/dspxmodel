#include "SingerList.h"
#include "SingerList_p.h"

#include <cstddef>

#include <dini/engine.h>
#include <dini/transaction.h>
#include <opendspx/singer.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/MixedSinger.h>
#include <dspxmodelORM/Singer.h>
#include <dspxmodelORM/SingleSinger.h>
#include <dspxmodelORM/Sources.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        ModelPrivate *modelFor(const SingerList *list) {
            if (auto *sources = list->sources()) {
                return ModelPrivate::get(sources->model());
            }
            if (auto *singer = list->mixedSinger()) {
                return ModelPrivate::get(singer->model());
            }
            return nullptr;
        }

        QList<Singer *> singersFromView(ModelPrivate *model, const dini::View &view) {
            QList<Singer *> result;
            for (const auto &snapshot : view.toVector()) {
                if (auto *item = model->ensure<Singer>(snapshot)) {
                    result.append(item);
                }
            }
            return result;
        }

    }

    SingerListPrivate::SingerListPrivate(SingerList *q, Sources *sources) : q_ptr(q), sources(sources), jsIterable(new JSIterable(q, JSIterable::List)) {
    }

    SingerListPrivate::SingerListPrivate(SingerList *q, MixedSinger *mixedSinger)
        : q_ptr(q), mixedSinger(mixedSinger), jsIterable(new JSIterable(q, JSIterable::List)) {
    }

    Handle SingerListPrivate::mixableHandle(bool create) const {
        auto *owner = sources ? static_cast<EntityObject *>(sources) : static_cast<EntityObject *>(mixedSinger);
        if (!owner) {
            return {};
        }
        auto *modelData = ModelPrivate::get(owner->model());
        const auto column = sources ? Schema::mixableSourcesColumn() : Schema::mixableMixedSingerColumn();
        const auto view = modelData->engine->query(Schema::mixableTable(), {
            .filter = orm::equalFilter(dini::FieldRef::column(column), orm::valueFromHandle(owner->handle())),
        });
        if (auto snapshot = orm::firstSnapshot(view)) {
            return orm::handleFromId(snapshot->id);
        }
        if (!create) {
            return {};
        }
        const auto id = modelData->requireTransaction()->insert(Schema::mixableTable(), {
            dini::ColumnValue {
                .column = Schema::mixableSourcesColumn(),
                .value = sources ? orm::valueFromHandle(owner->handle()) : dini::Value::null(),
            },
            dini::ColumnValue {
                .column = Schema::mixableMixedSingerColumn(),
                .value = mixedSinger ? orm::valueFromHandle(owner->handle()) : dini::Value::null(),
            },
        });
        return orm::handleFromId(id);
    }

    dini::Value SingerListPrivate::associationValue(bool create) const {
        return orm::valueFromHandle(mixableHandle(create));
    }

    void SingerListPrivate::refresh(bool notify, bool itemsChanged) {
        Q_Q(SingerList);
        auto *owner = sources ? static_cast<EntityObject *>(sources) : static_cast<EntityObject *>(mixedSinger);
        const auto mixable = mixableHandle(false);
        const auto newSize = (!owner || !mixable) ? 0 : static_cast<int>(ModelPrivate::get(owner->model())
                                                                             ->engine
                                                                             ->query(Schema::singerList(), {
                                                                                 .filter = orm::parentFilter(Schema::singerParent(), mixable),
                                                                             })
                                                                             .count());
        const bool sizeChanged = size != newSize;
        size = newSize;
        if (!notify) {
            return;
        }
        if (sizeChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *list) { emit list->sizeChanged(list->size()); });
        }
        if (sizeChanged || itemsChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *list) { emit list->itemsChanged(); });
        }
    }

    SingerList::SingerList(Sources *sources) : QObject(sources), d_ptr(new SingerListPrivate(this, sources)) {
    }

    SingerList::SingerList(MixedSinger *mixedSinger)
        : QObject(mixedSinger), d_ptr(new SingerListPrivate(this, mixedSinger)) {
    }

    SingerList::~SingerList() = default;

    int SingerList::size() const {
        Q_D(const SingerList);
        return d->size;
    }

    QList<Singer *> SingerList::items() const {
        Q_D(const SingerList);
        auto *owner = sources() ? static_cast<EntityObject *>(sources()) : static_cast<EntityObject *>(mixedSinger());
        const auto mixable = d->mixableHandle(false);
        if (!owner || !mixable) {
            return {};
        }
        auto *modelData = ModelPrivate::get(owner->model());
        return singersFromView(modelData, modelData->engine->query(Schema::singerList(), {
                                          .filter = orm::parentFilter(Schema::singerParent(), mixable),
                                      }));
    }

    bool SingerList::contains(Singer *item) const {
        return item && item->singerList() == this;
    }

    Singer *SingerList::item(int index) const {
        if (index < 0) {
            return nullptr;
        }
        Q_D(const SingerList);
        auto *owner = sources() ? static_cast<EntityObject *>(sources()) : static_cast<EntityObject *>(mixedSinger());
        const auto mixable = d->mixableHandle(false);
        if (!owner || !mixable) {
            return nullptr;
        }
        auto *modelData = ModelPrivate::get(owner->model());
        const auto values = modelData->engine->query(Schema::singerList(), {
                                      .filter = orm::parentFilter(Schema::singerParent(), mixable),
                                  })
                                .offset(static_cast<std::size_t>(index))
                                .limit(1)
                                .toVector();
        if (values.empty()) {
            return nullptr;
        }
        return modelData->ensure<Singer>(values.front());
    }

    bool SingerList::insertItem(int index, Singer *item) {
        if (auto *model = modelFor(this); model && model->recordingTransaction() &&
            model->recordListInsertion(Schema::singerList(), SingerListPrivate::get(this)->associationValue(false), index, item)) return true;
        if (auto *model = modelFor(this); model && model->deferMutation(this, &SingerList::insertItem, index, item)) {
            return true;
        }
        if (index < 0 || !item || item->singerList()) {
            return false;
        }
        Q_D(const SingerList);
        auto *owner = sources() ? static_cast<EntityObject *>(sources()) : static_cast<EntityObject *>(mixedSinger());
        if (!owner || item->model() != owner->model()) {
            return false;
        }
        const auto associationValue = d->associationValue(true);
        if (associationValue.isNull()) {
            return false;
        }
        ModelPrivate::get(owner->model())->update(item->handle(),
                                                  Schema::singerParent().column(),
                                                  associationValue,
                                                  dini::AssociationUpdateOptions {.targetIndex = static_cast<std::size_t>(index)});
        return true;
    }

    Singer *SingerList::removeItem(int index) {
        if (auto *model = modelFor(this); model && model->recordingTransaction() &&
            model->recordListRemoval(Schema::singerList(), SingerListPrivate::get(this)->associationValue(false), index)) return nullptr;
        if (auto *model = modelFor(this); model && model->deferMutation(this, &SingerList::removeItem, index)) {
            return nullptr;
        }
        auto *singer = item(index);
        if (!singer) {
            return nullptr;
        }
        ModelPrivate::get(singer->model())->update(singer->handle(), Schema::singerParent().column(), dini::Value::null());
        return singer;
    }

    bool SingerList::moveItem(int index, SingerList *list, int newIndex) {
        if (auto *model = modelFor(this); model && model->deferMutation(this, &SingerList::moveItem, index, list, newIndex)) {
            return true;
        }
        if (newIndex < 0 || !list) {
            return false;
        }
        auto *singer = item(index);
        if (!singer || !contains(singer) || list->contains(singer)) {
            return false;
        }
        auto *targetOwner = list->sources() ? static_cast<EntityObject *>(list->sources()) : static_cast<EntityObject *>(list->mixedSinger());
        if (!targetOwner || targetOwner->model() != singer->model()) {
            return false;
        }
        const auto associationValue = SingerListPrivate::get(list)->associationValue(true);
        if (associationValue.isNull()) {
            return false;
        }
        ModelPrivate::get(singer->model())->update(singer->handle(),
                                                   Schema::singerParent().column(),
                                                   associationValue,
                                                   dini::AssociationUpdateOptions {.targetIndex = static_cast<std::size_t>(newIndex)});
        return true;
    }

    bool SingerList::rotate(int leftIndex, int middleIndex, int rightIndex) {
        if (auto *model = modelFor(this); model && model->recordingTransaction() &&
            model->recordListRotation(Schema::singerList(), SingerListPrivate::get(this)->associationValue(false), leftIndex, middleIndex, rightIndex)) return true;
        if (auto *model = modelFor(this); model && model->deferMutation(this, &SingerList::rotate, leftIndex, middleIndex, rightIndex)) {
            return true;
        }
        if (leftIndex < 0 || middleIndex < leftIndex || rightIndex < middleIndex) {
            return false;
        }
        Q_D(const SingerList);
        auto *owner = sources() ? static_cast<EntityObject *>(sources()) : static_cast<EntityObject *>(mixedSinger());
        const auto associationValue = d->associationValue(false);
        if (!owner || associationValue.isNull()) {
            return false;
        }
        ModelPrivate::get(owner->model())->rotate(Schema::singerList(), associationValue, leftIndex, middleIndex, rightIndex);
        return true;
    }

    Sources *SingerList::sources() const {
        Q_D(const SingerList);
        return d->sources;
    }

    MixedSinger *SingerList::mixedSinger() const {
        Q_D(const SingerList);
        return d->mixedSinger;
    }

    std::vector<std::shared_ptr<opendspx::Singer>> SingerList::toOpenDSPX() const {
        std::vector<std::shared_ptr<opendspx::Singer>> result;
        const auto source = items();
        result.reserve(static_cast<std::size_t>(source.size()));
        for (auto *singer : source) {
            if (auto converted = singer->toOpenDSPX()) {
                result.push_back(std::move(converted));
            }
        }
        return result;
    }

    void SingerList::fromOpenDSPX(const std::vector<std::shared_ptr<opendspx::Singer>> &singers) {
        if (auto *model = modelFor(this); model && model->deferMutation(this, &SingerList::fromOpenDSPX, singers)) {
            return;
        }
        auto *owner = sources() ? static_cast<EntityObject *>(sources()) : static_cast<EntityObject *>(mixedSinger());
        if (!owner) {
            return;
        }
        auto *modelData = ModelPrivate::get(owner->model());
        const auto oldSize = size();
        modelData->applyBatch([&] {
            for (int i = 0; i < oldSize; ++i) removeItem(0);
        });
        QList<Singer *> items;
        for (const auto &source : singers) {
            if (!source) {
                continue;
            }
            Singer *target = nullptr;
            switch (source->type) {
                case opendspx::Singer::Type::Single:
                    target = owner->model()->createSingleSinger();
                    break;
                case opendspx::Singer::Type::Mixed:
                    target = owner->model()->createMixedSinger();
                    break;
            }
            if (!target) {
                continue;
            }
            target->fromOpenDSPX(source);
            items.append(target);
        }
        if (!items.isEmpty()) SingerListPrivate::get(this)->associationValue(true);
        const auto start = size();
        modelData->applyBatch([&] {
            for (qsizetype i = 0; i < items.size(); ++i) insertItem(start + static_cast<int>(i), items[i]);
        });
    }

}


#include "moc_SingerList.cpp"
