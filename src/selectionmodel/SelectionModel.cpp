#include "SelectionModel.h"
#include "SelectionModel_p.h"

#include <algorithm>
#include <utility>

#include <QPointer>
#include <QScopeGuard>
#include <QScopedValueRollback>

#include <dspxmodelORM/AnchorNode.h>
#include <dspxmodelORM/AnchorNodeSequence.h>
#include <dspxmodelORM/Clip.h>
#include <dspxmodelORM/DynamicMixingAnchor.h>
#include <dspxmodelORM/DynamicMixingAnchorSequence.h>
#include <dspxmodelORM/KeySignature.h>
#include <dspxmodelORM/Label.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/NoteSequence.h>
#include <dspxmodelORM/SingingClip.h>
#include <dspxmodelORM/Tempo.h>
#include <dspxmodelORM/Track.h>
#include <dspxmodelSelectionModel/FreeParameterSelectionModel.h>
#include <dspxmodelSelectionModel/private/AnchorNodeSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/ClipSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/DynamicMixingAnchorSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/FreeParameterSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/KeySignatureSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/LabelSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/NoteSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/TempoSelectionModel_p.h>
#include <dspxmodelSelectionModel/private/TrackSelectionModel_p.h>

namespace dspx {

    template<class T>
    static void connectSignals(T *itemSelectionModel, SelectionModel *selectionModel) {
        QObject::connect(itemSelectionModel, &T::currentItemChanged, selectionModel, &SelectionModel::currentItemChanged);
        QObject::connect(itemSelectionModel, &T::selectedCountChanged, selectionModel, &SelectionModel::selectedCountChanged);
        QObject::connect(itemSelectionModel, &T::itemSelected, selectionModel, &SelectionModel::itemSelected);
    }

    void SelectionModelPrivate::updateHasSelection() {
        if (applyingSelectionCommand) {
            return;
        }
        const bool hasSelection = q_ptr->hasSelection();
        if (reportedHasSelection != hasSelection) {
            reportedHasSelection = hasSelection;
            Q_EMIT q_ptr->hasSelectionChanged();
        }
    }

    SelectionModel::SelectionModel(Model *model, QObject *parent) : QObject(parent), d_ptr(new SelectionModelPrivate) {
        Q_D(SelectionModel);
        d->q_ptr = this;
        d->model = model;
        d->anchorNodeSelectionModel = new AnchorNodeSelectionModel(this);
        connectSignals(d->anchorNodeSelectionModel, this);
        d->clipSelectionModel = new ClipSelectionModel(this);
        connectSignals(d->clipSelectionModel, this);
        d->dynamicMixingAnchorSelectionModel = new DynamicMixingAnchorSelectionModel(this);
        connectSignals(d->dynamicMixingAnchorSelectionModel, this);
        d->freeParameterSelectionModel = new FreeParameterSelectionModel(this);
        d->keySignatureSelectionModel = new KeySignatureSelectionModel(this);
        connectSignals(d->keySignatureSelectionModel, this);
        d->labelSelectionModel = new LabelSelectionModel(this);
        connectSignals(d->labelSelectionModel, this);
        d->noteSelectionModel = new NoteSelectionModel(this);
        connectSignals(d->noteSelectionModel, this);
        d->tempoSelectionModel = new TempoSelectionModel(this);
        connectSignals(d->tempoSelectionModel, this);
        d->trackSelectionModel = new TrackSelectionModel(this);
        connectSignals(d->trackSelectionModel, this);
        connect(this, &SelectionModel::selectedCountChanged, this, [d] { d->updateHasSelection(); });
    }

    SelectionModel::~SelectionModel() = default;

    Model *SelectionModel::model() const {
        Q_D(const SelectionModel);
        return d->model;
    }

    SelectionModel::SelectionType SelectionModel::selectionType() const {
        Q_D(const SelectionModel);
        return d->selectionType;
    }

    AnchorNodeSelectionModel *SelectionModel::anchorNodeSelectionModel() const {
        Q_D(const SelectionModel);
        return d->anchorNodeSelectionModel;
    }

    ClipSelectionModel *SelectionModel::clipSelectionModel() const {
        Q_D(const SelectionModel);
        return d->clipSelectionModel;
    }

    DynamicMixingAnchorSelectionModel *SelectionModel::dynamicMixingAnchorSelectionModel() const {
        Q_D(const SelectionModel);
        return d->dynamicMixingAnchorSelectionModel;
    }

    FreeParameterSelectionModel *SelectionModel::freeParameterSelectionModel() const {
        Q_D(const SelectionModel);
        return d->freeParameterSelectionModel;
    }

    KeySignatureSelectionModel *SelectionModel::keySignatureSelectionModel() const {
        Q_D(const SelectionModel);
        return d->keySignatureSelectionModel;
    }

    LabelSelectionModel *SelectionModel::labelSelectionModel() const {
        Q_D(const SelectionModel);
        return d->labelSelectionModel;
    }

    NoteSelectionModel *SelectionModel::noteSelectionModel() const {
        Q_D(const SelectionModel);
        return d->noteSelectionModel;
    }

    TempoSelectionModel *SelectionModel::tempoSelectionModel() const {
        Q_D(const SelectionModel);
        return d->tempoSelectionModel;
    }

    TrackSelectionModel *SelectionModel::trackSelectionModel() const {
        Q_D(const SelectionModel);
        return d->trackSelectionModel;
    }

    QObject *SelectionModel::currentItemSelectionModel() const {
        Q_D(const SelectionModel);
        switch (d->selectionType) {
            case ST_AnchorNode: return d->anchorNodeSelectionModel;
            case ST_Clip: return d->clipSelectionModel;
            case ST_DynamicMixingAnchor: return d->dynamicMixingAnchorSelectionModel;
            case ST_KeySignature: return d->keySignatureSelectionModel;
            case ST_Label: return d->labelSelectionModel;
            case ST_Note: return d->noteSelectionModel;
            case ST_Tempo: return d->tempoSelectionModel;
            case ST_Track: return d->trackSelectionModel;
            default: return nullptr;
        }
    }

    QObject *SelectionModel::currentItem() const {
        Q_D(const SelectionModel);
        switch (d->selectionType) {
            case ST_AnchorNode: return d->anchorNodeSelectionModel->currentItem();
            case ST_Clip: return d->clipSelectionModel->currentItem();
            case ST_DynamicMixingAnchor: return d->dynamicMixingAnchorSelectionModel->currentItem();
            case ST_KeySignature: return d->keySignatureSelectionModel->currentItem();
            case ST_Label: return d->labelSelectionModel->currentItem();
            case ST_Note: return d->noteSelectionModel->currentItem();
            case ST_Tempo: return d->tempoSelectionModel->currentItem();
            case ST_Track: return d->trackSelectionModel->currentItem();
            default: return nullptr;
        }
    }

    int SelectionModel::selectedCount() const {
        Q_D(const SelectionModel);
        switch (d->selectionType) {
            case ST_AnchorNode: return d->anchorNodeSelectionModel->selectedCount();
            case ST_Clip: return d->clipSelectionModel->selectedCount();
            case ST_DynamicMixingAnchor: return d->dynamicMixingAnchorSelectionModel->selectedCount();
            case ST_KeySignature: return d->keySignatureSelectionModel->selectedCount();
            case ST_Label: return d->labelSelectionModel->selectedCount();
            case ST_Note: return d->noteSelectionModel->selectedCount();
            case ST_Tempo: return d->tempoSelectionModel->selectedCount();
            case ST_Track: return d->trackSelectionModel->selectedCount();
            default: return 0;
        }
    }

    bool SelectionModel::hasSelection() const {
        Q_D(const SelectionModel);
        if (d->selectionType == ST_FreeParameter) {
            return d->freeParameterSelectionModel->hasSelection();
        }
        return selectedCount() > 0;
    }

    bool SelectionModel::isItemSelected(QObject *item) const {
        Q_D(const SelectionModel);
        switch (d->selectionType) {
            case ST_AnchorNode: return d->anchorNodeSelectionModel->isItemSelected(qobject_cast<AnchorNode *>(item));
            case ST_Clip: return d->clipSelectionModel->isItemSelected(qobject_cast<Clip *>(item));
            case ST_DynamicMixingAnchor: return d->dynamicMixingAnchorSelectionModel->isItemSelected(qobject_cast<DynamicMixingAnchor *>(item));
            case ST_KeySignature: return d->keySignatureSelectionModel->isItemSelected(qobject_cast<KeySignature *>(item));
            case ST_Label: return d->labelSelectionModel->isItemSelected(qobject_cast<Label *>(item));
            case ST_Note: return d->noteSelectionModel->isItemSelected(qobject_cast<Note *>(item));
            case ST_Tempo: return d->tempoSelectionModel->isItemSelected(qobject_cast<Tempo *>(item));
            case ST_Track: return d->trackSelectionModel->isItemSelected(qobject_cast<Track *>(item));
            default: return false;
        }
    }

    SelectionModel::SelectionType SelectionModel::selectionTypeFromItem(QObject *item) {
        if (qobject_cast<AnchorNode *>(item)) {
            return ST_AnchorNode;
        }
        if (qobject_cast<Clip *>(item)) {
            return ST_Clip;
        }
        if (qobject_cast<DynamicMixingAnchor *>(item)) {
            return ST_DynamicMixingAnchor;
        }
        if (qobject_cast<KeySignature *>(item)) {
            return ST_KeySignature;
        }
        if (qobject_cast<Label *>(item)) {
            return ST_Label;
        }
        if (qobject_cast<Note *>(item)) {
            return ST_Note;
        }
        if (qobject_cast<Tempo *>(item)) {
            return ST_Tempo;
        }
        if (qobject_cast<Track *>(item)) {
            return ST_Track;
        }
        return ST_None;
    }

    void SelectionModel::clearItemSelection() {
        Q_D(SelectionModel);
        switch (d->selectionType) {
            case ST_AnchorNode:
                d->anchorNodeSelectionModel->d_func()->select(nullptr, ClearPreviousSelection, nullptr);
                break;
            case ST_Clip:
                d->clipSelectionModel->d_func()->select(nullptr, ClearPreviousSelection);
                break;
            case ST_DynamicMixingAnchor:
                d->dynamicMixingAnchorSelectionModel->d_func()->select(nullptr, ClearPreviousSelection, nullptr);
                break;
            case ST_KeySignature:
                d->keySignatureSelectionModel->d_func()->select(nullptr, ClearPreviousSelection);
                break;
            case ST_Label:
                d->labelSelectionModel->d_func()->select(nullptr, ClearPreviousSelection);
                break;
            case ST_Note:
                d->noteSelectionModel->d_func()->select(nullptr, ClearPreviousSelection, nullptr);
                break;
            case ST_Tempo:
                d->tempoSelectionModel->d_func()->select(nullptr, ClearPreviousSelection);
                break;
            case ST_Track:
                d->trackSelectionModel->d_func()->select(nullptr, ClearPreviousSelection);
                break;
            default:
                break;
        }
    }

    void SelectionModel::select(QObject *item, SelectionCommand command, SelectionType emptySelectionType, QObject *containerItemHint) {
        Q_D(SelectionModel);
        auto targetSelectionType = selectionTypeFromItem(item);
        if (!item && targetSelectionType == ST_None) {
            targetSelectionType = emptySelectionType;
        }
        if (targetSelectionType == ST_FreeParameter) {
            if (command & ClearPreviousSelection) {
                setFreeParameterRange(0, 0);
            }
            return;
        }

        const auto notifyHasSelection = qScopeGuard([d] { d->updateHasSelection(); });
        const QScopedValueRollback commandGuard(d->applyingSelectionCommand, true);
        auto *oldCurrentItem = currentItem();
        bool currentItemChangedEmitted = false;
        const auto currentItemChangedConnection = QObject::connect(this, &SelectionModel::currentItemChanged, this, [&currentItemChangedEmitted]() {
            currentItemChangedEmitted = true;
        });

        auto *freeSelection = d->freeParameterSelectionModel->d_func();
        const bool clearingFreeParameter = d->selectionType == ST_FreeParameter;
        const auto previousFreeSelection = freeSelection->state;
        if (targetSelectionType != d->selectionType) {
            auto *previousItemSelectionModel = currentItemSelectionModel();
            if (clearingFreeParameter) {
                freeSelection->setContext(nullptr, {}, FreeValueDataArray::Edited);
            } else {
                clearItemSelection();
            }
            d->selectionType = targetSelectionType;
            Q_EMIT selectionTypeChanged();
            if (previousItemSelectionModel != currentItemSelectionModel()) {
                Q_EMIT currentItemSelectionModelChanged();
            }
        }

        switch (targetSelectionType) {
            case ST_AnchorNode:
                d->anchorNodeSelectionModel->d_func()->select(qobject_cast<AnchorNode *>(item),
                                                              command,
                                                              qobject_cast<AnchorNodeSequence *>(containerItemHint));
                break;
            case ST_Clip:
                d->clipSelectionModel->d_func()->select(qobject_cast<Clip *>(item), command);
                break;
            case ST_DynamicMixingAnchor:
                d->dynamicMixingAnchorSelectionModel->d_func()->select(
                    qobject_cast<DynamicMixingAnchor *>(item), command,
                    qobject_cast<DynamicMixingAnchorSequence *>(containerItemHint));
                break;
            case ST_KeySignature:
                d->keySignatureSelectionModel->d_func()->select(qobject_cast<KeySignature *>(item), command);
                break;
            case ST_Label:
                d->labelSelectionModel->d_func()->select(qobject_cast<Label *>(item), command);
                break;
            case ST_Note:
                d->noteSelectionModel->d_func()->select(qobject_cast<Note *>(item), command, qobject_cast<NoteSequence *>(containerItemHint));
                break;
            case ST_Tempo:
                d->tempoSelectionModel->d_func()->select(qobject_cast<Tempo *>(item), command);
                break;
            case ST_Track:
                d->trackSelectionModel->d_func()->select(qobject_cast<Track *>(item), command);
                break;
            default:
                break;
        }

        QObject::disconnect(currentItemChangedConnection);
        if (!currentItemChangedEmitted && oldCurrentItem != currentItem()) {
            Q_EMIT currentItemChanged();
        }
        if (clearingFreeParameter) {
            freeSelection->notifyChanges(previousFreeSelection);
        }
    }

    bool SelectionModel::setFreeParameterContext(SingingClip *clip, const QString &parameterId, FreeValueDataArray::FreeValueRole role) {
        Q_D(SelectionModel);
        auto *freeSelection = d->freeParameterSelectionModel->d_func();
        if (parameterId.isEmpty() || (role != FreeValueDataArray::Edited && role != FreeValueDataArray::Transform) ||
            !freeSelection->attachedTrack(clip)) {
            return false;
        }

        const auto notifyHasSelection = qScopeGuard([d] { d->updateHasSelection(); });
        const QScopedValueRollback commandGuard(d->applyingSelectionCommand, true);
        const bool typeChanged = d->selectionType != ST_FreeParameter;
        auto *previousItemSelectionModel = currentItemSelectionModel();
        const auto previousFreeSelection = freeSelection->state;
        QObject *previousCurrentItem = nullptr;
        if (typeChanged) {
            const QPointer<SingingClip> target(clip);
            clearItemSelection();
            if (!freeSelection->attachedTrack(target)) {
                return false;
            }
            previousCurrentItem = currentItem();
            d->selectionType = ST_FreeParameter;
        }
        freeSelection->setContext(clip, parameterId, role);
        if (typeChanged) {
            Q_EMIT selectionTypeChanged();
            if (previousItemSelectionModel) {
                Q_EMIT currentItemSelectionModelChanged();
            }
            if (previousCurrentItem) {
                Q_EMIT currentItemChanged();
            }
        }
        freeSelection->notifyChanges(previousFreeSelection);
        return true;
    }

    void SelectionModel::setFreeParameterRange(int start, int end) {
        Q_D(SelectionModel);
        if (d->selectionType != ST_FreeParameter) {
            return;
        }
        start = std::max(0, start);
        end = std::max(0, end);
        if (start > end) {
            std::swap(start, end);
        }
        auto *freeSelection = d->freeParameterSelectionModel->d_func();
        const auto previous = freeSelection->state;
        freeSelection->state.start = start;
        freeSelection->state.end = end;
        freeSelection->notifyChanges(previous);
        d->updateHasSelection();
    }

    void SelectionModel::clearFreeParameterContext() {
        if (selectionType() == ST_FreeParameter) {
            select(nullptr, ClearPreviousSelection);
        }
    }

}

#include "moc_SelectionModel.cpp"
