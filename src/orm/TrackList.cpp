#include "TrackList.h"
#include "TrackList_p.h"

#include <cstddef>
#include <cstdint>

#include <dini/engine.h>
#include <dini/transaction.h>
#include <opendspx/model.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>
#include <dspxmodelORM/private/Track_p.h>

namespace dspx {

    namespace {

        dini::QuerySpec trackListQuery(Handle modelHandle) {
            return dini::QuerySpec {
                .filter = orm::parentFilter(Schema::trackParent(), modelHandle),
            };
        }

        QList<Track *> tracksFromView(ModelPrivate *model, const dini::View &view) {
            QList<Track *> result;
            for (const auto &snapshot : view.toVector()) {
                if (auto *item = model->ensure<Track>(snapshot)) {
                    result.append(item);
                }
            }
            return result;
        }

    }

    namespace orm {

        const ListBinding &trackListBinding() {
            static const ListBinding binding = makeIndexedListBinding<Track, TrackList>({
                .list = Schema::trackList(),
                .associationColumn = Schema::trackParent().column(),
                .ensure = [](ModelPrivate &model, const dini::ItemSnapshot &snapshot) { return model.ensure<Track>(snapshot); },
                .find = [](ModelPrivate &model, Handle handle) { return model.find<Track>(handle); },
                .removeObject = [](ModelPrivate &model, Handle handle) { model.trackObjects.remove(handle); },
                .sync = [](Track *item, const dini::ItemSnapshot &snapshot, bool notify) { syncTrackColumns(item, snapshot, notify); },
                .applyColumn = [](Track *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify) { return applyTrackColumn(item, column, value, notify); },
                .ownerForAssociationValue = [](ModelPrivate &model, const dini::Value &value) {
                    return model.isModelValue(value) ? model.tracks : nullptr;
                },
                .ownerForSnapshot = [](ModelPrivate &model, const dini::ItemSnapshot &snapshot) {
                    return model.isModelValue(orm::snapshotValue(snapshot, Schema::trackParent().column())) ? model.tracks : nullptr;
                },
                .setOwner = [](Track *item, TrackList *owner, bool notify) { TrackPrivate::get(item)->setTrackList(owner, notify); },
                .refreshOwner = [](TrackList *owner, bool notify, bool itemsChanged) { TrackListPrivate::get(owner)->refresh(notify, itemsChanged); },
                .ownerForObject = [](Track *item) { return item->trackList(); },
            });
            return binding;
        }

    }

    TrackListPrivate::TrackListPrivate(TrackList *q, Model *model) : q_ptr(q), model(model), jsIterable(new JSIterable(q, JSIterable::List)) {
    }

    void TrackListPrivate::refresh(bool notify, bool itemsChanged) {
        Q_Q(TrackList);
        auto *modelData = ModelPrivate::get(model);
        const auto view = modelData->engine->query(Schema::trackList(), trackListQuery(modelData->modelHandle));
        const auto newSize = static_cast<int>(view.count());
        Track *newFirst = nullptr;
        Track *newLast = nullptr;
        if (auto firstSnapshot = orm::firstSnapshot(view)) {
            newFirst = modelData->ensure<Track>(*firstSnapshot);
        }
        if (newSize > 0) {
            const auto last = view.offset(static_cast<std::size_t>(newSize - 1)).limit(1).toVector();
            if (!last.empty()) {
                newLast = modelData->ensure<Track>(last.front());
            }
        }

        const bool sizeChanged = size != newSize;
        const bool orderChanged = first != newFirst || last != newLast || itemsChanged;
        size = newSize;
        first = newFirst;
        last = newLast;

        if (!notify) {
            return;
        }
        if (sizeChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *list) { emit list->sizeChanged(list->size()); });
        }
        if (orderChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *list) { emit list->itemsChanged(); });
        }
    }

    TrackList::TrackList(Model *model) : QObject(model), d_ptr(new TrackListPrivate(this, model)) {
    }

    TrackList::~TrackList() = default;

    int TrackList::size() const {
        return TrackListPrivate::get(this)->size;
    }

    QList<Track *> TrackList::items() const {
        auto *modelData = ModelPrivate::get(model());
        return tracksFromView(modelData, modelData->engine->query(Schema::trackList(), trackListQuery(modelData->modelHandle)));
    }

    bool TrackList::contains(Track *item) const {
        return item && item->trackList() == this;
    }

    Track *TrackList::item(int index) const {
        if (index < 0) {
            return nullptr;
        }
        auto *modelData = ModelPrivate::get(model());
        const auto values = modelData->engine->query(Schema::trackList(), trackListQuery(modelData->modelHandle))
                                .offset(static_cast<std::size_t>(index))
                                .limit(1)
                                .toVector();
        if (values.empty()) {
            return nullptr;
        }
        return modelData->ensure<Track>(values.front());
    }

    bool TrackList::insertItem(int index, Track *item) {
        auto *modelData = ModelPrivate::get(model());
        if (modelData->recordListInsertion(Schema::trackList(), orm::valueFromHandle(modelData->modelHandle), index, item)) return true;
        if (ModelPrivate::get(model())->deferMutation(this, &TrackList::insertItem, index, item)) {
            return true;
        }
        if (index < 0 || !item || item->trackList()) {
            return false;
        }
        modelData->update(item->handle(), Schema::trackParent().column(), orm::valueFromHandle(modelData->modelHandle), dini::AssociationUpdateOptions {.targetIndex = static_cast<std::size_t>(index)});
        return true;
    }

    Track *TrackList::removeItem(int index) {
        auto *modelData = ModelPrivate::get(model());
        if (modelData->recordListRemoval(Schema::trackList(), orm::valueFromHandle(modelData->modelHandle), index)) return nullptr;
        if (ModelPrivate::get(model())->deferMutation(this, &TrackList::removeItem, index)) {
            return nullptr;
        }
        auto *track = item(index);
        if (!track) {
            return nullptr;
        }
        ModelPrivate::get(model())->update(track->handle(), Schema::trackParent().column(), dini::Value::null());
        return track;
    }

    bool TrackList::rotate(int leftIndex, int middleIndex, int rightIndex) {
        auto *modelData = ModelPrivate::get(model());
        if (modelData->recordListRotation(Schema::trackList(), orm::valueFromHandle(modelData->modelHandle), leftIndex, middleIndex, rightIndex)) return true;
        if (ModelPrivate::get(model())->deferMutation(this, &TrackList::rotate, leftIndex, middleIndex, rightIndex)) {
            return true;
        }
        if (leftIndex < 0 || middleIndex < leftIndex || rightIndex < middleIndex) {
            return false;
        }
        ModelPrivate::get(model())->rotate(Schema::trackList(), orm::valueFromHandle(ModelPrivate::get(model())->modelHandle), leftIndex, middleIndex, rightIndex);
        return true;
    }

    Model *TrackList::model() const {
        return TrackListPrivate::get(this)->model;
    }

    std::vector<opendspx::Track> TrackList::toOpenDSPX() const {
        std::vector<opendspx::Track> result;
        result.reserve(static_cast<std::size_t>(size()));
        for (auto track : items()) {
            result.push_back(track->toOpenDSPX());
        }
        return result;
    }

    void TrackList::fromOpenDSPX(const std::vector<opendspx::Track> &tracks) {
        if (ModelPrivate::get(model())->deferMutation(this, &TrackList::fromOpenDSPX, tracks)) {
            return;
        }
        auto *modelData = ModelPrivate::get(model());
        const auto oldSize = size();
        modelData->applyBatch([&] {
            for (int i = oldSize; i > 0; --i) removeItem(i - 1);
        });
        QList<Track *> items;
        items.reserve(static_cast<qsizetype>(tracks.size()));
        for (const auto &source : tracks) {
            auto track = model()->createTrack();
            track->fromOpenDSPX(source);
            items.append(track);
        }
        const auto start = size();
        modelData->applyBatch([&] {
            for (qsizetype i = 0; i < items.size(); ++i) insertItem(start + static_cast<int>(i), items[i]);
        });
    }

}


#include "moc_TrackList.cpp"
