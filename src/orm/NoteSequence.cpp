#include "NoteSequence.h"
#include "NoteSequence_p.h"

#include <array>

#include <algorithm>
#include <cstdint>
#include <utility>

#include <dini/engine.h>
#include <dini/transaction.h>
#include <opendspx/singingclip.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/SingingClip.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/Note_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        QList<Note *> notesFromView(ModelPrivate *model, const dini::View &view) {
            QList<Note *> result;
            for (const auto &snapshot : view.toVector()) {
                if (auto *item = model->ensure<Note>(snapshot)) {
                    result.append(item);
                }
            }
            return result;
        }

    }

    NoteSequencePrivate::NoteSequencePrivate(NoteSequence *q, SingingClip *singingClip) : q_ptr(q), singingClip(singingClip), jsIterable(new JSIterable(q, JSIterable::Sequence)) {
    }

    void NoteSequencePrivate::refresh(bool notify) {
        Q_Q(NoteSequence);
        auto *modelData = ModelPrivate::get(singingClip->model());
        const auto group = modelData->engine->orderedGroup(Schema::noteOrderIndex(),
                                                          std::array {orm::valueFromHandle(singingClip->handle())});
        const auto newSize = static_cast<int>(group.count);
        auto *newFirst = modelData->ensure<Note>(orm::handleFromId(group.first));
        auto *newLast = modelData->ensure<Note>(orm::handleFromId(group.last));

        const bool sizeChanged = size != newSize;
        const bool firstChanged = first != newFirst;
        const bool lastChanged = last != newLast;
        size = newSize;
        first = newFirst;
        last = newLast;

        if (!notify) {
            return;
        }
        if (sizeChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->sizeChanged(sequence->size()); });
        }
        if (firstChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->firstItemChanged(sequence->firstItem()); });
        }
        if (lastChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->lastItemChanged(sequence->lastItem()); });
        }
    }

    NoteSequence::NoteSequence(SingingClip *singingClip) : QObject(singingClip), d_ptr(new NoteSequencePrivate(this, singingClip)) {
    }

    NoteSequence::~NoteSequence() = default;

    int NoteSequence::size() const {
        Q_D(const NoteSequence);
        return d->size;
    }

    Note *NoteSequence::firstItem() const {
        Q_D(const NoteSequence);
        return d->first;
    }

    Note *NoteSequence::lastItem() const {
        Q_D(const NoteSequence);
        return d->last;
    }

    QList<Note *> NoteSequence::slice(int position, int length) const {
        if (position < 0 || length <= 0) {
            return {};
        }
        const auto queryEnd = static_cast<std::int64_t>(position) + static_cast<std::int64_t>(length);
        auto *modelData = ModelPrivate::get(singingClip()->model());
        auto filter = dini::FilterExpression::all({
            orm::parentFilter(Schema::noteParent(), singingClip()->handle()),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::notePositionColumn()),
                                                dini::ComparisonOperator::Less,
                                                dini::Value(queryEnd))),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::noteEndColumn()),
                                                dini::ComparisonOperator::Greater,
                                                dini::Value(static_cast<std::int64_t>(position)))),
        });
        const auto view = modelData->engine->query(Schema::noteTable(), {
            .filter = std::move(filter),
            .sortKeys = orm::sortKeys(orm::noteOrderSpec()),
        });
        return notesFromView(modelData, view);
    }

    bool NoteSequence::contains(Note *item) const {
        return item && item->noteSequence() == this;
    }

    bool NoteSequence::insertItem(Note *item) {
        auto *model = ModelPrivate::get(singingClip()->model());
        if (auto *transaction = model->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && item && item->model() == singingClip()->model()) {
            transaction->updateAssociation(orm::idFromHandle(item->handle()), Schema::noteParent().column(),
                                           dini::Value::null(), orm::valueFromHandle(singingClip()->handle()));
            return true;
        }
        if (ModelPrivate::get(singingClip()->model())->deferMutation(this, &NoteSequence::insertItem, item)) {
            return true;
        }
        if (!item || item->noteSequence()) {
            return false;
        }
        ModelPrivate::get(singingClip()->model())->update(item->handle(), Schema::noteParent().column(), orm::valueFromHandle(singingClip()->handle()));
        return true;
    }

    bool NoteSequence::removeItem(Note *item) {
        auto *model = ModelPrivate::get(singingClip()->model());
        if (auto *transaction = model->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && item && item->model() == singingClip()->model()) {
            transaction->updateAssociation(orm::idFromHandle(item->handle()), Schema::noteParent().column(),
                                           orm::valueFromHandle(singingClip()->handle()), dini::Value::null());
            return true;
        }
        if (ModelPrivate::get(singingClip()->model())->deferMutation(this, &NoteSequence::removeItem, item)) {
            return true;
        }
        if (!contains(item)) {
            return false;
        }
        ModelPrivate::get(singingClip()->model())->update(item->handle(), Schema::noteParent().column(), dini::Value::null());
        return true;
    }

    bool NoteSequence::moveItem(Note *item, NoteSequence *sequence) {
        auto *model = ModelPrivate::get(singingClip()->model());
        if (auto *transaction = model->recordingTransaction(); transaction &&
            transaction->batchMode() == dini::Transaction::BatchMode::Coalesced && item && sequence && sequence != this &&
            item->model() == singingClip()->model() && sequence->singingClip()->model() == singingClip()->model()) {
            transaction->updateAssociation(orm::idFromHandle(item->handle()), Schema::noteParent().column(),
                                           orm::valueFromHandle(singingClip()->handle()), orm::valueFromHandle(sequence->singingClip()->handle()));
            return true;
        }
        if (ModelPrivate::get(singingClip()->model())->deferMutation(this, &NoteSequence::moveItem, item, sequence)) {
            return true;
        }
        if (!contains(item) || !sequence || sequence->contains(item)) {
            return false;
        }
        ModelPrivate::get(singingClip()->model())->update(item->handle(), Schema::noteParent().column(), orm::valueFromHandle(sequence->singingClip()->handle()));
        return true;
    }

    SingingClip *NoteSequence::singingClip() const {
        Q_D(const NoteSequence);
        return d->singingClip;
    }

    std::vector<opendspx::Note> NoteSequence::toOpenDSPX() const {
        std::vector<opendspx::Note> result;
        for (auto note = firstItem(); note; note = note->nextItem()) {
            result.push_back(note->toOpenDSPX());
        }
        return result;
    }

    void NoteSequence::fromOpenDSPX(const std::vector<opendspx::Note> &notes) {
        if (ModelPrivate::get(singingClip()->model())->deferMutation(this, &NoteSequence::fromOpenDSPX, notes)) {
            return;
        }
        auto *modelData = ModelPrivate::get(singingClip()->model());
        const auto range = asRange();
        const QList<Note *> removed(range.begin(), range.end());
        if (!removed.isEmpty()) {
            modelData->applyMembershipGroup([&] {
                for (auto *note : removed) removeItem(note);
            });
        }
        QList<Note *> inserted;
        inserted.reserve(static_cast<qsizetype>(notes.size()));
        for (const auto &source : notes) {
            inserted.append(orm::createNoteFromOpenDSPX(singingClip()->model(), source));
        }
        if (!inserted.isEmpty()) {
            modelData->applyMembershipGroup([&] {
                for (auto *note : inserted) insertItem(note);
            });
        }
    }

}


#include "moc_NoteSequence.cpp"
