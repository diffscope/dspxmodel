#include <QtTest/QtTest>

#include "orm_test_context.h"

#include <QBuffer>
#include <QEvent>
#include <QPointer>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <type_traits>

#include <dini/errors.h>

#include <opendspx/param.h>
#include <opendspx/note.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/AnchorNode.h>
#include <dspxmodelORM/AnchorNodeSequence.h>
#include <dspxmodelORM/AudioClip.h>
#include <dspxmodelORM/ClipSequence.h>
#include <dspxmodelORM/FreeValueDataArray.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/NoteSequence.h>
#include <dspxmodelORM/Parameter.h>
#include <dspxmodelORM/ParameterMap.h>
#include <dspxmodelORM/Phoneme.h>
#include <dspxmodelORM/PhonemeSequence.h>
#include <dspxmodelORM/SingingClip.h>
#include <dspxmodelORM/SingerList.h>
#include <dspxmodelORM/SingleSinger.h>
#include <dspxmodelORM/Sources.h>
#include <dspxmodelORM/Tempo.h>
#include <dspxmodelORM/Track.h>
#include <dspxmodelORM/TrackList.h>
#include <dspxmodelORM/VibratoPointDataArray.h>

using namespace dspx;

class OrmSignalsTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void modelPropertySignals();
    void entityPropertySignals();
    void trackListSignals();
    void undoDestroyedIndexedListItemsRestoresOwnerState();
    void noteSequenceSignals();
    void destroyAttachedItemsRestoresSurvivorLinksAndCascadeOnUndo();
    void clipSequenceCountSignalsAndStorageUpdates();
    void clipSequenceCountsSurviveUndoRedoCascadeAndRestore();
    void clipSequenceCountsSurviveTrackInsertionUndoRedo();
    void clipSequenceCountsResetOnTrackInsertionRollback();
    void undoInsertedNoteDoesNotReadRemovedItem();
    void undoDataArraySpliceEmitsSingleSignal();
    void anchorImportPreservesOrderSignalsAndRecovery();
    void singletonAnchorImportsCreateUndoStep();
    void transactionBatchPreservesSignalSnapshots();
    void transactionBatchDiscardsOrmImportAndMutations();
    void failedTransactionBatchRestoresOrmState();
    void coalescedGeometryNotifiesFinalState();
    void coalescedMembershipNotifiesGroup();
    void groupedDestructionUpdatesSurvivors();
    void entityGroupsReuseSlotsAfterDeferredDeletion();
    void modelDestroysGroupedNotesAndOriginalPhonemes();
};

void OrmSignalsTest::initTestCase() {
    qRegisterMetaType<Note *>("Note*");
    qRegisterMetaType<Note *>("dspx::Note*");
    qRegisterMetaType<NoteSequence *>("NoteSequence*");
    qRegisterMetaType<NoteSequence *>("dspx::NoteSequence*");
    qRegisterMetaType<Track *>("Track*");
    qRegisterMetaType<Track *>("dspx::Track*");
    qRegisterMetaType<TrackList *>("TrackList*");
    qRegisterMetaType<TrackList *>("dspx::TrackList*");
}

void OrmSignalsTest::modelPropertySignals() {
    OrmTestContext context;

    QSignalSpy projectNameSpy(&context.model, &Model::projectNameChanged);
    QSignalSpy gainSpy(&context.model, &Model::gainChanged);
    QVERIFY(projectNameSpy.isValid());
    QVERIFY(gainSpy.isValid());

    context.withTransaction([&] {
        context.model.setProjectName(QStringLiteral("Signals"));
        context.model.setGain(0.5);
    });

    QCOMPARE(projectNameSpy.count(), 1);
    QCOMPARE(projectNameSpy.at(0).at(0).toString(), QStringLiteral("Signals"));
    QCOMPARE(gainSpy.count(), 1);
    QCOMPARE(gainSpy.at(0).at(0).toDouble(), 0.5);
}

void OrmSignalsTest::entityPropertySignals() {
    OrmTestContext context;
    Track *track = nullptr;
    Note *note = nullptr;

    context.withTransaction([&] {
        track = context.model.createTrack();
        note = context.model.createNote();
        context.verifyEntity(track);
        context.verifyEntity(note);
    });

    QSignalSpy trackNameSpy(track, &Track::nameChanged);
    QSignalSpy trackPanSpy(track, &Track::panChanged);
    QSignalSpy noteLyricSpy(note, &Note::lyricChanged);
    QSignalSpy notePositionSpy(note, &Note::positionChanged);
    QVERIFY(trackNameSpy.isValid());
    QVERIFY(trackPanSpy.isValid());
    QVERIFY(noteLyricSpy.isValid());
    QVERIFY(notePositionSpy.isValid());

    context.withTransaction([&] {
        track->setName(QStringLiteral("Signal Track"));
        track->setPan(-0.5);
        note->setLyric(QStringLiteral("mi"));
        note->setPosition(240);
    });

    QCOMPARE(trackNameSpy.count(), 1);
    QCOMPARE(trackNameSpy.at(0).at(0).toString(), QStringLiteral("Signal Track"));
    QCOMPARE(trackPanSpy.count(), 1);
    QCOMPARE(trackPanSpy.at(0).at(0).toDouble(), -0.5);
    QCOMPARE(noteLyricSpy.count(), 1);
    QCOMPARE(noteLyricSpy.at(0).at(0).toString(), QStringLiteral("mi"));
    QCOMPARE(notePositionSpy.count(), 1);
    QCOMPARE(notePositionSpy.at(0).at(0).toInt(), 240);
}

void OrmSignalsTest::trackListSignals() {
    OrmTestContext context;

    context.withTransaction([&] {
        auto *track = context.model.createTrack();
        context.verifyEntity(track);

        auto *tracks = context.model.tracks();
        QSignalSpy aboutToInsertSpy(tracks, &TrackList::itemAboutToInsert);
        QSignalSpy insertedSpy(tracks, &TrackList::itemInserted);
        QSignalSpy aboutToRemoveSpy(tracks, &TrackList::itemAboutToRemove);
        QSignalSpy removedSpy(tracks, &TrackList::itemRemoved);
        QSignalSpy itemsSpy(tracks, &TrackList::itemsChanged);
        QSignalSpy sizeSpy(tracks, &TrackList::sizeChanged);
        QVERIFY(aboutToInsertSpy.isValid());
        QVERIFY(insertedSpy.isValid());
        QVERIFY(aboutToRemoveSpy.isValid());
        QVERIFY(removedSpy.isValid());
        QVERIFY(itemsSpy.isValid());
        QVERIFY(sizeSpy.isValid());

        QVERIFY(tracks->insertItem(0, track));
        QCOMPARE(aboutToInsertSpy.count(), 1);
        QCOMPARE(insertedSpy.count(), 1);
        QCOMPARE(itemsSpy.count(), 1);
        QCOMPARE(sizeSpy.count(), 1);

        QVERIFY(tracks->removeItem(0));
        QCOMPARE(aboutToRemoveSpy.count(), 1);
        QCOMPARE(removedSpy.count(), 1);
        QCOMPARE(itemsSpy.count(), 2);
        QCOMPARE(sizeSpy.count(), 2);
    });
}

void OrmSignalsTest::undoDestroyedIndexedListItemsRestoresOwnerState() {
    OrmTestContext context;
    Track *track = nullptr;
    Sources *sources = nullptr;
    SingleSinger *singer = nullptr;

    context.withTransaction([&] {
        track = context.model.createTrack();
        sources = context.model.createSources();
        singer = context.model.createSingleSinger();
        context.verifyEntity(track);
        context.verifyEntity(sources);
        context.verifyEntity(singer);
        QVERIFY(context.model.tracks()->insertItem(0, track));
        QVERIFY(sources->singers()->insertItem(0, singer));
    });

    auto *tracks = context.model.tracks();
    auto *singers = sources->singers();
    QCOMPARE(tracks->size(), 1);
    QCOMPARE(singers->size(), 1);

    QSignalSpy trackSizeSpy(tracks, &TrackList::sizeChanged);
    QSignalSpy trackItemsSpy(tracks, &TrackList::itemsChanged);
    QSignalSpy singerSizeSpy(singers, &SingerList::sizeChanged);
    QSignalSpy singerItemsSpy(singers, &SingerList::itemsChanged);
    QVERIFY(trackSizeSpy.isValid());
    QVERIFY(trackItemsSpy.isValid());
    QVERIFY(singerSizeSpy.isValid());
    QVERIFY(singerItemsSpy.isValid());

    QObject signalContext;
    int trackAboutToInsertCount = 0;
    int trackInsertedCount = 0;
    int singerAboutToInsertCount = 0;
    int singerInsertedCount = 0;
    QObject::connect(tracks, &TrackList::itemAboutToInsert, &signalContext,
                     [&](int, Track *) { ++trackAboutToInsertCount; });
    QObject::connect(tracks, &TrackList::itemInserted, &signalContext,
                     [&](int, Track *) { ++trackInsertedCount; });
    QObject::connect(singers, &SingerList::itemAboutToInsert, &signalContext,
                     [&](int, Singer *, SingerList *) { ++singerAboutToInsertCount; });
    QObject::connect(singers, &SingerList::itemInserted, &signalContext,
                     [&](int, Singer *, SingerList *) { ++singerInsertedCount; });

    context.document.engine()->clearUndoHistory();
    context.withTransaction([&] {
        QVERIFY(context.model.destroyItem(track));
    });
    QCOMPARE(tracks->size(), 0);

    context.document.engine()->undo();
    QCOMPARE(tracks->size(), 1);
    QCOMPARE(tracks->items().size(), 1);
    auto *restoredTrack = tracks->item(0);
    QVERIFY(restoredTrack != nullptr);
    QCOMPARE(restoredTrack->trackList(), tracks);
    QCOMPARE(trackSizeSpy.count(), 2);
    QCOMPARE(trackSizeSpy.at(0).at(0).toInt(), 0);
    QCOMPARE(trackSizeSpy.at(1).at(0).toInt(), 1);
    QCOMPARE(trackItemsSpy.count(), 2);
    QCOMPARE(trackAboutToInsertCount, 1);
    QCOMPARE(trackInsertedCount, 1);

    context.document.engine()->clearUndoHistory();
    context.withTransaction([&] {
        QVERIFY(context.model.destroyItem(singer));
    });
    QCOMPARE(singers->size(), 0);

    context.document.engine()->undo();
    QCOMPARE(singers->size(), 1);
    QCOMPARE(singers->items().size(), 1);
    auto *restoredSinger = singers->item(0);
    QVERIFY(restoredSinger != nullptr);
    QCOMPARE(restoredSinger->singerList(), singers);
    QCOMPARE(singerSizeSpy.count(), 2);
    QCOMPARE(singerSizeSpy.at(0).at(0).toInt(), 0);
    QCOMPARE(singerSizeSpy.at(1).at(0).toInt(), 1);
    QCOMPARE(singerItemsSpy.count(), 2);
    QCOMPARE(singerAboutToInsertCount, 1);
    QCOMPARE(singerInsertedCount, 1);
}

void OrmSignalsTest::noteSequenceSignals() {
    OrmTestContext context;

    context.withTransaction([&] {
        auto *clip = context.model.createSingingClip();
        auto *note = context.model.createNote();
        context.verifyEntity(clip);
        context.verifyEntity(note);
        note->setPosition(0);
        note->setLength(120);

        auto *notes = clip->notes();
        QSignalSpy aboutToInsertSpy(notes, &NoteSequence::itemAboutToInsert);
        QSignalSpy insertedSpy(notes, &NoteSequence::itemInserted);
        QSignalSpy aboutToRemoveSpy(notes, &NoteSequence::itemAboutToRemove);
        QSignalSpy removedSpy(notes, &NoteSequence::itemRemoved);
        QSignalSpy firstSpy(notes, &NoteSequence::firstItemChanged);
        QSignalSpy lastSpy(notes, &NoteSequence::lastItemChanged);
        QSignalSpy sizeSpy(notes, &NoteSequence::sizeChanged);
        QVERIFY(aboutToInsertSpy.isValid());
        QVERIFY(insertedSpy.isValid());
        QVERIFY(aboutToRemoveSpy.isValid());
        QVERIFY(removedSpy.isValid());
        QVERIFY(firstSpy.isValid());
        QVERIFY(lastSpy.isValid());
        QVERIFY(sizeSpy.isValid());

        QVERIFY(notes->insertItem(note));
        QCOMPARE(aboutToInsertSpy.count(), 1);
        QCOMPARE(insertedSpy.count(), 1);
        QCOMPARE(firstSpy.count(), 1);
        QCOMPARE(lastSpy.count(), 1);
        QCOMPARE(sizeSpy.count(), 1);

        QVERIFY(notes->removeItem(note));
        QCOMPARE(aboutToRemoveSpy.count(), 1);
        QCOMPARE(removedSpy.count(), 1);
        QCOMPARE(sizeSpy.count(), 2);
    });
}

void OrmSignalsTest::destroyAttachedItemsRestoresSurvivorLinksAndCascadeOnUndo() {
    OrmTestContext context;
    SingingClip *clip = nullptr;
    Note *first = nullptr;
    Note *middle = nullptr;
    Note *last = nullptr;
    Parameter *parameter = nullptr;
    context.withTransaction([&] {
        auto *track = context.model.createTrack();
        QVERIFY(context.model.tracks()->insertItem(0, track));
        clip = context.model.createSingingClip();
        QVERIFY(track->clips()->insertItem(clip));
        first = context.model.createNote();
        middle = context.model.createNote();
        last = context.model.createNote();
        first->setPosition(0);
        middle->setPosition(60);
        last->setPosition(120);
        for (auto *note : {first, middle, last}) {
            note->setLength(90);
            QVERIFY(clip->notes()->insertItem(note));
        }
        parameter = context.model.createParameter();
        QVERIFY(clip->parameters()->insertItem(QStringLiteral("pitch"), parameter));
        for (int x : {0, 30, 60}) {
            auto *node = context.model.createAnchorNode();
            node->setX(x);
            QVERIFY(parameter->anchorEdited()->insertItem(node));
        }
    });
    auto *engine = context.document.engine();
    engine->clearUndoHistory();
    const auto clipHandle = clip->handle();
    const auto middleHandle = middle->handle();
    const auto parameterHandle = parameter->handle();
    auto *clips = clip->clipSequence();
    QVERIFY(first->overlapped());
    QVERIFY(last->overlapped());
    QSignalSpy noteAboutToRemove(clip->notes(), &NoteSequence::itemAboutToRemove);
    QSignalSpy noteRemoved(clip->notes(), &NoteSequence::itemRemoved);
    context.withTransaction([&] { QVERIFY(context.model.destroyItem(middle)); });
    QCOMPARE(noteAboutToRemove.count(), 1);
    QCOMPARE(noteRemoved.count(), 1);
    QCOMPARE(clip->notes()->size(), 2);
    QCOMPARE(first->nextItem(), last);
    QCOMPARE(last->previousItem(), first);
    QVERIFY(!first->overlapped());
    QVERIFY(!last->overlapped());

    engine->undo();
    auto *restoredMiddle = context.model.find<Note>(middleHandle);
    QVERIFY(restoredMiddle);
    QCOMPARE(clip->notes()->size(), 3);
    QCOMPARE(first->nextItem(), restoredMiddle);
    QCOMPARE(last->previousItem(), restoredMiddle);
    QVERIFY(first->overlapped());
    QVERIFY(last->overlapped());

    auto *anchorSequence = parameter->anchorEdited();
    auto *middleAnchor = anchorSequence->firstItem()->nextItem();
    QVERIFY(middleAnchor);
    int anchorsRemoved = 0;
    QObject listener;
    connect(anchorSequence, &AnchorNodeSequence::itemRemoved, &listener, [&] { ++anchorsRemoved; });
    context.withTransaction([&] { QVERIFY(context.model.destroyItem(middleAnchor)); });
    QCOMPARE(anchorsRemoved, 1);
    QCOMPARE(anchorSequence->size(), 2);
    QCOMPARE(anchorSequence->firstItem()->nextItem(), anchorSequence->lastItem());
    engine->undo();
    QCOMPARE(anchorSequence->size(), 3);
    QCOMPARE(anchorSequence->firstItem()->nextItem()->x(), 30);

    int clipsRemoved = 0;
    connect(clips, &ClipSequence::itemRemoved, &listener, [&] { ++clipsRemoved; });
    context.withTransaction([&] { QVERIFY(context.model.destroyItem(clip)); });
    QCOMPARE(clipsRemoved, 1);
    QCOMPARE(clips->size(), 0);
    QCOMPARE(clips->singingClipCount(), 0);
    QVERIFY(!context.model.find<Parameter>(parameterHandle));

    engine->undo();
    auto *restoredClip = context.model.find<SingingClip>(clipHandle);
    QVERIFY(restoredClip);
    QCOMPARE(clips->singingClipCount(), 1);
    auto *restoredNotes = restoredClip->notes();
    QCOMPARE(restoredNotes->size(), 3);
    QCOMPARE(restoredNotes->firstItem()->nextItem()->handle(), middleHandle);
    QCOMPARE(restoredNotes->lastItem()->previousItem()->handle(), middleHandle);
    QVERIFY(restoredNotes->firstItem()->overlapped());
    QVERIFY(restoredNotes->lastItem()->overlapped());
    auto *restoredParameter = context.model.find<Parameter>(parameterHandle);
    QVERIFY(restoredParameter);
    auto *anchors = restoredParameter->anchorEdited();
    QCOMPARE(anchors->size(), 3);
    QCOMPARE(anchors->firstItem()->nextItem()->x(), 30);
    QCOMPARE(anchors->lastItem()->previousItem()->x(), 30);

    engine->redo();
    QCOMPARE(clips->size(), 0);
    QCOMPARE(clips->singingClipCount(), 0);
}

void OrmSignalsTest::clipSequenceCountSignalsAndStorageUpdates() {
    OrmTestContext context;
    Track *track1 = nullptr;
    Track *track2 = nullptr;

    context.withTransaction([&] {
        track1 = context.model.createTrack();
        track2 = context.model.createTrack();
        context.verifyEntity(track1);
        context.verifyEntity(track2);
        QVERIFY(context.model.tracks()->insertItem(0, track1));
        QVERIFY(context.model.tracks()->insertItem(1, track2));
    });

    auto *clips1 = track1->clips();
    auto *clips2 = track2->clips();
    QCOMPARE(clips1->audioClipCount(), 0);
    QCOMPARE(clips1->singingClipCount(), 0);
    QCOMPARE(clips2->audioClipCount(), 0);
    QCOMPARE(clips2->singingClipCount(), 0);

    QSignalSpy audio1Spy(clips1, &ClipSequence::audioClipCountChanged);
    QSignalSpy singing1Spy(clips1, &ClipSequence::singingClipCountChanged);
    QSignalSpy audio2Spy(clips2, &ClipSequence::audioClipCountChanged);
    QSignalSpy singing2Spy(clips2, &ClipSequence::singingClipCountChanged);
    QVERIFY(audio1Spy.isValid());
    QVERIFY(singing1Spy.isValid());
    QVERIFY(audio2Spy.isValid());
    QVERIFY(singing2Spy.isValid());

    AudioClip *audio = nullptr;
    SingingClip *singing = nullptr;
    context.withTransaction([&] {
        audio = context.model.createAudioClip();
        singing = context.model.createSingingClip();
        QVERIFY(clips1->insertItem(audio));
        QVERIFY(clips1->insertItem(singing));
    });

    QCOMPARE(clips1->size(), 2);
    QCOMPARE(clips1->audioClipCount(), 1);
    QCOMPARE(clips1->singingClipCount(), 1);
    QCOMPARE(audio1Spy.count(), 1);
    QCOMPARE(audio1Spy.at(0).at(0).toInt(), 1);
    QCOMPARE(singing1Spy.count(), 1);
    QCOMPARE(singing1Spy.at(0).at(0).toInt(), 1);
    QCOMPARE(audio2Spy.count(), 0);
    QCOMPARE(singing2Spy.count(), 0);

    context.withTransaction([&] {
        QVERIFY(clips1->moveItem(audio, clips2));
    });

    QCOMPARE(clips1->audioClipCount(), 0);
    QCOMPARE(clips1->singingClipCount(), 1);
    QCOMPARE(clips2->audioClipCount(), 1);
    QCOMPARE(clips2->singingClipCount(), 0);
    QCOMPARE(audio1Spy.count(), 2);
    QCOMPARE(audio1Spy.at(1).at(0).toInt(), 0);
    QCOMPARE(audio2Spy.count(), 1);
    QCOMPARE(audio2Spy.at(0).at(0).toInt(), 1);
    QCOMPARE(singing1Spy.count(), 1);
    QCOMPARE(singing2Spy.count(), 0);

    context.withTransaction([&] {
        QVERIFY(clips1->removeItem(singing));
    });

    QCOMPARE(clips1->size(), 0);
    QCOMPARE(clips1->audioClipCount(), 0);
    QCOMPARE(clips1->singingClipCount(), 0);
    QCOMPARE(singing1Spy.count(), 2);
    QCOMPARE(singing1Spy.at(1).at(0).toInt(), 0);

    dini::ItemId rawSingingId = 0;
    context.withTransaction([&] {
        rawSingingId = context.document.transaction()->insert(
            Schema::clipTable(),
            {{
                .column = Schema::clipParent().column(),
                .value = dini::Value(static_cast<std::uint64_t>(track2->handle().d)),
            }},
            Schema::singingClipVariant());
    });

    QCOMPARE(clips2->size(), 2);
    QCOMPARE(clips2->audioClipCount(), 1);
    QCOMPARE(clips2->singingClipCount(), 1);
    QCOMPARE(singing2Spy.count(), 1);
    QCOMPARE(singing2Spy.at(0).at(0).toInt(), 1);

    context.withTransaction([&] {
        context.document.transaction()->remove(rawSingingId);
    });

    QCOMPARE(clips2->size(), 1);
    QCOMPARE(clips2->audioClipCount(), 1);
    QCOMPARE(clips2->singingClipCount(), 0);
    QCOMPARE(singing2Spy.count(), 2);
    QCOMPARE(singing2Spy.at(1).at(0).toInt(), 0);
}

void OrmSignalsTest::clipSequenceCountsSurviveUndoRedoCascadeAndRestore() {
    OrmTestContext context;
    Track *track = nullptr;

    context.withTransaction([&] {
        track = context.model.createTrack();
        context.verifyEntity(track);
        QVERIFY(context.model.tracks()->insertItem(0, track));
    });
    context.document.engine()->clearUndoHistory();

    auto *clips = track->clips();
    QSignalSpy audioSpy(clips, &ClipSequence::audioClipCountChanged);
    QSignalSpy singingSpy(clips, &ClipSequence::singingClipCountChanged);
    QVERIFY(audioSpy.isValid());
    QVERIFY(singingSpy.isValid());

    context.withTransaction([&] {
        QVERIFY(clips->insertItem(context.model.createAudioClip()));
        QVERIFY(clips->insertItem(context.model.createSingingClip()));
    });
    QCOMPARE(clips->audioClipCount(), 1);
    QCOMPARE(clips->singingClipCount(), 1);

    context.document.engine()->undo();
    QCOMPARE(clips->size(), 0);
    QCOMPARE(clips->audioClipCount(), 0);
    QCOMPARE(clips->singingClipCount(), 0);
    QCOMPARE(audioSpy.count(), 2);
    QCOMPARE(audioSpy.at(1).at(0).toInt(), 0);
    QCOMPARE(singingSpy.count(), 2);
    QCOMPARE(singingSpy.at(1).at(0).toInt(), 0);

    context.document.engine()->redo();
    QCOMPARE(clips->size(), 2);
    QCOMPARE(clips->audioClipCount(), 1);
    QCOMPARE(clips->singingClipCount(), 1);
    QCOMPARE(audioSpy.count(), 3);
    QCOMPARE(audioSpy.at(2).at(0).toInt(), 1);
    QCOMPARE(singingSpy.count(), 3);
    QCOMPARE(singingSpy.at(2).at(0).toInt(), 1);

    context.document.engine()->clearUndoHistory();
    const auto trackId = static_cast<dini::ItemId>(track->handle().d);
    context.withTransaction([&] {
        QVERIFY(context.model.destroyItem(track));
    });
    QCOMPARE(context.model.tracks()->size(), 0);

    context.document.engine()->undo();
    QCOMPARE(context.model.tracks()->size(), 1);
    QVERIFY(context.document.engine()->contains(trackId));
    QCOMPARE(context.document.engine()->read(trackId, Schema::trackAudioClipCountColumn()).asInt64(), INT64_C(1));
    QCOMPARE(context.document.engine()->read(trackId, Schema::trackSingingClipCountColumn()).asInt64(), INT64_C(1));
    auto *restoredTrack = context.model.tracks()->item(0);
    QVERIFY(restoredTrack != nullptr);
    QCOMPARE(restoredTrack->clips()->size(), 2);
    QCOMPARE(restoredTrack->clips()->audioClipCount(), 1);
    QCOMPARE(restoredTrack->clips()->singingClipCount(), 1);

    QBuffer snapshot;
    QBuffer commitLog;
    QVERIFY(snapshot.open(QIODevice::ReadWrite));
    QVERIFY(commitLog.open(QIODevice::ReadWrite));
    context.document.writeSnapshot(&snapshot);
    context.document.setCommitLogDevice(&commitLog);
    context.withTransaction([&] {
        QVERIFY(restoredTrack->clips()->insertItem(context.model.createSingingClip()));
    });
    context.document.setCommitLogDevice(nullptr);

    QVERIFY(snapshot.seek(0));
    QVERIFY(commitLog.seek(0));
    std::unique_ptr<Document> restoredDocument(Document::restore(&snapshot, &commitLog));
    QVERIFY(restoredDocument != nullptr);
    Model restoredModel(restoredDocument.get());
    QCOMPARE(restoredModel.tracks()->size(), 1);
    auto *replayedTrack = restoredModel.tracks()->item(0);
    QVERIFY(replayedTrack != nullptr);
    QCOMPARE(replayedTrack->clips()->size(), 3);
    QCOMPARE(replayedTrack->clips()->audioClipCount(), 1);
    QCOMPARE(replayedTrack->clips()->singingClipCount(), 2);
}

void OrmSignalsTest::clipSequenceCountsSurviveTrackInsertionUndoRedo() {
    OrmTestContext context;
    Track *track = nullptr;

    context.withTransaction([&] {
        track = context.model.createTrack();
        QVERIFY(context.model.tracks()->insertItem(0, track));
        QVERIFY(track->clips()->insertItem(context.model.createAudioClip()));
        QVERIFY(track->clips()->insertItem(context.model.createSingingClip()));
    });

    auto *clips = track->clips();
    QCOMPARE(clips->size(), 2);
    QCOMPARE(clips->audioClipCount(), 1);
    QCOMPARE(clips->singingClipCount(), 1);
    QSignalSpy audioSpy(clips, &ClipSequence::audioClipCountChanged);
    QSignalSpy singingSpy(clips, &ClipSequence::singingClipCountChanged);
    QVERIFY(audioSpy.isValid());
    QVERIFY(singingSpy.isValid());

    context.document.engine()->undo();
    QCOMPARE(context.model.tracks()->size(), 0);
    QCOMPARE(clips->size(), 0);
    QCOMPARE(clips->audioClipCount(), 0);
    QCOMPARE(clips->singingClipCount(), 0);
    QVERIFY(clips->firstItem() == nullptr);
    QVERIFY(clips->lastItem() == nullptr);
    QCOMPARE(audioSpy.count(), 1);
    QCOMPARE(audioSpy.at(0).at(0).toInt(), 0);
    QCOMPARE(singingSpy.count(), 1);
    QCOMPARE(singingSpy.at(0).at(0).toInt(), 0);

    context.document.engine()->redo();
    QCOMPARE(context.model.tracks()->size(), 1);
    auto *restoredClips = context.model.tracks()->item(0)->clips();
    QCOMPARE(restoredClips->size(), 2);
    QCOMPARE(restoredClips->audioClipCount(), 1);
    QCOMPARE(restoredClips->singingClipCount(), 1);
    QVERIFY(restoredClips->firstItem() != nullptr);
    QVERIFY(restoredClips->lastItem() != nullptr);

    context.document.engine()->undo();
    QCOMPARE(context.model.tracks()->size(), 0);
    QCOMPARE(restoredClips->size(), 0);
    QCOMPARE(restoredClips->audioClipCount(), 0);
    QCOMPARE(restoredClips->singingClipCount(), 0);
}

void OrmSignalsTest::clipSequenceCountsResetOnTrackInsertionRollback() {
    OrmTestContext context;
    auto transaction = context.document.engine()->beginTransaction();
    context.document.setTransaction(&transaction);
    auto *track = context.model.createTrack();
    QVERIFY(context.model.tracks()->insertItem(0, track));
    auto *clips = track->clips();
    QVERIFY(clips->insertItem(context.model.createAudioClip()));
    QVERIFY(clips->insertItem(context.model.createSingingClip()));
    QCOMPARE(clips->size(), 2);
    QCOMPARE(clips->audioClipCount(), 1);
    QCOMPARE(clips->singingClipCount(), 1);

    transaction.rollback();
    context.document.setTransaction(nullptr);
    QCOMPARE(context.model.tracks()->size(), 0);
    QCOMPARE(clips->size(), 0);
    QCOMPARE(clips->audioClipCount(), 0);
    QCOMPARE(clips->singingClipCount(), 0);
    QVERIFY(clips->firstItem() == nullptr);
    QVERIFY(clips->lastItem() == nullptr);
}

void OrmSignalsTest::undoInsertedNoteDoesNotReadRemovedItem() {
    OrmTestContext context;
    SingingClip *clip = nullptr;
    Note *note = nullptr;

    context.withTransaction([&] {
        clip = context.model.createSingingClip();
        context.verifyEntity(clip);
    });

    context.withTransaction([&] {
        note = context.model.createNote();
        context.verifyEntity(note);
        note->setPosition(0);
        note->setLength(120);
        note->setKeyNumber(60);
        note->setLyric(QStringLiteral("la"));
        QVERIFY(clip->notes()->insertItem(note));
    });

    QCOMPARE(clip->notes()->size(), 1);
    QVERIFY(context.document.engine()->canUndo());

    try {
        context.document.engine()->undo();
    } catch (const std::exception &e) {
        QFAIL(e.what());
    }

    QCOMPARE(clip->notes()->size(), 0);
    QVERIFY(!context.document.engine()->contains(static_cast<dini::ItemId>(note->handle().d)));
}

void OrmSignalsTest::undoDataArraySpliceEmitsSingleSignal() {
    OrmTestContext context;
    Parameter *parameter = nullptr;
    Note *note = nullptr;

    context.withTransaction([&] {
        parameter = context.model.createParameter();
        note = context.model.createNote();
        context.verifyEntity(parameter);
        context.verifyEntity(note);
    });

    auto *freeValues = parameter->freeTransform();
    auto *vibratoPoints = note->vibratoAmplitudeControlPoints();
    context.withTransaction([&] {
        QVERIFY(freeValues->splice(0, 0, QList<QVariant> {10, 20}));
        QVERIFY(vibratoPoints->splice(0, 0, QList<QPointF> {
                                                    QPointF(0.0, 0.1),
                                                    QPointF(1.0, 0.1),
                                                }));
    });
    context.withTransaction([&] {
        QVERIFY(freeValues->splice(1, 0, QList<QVariant> {1, 2, 3}));
        QVERIFY(vibratoPoints->splice(1, 0, QList<QPointF> {
                                                    QPointF(0.0, 0.2),
                                                    QPointF(0.5, 0.7),
                                                    QPointF(1.0, 0.4),
                                                }));
    });

    QSignalSpy freeValuesSpy(freeValues, &FreeValueDataArray::spliced);
    QSignalSpy vibratoPointsSpy(vibratoPoints, &VibratoPointDataArray::spliced);
    QVERIFY(freeValuesSpy.isValid());
    QVERIFY(vibratoPointsSpy.isValid());

    context.document.engine()->undo();

    QCOMPARE(freeValues->items(), QList<QVariant>({10, 20}));
    QCOMPARE(vibratoPoints->items(), QList<QPointF>({
                                        QPointF(0.0, 0.1),
                                        QPointF(1.0, 0.1),
                                    }));

    QCOMPARE(freeValuesSpy.count(), 1);
    QCOMPARE(freeValuesSpy.at(0).at(0).toInt(), 1);
    QCOMPARE(freeValuesSpy.at(0).at(1).toInt(), 3);
    QCOMPARE(freeValuesSpy.at(0).at(2).value<QList<QVariant>>(), QList<QVariant>());

    QCOMPARE(vibratoPointsSpy.count(), 1);
    QCOMPARE(vibratoPointsSpy.at(0).at(0).toInt(), 1);
    QCOMPARE(vibratoPointsSpy.at(0).at(1).toInt(), 3);
    QCOMPARE(vibratoPointsSpy.at(0).at(2).value<QList<QPointF>>(), QList<QPointF>());
}

void OrmSignalsTest::anchorImportPreservesOrderSignalsAndRecovery() {
    OrmTestContext context;
    Parameter *parameter = nullptr;
    context.withTransaction([&] { parameter = context.model.createParameter(); });
    context.document.engine()->clearUndoHistory();

    QBuffer snapshot;
    QBuffer log;
    QVERIFY(snapshot.open(QIODevice::ReadWrite));
    QVERIFY(log.open(QIODevice::ReadWrite));
    context.document.writeSnapshot(&snapshot);
    context.document.setCommitLogDevice(&log);

    using Interpolation = opendspx::AnchorNode::Interpolation;
    opendspx::Param input;
    input.edited = {
        std::make_shared<opendspx::ParamCurveAnchor>(100, std::vector<opendspx::AnchorNode> {
            {Interpolation::Hermite, 0, 1000}, {Interpolation::Linear, 50, 1500},
        }),
        std::make_shared<opendspx::ParamCurveAnchor>(50, std::vector<opendspx::AnchorNode> {
            {Interpolation::Linear, 0, 500}, {Interpolation::Hermite, 25, 750}, {Interpolation::Linear, 100, 9999},
        }),
    };

    auto *sequence = parameter->anchorEdited();
    QList<int> aboutToInsertPositions;
    QList<int> insertedPositions;
    {
        QObject listener;
        connect(sequence, &AnchorNodeSequence::itemAboutToInsert, &listener, [&](AnchorNode *node) {
            QVERIFY(!node->anchorNodeSequence());
            QVERIFY(!node->previousItem());
            QVERIFY(!node->nextItem());
            QCOMPARE(sequence->size(), aboutToInsertPositions.size());
            aboutToInsertPositions.append(node->x());
        });
        connect(sequence, &AnchorNodeSequence::itemInserted, &listener, [&](AnchorNode *node) {
            QCOMPARE(node->anchorNodeSequence(), sequence);
            insertedPositions.append(node->x());
            QCOMPARE(sequence->size(), insertedPositions.size());
            const auto [first, last] = std::minmax_element(insertedPositions.cbegin(), insertedPositions.cend());
            QVERIFY(sequence->firstItem());
            QVERIFY(sequence->lastItem());
            QCOMPARE(sequence->firstItem()->x(), *first);
            QCOMPARE(sequence->lastItem()->x(), *last);
        });
        context.withTransaction([&] { parameter->fromOpenDSPX(input); });
    }
    context.document.setCommitLogDevice(nullptr);
    QCOMPARE(aboutToInsertPositions, (QList<int> {100, 150, 50, 75}));
    QCOMPARE(insertedPositions, aboutToInsertPositions);

    const auto verifySequence = [](AnchorNodeSequence *loaded) {
        QCOMPARE(loaded->size(), 4);
        const auto nodes = loaded->slice(0, 151);
        QCOMPARE(nodes.size(), 4);
        QCOMPARE(loaded->firstItem(), nodes.front());
        QCOMPARE(loaded->lastItem(), nodes.back());
        QCOMPARE(nodes[0]->x(), 50);
        QCOMPARE(nodes[1]->x(), 75);
        QCOMPARE(nodes[2]->x(), 100);
        QCOMPARE(nodes[3]->x(), 150);
        QCOMPARE(nodes[3]->y(), 1500);
        QCOMPARE(nodes[0]->interpolationMode(), AnchorNode::Linear);
        QCOMPARE(nodes[2]->interpolationMode(), AnchorNode::Hermite);
        QCOMPARE(nodes[3]->interpolationMode(), AnchorNode::None);
        for (qsizetype i = 0; i < nodes.size(); ++i) {
            QCOMPARE(nodes[i]->previousItem(), i == 0 ? nullptr : nodes[i - 1]);
            QCOMPARE(nodes[i]->nextItem(), i + 1 == nodes.size() ? nullptr : nodes[i + 1]);
        }
    };
    verifySequence(sequence);
    context.document.engine()->undo();
    QCOMPARE(sequence->size(), 0);
    context.document.engine()->redo();
    verifySequence(sequence);

    QVERIFY(snapshot.seek(0));
    QVERIFY(log.seek(0));
    std::unique_ptr<Document> restoredDocument(Document::restore(&snapshot, &log));
    Model restoredModel(restoredDocument.get());
    auto *restoredParameter = restoredModel.find<Parameter>(parameter->handle());
    QVERIFY(restoredParameter);
    verifySequence(restoredParameter->anchorEdited());
}

void OrmSignalsTest::singletonAnchorImportsCreateUndoStep() {
    OrmTestContext context;
    Parameter *parameter = nullptr;
    context.withTransaction([&] { parameter = context.model.createParameter(); });
    context.document.engine()->clearUndoHistory();

    opendspx::Param input;
    const auto curve = std::make_shared<opendspx::ParamCurveAnchor>(40, std::vector<opendspx::AnchorNode> {
        {.y = 100},
    });
    input.edited = {curve};
    input.transform = {curve};
    context.withTransaction([&] { parameter->fromOpenDSPX(input); });
    QCOMPARE(parameter->anchorEdited()->size(), 1);
    QCOMPARE(parameter->anchorTransform()->size(), 1);
    QCOMPARE(context.document.engine()->undoHistory().size(), std::size_t {1});

    context.document.engine()->undo();
    QCOMPARE(parameter->anchorEdited()->size(), 0);
    QCOMPARE(parameter->anchorTransform()->size(), 0);
    context.document.engine()->redo();
    QCOMPARE(parameter->anchorEdited()->size(), 1);
    QCOMPARE(parameter->anchorTransform()->size(), 1);
}

void OrmSignalsTest::transactionBatchPreservesSignalSnapshots() {
    auto run = [](bool batched, QList<QVariantList> &trace) {
        OrmTestContext context;
        Track *firstTrack = nullptr;
        Track *secondTrack = nullptr;
        SingingClip *clip = nullptr;
        Note *note = nullptr;
        Note *otherNote = nullptr;
        Tempo *tempo = nullptr;
        Parameter *parameter = nullptr;
        context.withTransaction([&] {
            firstTrack = context.model.createTrack();
            firstTrack->setName(QStringLiteral("First"));
            secondTrack = context.model.createTrack();
            secondTrack->setName(QStringLiteral("Second"));
            QVERIFY(context.model.tracks()->insertItem(0, firstTrack));
            clip = context.model.createSingingClip();
            note = context.model.createNote();
            otherNote = context.model.createNote();
            tempo = context.model.createTempo();
            parameter = context.model.createParameter();
        });

        auto *tracks = context.model.tracks();
        auto *notes = clip->notes();
        auto *freeValues = parameter->freeEdited();
        auto *vibrato = note->vibratoAmplitudeControlPoints();
        auto snapshot = [&] {
            QStringList trackNames;
            for (auto *track : tracks->items()) {
                trackNames.append(track->name());
            }
            return QVariantList {
                note->keyNumber(), note->lyric(), otherNote->position(), note->noteSequence() == notes,
                otherNote->noteSequence() == notes, notes->size(), trackNames, firstTrack->pan(), tempo->position(),
                QVariant::fromValue(freeValues->slice(0, freeValues->size())),
                QVariant::fromValue(vibrato->slice(0, vibrato->size())),
            };
        };
        QObject receiver;
        auto watch = [&](auto *sender, auto signal, const char *name) {
            ::QObject::connect(sender, signal, &receiver, [&snapshot, &trace, name] {
                auto state = snapshot();
                state.prepend(QString::fromLatin1(name));
                trace.append(std::move(state));
            }, Qt::DirectConnection);
        };
        watch(note, &Note::keyNumberChanged, "pitch");
        watch(note, &Note::lyricChanged, "lyric");
        watch(otherNote, &Note::positionChanged, "position");
        watch(tempo, &Tempo::positionChanged, "tempo position");
        watch(note, &Note::noteSequenceChanged, "note parent");
        watch(firstTrack, &Track::panChanged, "pan");
        watch(notes, &NoteSequence::itemAboutToInsert, "note about to insert");
        watch(notes, &NoteSequence::itemInserted, "note inserted");
        watch(notes, &NoteSequence::itemAboutToRemove, "note about to remove");
        watch(notes, &NoteSequence::itemRemoved, "note removed");
        watch(notes, &NoteSequence::sizeChanged, "note count");
        watch(tracks, &TrackList::itemAboutToInsert, "track about to insert");
        watch(tracks, &TrackList::itemInserted, "track inserted");
        watch(tracks, &TrackList::itemAboutToRemove, "track about to remove");
        watch(tracks, &TrackList::itemRemoved, "track removed");
        watch(tracks, &TrackList::aboutToRotate, "tracks about to rotate");
        watch(tracks, &TrackList::rotated, "tracks rotated");
        watch(tracks, &TrackList::sizeChanged, "track count");
        watch(tracks, &TrackList::itemsChanged, "track items");
        const auto watchArray = [&](auto *array) {
            using Array = std::remove_pointer_t<decltype(array)>;
            watch(array, &Array::aboutToSplice, "array about to splice");
            watch(array, &Array::spliced, "array spliced");
            watch(array, &Array::aboutToRotate, "array about to rotate");
            watch(array, &Array::rotated, "array rotated");
            watch(array, &Array::sizeChanged, "array size");
            watch(array, &Array::itemsChanged, "array items");
        };
        watchArray(freeValues);
        watchArray(vibrato);

        const auto initial = snapshot();
        context.withTransaction([&] {
            auto *transaction = context.document.transaction();
            if (batched) {
                transaction->beginBatch(dini::Transaction::BatchMode::Sequential);
            }
            const auto tempoPosition = tempo->position();
            tempo->setPosition(tempoPosition + 12);
            tempo->setPosition(tempoPosition);
            note->setKeyNumber(62);
            note->setLyric(QStringLiteral("mi"));
            note->setKeyNumber(64);
            QVERIFY(notes->insertItem(note));
            otherNote->setPosition(480);
            QVERIFY(notes->insertItem(otherNote));
            QVERIFY(notes->removeItem(note));
            QVERIFY(tracks->insertItem(1, secondTrack));
            QVERIFY(tracks->rotate(0, 1, 2));
            auto *removed = tracks->removeItem(0);
            QCOMPARE(removed, batched ? nullptr : secondTrack);
            firstTrack->setPan(0.5);
            QVERIFY(freeValues->splice(0, 0, {1, 2}));
            QVERIFY(freeValues->splice(2, 0, {3}));
            QVERIFY(freeValues->rotate(0, 1, 3));
            QVERIFY(vibrato->splice(0, 0, {{0.1, 0.2}, {0.3, 0.4}}));
            QVERIFY(vibrato->rotate(0, 1, 2));
            QVERIFY(vibrato->splice(1, 1, {{0.5, 0.6}}));

            if (batched) {
                QVERIFY(trace.isEmpty());
                QCOMPARE(snapshot(), initial);
                transaction->applyBatch();
            }
            QCOMPARE(tracks->items(), (QList<Track *> {firstTrack}));
            QCOMPARE(notes->size(), 1);
            QCOMPARE(freeValues->slice(0, 3), (QList<QVariant> {2, 3, 1}));
            QCOMPARE(vibrato->slice(0, 2), (QList<QPointF> {{0.3, 0.4}, {0.5, 0.6}}));
        });
    };

    QList<QVariantList> immediateTrace;
    QList<QVariantList> batchedTrace;
    run(false, immediateTrace);
    run(true, batchedTrace);
    QVERIFY(!immediateTrace.empty());
    QCOMPARE(batchedTrace, immediateTrace);
}

void OrmSignalsTest::failedTransactionBatchRestoresOrmState() {
    OrmTestContext context;
    Note *note = nullptr;
    context.withTransaction([&] { note = context.model.createNote(); });
    auto *points = note->vibratoAmplitudeControlPoints();
    const auto initialKey = note->keyNumber();
    auto transaction = context.document.engine()->beginTransaction();
    context.document.setTransaction(&transaction);
    transaction.beginBatch(dini::Transaction::BatchMode::Sequential);
    note->setKeyNumber(initialKey + 1);
    QVERIFY(points->splice(0, 0, {{0.1, 0.2}}));
    QVERIFY(points->rotate(0, 1, 2));
    QVERIFY_THROWS_EXCEPTION(dini::ConstraintError, transaction.applyBatch());
    QCOMPARE(transaction.state(), dini::TransactionState::Failed);
    QCOMPARE(note->keyNumber(), initialKey);
    QCOMPARE(points->size(), 0);
    transaction.rollback();
    context.document.setTransaction(nullptr);
}

void OrmSignalsTest::transactionBatchDiscardsOrmImportAndMutations() {
    OrmTestContext context;
    context.withTransaction([&] {
        auto *clip = context.model.createSingingClip();
        auto *notes = clip->notes();
        auto *detached = context.model.createNote();
        auto *transaction = context.document.transaction();
        QSignalSpy inserted(notes, &NoteSequence::itemInserted);
        QSignalSpy lyric(detached, &Note::lyricChanged);
        const opendspx::Note imported {.pos = 120, .length = 240};
        transaction->beginBatch(dini::Transaction::BatchMode::Sequential);
        transaction->beginBatch(dini::Transaction::BatchMode::Sequential);
        notes->fromOpenDSPX({imported});
        QVERIFY(notes->insertItem(detached));
        detached->setLyric(QStringLiteral("queued"));
        transaction->applyBatch();
        QCOMPARE(notes->size(), 0);
        QCOMPARE(inserted.count(), 0);
        QCOMPARE(lyric.count(), 0);
        QVERIFY_THROWS_EXCEPTION(dini::TransactionError, context.model.createNote());
        transaction->discardBatch();
        QCOMPARE(notes->size(), 0);
        QCOMPARE(inserted.count(), 0);
        QCOMPARE(lyric.count(), 0);

        transaction->beginBatch(dini::Transaction::BatchMode::Sequential);
        notes->fromOpenDSPX({imported});
        QVERIFY(notes->insertItem(detached));
        transaction->applyBatch();
        QCOMPARE(notes->size(), 2);
        QCOMPARE(inserted.count(), 2);
        QCOMPARE(notes->lastItem()->position(), imported.pos);
    });
}

void OrmSignalsTest::entityGroupsReuseSlotsAfterDeferredDeletion() {
    OrmTestContext context;
    constexpr qsizetype capacity = 512;
    QPointer<AnchorNode> removed;
    QObject *firstGroup = nullptr;
    QObject *secondGroup = nullptr;
    context.withTransaction([&] {
        removed = context.model.createAnchorNode();
        firstGroup = removed->parent();
        for (qsizetype i = 1; i < capacity; ++i) {
            QCOMPARE(context.model.createAnchorNode()->parent(), firstGroup);
        }
        secondGroup = context.model.createAnchorNode()->parent();
        for (qsizetype i = 1; i < capacity; ++i) {
            QCOMPARE(context.model.createAnchorNode()->parent(), secondGroup);
        }
    });
    QVERIFY(firstGroup != secondGroup);
    QCOMPARE(firstGroup->parent(), &context.model);
    QCOMPARE(secondGroup->parent(), &context.model);
    QCOMPARE(removed->model(), &context.model);
    QCOMPARE(firstGroup->children().size(), capacity);
    QCOMPARE(secondGroup->children().size(), capacity);

    const auto removedHandle = removed->handle();
    context.withTransaction([&] { QVERIFY(context.model.destroyItem(removed)); });
    QVERIFY(removed);
    QVERIFY(!context.model.find<AnchorNode>(removedHandle));
    QCOMPARE(firstGroup->children().size(), capacity);
    context.withTransaction([&] {
        auto *thirdGroup = context.model.createAnchorNode()->parent();
        QVERIFY(thirdGroup != firstGroup);
        QVERIFY(thirdGroup != secondGroup);
    });

    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(removed.isNull());
    QCOMPARE(firstGroup->children().size(), capacity - 1);
    context.withTransaction([&] {
        QCOMPARE(context.model.createAnchorNode()->parent(), firstGroup);
    });
    QCOMPARE(firstGroup->children().size(), capacity);
}

void OrmSignalsTest::modelDestroysGroupedNotesAndOriginalPhonemes() {
    QPointer<Note> note;
    QPointer<Phoneme> phoneme;
    QPointer<Note> pendingNote;
    QPointer<Phoneme> pendingPhoneme;
    bool originalPhonemesCleared = false;
    {
        OrmTestContext context;
        connect(&context.model, &QObject::destroyed, this, [&] {
            originalPhonemesCleared = note && note->originalPhonemes()->size() == 0;
        });
        context.withTransaction([&] {
            note = context.model.createNote();
            phoneme = context.model.createOriginalPhoneme();
            QVERIFY(note->originalPhonemes()->insertItem(phoneme));

            pendingNote = context.model.createNote();
            pendingPhoneme = context.model.createOriginalPhoneme();
            QVERIFY(pendingNote->originalPhonemes()->insertItem(pendingPhoneme));
            QVERIFY(context.model.destroyItem(pendingNote));
        });
        QVERIFY(note && phoneme && pendingNote && pendingPhoneme);
        QCOMPARE(note->originalPhonemes()->size(), 1);
        QCOMPARE(pendingNote->originalPhonemes()->size(), 0);
    }
    QVERIFY(originalPhonemesCleared);
    QVERIFY(note.isNull());
    QVERIFY(phoneme.isNull());
    QVERIFY(pendingNote.isNull());
    QVERIFY(pendingPhoneme.isNull());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void OrmSignalsTest::coalescedGeometryNotifiesFinalState() {
    OrmTestContext context;
    SingingClip *clip = nullptr;
    Note *a = nullptr, *b = nullptr, *c = nullptr;
    context.withTransaction([&] {
        clip = context.model.createSingingClip();
        a = context.model.createNote();
        b = context.model.createNote();
        c = context.model.createNote();
        a->setPosition(0); a->setLength(100);
        b->setPosition(150); b->setLength(100);
        c->setPosition(300); c->setLength(100);
        QVERIFY(clip->notes()->insertItem(a));
        QVERIFY(clip->notes()->insertItem(b));
        QVERIFY(clip->notes()->insertItem(c));
    });
    QObject listener;
    int notifications = 0;
    auto verify = [&] {
        ++notifications;
        QCOMPARE(a->position(), 180);
        QCOMPARE(a->length(), 150);
        QCOMPARE(b->position(), 300);
        QCOMPARE(c->position(), 20);
        QCOMPARE(clip->notes()->firstItem(), c);
        QCOMPARE(c->nextItem(), a);
        QCOMPARE(a->nextItem(), b);
        QCOMPARE(b->previousItem(), a);
        QVERIFY(a->overlapped());
        QVERIFY(b->overlapped());
        QVERIFY(!c->overlapped());
    };
    connect(a, &Note::positionChanged, &listener, verify);
    connect(a, &Note::lengthChanged, &listener, verify);
    connect(b, &Note::positionChanged, &listener, verify);
    connect(c, &Note::positionChanged, &listener, verify);
    connect(a, &Note::overlappedChanged, &listener, verify);
    context.withTransaction([&] {
        auto *transaction = context.document.transaction();
        transaction->beginBatch();
        a->setPosition(160);
        b->setPosition(300);
        a->setLength(150);
        c->setPosition(20);
        a->setPosition(180);
        QCOMPARE(notifications, 0);
        transaction->applyBatch();
    });
    QCOMPARE(notifications, 5);
    a->disconnect(&listener);
    b->disconnect(&listener);
    c->disconnect(&listener);
    context.document.engine()->undo();
    QCOMPARE(a->position(), 0);
    QCOMPARE(clip->notes()->firstItem(), a);
    QVERIFY(!a->overlapped());
    context.document.engine()->redo();
    QCOMPARE(a->position(), 180);
    QCOMPARE(clip->notes()->firstItem(), c);
    QVERIFY(a->overlapped());
}

void OrmSignalsTest::coalescedMembershipNotifiesGroup() {
    OrmTestContext context;
    SingingClip *clip = nullptr;
    QList<Note *> notes;
    context.withTransaction([&] {
        clip = context.model.createSingingClip();
        for (int i = 0; i < 3; ++i) {
            auto *note = context.model.createNote();
            note->setPosition(i * 30);
            note->setLength(50);
            notes.append(note);
        }
    });
    auto *sequence = clip->notes();
    QObject listener;
    int aboutTo = 0, completed = 0, individual = 0;
    connect(sequence, &NoteSequence::itemsAboutToInsert, &listener, [&](const QList<Note *> &items) {
        ++aboutTo;
        QCOMPARE(items, notes);
        QCOMPARE(sequence->size(), 0);
        for (auto *note : items) QCOMPARE(note->noteSequence(), nullptr);
    });
    connect(sequence, &NoteSequence::itemsInserted, &listener, [&](const QList<Note *> &items) {
        ++completed;
        QCOMPARE(items, notes);
        QCOMPARE(sequence->size(), 3);
        for (auto *note : items) QCOMPARE(note->noteSequence(), sequence);
        QCOMPARE(notes[0]->nextItem(), notes[1]);
        QVERIFY(notes[1]->overlapped());
    });
    connect(sequence, &NoteSequence::itemInserted, &listener, [&](Note *) {
        ++individual;
        QCOMPARE(sequence->size(), 3);
    });
    context.withTransaction([&] {
        auto *transaction = context.document.transaction();
        transaction->beginBatch();
        for (auto *note : notes) QVERIFY(sequence->insertItem(note));
        QCOMPARE(sequence->size(), 0);
        transaction->applyBatch();
    });
    QCOMPARE(aboutTo, 1);
    QCOMPARE(completed, 1);
    QCOMPARE(individual, 3);
    sequence->disconnect(&listener);
    QSignalSpy removed(sequence, &NoteSequence::itemsRemoved);
    context.withTransaction([&] {
        auto *transaction = context.document.transaction();
        transaction->beginBatch();
        QVERIFY(sequence->removeItem(notes[0]));
        QVERIFY(sequence->removeItem(notes[2]));
        transaction->applyBatch();
    });
    QCOMPARE(removed.count(), 1);
    QCOMPARE(sequence->size(), 1);
    QCOMPARE(sequence->firstItem(), notes[1]);
    QVERIFY(!notes[1]->overlapped());
    QCOMPARE(notes[1]->nextItem(), nullptr);
    QCOMPARE(notes[1]->previousItem(), nullptr);
}

void OrmSignalsTest::groupedDestructionUpdatesSurvivors() {
    OrmTestContext context;
    SingingClip *clip = nullptr;
    QList<Note *> notes;
    context.withTransaction([&] {
        clip = context.model.createSingingClip();
        for (int i = 0; i < 5; ++i) {
            auto *note = context.model.createNote();
            note->setPosition(i * 40);
            note->setLength(100);
            QVERIFY(clip->notes()->insertItem(note));
            notes.append(note);
        }
    });
    auto *sequence = clip->notes();
    QSignalSpy aboutTo(sequence, &NoteSequence::itemsAboutToRemove);
    QSignalSpy removed(sequence, &NoteSequence::itemsRemoved);
    context.withTransaction([&] {
        QVERIFY(context.model.destroyItems({notes[1], notes[2], notes[3]}));
    });
    QCOMPARE(aboutTo.count(), 1);
    QCOMPARE(removed.count(), 1);
    QCOMPARE(sequence->size(), 2);
    QCOMPARE(notes[0]->nextItem(), notes[4]);
    QCOMPARE(notes[4]->previousItem(), notes[0]);
    QVERIFY(!notes[0]->overlapped());
    QVERIFY(!notes[4]->overlapped());
    context.document.engine()->undo();
    QCOMPARE(sequence->size(), 5);
    QVERIFY(notes[0]->overlapped());
    context.document.engine()->redo();
    QCOMPARE(sequence->size(), 2);
    QVERIFY(!notes[4]->overlapped());
}

QTEST_GUILESS_MAIN(OrmSignalsTest)

#include "tst_orm_signals.moc"
