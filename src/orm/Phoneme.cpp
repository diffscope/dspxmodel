#include "Phoneme.h"
#include "Phoneme_p.h"

#include <cstdint>
#include <vector>

#include <dini/engine.h>
#include <opendspx/phoneme.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/PhonemeSequence.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/Note_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>
#include <dspxmodelORM/private/PhonemeSequence_p.h>

namespace dspx {

    namespace {

        std::vector<dini::ColumnValue> phonemeValuesFromOpenDSPX(const opendspx::Phoneme &phoneme,
                                                                 std::optional<dini::Value> parentValue = {}) {
            std::vector<dini::ColumnValue> values;
            values.reserve(parentValue.has_value() ? 5 : 4);
            values.push_back({.column = Schema::phonemeLanguageColumn(),
                              .value = orm::valueFromString(QString::fromStdString(phoneme.language))});
            values.push_back({.column = Schema::phonemeTokenColumn(),
                              .value = orm::valueFromString(QString::fromStdString(phoneme.token))});
            values.push_back({.column = Schema::phonemeStartColumn(),
                              .value = dini::Value(static_cast<std::int64_t>(phoneme.start))});
            values.push_back({.column = Schema::phonemeOnsetColumn(), .value = dini::Value(phoneme.onset)});
            if (parentValue.has_value()) {
                values.push_back({.column = Schema::phonemeParent().column(), .value = std::move(*parentValue)});
            }
            return values;
        }

        PhonemeSequence *phonemeOwnerFromAssociationValue(ModelPrivate &model, const dini::Value &value) {
            const auto noteHandle = orm::handleFromValue(value);
            if (!noteHandle) {
                return nullptr;
            }
            auto *note = model.ensure<Note>(noteHandle);
            return note ? note->editedPhonemes() : nullptr;
        }

        PhonemeSequence *phonemeOwnerFromSnapshot(ModelPrivate &model, const dini::ItemSnapshot &snapshot) {
            return phonemeOwnerFromAssociationValue(model, orm::snapshotValue(snapshot, Schema::phonemeParent().column()));
        }

        const std::vector<orm::ColumnBinding<Phoneme>> &phonemeColumnBindings() {
            static const std::vector<orm::ColumnBinding<Phoneme>> bindings {
                orm::stringFieldWithSignal<Phoneme, PhonemePrivate>(Schema::phonemeLanguageColumn(), &PhonemePrivate::language, &Phoneme::languageChanged),
                orm::intFieldWithSignal<Phoneme, PhonemePrivate>(Schema::phonemeStartColumn(), &PhonemePrivate::start, &Phoneme::startChanged),
                orm::stringFieldWithSignal<Phoneme, PhonemePrivate>(Schema::phonemeTokenColumn(), &PhonemePrivate::token, &Phoneme::tokenChanged),
                orm::boolFieldWithSignal<Phoneme, PhonemePrivate>(Schema::phonemeOnsetColumn(), &PhonemePrivate::onset, &Phoneme::onsetChanged),
                orm::previousNextFieldWithSignal<Phoneme, PhonemePrivate>(Schema::phonemePreviousItemColumn(), &PhonemePrivate::previousHandle, &PhonemePrivate::previous, &Phoneme::previousItemChanged),
                orm::previousNextFieldWithSignal<Phoneme, PhonemePrivate>(Schema::phonemeNextItemColumn(), &PhonemePrivate::nextHandle, &PhonemePrivate::next, &Phoneme::nextItemChanged),
            };
            return bindings;
        }

    }

    namespace orm {

        void insertPhonemesFromOpenDSPX(Note *note, const std::vector<opendspx::Phoneme> &phonemes) {
            auto *modelData = ModelPrivate::get(note->model());
            auto *transaction = modelData->requireTransaction();
            const auto parent = orm::valueFromHandle(note->handle());
            modelData->applyBatch([&] {
                for (const auto &source : phonemes) {
                    transaction->insert(Schema::phonemeTable(), phonemeValuesFromOpenDSPX(source, parent));
                }
            });
        }

        const OrderSpec &phonemeOrderSpec() {
            static const OrderSpec spec {{Schema::phonemeStartColumn()}, true};
            return spec;
        }

        const TableBinding &phonemeTableBinding() {
            static const TableBinding binding = makeAssociatedTableBinding<Phoneme, PhonemeSequence>({
                .table = Schema::phonemeTable(),
                .membershipColumns = {Schema::phonemeParent().column()},
                .orderColumns = {Schema::phonemeStartColumn()},
                .linkColumns = {Schema::phonemePreviousItemColumn(), Schema::phonemeNextItemColumn()},
                .ensure = [](ModelPrivate &model, const dini::ItemSnapshot &snapshot) { return model.ensure<Phoneme>(snapshot); },
                .find = [](ModelPrivate &model, Handle handle) { return model.find<Phoneme>(handle); },
                .removeObject = [](ModelPrivate &model, Handle handle) { model.phonemeObjects.remove(handle); },
                .sync = [](Phoneme *item, const dini::ItemSnapshot &snapshot, bool notify) { syncPhonemeColumns(item, snapshot, notify); },
                .applyColumn = [](Phoneme *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify) { return applyPhonemeColumn(item, column, value, notify); },
                .ownerForSnapshot = [](ModelPrivate &model, const dini::ItemSnapshot &snapshot) {
                    return phonemeOwnerFromSnapshot(model, snapshot);
                },
                .setOwner = [](Phoneme *item, PhonemeSequence *owner, bool notify) { PhonemePrivate::get(item)->setSequence(owner, notify); },
                .refreshOwner = [](PhonemeSequence *owner, bool notify) { PhonemeSequencePrivate::get(owner)->refresh(notify); },
                .ownerForObject = [](Phoneme *item) { return item->phonemeSequence(); },
            });
            return binding;
        }

        void syncPhonemeColumns(Phoneme *item, const dini::ItemSnapshot &snapshot, bool notify) {
            syncColumnBindings(phonemeColumnBindings(), item, snapshot, notify);
            PhonemePrivate::get(item)->setPlacement(
                orm::handleFromValue(orm::snapshotValue(snapshot, Schema::phonemeParent().column())),
                notify);
        }

        bool applyPhonemeColumn(Phoneme *item, const dini::ColumnHandle &column, const dini::Value &value, bool notify) {
            auto *d = PhonemePrivate::get(item);
            if (column == Schema::phonemeParent().column()) {
                d->setPlacement(orm::handleFromValue(value), notify);
                return true;
            }
            return applyColumnBinding(phonemeColumnBindings(), item, column, value, notify);
        }

    }

    PhonemePrivate::PhonemePrivate(Phoneme *q, Phoneme::PhonemeRole role) : q_ptr(q), role(role) {
    }

    void PhonemePrivate::setPlacement(Handle newRelation, bool notify) {
        Q_Q(Phoneme);
        auto *modelData = ModelPrivate::get(q->model());
        auto *newSequence = phonemeOwnerFromAssociationValue(*modelData, orm::valueFromHandle(newRelation));
        const bool changed = relationHandle != newRelation || sequence != newSequence;
        relationHandle = newRelation;
        sequence = newSequence;
        if (notify && changed) {
            emit q->phonemeSequenceChanged(sequence);
        }
    }

    void PhonemePrivate::setSequence(PhonemeSequence *newSequence, bool notify) {
        Q_Q(Phoneme);
        if (sequence == newSequence) {
            return;
        }
        sequence = newSequence;
        if (notify) {
            emit q->phonemeSequenceChanged(sequence);
        }
    }

    void PhonemePrivate::setPreviousItem(Phoneme *newPrevious, bool notify) {
        Q_Q(Phoneme);
        if (previous == newPrevious) {
            return;
        }
        previous = newPrevious;
        previousHandle = previous ? previous->handle() : Handle {};
        if (notify) {
            emit q->previousItemChanged(previous);
        }
    }

    void PhonemePrivate::setNextItem(Phoneme *newNext, bool notify) {
        Q_Q(Phoneme);
        if (next == newNext) {
            return;
        }
        next = newNext;
        nextHandle = next ? next->handle() : Handle {};
        if (notify) {
            emit q->nextItemChanged(next);
        }
    }

    Phoneme::Phoneme(Handle handle, Model *model, PhonemeRole role)
        : EntityObject(handle, model, ModelPrivate::get(model)->entityParent()), d_ptr(new PhonemePrivate(this, role)) {
    }

    Phoneme::~Phoneme() = default;

    Phoneme::PhonemeRole Phoneme::role() const {
        Q_D(const Phoneme);
        return d->role;
    }

    QString Phoneme::language() const {
        Q_D(const Phoneme);
        return d->language;
    }

    void Phoneme::setLanguage(const QString &language) {
        Q_D(Phoneme);
        if (d->role == Original) {
            if (ModelPrivate::get(model())->deferMutation(this, &Phoneme::setLanguage, language)) {
                return;
            }
            if (d->language == language) {
                return;
            }
            d->language = language;
            emit languageChanged(language);
            if (d->sequence) {
                emit d->sequence->itemsUpdated({this});
            }
            return;
        }
        ModelPrivate::get(model())->update(handle(), Schema::phonemeLanguageColumn(), orm::valueFromString(language));
    }

    int Phoneme::start() const {
        Q_D(const Phoneme);
        return d->start;
    }

    void Phoneme::setStart(int start) {
        Q_D(Phoneme);
        if (d->role == Original) {
            if (ModelPrivate::get(model())->deferMutation(this, &Phoneme::setStart, start)) {
                return;
            }
            if (d->start == start) {
                return;
            }
            d->start = start;
            emit startChanged(start);
            if (d->sequence) {
                emit d->sequence->itemsUpdated({this});
            }
            return;
        }
        ModelPrivate::get(model())->update(handle(), Schema::phonemeStartColumn(), dini::Value(static_cast<std::int64_t>(start)));
    }

    QString Phoneme::token() const {
        Q_D(const Phoneme);
        return d->token;
    }

    void Phoneme::setToken(const QString &token) {
        Q_D(Phoneme);
        if (d->role == Original) {
            if (ModelPrivate::get(model())->deferMutation(this, &Phoneme::setToken, token)) {
                return;
            }
            if (d->token == token) {
                return;
            }
            d->token = token;
            emit tokenChanged(token);
            if (d->sequence) {
                emit d->sequence->itemsUpdated({this});
            }
            return;
        }
        ModelPrivate::get(model())->update(handle(), Schema::phonemeTokenColumn(), orm::valueFromString(token));
    }

    bool Phoneme::onset() const {
        Q_D(const Phoneme);
        return d->onset;
    }

    void Phoneme::setOnset(bool onset) {
        Q_D(Phoneme);
        if (d->role == Original) {
            if (ModelPrivate::get(model())->deferMutation(this, &Phoneme::setOnset, onset)) {
                return;
            }
            if (d->onset == onset) {
                return;
            }
            d->onset = onset;
            emit onsetChanged(onset);
            if (d->sequence) {
                emit d->sequence->itemsUpdated({this});
            }
            return;
        }
        ModelPrivate::get(model())->update(handle(), Schema::phonemeOnsetColumn(), dini::Value(onset));
    }

    Phoneme *Phoneme::previousItem() const {
        Q_D(const Phoneme);
        if (d->role == Original) {
            return d->previous;
        }
        if (!d->previous && d->previousHandle) {
            d->previous = ModelPrivate::get(model())->ensure<Phoneme>(d->previousHandle);
        }
        return d->previous;
    }

    Phoneme *Phoneme::nextItem() const {
        Q_D(const Phoneme);
        if (d->role == Original) {
            return d->next;
        }
        if (!d->next && d->nextHandle) {
            d->next = ModelPrivate::get(model())->ensure<Phoneme>(d->nextHandle);
        }
        return d->next;
    }

    PhonemeSequence *Phoneme::phonemeSequence() const {
        Q_D(const Phoneme);
        return d->sequence;
    }

    opendspx::Phoneme Phoneme::toOpenDSPX() const {
        return opendspx::Phoneme {
            .language = language().toStdString(),
            .token = token().toStdString(),
            .start = start(),
            .onset = onset(),
        };
    }

    void Phoneme::fromOpenDSPX(const opendspx::Phoneme &phoneme) {
        if (ModelPrivate::get(model())->deferMutation(this, &Phoneme::fromOpenDSPX, phoneme)) {
            return;
        }
        if (role() == Original) {
            setLanguage(QString::fromStdString(phoneme.language));
            setToken(QString::fromStdString(phoneme.token));
            setStart(phoneme.start);
            setOnset(phoneme.onset);
            return;
        }
        ModelPrivate::get(model())->update(handle(), phonemeValuesFromOpenDSPX(phoneme));
    }

}


#include "moc_Phoneme.cpp"
