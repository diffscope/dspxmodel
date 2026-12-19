#include "ClipSequence.h"
#include "ClipSequence_p.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>

#include <dini/engine.h>
#include <dini/transaction.h>
#include <opendspx/audioclip.h>
#include <opendspx/singingclip.h>
#include <opendspx/track.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/AudioClip.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/SingingClip.h>
#include <dspxmodelORM/Track.h>
#include <dspxmodelORM/private/Clip_p.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        dini::QuerySpec orderedClipQuery(Handle trackHandle, dini::SortDirection direction = dini::SortDirection::Ascending) {
            return dini::QuerySpec {
                .filter = orm::parentFilter(Schema::clipParent(), trackHandle),
                .sortKeys = orm::sortKeys(orm::clipOrderSpec(), direction),
            };
        }

        QList<Clip *> clipsFromView(ModelPrivate *model, const dini::View &view) {
            QList<Clip *> result;
            for (const auto &snapshot : view.toVector()) {
                if (auto *item = model->ensure<Clip>(snapshot)) {
                    result.append(item);
                }
            }
            return result;
        }

    }

    ClipSequencePrivate::ClipSequencePrivate(ClipSequence *q, Track *track) : q_ptr(q), track(track), jsIterable(new JSIterable(q, JSIterable::Sequence)) {
    }

    void ClipSequencePrivate::refresh(bool notify) {
        Q_Q(ClipSequence);
        auto *modelData = ModelPrivate::get(track->model());
        const auto view = modelData->engine->query(Schema::clipTable(), orderedClipQuery(track->handle()));
        const auto newSize = static_cast<int>(view.count());
        const auto trackId = orm::idFromHandle(track->handle());
        // Child removal notifications can follow removal of the owning track in the same change set.
        const bool trackExists = modelData->engine->contains(trackId);
        const auto newAudioClipCount = trackExists ? static_cast<int>(modelData->engine->read(trackId, Schema::trackAudioClipCountColumn()).asInt64()) : 0;
        const auto newSingingClipCount = trackExists ? static_cast<int>(modelData->engine->read(trackId, Schema::trackSingingClipCountColumn()).asInt64()) : 0;
        Clip *newFirst = nullptr;
        Clip *newLast = nullptr;
        if (auto firstSnapshot = orm::firstSnapshot(view)) {
            newFirst = modelData->ensure<Clip>(*firstSnapshot);
        }
        if (newSize > 0) {
            const auto lastView = modelData->engine->query(Schema::clipTable(), orderedClipQuery(track->handle(), dini::SortDirection::Descending));
            if (auto lastSnapshot = orm::firstSnapshot(lastView)) {
                newLast = modelData->ensure<Clip>(*lastSnapshot);
            }
        }

        const bool sizeChanged = size != newSize;
        const bool audioClipCountChanged = audioClipCount != newAudioClipCount;
        const bool singingClipCountChanged = singingClipCount != newSingingClipCount;
        const bool firstChanged = first != newFirst;
        const bool lastChanged = last != newLast;
        size = newSize;
        audioClipCount = newAudioClipCount;
        singingClipCount = newSingingClipCount;
        first = newFirst;
        last = newLast;

        if (!notify) {
            return;
        }
        if (sizeChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->sizeChanged(sequence->size()); });
        }
        if (audioClipCountChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->audioClipCountChanged(sequence->audioClipCount()); });
        }
        if (singingClipCountChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->singingClipCountChanged(sequence->singingClipCount()); });
        }
        if (firstChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->firstItemChanged(sequence->firstItem()); });
        }
        if (lastChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->lastItemChanged(sequence->lastItem()); });
        }
    }

    ClipSequence::ClipSequence(Track *track) : QObject(track), d_ptr(new ClipSequencePrivate(this, track)) {
    }

    ClipSequence::~ClipSequence() = default;

    int ClipSequence::size() const {
        Q_D(const ClipSequence);
        return d->size;
    }

    int ClipSequence::audioClipCount() const {
        Q_D(const ClipSequence);
        return d->audioClipCount;
    }

    int ClipSequence::singingClipCount() const {
        Q_D(const ClipSequence);
        return d->singingClipCount;
    }

    Clip *ClipSequence::firstItem() const {
        Q_D(const ClipSequence);
        return d->first;
    }

    Clip *ClipSequence::lastItem() const {
        Q_D(const ClipSequence);
        return d->last;
    }

    QList<Clip *> ClipSequence::slice(int position, int length) const {
        if (position < 0 || length <= 0) {
            return {};
        }
        const auto queryEnd = static_cast<std::int64_t>(position) + static_cast<std::int64_t>(length);
        auto *modelData = ModelPrivate::get(track()->model());
        auto filter = dini::FilterExpression::all({
            orm::parentFilter(Schema::clipParent(), track()->handle()),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::clipPositionColumn()),
                                                dini::ComparisonOperator::Less,
                                                dini::Value(queryEnd))),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::clipEndColumn()),
                                                dini::ComparisonOperator::Greater,
                                                dini::Value(static_cast<std::int64_t>(position)))),
        });
        const auto view = modelData->engine->query(Schema::clipTable(), {
            .filter = std::move(filter),
            .sortKeys = orm::sortKeys(orm::clipOrderSpec()),
        });
        return clipsFromView(modelData, view);
    }

    bool ClipSequence::contains(Clip *item) const {
        return item && item->clipSequence() == this;
    }

    bool ClipSequence::insertItem(Clip *item) {
        auto *model = ModelPrivate::get(track()->model());
        if (auto *transaction = model->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && item && item->model() == track()->model()) {
            transaction->updateAssociation(orm::idFromHandle(item->handle()), Schema::clipParent().column(),
                                           dini::Value::null(), orm::valueFromHandle(track()->handle()));
            return true;
        }
        if (ModelPrivate::get(track()->model())->deferMutation(this, &ClipSequence::insertItem, item)) {
            return true;
        }
        if (!item || item->clipSequence()) {
            return false;
        }
        ModelPrivate::get(track()->model())->update(item->handle(), Schema::clipParent().column(), orm::valueFromHandle(track()->handle()));
        return true;
    }

    bool ClipSequence::removeItem(Clip *item) {
        auto *model = ModelPrivate::get(track()->model());
        if (auto *transaction = model->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && item && item->model() == track()->model()) {
            transaction->updateAssociation(orm::idFromHandle(item->handle()), Schema::clipParent().column(),
                                           orm::valueFromHandle(track()->handle()), dini::Value::null());
            return true;
        }
        if (ModelPrivate::get(track()->model())->deferMutation(this, &ClipSequence::removeItem, item)) {
            return true;
        }
        if (!contains(item)) {
            return false;
        }
        ModelPrivate::get(track()->model())->update(item->handle(), Schema::clipParent().column(), dini::Value::null());
        return true;
    }

    bool ClipSequence::moveItem(Clip *item, ClipSequence *sequence) {
        auto *model = ModelPrivate::get(track()->model());
        if (auto *transaction = model->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && item && sequence && sequence != this &&
            item->model() == track()->model() && sequence->track()->model() == track()->model()) {
            transaction->updateAssociation(orm::idFromHandle(item->handle()), Schema::clipParent().column(),
                                           orm::valueFromHandle(track()->handle()), orm::valueFromHandle(sequence->track()->handle()));
            return true;
        }
        if (ModelPrivate::get(track()->model())->deferMutation(this, &ClipSequence::moveItem, item, sequence)) {
            return true;
        }
        if (!contains(item) || !sequence || sequence->contains(item)) {
            return false;
        }
        ModelPrivate::get(track()->model())->update(item->handle(), Schema::clipParent().column(), orm::valueFromHandle(sequence->track()->handle()));
        return true;
    }

    std::vector<std::shared_ptr<opendspx::Clip>> ClipSequence::toOpenDSPX() const {
        std::vector<std::shared_ptr<opendspx::Clip>> result;
        for (auto clip = firstItem(); clip; clip = clip->nextItem()) {
            if (auto converted = clip->toOpenDSPX()) {
                result.push_back(std::move(converted));
            }
        }
        return result;
    }

    void ClipSequence::fromOpenDSPX(const std::vector<std::shared_ptr<opendspx::Clip>> &clips) {
        if (ModelPrivate::get(track()->model())->deferMutation(this, &ClipSequence::fromOpenDSPX, clips)) {
            return;
        }
        auto *modelData = ModelPrivate::get(track()->model());
        const auto range = asRange();
        const QList<Clip *> removed(range.begin(), range.end());
        if (!removed.isEmpty()) {
            modelData->applyMembershipGroup([&] {
                for (auto *clip : removed) removeItem(clip);
            });
        }

        QList<Clip *> inserted;
        inserted.reserve(static_cast<qsizetype>(clips.size()));
        for (const auto &source : clips) {
            if (!source) {
                continue;
            }
            switch (source->type) {
                case opendspx::Clip::Type::Audio: {
                    auto *clip = track()->model()->createAudioClip();
                    clip->fromOpenDSPX(*static_cast<const opendspx::AudioClip *>(source.get()));
                    inserted.append(clip);
                    break;
                }
                case opendspx::Clip::Type::Singing: {
                    auto *clip = track()->model()->createSingingClip();
                    clip->fromOpenDSPX(*static_cast<const opendspx::SingingClip *>(source.get()));
                    inserted.append(clip);
                    break;
                }
            }
        }
        if (!inserted.isEmpty()) {
            modelData->applyMembershipGroup([&] {
                for (auto *clip : inserted) insertItem(clip);
            });
        }
    }

    Track *ClipSequence::track() const {
        Q_D(const ClipSequence);
        return d->track;
    }

}

#include "moc_ClipSequence.cpp"
