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
#include <dini/transaction.h>

#include <dspxmodelCore/Document.h>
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

QTEST_GUILESS_MAIN(DataArrayBlobStorageTest)

#include "tst_data_array_blob_storage.moc"
