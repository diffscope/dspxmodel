#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include <benchmark/benchmark.h>

#include <QBuffer>
#include <QFile>
#include <QTemporaryDir>

#include <dini/engine.h>
#include <dini/transaction.h>

#include <opendspx/param.h>

#include <dspxmodelCore/Document.h>
#include <dspxmodelORM/AnchorNode.h>
#include <dspxmodelORM/AnchorNodeSequence.h>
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

#include <dspxmodelORM/Tempo.h>
#include <dspxmodelORM/TempoSequence.h>

namespace {

using namespace dspx;

constexpr std::uint32_t noteSeed = 0x44535058;

struct GeneratedNote {
    int keyNumber = 60;
    int position = 0;
    int length = 480;
};

template <typename Func>
void withTransaction(Document &document, Func &&func) {
    auto transaction = document.engine()->beginTransaction();
    document.setTransaction(&transaction);
    std::invoke(std::forward<Func>(func));
    transaction.commit();
    document.setTransaction(nullptr);
}

int randomGap(std::mt19937 &rng) {
    std::uniform_int_distribution<int> bucketDistribution(0, 99);
    const auto bucket = bucketDistribution(rng);
    if (bucket < 80) {
        return 0;
    }
    if (bucket < 90) {
        std::uniform_int_distribution<int> negativeGapDistribution(-480, 0);
        return negativeGapDistribution(rng);
    }
    std::uniform_int_distribution<int> positiveGapDistribution(0, 480);
    return positiveGapDistribution(rng);
}

std::vector<GeneratedNote> generateNotes(int noteCount) {
    std::mt19937 rng(noteSeed);
    std::uniform_int_distribution<int> keyNumberDistribution(48, 72);
    std::uniform_int_distribution<int> lengthDistribution(240, 960);

    std::vector<GeneratedNote> notes;
    notes.reserve(static_cast<std::size_t>(noteCount));

    for (int i = 0; i < noteCount; ++i) {
        GeneratedNote note;
        note.keyNumber = keyNumberDistribution(rng);
        note.length = lengthDistribution(rng);
        if (!notes.empty()) {
            const auto &previousNote = notes.back();
            note.position = qMax(0, previousNote.position + previousNote.length + randomGap(rng));
        }
        notes.push_back(note);
    }

    return notes;
}

SingingClip *createSingingClipWithNotes(Document &document, Model &model, const std::vector<GeneratedNote> &generatedNotes) {
    SingingClip *clip = nullptr;
    withTransaction(document, [&] {
        auto *track = model.createTrack();
        model.tracks()->insertItem(0, track);

        clip = model.createSingingClip();
        clip->setPosition(0);
        clip->setClipStart(0);
        track->clips()->insertItem(clip);

        for (const auto &generatedNote : generatedNotes) {
            auto *note = model.createNote();
            note->setKeyNumber(generatedNote.keyNumber);
            note->setLength(generatedNote.length);
            note->setPosition(generatedNote.position);
            clip->notes()->insertItem(note);
        }

        if (!generatedNotes.empty()) {
            const auto &lastNote = generatedNotes.back();
            const auto clipLength = lastNote.position + lastNote.length;
            clip->setLength(clipLength);
            clip->setClipLength(clipLength);
        }
    });

    return clip;
}

void buildModelWithSingingClipAndNotes(const std::vector<GeneratedNote> &generatedNotes) {
    Document document;
    Model model(&document);

    createSingingClipWithNotes(document, model, generatedNotes);

    benchmark::DoNotOptimize(model.tracks()->size());
    benchmark::ClobberMemory();
}

void addNoteCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_CreateModelWithSingingClipAndNotes(benchmark::State &state) {
    const auto noteCount = static_cast<int>(state.range(0));
    const auto generatedNotes = generateNotes(noteCount);
    for (auto _ : state) {
        buildModelWithSingingClipAndNotes(generatedNotes);
    }
    state.SetItemsProcessed(state.iterations() * noteCount);
}

BENCHMARK(BM_CreateModelWithSingingClipAndNotes)->Apply(addNoteCounts);

void shiftAllNotePositions(Document &document, SingingClip *clip, int offset) {
    withTransaction(document, [&] {
        QVector<Note *> notes;
        std::ranges::copy(clip->notes()->asRange(), std::back_inserter(notes));
        for (auto *note : notes) {
            note->setPosition(note->position() + offset);
        }
    });
}

void shiftNoteCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_ShiftAllNotePositions(benchmark::State &state) {
    const auto noteCount = static_cast<int>(state.range(0));
    const auto generatedNotes = generateNotes(noteCount);
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        auto *clip = createSingingClipWithNotes(document, model, generatedNotes);
        state.ResumeTiming();

        shiftAllNotePositions(document, clip, 240);

        benchmark::DoNotOptimize(clip->notes()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * noteCount);
}

BENCHMARK(BM_ShiftAllNotePositions)->Apply(shiftNoteCounts);

void removeAllNotes(Document &document, SingingClip *clip) {
    withTransaction(document, [&] {
        QVector<Note *> notes;
        std::ranges::copy(clip->notes()->asRange(), std::back_inserter(notes));
        for (auto it = notes.rbegin(); it != notes.rend(); ++it) {
            clip->notes()->removeItem(*it);
        }
    });
}

void removeNoteCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_RemoveAllNotes(benchmark::State &state) {
    const auto noteCount = static_cast<int>(state.range(0));
    const auto generatedNotes = generateNotes(noteCount);
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        auto *clip = createSingingClipWithNotes(document, model, generatedNotes);
        state.ResumeTiming();

        removeAllNotes(document, clip);

        benchmark::DoNotOptimize(clip->notes()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * noteCount);
}

BENCHMARK(BM_RemoveAllNotes)->Apply(removeNoteCounts);

void BM_RemoveAllNotesWithUndoRedo(benchmark::State &state) {
    const auto noteCount = static_cast<int>(state.range(0));
    const auto generatedNotes = generateNotes(noteCount);
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        auto *clip = createSingingClipWithNotes(document, model, generatedNotes);
        state.ResumeTiming();

        removeAllNotes(document, clip);
        document.engine()->undo();
        document.engine()->redo();

        benchmark::DoNotOptimize(clip->notes()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * noteCount);
}

BENCHMARK(BM_RemoveAllNotesWithUndoRedo)->Apply(removeNoteCounts);

void createTracks(Document &document, Model &model, int trackCount) {
    withTransaction(document, [&] {
        for (int i = 0; i < trackCount; ++i) {
            auto *track = model.createTrack();
            model.tracks()->insertItem(model.tracks()->size(), track);
        }
    });
}

void buildModelWithTracks(int trackCount) {
    Document document;
    Model model(&document);

    createTracks(document, model, trackCount);

    benchmark::DoNotOptimize(model.tracks()->size());
    benchmark::ClobberMemory();
}

void addTrackCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_CreateModelWithTracks(benchmark::State &state) {
    const auto trackCount = static_cast<int>(state.range(0));
    for (auto _ : state) {
        buildModelWithTracks(trackCount);
    }
    state.SetItemsProcessed(state.iterations() * trackCount);
}

BENCHMARK(BM_CreateModelWithTracks)->Apply(addTrackCounts);

void removeAllTracks(Document &document, Model &model) {
    withTransaction(document, [&] {
        while (model.tracks()->size() > 0) {
            model.tracks()->removeItem(model.tracks()->size() - 1);
        }
    });
}

void removeTrackCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_RemoveAllTracksFromEnd(benchmark::State &state) {
    const auto trackCount = static_cast<int>(state.range(0));
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        createTracks(document, model, trackCount);
        state.ResumeTiming();

        removeAllTracks(document, model);

        benchmark::DoNotOptimize(model.tracks()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * trackCount);
}

BENCHMARK(BM_RemoveAllTracksFromEnd)->Apply(removeTrackCounts);

constexpr double defaultTempoValue = 120.0;

void createTempos(Document &document, Model &model, int tempoCount) {
    withTransaction(document, [&] {
        for (int i = 0; i < tempoCount; ++i) {
            auto *tempo = model.createTempo();
            tempo->setPosition(i);
            tempo->setValue(defaultTempoValue);
            model.tempos()->insertItem(tempo);
        }
    });
}

void buildModelWithTempos(int tempoCount) {
    Document document;
    Model model(&document);

    createTempos(document, model, tempoCount);

    benchmark::DoNotOptimize(model.tempos()->size());
    benchmark::ClobberMemory();
}

void addTempoCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_CreateModelWithTempos(benchmark::State &state) {
    const auto tempoCount = static_cast<int>(state.range(0));
    for (auto _ : state) {
        buildModelWithTempos(tempoCount);
    }
    state.SetItemsProcessed(state.iterations() * tempoCount);
}

BENCHMARK(BM_CreateModelWithTempos)->Apply(addTempoCounts);

void shiftAllTempoPositions(Document &document, Model &model, int offset) {
    withTransaction(document, [&] {
        QVector<Tempo *> tempos;
        std::ranges::copy(model.tempos()->asRange(), std::back_inserter(tempos));
        for (auto it = tempos.rbegin(); it != tempos.rend(); ++it) {
            auto *tempo = *it;
            tempo->setPosition(tempo->position() + offset);
        }
    });
}

void shiftTempoCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_ShiftAllTempoPositions(benchmark::State &state) {
    const auto tempoCount = static_cast<int>(state.range(0));
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        createTempos(document, model, tempoCount);
        state.ResumeTiming();

        shiftAllTempoPositions(document, model, 240);

        benchmark::DoNotOptimize(model.tempos()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * tempoCount);
}

BENCHMARK(BM_ShiftAllTempoPositions)->Apply(shiftTempoCounts);

void removeAllTempos(Document &document, Model &model) {
    withTransaction(document, [&] {
        QVector<Tempo *> tempos;
        std::ranges::copy(model.tempos()->asRange(), std::back_inserter(tempos));
        for (auto it = tempos.rbegin(); it != tempos.rend(); ++it) {
            model.tempos()->removeItem(*it);
        }
    });
}

void removeTempoCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(10)->Arg(20)->Arg(50)->Arg(100)->Arg(200)->Arg(500)->Arg(1000)->Arg(2000);
}

void BM_RemoveAllTempos(benchmark::State &state) {
    const auto tempoCount = static_cast<int>(state.range(0));
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        createTempos(document, model, tempoCount);
        state.ResumeTiming();

        removeAllTempos(document, model);

        benchmark::DoNotOptimize(model.tempos()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * tempoCount);
}

BENCHMARK(BM_RemoveAllTempos)->Apply(removeTempoCounts);

constexpr std::uint32_t freeValueSeed = 0x46564152;

struct GeneratedFreeValueSplice {
    QList<QVariant> initialValues;
    QList<QVariant> insertedValues;
    int index = 0;
};

QList<QVariant> generateFreeValues(int valueCount, std::mt19937 &rng) {
    std::uniform_int_distribution<int> valueDistribution(-1000, 1000);

    QList<QVariant> values;
    values.reserve(valueCount);
    for (int i = 0; i < valueCount; ++i) {
        values.append(QVariant(valueDistribution(rng)));
    }
    return values;
}

GeneratedFreeValueSplice generateFreeValueSplice(int dataSize) {
    std::mt19937 rng(freeValueSeed + static_cast<std::uint32_t>(dataSize));
    std::uniform_int_distribution<int> indexDistribution(0, dataSize * 8);

    return {
        .initialValues = generateFreeValues(dataSize * 10, rng),
        .insertedValues = generateFreeValues(dataSize, rng),
        .index = indexDistribution(rng),
    };
}

FreeValueDataArray *createFreeValueDataArray(Document &document, Model &model, const QList<QVariant> &values) {
    FreeValueDataArray *array = nullptr;
    withTransaction(document, [&] {
        auto *parameter = model.createParameter();
        array = parameter->freeEdited();
        array->splice(0, 0, values);
    });
    document.engine()->clearUndoHistory();
    return array;
}

FreeValueDataArray *createInternalFreeValueDataArray(Document &document, Model &model, const QList<QVariant> &values) {
    FreeValueDataArray *array = nullptr;
    withTransaction(document, [&] {
        auto *parameter = model.createParameter();
        array = parameter->original();
        array->splice(0, 0, values);
    });
    document.engine()->clearUndoHistory();
    return array;
}

void spliceFreeValueDataArray(Document &document,
                              FreeValueDataArray *array,
                              int index,
                              int removedValueCount,
                              const QList<QVariant> &insertedValues) {
    withTransaction(document, [&] {
        array->splice(index, removedValueCount, insertedValues);
    });
}

void addFreeValueDataSizes(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(100)->Arg(500)->Arg(1000)->Arg(5000)->Arg(10000)->Arg(50000);
}

void BM_SpliceFreeValueDataArray(benchmark::State &state) {
    const auto dataSize = static_cast<int>(state.range(0));
    const auto generatedSplice = generateFreeValueSplice(dataSize);
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        auto *array = createFreeValueDataArray(document, model, generatedSplice.initialValues);
        state.ResumeTiming();

        spliceFreeValueDataArray(document, array, generatedSplice.index, dataSize * 2, generatedSplice.insertedValues);

        benchmark::DoNotOptimize(array->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * dataSize);
}

BENCHMARK(BM_SpliceFreeValueDataArray)->Apply(addFreeValueDataSizes);

void BM_SpliceFreeValueDataArrayLoadSnapshot(benchmark::State &state) {
    const auto dataSize = static_cast<int>(state.range(0));
    const auto generatedSplice = generateFreeValueSplice(dataSize);
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        auto *array = createFreeValueDataArray(document, model, generatedSplice.initialValues);
        spliceFreeValueDataArray(document, array, generatedSplice.index, dataSize * 2, generatedSplice.insertedValues);

        QBuffer snapshot;
        snapshot.open(QIODevice::ReadWrite);
        document.writeSnapshot(&snapshot);
        snapshot.seek(0);
        state.ResumeTiming();

        std::unique_ptr<Document> restoredDocument(Document::restore(&snapshot));

        benchmark::DoNotOptimize(restoredDocument.get());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * dataSize);
}

BENCHMARK(BM_SpliceFreeValueDataArrayLoadSnapshot)->Apply(addFreeValueDataSizes);

void BM_SpliceInternalFreeValueDataArray(benchmark::State &state) {
    const auto dataSize = static_cast<int>(state.range(0));
    const auto generatedSplice = generateFreeValueSplice(dataSize);
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        auto *array = createInternalFreeValueDataArray(document, model, generatedSplice.initialValues);
        state.ResumeTiming();

        spliceFreeValueDataArray(document, array, generatedSplice.index, dataSize * 2, generatedSplice.insertedValues);

        benchmark::DoNotOptimize(array->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * dataSize);
}

BENCHMARK(BM_SpliceInternalFreeValueDataArray)->Apply(addFreeValueDataSizes);

void BM_SpliceFreeValueDataArrayWithUndoRedo(benchmark::State &state) {
    const auto dataSize = static_cast<int>(state.range(0));
    const auto generatedSplice = generateFreeValueSplice(dataSize);
    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        auto *array = createFreeValueDataArray(document, model, generatedSplice.initialValues);
        state.ResumeTiming();

        spliceFreeValueDataArray(document, array, generatedSplice.index, dataSize * 2, generatedSplice.insertedValues);
        document.engine()->undo();
        document.engine()->redo();

        benchmark::DoNotOptimize(array->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * dataSize);
}

BENCHMARK(BM_SpliceFreeValueDataArrayWithUndoRedo)->Apply(addFreeValueDataSizes);

struct SingingClipWithTrack {
    Track *track = nullptr;
    SingingClip *clip = nullptr;
};

SingingClipWithTrack createSingingClipWithFreeEditedPitchValues(Document &document,
                                                                Model &model,
                                                                const QList<QVariant> &values) {
    SingingClipWithTrack result;
    withTransaction(document, [&] {
        result.track = model.createTrack();
        model.tracks()->insertItem(0, result.track);

        result.clip = model.createSingingClip();
        result.track->clips()->insertItem(result.clip);

        auto *pitch = model.createParameter();
        result.clip->parameters()->insertItem(QStringLiteral("pitch"), pitch);
        pitch->freeEdited()->splice(0, 0, values);
    });
    document.engine()->clearUndoHistory();
    return result;
}

void removeAndDestroySingingClip(Document &document, Model &model, Track *track, SingingClip *clip) {
    withTransaction(document, [&] {
        track->clips()->removeItem(clip);
        model.destroyItem(clip);
    });
}

void addFreeEditedPitchValueCounts(benchmark::internal::Benchmark *benchmark) {
    benchmark->Arg(1000)->Arg(5000)->Arg(10000)->Arg(50000)->Arg(100000)->Arg(500000);
}

void BM_RemoveAndDestroySingingClipWithFreeEditedPitchValues(benchmark::State &state) {
    const auto valueCount = static_cast<int>(state.range(0));
    std::mt19937 rng(freeValueSeed + static_cast<std::uint32_t>(valueCount));
    const auto values = generateFreeValues(valueCount, rng);

    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        const auto fixture = createSingingClipWithFreeEditedPitchValues(document, model, values);
        state.ResumeTiming();

        removeAndDestroySingingClip(document, model, fixture.track, fixture.clip);

        benchmark::DoNotOptimize(fixture.track->clips()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * valueCount);
}

BENCHMARK(BM_RemoveAndDestroySingingClipWithFreeEditedPitchValues)->Apply(addFreeEditedPitchValueCounts);

void BM_RemoveAndDestroySingingClipWithFreeEditedPitchValuesWithUndoRedo(benchmark::State &state) {
    const auto valueCount = static_cast<int>(state.range(0));
    std::mt19937 rng(freeValueSeed + static_cast<std::uint32_t>(valueCount));
    const auto values = generateFreeValues(valueCount, rng);

    for (auto _ : state) {
        state.PauseTiming();
        Document document;
        Model model(&document);
        const auto fixture = createSingingClipWithFreeEditedPitchValues(document, model, values);
        state.ResumeTiming();

        removeAndDestroySingingClip(document, model, fixture.track, fixture.clip);
        document.engine()->undo();
        document.engine()->redo();

        benchmark::DoNotOptimize(fixture.track->clips()->size());
        benchmark::ClobberMemory();
    }
    state.SetItemsProcessed(state.iterations() * valueCount);
}

BENCHMARK(BM_RemoveAndDestroySingingClipWithFreeEditedPitchValuesWithUndoRedo)->Apply(addFreeEditedPitchValueCounts);

opendspx::Param generateAnchorGroup(int count) {
    opendspx::Param source;
    if (count == 0) {
        return source;
    }
    std::vector<opendspx::AnchorNode> nodes;
    nodes.reserve(count);
    using Interpolation = opendspx::AnchorNode::Interpolation;
    for (int i = 0; i < count; ++i) {
        nodes.push_back({.interp = i + 1 == count ? Interpolation::None : Interpolation::Linear,
                         .x = 5 * i,
                         .y = 1'000 + i});
    }
    source.edited.push_back(std::make_shared<opendspx::ParamCurveAnchor>(0, std::move(nodes)));
    return source;
}

void BM_DestroySingingClipWithOrderedChildren(benchmark::State &state) {
    const auto notes = generateNotes(static_cast<int>(state.range(0)));
    const auto anchors = generateAnchorGroup(static_cast<int>(state.range(1)));
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *clip = createSingingClipWithNotes(document, model, notes);
            auto *clips = clip->clipSequence();
            withTransaction(document, [&] {
                auto *parameter = model.createParameter();
                clip->parameters()->insertItem(QStringLiteral("pitch"), parameter);
                parameter->fromOpenDSPX(anchors);
            });
            auto transaction = document.engine()->beginTransaction();
            document.setTransaction(&transaction);

            state.ResumeTiming();
            const bool destroyed = model.destroyItem(clip);
            state.PauseTiming();

            if (!destroyed || clips->size() != 0) {
                state.SkipWithError("Clip was not destroyed");
                return;
            }
            transaction.commit();
            document.setTransaction(nullptr);
        }
        state.ResumeTiming();
    }
}

BENCHMARK(BM_DestroySingingClipWithOrderedChildren)
    ->ArgNames({"notes", "anchors"})
    ->Args({256, 0})
    ->Args({1024, 0})
    ->Args({0, 512})
    ->Args({0, 2048})
    ->Args({1024, 2432})
    ->UseRealTime();

void BM_DestroySelectedAnchorGroup(benchmark::State &state) {
    const int count = static_cast<int>(state.range(0));
    const bool detachFirst = state.range(1) != 0;
    const auto anchors = generateAnchorGroup(count);
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            Parameter *parameter = nullptr;
            withTransaction(document, [&] {
                parameter = model.createParameter();
                parameter->fromOpenDSPX(anchors);
            });
            auto *sequence = parameter->anchorEdited();
            const auto selection = sequence->slice(0, count * 5);
            if (selection.size() != count) {
                state.SkipWithError("Unexpected anchor group size");
                return;
            }
            auto transaction = document.engine()->beginTransaction();
            document.setTransaction(&transaction);

            state.ResumeTiming();
            for (auto *node : selection) {
                if ((detachFirst && !sequence->removeItem(node)) || !model.destroyItem(node)) {
                    state.SkipWithError("Anchor was not destroyed");
                    return;
                }
            }
            state.PauseTiming();

            if (sequence->size() != 0) {
                state.SkipWithError("Anchor group was not emptied");
                return;
            }
            transaction.commit();
            document.setTransaction(nullptr);
        }
        state.ResumeTiming();
    }
}

BENCHMARK(BM_DestroySelectedAnchorGroup)
    ->ArgNames({"anchors", "detach_first"})
    ->Args({512, 0})
    ->Args({512, 1})
    ->Args({2432, 0})
    ->Args({2432, 1})
    ->UseRealTime();

void BM_FreeValueLocalEditsWithHistoryAndRecoveryLog(benchmark::State &state) {
    constexpr int gestures = 24;
    constexpr int patchesPerGesture = 4;
    const auto samples = static_cast<int>(state.range(0));
    const QList<QVariant> initial(samples, QVariant(5));
    const QList<QVariant> patch {QVariant(7), QVariant(), QVariant(9)};
    double logBytes = 0;
    double historyBytes = 0;
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *array = createFreeValueDataArray(document, model, initial);
            QTemporaryDir scratch;
            QFile log(scratch.filePath(QStringLiteral("commit.log")));
            if (!scratch.isValid() || !log.open(QIODevice::WriteOnly | QIODevice::Unbuffered)) {
                state.SkipWithError("could not open recovery log");
                break;
            }
            document.setCommitLogDevice(&log);
            state.ResumeTiming();

            for (int gesture = 0; gesture < gestures; ++gesture) {
                withTransaction(document, [&] {
                    for (int segment = 0; segment < patchesPerGesture; ++segment) {
                        const int index = (segment + 1) * (samples / 5) + gesture * 4;
                        array->splice(index, static_cast<int>(patch.size()), patch);
                    }
                });
            }

            state.PauseTiming();
            for (const auto &step : document.engine()->undoHistory()) {
                historyBytes += static_cast<double>(step.changeSet().serialize().size());
            }
            logBytes += static_cast<double>(log.size());
            document.setCommitLogDevice(nullptr);
        }
        state.ResumeTiming();
    }
    state.counters["history_wire_bytes"] = benchmark::Counter(historyBytes, benchmark::Counter::kAvgIterations);
    state.counters["log_bytes"] = benchmark::Counter(logBytes, benchmark::Counter::kAvgIterations);
}

BENCHMARK(BM_FreeValueLocalEditsWithHistoryAndRecoveryLog)->Arg(5000)->Arg(50000)->Arg(500000)->UseRealTime();

void BM_UndoEqualLengthFreeValueSplice(benchmark::State &state) {
    const auto samples = static_cast<int>(state.range(0));
    QList<QVariant> before(samples, QVariant());
    auto after = before;
    before[0] = QVariant(3);
    before[samples - 1] = QVariant(4);
    after[samples / 2] = QVariant(9);
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *array = createFreeValueDataArray(document, model, before);
            spliceFreeValueDataArray(document, array, 0, samples, after);
            state.ResumeTiming();
            document.engine()->undo();
            benchmark::DoNotOptimize(array->size());
            state.PauseTiming();
            document.engine()->clearUndoHistory();
        }
        state.ResumeTiming();
    }
}

BENCHMARK(BM_UndoEqualLengthFreeValueSplice)->Arg(5000)->Arg(50000)->Arg(500000);

void BM_EditNoteWithDenseVibrato(benchmark::State &state) {
    const auto points = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, {{60, 0, 480}});
    auto *note = clip->notes()->firstItem();
    withTransaction(document, [&] {
        const QList<QPointF> controlPoints(points, QPointF(0.5, 1.0));
        note->vibratoAmplitudeControlPoints()->splice(0, 0, controlPoints);
        note->vibratoFrequencyControlPoints()->splice(0, 0, controlPoints);
    });
    document.engine()->clearUndoHistory();

    for (auto _ : state) {
        withTransaction(document, [&] { note->setPosition(1 - note->position()); });
        benchmark::DoNotOptimize(note->position());
        document.engine()->clearUndoHistory();
    }
}

BENCHMARK(BM_EditNoteWithDenseVibrato)->Arg(0)->Arg(1000)->Arg(50000);

} // namespace
