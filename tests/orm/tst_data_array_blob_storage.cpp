#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <utility>

#include <QBuffer>
#include <QPointF>
#include <QSignalSpy>
#include <QVariant>
#include <QtTest/QtTest>

#include <dini/engine.h>
#include <dini/errors.h>
#include <dini/transaction.h>

#include <opendspx/model.h>

#include <dspxmodelCore/Document.h>
#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/ClipSequence.h>
#include <dspxmodelORM/FreeValueDataArray.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/NoteSequence.h>
#include <dspxmodelORM/Parameter.h>
#include <dspxmodelORM/ParameterMap.h>
#include <dspxmodelORM/SingingClip.h>
#include <dspxmodelORM/Track.h>
#include <dspxmodelORM/TrackList.h>
#include <dspxmodelORM/VibratoPointDataArray.h>

using namespace dspx;

class DataArrayBlobStorageTest : public QObject {
    Q_OBJECT

private slots:
    void freeValueSpliceUndoRedoAndSnapshot();
    void freeValueRotateUndoRedo();
    void emptySpliceDoesNotCreateUndoStep();
    void largeFreeValueEncodingRoundTrip();
    void freeValueLocalEditsHaveSmallLogsAndExactSignals();
    void vibratoMultiRoleUndoAndRedo();
    void failedDenseEditRestoresExistingCaches();
    void importedNoteIsCompleteWhenInserted();
    void vibratoPointSpliceUndoRedoAndSnapshot();

private:
    template <typename Func>
    void withTransaction(Document &document, Func &&func) {
        auto transaction = document.engine()->beginTransaction();
        document.setTransaction(&transaction);
        std::invoke(std::forward<Func>(func));
        transaction.commit();
        document.setTransaction(nullptr);
    }

    static Parameter *createParameter(Document &document, Model &model, FreeValueDataArray **array = nullptr) {
        Parameter *parameter = nullptr;
        auto transaction = document.engine()->beginTransaction();
        document.setTransaction(&transaction);
        auto *track = model.createTrack();
        model.tracks()->insertItem(0, track);
        auto *clip = model.createSingingClip();
        track->clips()->insertItem(clip);
        parameter = model.createParameter();
        clip->parameters()->insertItem(QStringLiteral("pitch"), parameter);
        transaction.commit();
        document.setTransaction(nullptr);
        if (array) {
            *array = parameter->freeEdited();
        }
        return parameter;
    }
};

void DataArrayBlobStorageTest::freeValueSpliceUndoRedoAndSnapshot() {
    Document document;
    Model model(&document);
    FreeValueDataArray *array = nullptr;
    createParameter(document, model, &array);
    QVERIFY(array != nullptr);

    const QList<QVariant> initial {
        QVariant(1),
        QVariant(),
        QVariant(-5),
        QVariant(std::numeric_limits<int>::max()),
        QVariant(std::numeric_limits<int>::min()),
    };
    withTransaction(document, [&] { QVERIFY(array->splice(0, 0, initial)); });
    QCOMPARE(array->items(), initial);
    document.engine()->clearUndoHistory();

    QSignalSpy aboutSpy(array, &FreeValueDataArray::aboutToSplice);
    QSignalSpy splicedSpy(array, &FreeValueDataArray::spliced);
    const QList<QVariant> inserted {QVariant(10), QVariant(11), QVariant(12)};
    withTransaction(document, [&] { QVERIFY(array->splice(1, 2, inserted)); });

    const QList<QVariant> modified {
        QVariant(1),
        QVariant(10),
        QVariant(11),
        QVariant(12),
        QVariant(std::numeric_limits<int>::max()),
        QVariant(std::numeric_limits<int>::min()),
    };
    QCOMPARE(array->items(), modified);
    QCOMPARE(array->size(), modified.size());
    QCOMPARE(aboutSpy.count(), 1);
    QCOMPARE(splicedSpy.count(), 1);

    document.engine()->undo();
    QCOMPARE(array->items(), initial);
    document.engine()->redo();
    QCOMPARE(array->items(), modified);

    QBuffer snapshot;
    QVERIFY(snapshot.open(QIODevice::ReadWrite));
    document.writeSnapshot(&snapshot);
    QVERIFY(snapshot.seek(0));
    std::unique_ptr<Document> restored(Document::restore(&snapshot));
    QVERIFY(restored != nullptr);
    Model restoredModel(restored.get());
    auto *restoredClip = qobject_cast<SingingClip *>(restoredModel.tracks()->item(0)->clips()->firstItem());
    QVERIFY(restoredClip != nullptr);
    auto *restoredParameter = restoredClip->parameters()->item(QStringLiteral("pitch"));
    QVERIFY(restoredParameter != nullptr);
    QCOMPARE(restoredParameter->freeEdited()->items(), modified);
}

void DataArrayBlobStorageTest::freeValueRotateUndoRedo() {
    Document document;
    Model model(&document);
    FreeValueDataArray *array = nullptr;
    createParameter(document, model, &array);
    const QList<QVariant> initial {
        QVariant(0), QVariant(1), QVariant(2), QVariant(3), QVariant(4),
    };
    withTransaction(document, [&] { QVERIFY(array->splice(0, 0, initial)); });
    document.engine()->clearUndoHistory();

    QSignalSpy aboutSpy(array, &FreeValueDataArray::aboutToRotate);
    QSignalSpy rotatedSpy(array, &FreeValueDataArray::rotated);
    withTransaction(document, [&] { QVERIFY(array->rotate(1, 3, 5)); });
    const QList<QVariant> rotated {
        QVariant(0), QVariant(3), QVariant(4), QVariant(1), QVariant(2),
    };
    QCOMPARE(array->items(), rotated);
    QCOMPARE(aboutSpy.count(), 1);
    QCOMPARE(rotatedSpy.count(), 1);

    document.engine()->undo();
    QCOMPARE(array->items(), initial);
    document.engine()->redo();
    QCOMPARE(array->items(), rotated);
}

void DataArrayBlobStorageTest::emptySpliceDoesNotCreateUndoStep() {
    Document document;
    Model model(&document);
    FreeValueDataArray *array = nullptr;
    createParameter(document, model, &array);
    withTransaction(document, [&] { QVERIFY(array->splice(0, 0, {QVariant(7)})); });
    document.engine()->clearUndoHistory();
    withTransaction(document, [&] { QVERIFY(array->splice(0, 0, {})); });
    QCOMPARE(array->items(), QList<QVariant> {QVariant(7)});
    QCOMPARE(document.engine()->undoHistory().size(), std::size_t {0});
}

void DataArrayBlobStorageTest::largeFreeValueEncodingRoundTrip() {
    Document document;
    Model model(&document);
    FreeValueDataArray *array = nullptr;
    createParameter(document, model, &array);
    QList<QVariant> values;
    values.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        if (i % 7 == 0) {
            values.append(QVariant());
        } else if (i == 999) {
            values.append(QVariant(std::numeric_limits<int>::min()));
        } else {
            values.append(QVariant(i * 37 - 500));
        }
    }
    withTransaction(document, [&] { QVERIFY(array->splice(0, 0, values)); });
    QCOMPARE(array->items(), values);
    QCOMPARE(array->slice(10, 5), values.mid(10, 5));
    document.engine()->undo();
    QVERIFY(array->items().isEmpty());
    document.engine()->redo();
    QCOMPARE(array->items(), values);
}

void DataArrayBlobStorageTest::vibratoPointSpliceUndoRedoAndSnapshot() {
    Document document;
    Model model(&document);
    Note *note = nullptr;
    auto transaction = document.engine()->beginTransaction();
    document.setTransaction(&transaction);
    auto *track = model.createTrack();
    model.tracks()->insertItem(0, track);
    auto *clip = model.createSingingClip();
    track->clips()->insertItem(clip);
    note = model.createNote();
    clip->notes()->insertItem(note);
    transaction.commit();
    document.setTransaction(nullptr);
    QVERIFY(note != nullptr);

    auto *amplitude = note->vibratoAmplitudeControlPoints();
    auto *frequency = note->vibratoFrequencyControlPoints();
    const QList<QPointF> ampPoints {QPointF(1.5, 2.5), QPointF(-3.0, 4.25)};
    const QList<QPointF> freqPoints {QPointF(0.0, 1.0)};
    withTransaction(document, [&] {
        QVERIFY(amplitude->splice(0, 0, ampPoints));
        QVERIFY(frequency->splice(0, 0, freqPoints));
    });
    QCOMPARE(amplitude->items(), ampPoints);
    QCOMPARE(frequency->items(), freqPoints);
    document.engine()->clearUndoHistory();

    withTransaction(document, [&] { QVERIFY(amplitude->splice(1, 1, {QPointF(9.0, 8.0)})); });
    const QList<QPointF> changed {QPointF(1.5, 2.5), QPointF(9.0, 8.0)};
    QCOMPARE(amplitude->items(), changed);
    document.engine()->undo();
    QCOMPARE(amplitude->items(), ampPoints);
    document.engine()->redo();
    QCOMPARE(amplitude->items(), changed);

    QBuffer snapshot;
    QVERIFY(snapshot.open(QIODevice::ReadWrite));
    document.writeSnapshot(&snapshot);
    QVERIFY(snapshot.seek(0));
    std::unique_ptr<Document> restored(Document::restore(&snapshot));
    QVERIFY(restored != nullptr);
    Model restoredModel(restored.get());
    auto *restoredClip = qobject_cast<SingingClip *>(restoredModel.tracks()->item(0)->clips()->firstItem());
    QVERIFY(restoredClip != nullptr);
    auto *restoredNote = restoredClip->notes()->firstItem();
    QVERIFY(restoredNote != nullptr);
    QCOMPARE(restoredNote->vibratoAmplitudeControlPoints()->items(), changed);
    QCOMPARE(restoredNote->vibratoFrequencyControlPoints()->items(), freqPoints);
}

void DataArrayBlobStorageTest::freeValueLocalEditsHaveSmallLogsAndExactSignals() {
    Document document;
    Model model(&document);
    FreeValueDataArray *array = nullptr;
    createParameter(document, model, &array);
    QList<QVariant> initial(50000, QVariant(5));
    initial[100] = QVariant(7);
    initial[101] = QVariant(9);
    withTransaction(document, [&] { QVERIFY(array->splice(0, 0, initial)); });
    document.engine()->clearUndoHistory();

    QBuffer snapshot;
    QVERIFY(snapshot.open(QIODevice::ReadWrite));
    document.writeSnapshot(&snapshot);
    QVERIFY(snapshot.seek(0));
    QBuffer log;
    QVERIFY(log.open(QIODevice::ReadWrite));
    document.setCommitLogDevice(&log);
    QSignalSpy spliced(array, &FreeValueDataArray::spliced);
    QSignalSpy rotated(array, &FreeValueDataArray::rotated);
    withTransaction(document, [&] {
        QVERIFY(array->splice(100, 2, {QVariant(9), QVariant(7)}));
        QVERIFY(array->rotate(200, 201, 203));
        QVERIFY(array->splice(49000, 1, {QVariant(8)}));
    });
    document.setCommitLogDevice(nullptr);
    QVERIFY(log.size() < 512);
    const auto edited = array->items();
    document.engine()->undo();
    QCOMPARE(array->items(), initial);
    QCOMPARE(spliced.count(), 4);
    QCOMPARE(rotated.count(), 2);
    document.engine()->redo();
    QCOMPARE(array->items(), edited);
    QCOMPARE(spliced.count(), 6);
    QCOMPARE(rotated.count(), 3);

    QVERIFY(log.seek(0));
    std::unique_ptr<Document> restored(Document::restore(&snapshot, &log));
    Model restoredModel(restored.get());
    auto *clip = qobject_cast<SingingClip *>(restoredModel.tracks()->item(0)->clips()->firstItem());
    QVERIFY(clip);
    QCOMPARE(clip->parameters()->item(QStringLiteral("pitch"))->freeEdited()->items(), edited);
}

void DataArrayBlobStorageTest::vibratoMultiRoleUndoAndRedo() {
    Document document;
    Model model(&document);
    Note *note = nullptr;
    withTransaction(document, [&] {
        auto *track = model.createTrack();
        model.tracks()->insertItem(0, track);
        auto *clip = model.createSingingClip();
        track->clips()->insertItem(clip);
        note = model.createNote();
        clip->notes()->insertItem(note);
    });
    auto *amplitude = note->vibratoAmplitudeControlPoints();
    auto *frequency = note->vibratoFrequencyControlPoints();
    QSignalSpy ampChanged(amplitude, &VibratoPointDataArray::itemsChanged);
    QSignalSpy freqChanged(frequency, &VibratoPointDataArray::itemsChanged);
    withTransaction(document, [&] {
        QVERIFY(amplitude->splice(0, 0, {QPointF(1, 2), QPointF(3, 4)}));
        QVERIFY(frequency->splice(0, 0, {QPointF(1, 2)}));
        QVERIFY(amplitude->rotate(0, 1, 2));
    });
    document.engine()->undo();
    QVERIFY(amplitude->items().isEmpty());
    QVERIFY(frequency->items().isEmpty());
    document.engine()->redo();
    QCOMPARE(amplitude->items(), (QList<QPointF> {QPointF(3, 4), QPointF(1, 2)}));
    QCOMPARE(frequency->size(), 1);

    withTransaction(document, [&] {
        QVERIFY(amplitude->splice(1, 1, {QPointF(1, 2.0000000000001)}));
        QVERIFY(frequency->splice(0, 1, {QPointF(1, 2.0000000000001)}));
    });
    document.engine()->undo();
    QVERIFY(amplitude->items().at(1).y() == 2.0);
    QVERIFY(frequency->items().at(0).y() == 2.0);
    document.engine()->redo();
    QVERIFY(amplitude->items().at(1).y() == 2.0000000000001);
    QVERIFY(frequency->items().at(0).y() == 2.0000000000001);
    QVERIFY(ampChanged.count() >= 9);
    QVERIFY(freqChanged.count() >= 6);
}

void DataArrayBlobStorageTest::failedDenseEditRestoresExistingCaches() {
    Document document;
    Model model(&document);
    FreeValueDataArray *edited = nullptr;
    auto *parameter = createParameter(document, model, &edited);
    auto *transform = parameter->freeTransform();
    const QList<QVariant> initial {QVariant(1), QVariant(2), QVariant(3)};
    withTransaction(document, [&] {
        QVERIFY(edited->splice(0, 0, initial));
        QVERIFY(transform->splice(0, 0, initial));
    });

    auto transaction = document.engine()->beginTransaction();
    document.setTransaction(&transaction);
    QVERIFY(edited->splice(1, 1, {QVariant(7)}));
    QVERIFY(transform->rotate(0, 1, 3));
    QVERIFY_THROWS_EXCEPTION(dini::QueryError,
        transaction.rotateBinary(parameter->handle().d, Schema::freeValueRelationDataColumn(), 0, 0, 0));
    QCOMPARE(edited->items(), initial);
    QCOMPARE(transform->items(), initial);
    transaction.rollback();
    document.setTransaction(nullptr);
}

void DataArrayBlobStorageTest::importedNoteIsCompleteWhenInserted() {
    Document document;
    Model model(&document);
    SingingClip *clip = nullptr;
    withTransaction(document, [&] {
        auto *track = model.createTrack();
        model.tracks()->insertItem(0, track);
        clip = model.createSingingClip();
        track->clips()->insertItem(clip);
    });

    opendspx::Note source;
    source.length = 120;
    source.pronunciation.original = "la";
    source.vibrato.points.amp = {{.x = 0.5, .y = 0.75}};
    int seen = 0;
    connect(clip->notes(), &NoteSequence::itemInserted, this, [&](Note *note) {
        ++seen;
        QCOMPARE(note->originalPronunciation(), QStringLiteral("la"));
        QCOMPARE(note->vibratoAmplitudeControlPoints()->items(), (QList<QPointF> {QPointF(0.5, 0.75)}));
        QCOMPARE(clip->notes()->size(), 1);
    });
    withTransaction(document, [&] { clip->notes()->fromOpenDSPX({source}); });
    QCOMPARE(seen, 1);
}

QTEST_GUILESS_MAIN(DataArrayBlobStorageTest)

#include "tst_data_array_blob_storage.moc"
