#include <algorithm>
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

#include <opendspx/note.h>
#include <opendspx/dynamicmixinganchor.h>
#include <opendspx/label.h>
#include <opendspx/param.h>
#include <opendspx/phoneme.h>
#include <opendspx/track.h>

#include <dspxmodelCore/Document.h>
#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/AnchorNode.h>
#include <dspxmodelORM/AnchorNodeSequence.h>
#include <dspxmodelORM/ClipSequence.h>
#include <dspxmodelORM/DynamicMixingAnchor.h>
#include <dspxmodelORM/DynamicMixingAnchorSequence.h>
#include <dspxmodelORM/FreeValueDataArray.h>
#include <dspxmodelORM/Label.h>
#include <dspxmodelORM/LabelSequence.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Note.h>
#include <dspxmodelORM/NoteSequence.h>
#include <dspxmodelORM/Parameter.h>
#include <dspxmodelORM/ParameterMap.h>
#include <dspxmodelORM/PhonemeSequence.h>
#include <dspxmodelORM/SingingClip.h>
#include <dspxmodelORM/Sources.h>
#include <dspxmodelORM/Track.h>
#include <dspxmodelORM/TrackList.h>
#include <dspxmodelORM/VibratoPointDataArray.h>
#include <dspxmodelPropertyMapper/NotePropertyMapper.h>
#include <dspxmodelSelectionModel/ClipSelectionModel.h>
#include <dspxmodelSelectionModel/NoteSelectionModel.h>
#include <dspxmodelSelectionModel/SelectionModel.h>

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

template <typename Edit>
void measureModelBatch(benchmark::State &state, Document &document, bool batched, std::int64_t operations, Edit edit,
                       dini::Transaction::BatchMode mode = dini::Transaction::BatchMode::Coalesced) {
    for (auto _ : state) {
        auto transaction = document.engine()->beginTransaction(dini::TransactionOptions {.undoable = false});
        document.setTransaction(&transaction);
        if (batched) {
            transaction.beginBatch(mode);
        }
        edit();
        if (batched) {
            transaction.applyBatch();
        }
        transaction.commit();
        document.setTransaction(nullptr);
    }
    state.SetItemsProcessed(state.iterations() * operations);
}

void BM_NoteSettersBatch(benchmark::State &state, bool batched) {
    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, generateNotes(static_cast<int>(state.range(0))));
    const auto range = clip->notes()->asRange();
    const QList<Note *> notes(range.begin(), range.end());
    int centShift = 0;
    measureModelBatch(state, document, batched, 2 * notes.size(), [&] {
        for (auto *note : notes) {
            note->setCentShift(centShift + 1);
            note->setCentShift(centShift);
        }
        centShift = 1 - centShift;
    });
}

void BM_NoteMembershipBatch(benchmark::State &state, bool batched) {
    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, {});
    auto *sequence = clip->notes();
    QList<Note *> notes;
    withTransaction(document, [&] {
        for (int i = 0; i < state.range(0); ++i) {
            auto *note = model.createNote();
            note->setPosition(i * 480);
            note->setLength(240);
            notes.append(note);
        }
    });
    measureModelBatch(state, document, batched, 2 * notes.size(), [&] {
        for (auto *note : notes) {
            sequence->insertItem(note);
        }
        for (auto *note : notes) {
            sequence->removeItem(note);
        }
    });
}

void BM_DenseArrayEditsBatch(benchmark::State &state, bool batched) {
    Document document;
    Model model(&document);
    auto *array = createFreeValueDataArray(document, model, QList<QVariant>(4096, QVariant(1)));
    const QList<QVariant> replacement {1, 2, 3, 4};
    measureModelBatch(state, document, batched, 2 * state.range(0), [&] {
        for (int i = 0; i < state.range(0); ++i) {
            array->splice(i, 4, replacement);
            array->rotate(i, i + 2, i + 4);
        }
    });
}

void BM_AdjacentDenseSplices(benchmark::State &state, bool vibrato, bool batched, dini::Transaction::BatchMode mode) {
    const auto count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    bool shifted = false;
    if (vibrato) {
        auto *clip = createSingingClipWithNotes(document, model, {{60, 0, 480}});
        auto *array = clip->notes()->firstItem()->vibratoAmplitudeControlPoints();
        withTransaction(document, [&] { array->splice(0, 0, QList<QPointF>(count * 4, QPointF(0.5, 1.0))); });
        measureModelBatch(state, document, batched, count, [&] {
            shifted = !shifted;
            const QList<QPointF> replacement(4, QPointF(0.5, shifted ? 0.75 : 1.0));
            for (int i = 0; i < count; ++i) array->splice(i * 4, 4, replacement);
        }, mode);
    } else {
        auto *array = createFreeValueDataArray(document, model, QList<QVariant>(count * 4, QVariant(1)));
        measureModelBatch(state, document, batched, count, [&] {
            shifted = !shifted;
            const QList<QVariant> replacement(4, QVariant(shifted ? 2 : 1));
            for (int i = 0; i < count; ++i) array->splice(i * 4, 4, replacement);
        }, mode);
    }
}

using BatchMode = dini::Transaction::BatchMode;
BENCHMARK_CAPTURE(BM_AdjacentDenseSplices, FreeImmediate, false, false, BatchMode::Sequential)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_AdjacentDenseSplices, FreeSequential, false, true, BatchMode::Sequential)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_AdjacentDenseSplices, FreeCoalesced, false, true, BatchMode::Coalesced)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_AdjacentDenseSplices, VibratoImmediate, true, false, BatchMode::Sequential)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_AdjacentDenseSplices, VibratoSequential, true, true, BatchMode::Sequential)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_AdjacentDenseSplices, VibratoCoalesced, true, true, BatchMode::Coalesced)->Arg(64)->Arg(1024);

BENCHMARK_CAPTURE(BM_NoteSettersBatch, Immediate, false)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_NoteSettersBatch, Batched, true)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_NoteMembershipBatch, Immediate, false)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_NoteMembershipBatch, Batched, true)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_DenseArrayEditsBatch, Immediate, false)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_DenseArrayEditsBatch, Batched, true)->Arg(64)->Arg(1024);

enum class EditSubmission {
    Separate,
    DeferredSeparate,
    Combined,
    DeferredCombined,
};

void BM_EditNoteGeometry(benchmark::State &state, EditSubmission submission) {
    const auto count = static_cast<int>(state.range(0));
    const auto positionFor = [](int i, bool shifted) {
        return 120 + 480 * i + (shifted ? (i % 2 == 0 ? 144 : -144) : 0);
    };
    const auto lengthFor = [](bool shifted) { return shifted ? 540 : 360; };
    std::vector<GeneratedNote> input;
    input.reserve(count);
    for (int i = 0; i < count; ++i) {
        input.push_back({.position = positionFor(i, false), .length = lengthFor(false)});
    }

    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, input);
    const auto range = clip->notes()->asRange();
    const QList<Note *> notes(range.begin(), range.end());
    const bool batched = submission == EditSubmission::DeferredSeparate || submission == EditSubmission::DeferredCombined;
    const bool combined = submission == EditSubmission::Combined || submission == EditSubmission::DeferredCombined;
    const auto positionColumn = Schema::notePositionColumn();
    const auto lengthColumn = Schema::noteLengthColumn();
    bool shifted = false;
    measureModelBatch(state, document, batched, count, [&] {
        shifted = !shifted;
        const auto length = lengthFor(shifted);
        if (combined) {
            auto *transaction = document.transaction();
            for (int i = 0; i < count; ++i) {
                transaction->update(static_cast<dini::ItemId>(notes[i]->handle().d), {
                    {.column = positionColumn, .value = dini::Value(std::int64_t {positionFor(i, shifted)})},
                    {.column = lengthColumn, .value = dini::Value(std::int64_t {length})},
                });
            }
        } else {
            for (int i = 0; i < count; ++i) {
                notes[i]->setPosition(positionFor(i, shifted));
                notes[i]->setLength(length);
            }
        }
    });
    for (int i = 0; i < count; ++i) {
        auto *note = notes[i];
        if (note->position() != positionFor(i, shifted) || note->length() != lengthFor(shifted) ||
            note->overlapped() != shifted || note->previousItem() != (i == 0 ? nullptr : notes[i - 1]) ||
            note->nextItem() != (i + 1 == count ? nullptr : notes[i + 1])) {
            state.SkipWithError("Note geometry, overlap or links differ from the expected result");
            break;
        }
    }
}

void BM_ReplaceFreeValueRange(benchmark::State &state, EditSubmission submission) {
    const auto count = static_cast<int>(state.range(0));
    constexpr int first = 512;
    Document document;
    Model model(&document);
    auto *array = createFreeValueDataArray(document, model, QList<QVariant>(4096, QVariant(1)));
    const QList<QVariant> singleValues[] {{1}, {2}};
    const QList<QVariant> ranges[] {QList<QVariant>(count, QVariant(1)), QList<QVariant>(count, QVariant(2))};
    const bool batched = submission == EditSubmission::DeferredSeparate || submission == EditSubmission::DeferredCombined;
    const bool combined = submission == EditSubmission::Combined || submission == EditSubmission::DeferredCombined;
    int replacement = 0;
    measureModelBatch(state, document, batched, count, [&] {
        replacement = 1 - replacement;
        if (combined) {
            array->splice(first, count, ranges[replacement]);
        } else {
            for (int i = 0; i < count; ++i) {
                array->splice(first + i, 1, singleValues[replacement]);
            }
        }
    });
    if (array->size() != 4096 || array->slice(first, count) != ranges[replacement] ||
        array->slice(first - 1, 1) != singleValues[0] || array->slice(first + count, 1) != singleValues[0]) {
        state.SkipWithError("Free values differ from the expected result");
    }
}

BENCHMARK_CAPTURE(BM_EditNoteGeometry, SeparateSetters, EditSubmission::Separate)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_EditNoteGeometry, BatchedSetters, EditSubmission::DeferredSeparate)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_EditNoteGeometry, SingleMultiColumnUpdate, EditSubmission::Combined)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_EditNoteGeometry, BatchedMultiColumnUpdates, EditSubmission::DeferredCombined)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_ReplaceFreeValueRange, SingleSampleSplices, EditSubmission::Separate)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_ReplaceFreeValueRange, BatchedSampleSplices, EditSubmission::DeferredSeparate)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_ReplaceFreeValueRange, SingleRangeSplice, EditSubmission::Combined)->Arg(64)->Arg(1024);
BENCHMARK_CAPTURE(BM_ReplaceFreeValueRange, BatchedRangeSplice, EditSubmission::DeferredCombined)->Arg(64)->Arg(1024);

// Use the same transaction boundaries and deferred membership writes as DspxProject::Document.
template <typename Edit>
bool submitDiffScopeBatch(Document &document, bool batched, Edit edit) {
    auto *transaction = document.transaction();
    if (batched)
        transaction->beginBatch();
    if (!edit()) {
        if (batched)
            transaction->discardBatch();
        return false;
    }
    if (batched)
        transaction->applyBatch();
    return true;
}

template <typename Edit>
void measureDiffScopeRepeatedEdit(benchmark::State &state, Document &document, int count, Edit edit) {
    for (auto _ : state) {
        withTransaction(document, edit);
        state.PauseTiming();
        document.engine()->clearUndoHistory();
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_DiffScopeDeleteSelectedNotes(benchmark::State &state, bool batched) {
    const auto count = static_cast<int>(state.range(0));
    const auto generated = generateNotes(count);
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            SelectionModel selection(&model);
            auto *clip = createSingingClipWithNotes(document, model, generated);
            for (auto *note : clip->notes()->asRange())
                selection.select(note, SelectionModel::Select);
            state.ResumeTiming();
            bool succeeded = false;
            withTransaction(document, [&] {
                succeeded = submitDiffScopeBatch(document, batched, [&] {
                    for (auto *note : selection.noteSelectionModel()->selectedItems()) {
                        if (note->noteSequence() && !model.destroyItem(note))
                            return false;
                    }
                    return true;
                });
            });
            state.PauseTiming();
            if (!succeeded || clip->notes()->size() || selection.hasSelection()) {
                state.SkipWithError("Selected notes were not deleted");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_DiffScopeDeleteSelectedClips(benchmark::State &state, bool batched) {
    const int clipCount = static_cast<int>(state.range(0));
    const int noteCount = static_cast<int>(state.range(1));
    const int anchorCount = static_cast<int>(state.range(2));
    const auto notes = generateNotes(noteCount);
    const auto anchors = generateAnchorGroup(anchorCount);
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            SelectionModel selection(&model);
            QList<Track *> tracks;
            for (int i = 0; i < clipCount; ++i) {
                auto *clip = createSingingClipWithNotes(document, model, notes);
                tracks.append(clip->clipSequence()->track());
                withTransaction(document, [&] {
                    auto *parameter = model.createParameter();
                    clip->parameters()->insertItem(QStringLiteral("pitch"), parameter);
                    parameter->fromOpenDSPX(anchors);
                });
                selection.select(clip, SelectionModel::Select);
            }
            state.ResumeTiming();
            bool succeeded = false;
            withTransaction(document, [&] {
                succeeded = submitDiffScopeBatch(document, batched, [&] {
                    for (auto *clip : selection.clipSelectionModel()->selectedItems()) {
                        if (clip->clipSequence() && !model.destroyItem(clip))
                            return false;
                    }
                    return true;
                });
            });
            state.PauseTiming();
            if (!succeeded || selection.hasSelection() || std::ranges::any_of(tracks, [](auto *track) { return track->clips()->size() != 0; })) {
                state.SkipWithError("Selected clips were not deleted");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * clipCount);
}

void BM_DiffScopeDeleteSelectedAnchors(benchmark::State &state, bool grouped) {
    const auto count = static_cast<int>(state.range(0));
    const auto anchors = generateAnchorGroup(count);
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *clip = createSingingClipWithNotes(document, model, {});
            Parameter *parameter = nullptr;
            withTransaction(document, [&] {
                parameter = model.createParameter();
                clip->parameters()->insertItem(QStringLiteral("pitch"), parameter);
                parameter->fromOpenDSPX(anchors);
            });
            QList<EntityObject *> selected;
            for (auto *node : parameter->anchorEdited()->asRange()) selected.append(node);
            state.ResumeTiming();
            bool succeeded = true;
            withTransaction(document, [&] {
                succeeded = submitDiffScopeBatch(document, grouped, [&] {
                    for (auto *node : selected) {
                        if (!model.destroyItem(node)) return false;
                    }
                    return true;
                });
            });
            state.PauseTiming();
            if (!succeeded || parameter->anchorEdited()->size()) {
                state.SkipWithError("Selected anchors were not deleted");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_DiffScopeDeleteSelectedTracks(benchmark::State &state, bool grouped) {
    const auto count = static_cast<int>(state.range(0));
    const auto notes = generateNotes(static_cast<int>(state.range(1)));
    const auto anchors = generateAnchorGroup(static_cast<int>(state.range(2)));
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            QList<EntityObject *> selected;
            for (int i = 0; i < count; ++i) {
                auto *clip = createSingingClipWithNotes(document, model, notes);
                selected.prepend(clip->clipSequence()->track());
                withTransaction(document, [&] {
                    auto *parameter = model.createParameter();
                    clip->parameters()->insertItem(QStringLiteral("pitch"), parameter);
                    parameter->fromOpenDSPX(anchors);
                });
            }
            state.ResumeTiming();
            bool succeeded = true;
            withTransaction(document, [&] {
                succeeded = submitDiffScopeBatch(document, grouped, [&] {
                    for (auto *track : selected) {
                        if (!model.destroyItem(track)) return false;
                    }
                    return true;
                });
            });
            state.PauseTiming();
            if (!succeeded || model.tracks()->size()) {
                state.SkipWithError("Selected tracks were not deleted");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_DiffScopeMoveSelectedNotes(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    SelectionModel selection(&model);
    auto *clip = createSingingClipWithNotes(document, model, generateNotes(count));
    for (auto *note : clip->notes()->asRange())
        selection.select(note, SelectionModel::Select);
    struct Move {
        Note *note;
        int position;
        int key;
        int length;
    };
    QList<Move> moves;
    for (auto *note : selection.noteSelectionModel()->selectedItems())
        moves.append({note, note->position(), note->keyNumber(), note->length()});
    bool shifted = false;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        shifted = !shifted;
        const int delta = shifted ? 120 : 0;
        submitDiffScopeBatch(document, batched, [&] {
            for (const auto &move : std::as_const(moves)) {
                auto *note = move.note;
                const int length = move.length + delta;
                const int position = move.position + delta;
                const int key = move.key + (shifted ? 1 : 0);
                const int originalLength = note->length();
                if (length < originalLength)
                    note->setLength(length);
                if (position != note->position())
                    note->setPosition(position);
                if (key != note->keyNumber())
                    note->setKeyNumber(key);
                if (length > originalLength)
                    note->setLength(length);
            }
            return true;
        });
    });
    for (const auto &move : std::as_const(moves)) {
        if (move.note->position() != move.position + (shifted ? 120 : 0) ||
            move.note->length() != move.length + (shifted ? 120 : 0) ||
            move.note->keyNumber() != move.key + (shifted ? 1 : 0)) {
            state.SkipWithError("Moved note geometry differs from the requested values");
            break;
        }
    }
}

void BM_DiffScopeFillSelectedLyrics(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    SelectionModel selection(&model);
    auto *clip = createSingingClipWithNotes(document, model, generateNotes(count));
    for (auto *note : clip->notes()->asRange())
        selection.select(note, SelectionModel::Select);
    auto notes = selection.noteSelectionModel()->selectedItems();
    std::ranges::sort(notes, {}, &Note::position);
    const QString lyrics[] {QStringLiteral("la"), QStringLiteral("lu")};
    int replacement = 0;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        replacement = 1 - replacement;
        submitDiffScopeBatch(document, batched, [&] {
            for (auto *note : std::as_const(notes)) {
                if (note->lyric() != lyrics[replacement])
                    note->setLyric(lyrics[replacement]);
            }
            return true;
        });
    });
    if (std::ranges::any_of(notes, [&](auto *note) { return note->lyric() != lyrics[replacement]; }))
        state.SkipWithError("Selected lyrics were not filled");
}

void observeNoteMembership(NoteSequence *sequence, QObject &listener, QList<Note *> &entries) {
    const auto range = sequence->asRange();
    entries = QList<Note *>(range.begin(), range.end());
    // The item selector derives its rows from the sequence and reconciles
    // existing entries on membership changes.
    const auto synchronize = [sequence, &entries] {
        const auto range = sequence->asRange();
        const QList<Note *> desired(range.begin(), range.end());
        for (qsizetype i = entries.size(); i > 0; --i) {
            if (!desired.contains(entries.at(i - 1))) entries.removeAt(i - 1);
        }
        for (qsizetype i = 0; i < desired.size(); ++i) {
            if (i < entries.size() && entries.at(i) == desired.at(i)) continue;
            const auto source = entries.indexOf(desired.at(i), i + 1);
            if (source >= 0) entries.move(source, i);
            else entries.insert(i, desired.at(i));
        }
        benchmark::DoNotOptimize(entries.size());
    };
    QObject::connect(sequence, &NoteSequence::itemsInserted, &listener, synchronize);
    QObject::connect(sequence, &NoteSequence::itemsRemoved, &listener, synchronize);
}

void BM_DiffScopeCopyAndMoveSelectedNotes(benchmark::State &state, bool batched, bool observe) {
    const int count = static_cast<int>(state.range(0));
    const auto generated = generateNotes(count);
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *clip = createSingingClipWithNotes(document, model, generated);
            auto *sequence = clip->notes();
            const auto range = sequence->asRange();
            const QList<Note *> originals(range.begin(), range.end());
            QList<Note *> entries;
            QObject listener;
            if (observe) observeNoteMembership(sequence, listener, entries);
            state.ResumeTiming();
            bool succeeded = true;
            withTransaction(document, [&] {
                const auto copyNote = [&](Note *note) {
                    auto *copy = model.createNote();
                    copy->fromOpenDSPX(note->toOpenDSPX());
                    return copy;
                };
                const auto moveNote = [](Note *note) {
                    note->setLength(note->length() + 120);
                    note->setPosition(note->position() + 120);
                    note->setKeyNumber(note->keyNumber() + 1);
                };
                if (batched) {
                    QList<Note *> copies;
                    for (auto *note : originals) copies.append(copyNote(note));
                    succeeded = submitDiffScopeBatch(document, true, [&] {
                        for (auto *copy : copies) if (!sequence->insertItem(copy)) return false;
                        for (auto *note : originals) moveNote(note);
                        return true;
                    });
                } else {
                    for (auto *note : originals) {
                        if (!sequence->insertItem(copyNote(note))) { succeeded = false; return; }
                        moveNote(note);
                    }
                }
            });
            state.PauseTiming();
            if (!succeeded || sequence->size() != count * 2) {
                state.SkipWithError("Notes were not copied and moved");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_DiffScopePasteNotes(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    const auto generated = generateNotes(count);
    QList<opendspx::Note> values;
    for (const auto &generatedNote : generated) {
        opendspx::Note note{};
        note.pos = generatedNote.position;
        note.length = generatedNote.length;
        note.keyNum = generatedNote.keyNumber;
        values.append(note);
    }
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *clip = createSingingClipWithNotes(document, model, {});
            auto *sequence = clip->notes();
            state.ResumeTiming();
            bool succeeded = true;
            withTransaction(document, [&] {
                QList<Note *> pending;
                for (const auto &value : std::as_const(values)) {
                    auto *note = model.createNote();
                    note->fromOpenDSPX(value);
                    if (batched)
                        pending.append(note);
                    else if (!sequence->insertItem(note)) {
                        succeeded = false;
                        return;
                    }
                }
                if (batched) {
                    succeeded = submitDiffScopeBatch(document, true, [&] {
                        for (auto *note : std::as_const(pending)) {
                            if (!sequence->insertItem(note))
                                return false;
                        }
                        return true;
                    });
                }
            });
            state.PauseTiming();
            if (!succeeded || sequence->size() != count) {
                state.SkipWithError("Notes were not pasted");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_DiffScopePasteLabels(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    QList<opendspx::Label> values;
    for (int i = 0; i < count; ++i)
        values.append(opendspx::Label{.pos = i * 480, .text = "Label"});
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *sequence = model.labels();
            state.ResumeTiming();
            bool succeeded = true;
            withTransaction(document, [&] {
                QList<Label *> pending;
                for (const auto &value : std::as_const(values)) {
                    auto *label = model.createLabel();
                    label->fromOpenDSPX(value);
                    if (batched)
                        pending.append(label);
                    else if (!sequence->insertItem(label)) {
                        succeeded = false;
                        return;
                    }
                }
                if (batched) {
                    succeeded = submitDiffScopeBatch(document, true, [&] {
                        for (auto *label : std::as_const(pending)) {
                            if (!sequence->insertItem(label))
                                return false;
                        }
                        return true;
                    });
                }
            });
            state.PauseTiming();
            if (!succeeded || sequence->size() != count) {
                state.SkipWithError("Labels were not pasted");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_DiffScopeAdjustNoteLengths(benchmark::State &state, bool batched, bool skipUnchanged) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, generateNotes(count));
    struct Target {
        Note *note;
        int position;
        int key;
        int length;
    };
    QList<Target> targets;
    for (auto *note : clip->notes()->asRange())
        targets.append({note, note->position(), note->keyNumber(), note->length()});
    bool extended = false;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        extended = !extended;
        submitDiffScopeBatch(document, batched, [&] {
            for (const auto &target : std::as_const(targets)) {
                auto *note = target.note;
                const auto length = target.length + (extended ? 120 : 0);
                if (!skipUnchanged || note->length() != length)
                    note->setLength(length);
                if (!skipUnchanged || note->position() != target.position)
                    note->setPosition(target.position);
                if (!skipUnchanged || note->keyNumber() != target.key)
                    note->setKeyNumber(target.key);
            }
            return true;
        });
    });
    for (const auto &target : std::as_const(targets)) {
        if (target.note->position() != target.position || target.note->keyNumber() != target.key ||
            target.note->length() != target.length + (extended ? 120 : 0)) {
            state.SkipWithError("Adjusted note geometry differs from the requested values");
            break;
        }
    }
}

void BM_DiffScopeAdjustClipLengths(benchmark::State &state, bool batched, bool skipUnchanged) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    QList<SingingClip *> clips;
    withTransaction(document, [&] {
        auto *track = model.createTrack();
        model.tracks()->insertItem(0, track);
        for (int i = 0; i < count; ++i) {
            auto *clip = model.createSingingClip();
            clip->setPosition(i * 480);
            clip->setClipLength(240);
            track->clips()->insertItem(clip);
            clips.append(clip);
        }
    });
    bool extended = false;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        extended = !extended;
        submitDiffScopeBatch(document, batched, [&] {
            const int length = extended ? 360 : 240;
            for (qsizetype i = 0; i < clips.size(); ++i) {
                auto *clip = clips.at(i);
                const int position = static_cast<int>(i) * 480;
                if (!skipUnchanged || clip->position() != position)
                    clip->setPosition(position);
                if (!skipUnchanged || clip->clipLength() != length)
                    clip->setClipLength(length);
                if (!skipUnchanged || clip->clipStart() != 0)
                    clip->setClipStart(0);
            }
            return true;
        });
    });
    for (qsizetype i = 0; i < clips.size(); ++i) {
        auto *clip = clips.at(i);
        if (clip->position() != static_cast<int>(i) * 480 || clip->clipStart() != 0 ||
            clip->clipLength() != (extended ? 360 : 240)) {
            state.SkipWithError("Adjusted clip geometry differs from the requested values");
            break;
        }
    }
}

void BM_DiffScopeMoveAnchors(benchmark::State &state, bool batched, bool skipUnchanged, bool direct) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, {});
    Parameter *parameter = nullptr;
    withTransaction(document, [&] {
        parameter = model.createParameter();
        clip->parameters()->insertItem(QStringLiteral("pitch"), parameter);
        parameter->fromOpenDSPX(generateAnchorGroup(count));
    });
    auto *sequence = parameter->anchorEdited();
    const auto range = sequence->asRange();
    const QList<AnchorNode *> nodes(range.begin(), range.end());
    QList<int> positions;
    for (auto *node : nodes)
        positions.append(node->x());
    bool shifted = false;
    bool succeeded = true;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        shifted = !shifted;
        const auto detach = [&] {
            for (auto *node : nodes) {
                if (!sequence->removeItem(node))
                    return false;
            }
            return true;
        };
        const auto setProperties = [&](qsizetype i) {
            auto *node = nodes.at(i);
            const auto position = positions.at(i) + (shifted ? 1 : 0);
            if (!skipUnchanged || node->x() != position)
                node->setX(position);
            if (!skipUnchanged) {
                node->setY(node->y());
                node->setInterpolationMode(node->interpolationMode());
            }
        };
        if (direct) {
            succeeded = submitDiffScopeBatch(document, true, [&] {
                for (qsizetype i = 0; i < nodes.size(); ++i) setProperties(i);
                return true;
            });
            return;
        }
        succeeded = submitDiffScopeBatch(document, batched, detach);
        if (batched) {
            succeeded = succeeded && submitDiffScopeBatch(document, true, [&] {
                for (qsizetype i = 0; i < nodes.size(); ++i)
                    setProperties(i);
                return true;
            });
        }
        succeeded = succeeded && submitDiffScopeBatch(document, batched, [&] {
            for (qsizetype i = 0; i < nodes.size(); ++i) {
                if (!batched) setProperties(i);
                if (!sequence->insertItem(nodes.at(i))) return false;
            }
            return true;
        });
    });
    if (!succeeded || sequence->size() != count || sequence->firstItem()->x() != positions.first() + (shifted ? 1 : 0))
        state.SkipWithError("Anchor positions or membership differ from the requested values");
}

// An audio parameter snapshot is rebuilt from the whole sequence when its
// contents change. Measure the cost of this real consumer along with the edit.
void BM_AnchorContentObserver(benchmark::State &state, bool batched) {
    const auto count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, {});
    Parameter *parameter = nullptr;
    withTransaction(document, [&] {
        parameter = model.createParameter();
        clip->parameters()->insertItem(QStringLiteral("pitch"), parameter);
        parameter->fromOpenDSPX(generateAnchorGroup(count));
    });
    auto *sequence = parameter->anchorEdited();
    const auto range = sequence->asRange();
    const QList<AnchorNode *> nodes(range.begin(), range.end());
    QObject listener;
    int notifications = 0;
    QObject::connect(sequence, &AnchorNodeSequence::itemsUpdated, &listener, [&] {
        std::vector<opendspx::AnchorNode> snapshot;
        snapshot.reserve(sequence->size());
        for (auto *node : sequence->asRange()) snapshot.push_back(node->toOpenDSPX());
        benchmark::DoNotOptimize(snapshot.data());
        benchmark::ClobberMemory();
        ++notifications;
    });
    bool shifted = false;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        shifted = !shifted;
        submitDiffScopeBatch(document, batched, [&] {
            for (int i = 0; i < count; ++i) nodes[i]->setX(5 * i + (shifted ? 1 : 0));
            return true;
        });
    });
    if (notifications != state.iterations() * (batched ? 1 : count)) state.SkipWithError("Incorrect content notification count");
}

void BM_DiffScopeMoveDynamicMixingAnchors(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    auto *clip = createSingingClipWithNotes(document, model, {});
    DynamicMixingAnchorSequence *sequence = nullptr;
    QList<DynamicMixingAnchor *> anchors;
    withTransaction(document, [&] {
        auto *sources = model.createSources();
        clip->setSources(sources);
        sequence = sources->dynamicMixingAnchors();
        for (int i = 0; i < count; ++i) {
            auto *anchor = model.createDynamicMixingAnchor();
            anchor->setPosition(i * 5);
            anchor->setRatio({0.25});
            sequence->insertItem(anchor);
            anchors.append(anchor);
        }
    });
    QObject listener;
    const auto rebuild = [&] {
        const auto mix = sequence->toOpenDSPX();
        benchmark::DoNotOptimize(mix.data());
        benchmark::ClobberMemory();
    };
    QObject::connect(sequence, &DynamicMixingAnchorSequence::itemsInserted, &listener, rebuild);
    QObject::connect(sequence, &DynamicMixingAnchorSequence::itemsRemoved, &listener, rebuild);
    QObject::connect(sequence, &DynamicMixingAnchorSequence::itemsUpdated, &listener, rebuild);
    bool shifted = false;
    bool succeeded = true;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        shifted = !shifted;
        if (!batched) for (auto *anchor : anchors) sequence->removeItem(anchor);
        succeeded = submitDiffScopeBatch(document, batched, [&] {
            for (int i = 0; i < count; ++i) {
                auto *anchor = anchors.at(i);
                anchor->setPosition(i * 5 + (shifted ? 1 : 0));
                anchor->setRatio({shifted ? 0.75 : 0.25});
                if (!batched && !sequence->insertItem(anchor)) return false;
            }
            return true;
        });
    });
    if (!succeeded || sequence->size() != count || sequence->firstItem()->position() != (shifted ? 1 : 0))
        state.SkipWithError("Dynamic mixing anchors were not moved");
}

void BM_DiffScopeEditSelectedProperty(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    SelectionModel selection(&model);
    auto *clip = createSingingClipWithNotes(document, model, generateNotes(count));
    for (auto *note : clip->notes()->asRange())
        selection.select(note, SelectionModel::Select);
    NotePropertyMapper mapper;
    mapper.setSelectionModel(&selection);
    int shift = 0;
    measureDiffScopeRepeatedEdit(state, document, count, [&] {
        shift = 1 - shift;
        submitDiffScopeBatch(document, batched, [&] {
            mapper.setCentShift(shift);
            return true;
        });
    });
    if (mapper.centShift().toInt() != shift)
        state.SkipWithError("The selected note property did not have the requested value");
}

void BM_DiffScopeInsertTracks(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *tracks = model.tracks();
            state.ResumeTiming();
            bool succeeded = true;
            withTransaction(document, [&] {
                QList<Track *> pending;
                for (int i = 0; i < count; ++i) {
                    auto *track = model.createTrack();
                    track->fromOpenDSPX(opendspx::Track{});
                    track->setName(QString::number(i));
                    if (batched)
                        pending.append(track);
                    else if (!tracks->insertItem(i, track)) {
                        succeeded = false;
                        return;
                    }
                }
                if (batched) {
                    succeeded = submitDiffScopeBatch(document, true, [&] {
                        for (qsizetype i = 0; i < pending.size(); ++i) {
                            if (!tracks->insertItem(static_cast<int>(i), pending.at(i)))
                                return false;
                        }
                        return true;
                    });
                }
            });
            state.PauseTiming();
            if (!succeeded || tracks->size() != count) {
                state.SkipWithError("Tracks were not inserted");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

// Paste and import create detached objects before attaching them. Isolate the
// actual membership writes so parent-validation and count hooks are measurable.
void BM_DiffScopeAttachNotes(benchmark::State &state, bool batched, bool observe) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    auto *sequence = createSingingClipWithNotes(document, model, {})->notes();
    QList<Note *> notes;
    withTransaction(document, [&] {
        for (int i = 0; i < count; ++i) {
            auto *note = model.createNote();
            note->setPosition(i * 480);
            note->setLength(240);
            notes.append(note);
        }
    });
    document.engine()->clearUndoHistory();
    QList<Note *> entries;
    QObject listener;
    if (observe) observeNoteMembership(sequence, listener, entries);
    for (auto _ : state) {
        bool succeeded = false;
        withTransaction(document, [&] {
            succeeded = submitDiffScopeBatch(document, batched, [&] {
                for (auto *note : notes) if (!sequence->insertItem(note)) return false;
                return true;
            });
        });
        state.PauseTiming();
        if (!succeeded || sequence->size() != count) {
            state.SkipWithError("Notes were not attached");
            return;
        }
        document.engine()->undo();
        document.engine()->clearUndoHistory();
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

void BM_ImportEditedPhonemes(benchmark::State &state) {
    const auto count = static_cast<int>(state.range(0));
    const auto perNote = static_cast<int>(state.range(1));
    std::vector<opendspx::Phoneme> phonemes;
    for (int i = 0; i < perNote; ++i) {
        phonemes.push_back({.language = "cmn", .token = "a", .start = i * 20, .onset = i == 0});
    }
    const auto input = generateNotes(count);
    for (auto _ : state) {
        state.PauseTiming();
        {
            Document document;
            Model model(&document);
            auto *clip = createSingingClipWithNotes(document, model, input);
            const auto range = clip->notes()->asRange();
            const QList<Note *> notes(range.begin(), range.end());
            state.ResumeTiming();
            withTransaction(document, [&] {
                for (auto *note : notes) note->editedPhonemes()->fromOpenDSPX(phonemes);
            });
            state.PauseTiming();
            if (std::ranges::any_of(notes, [&](auto *note) { return note->editedPhonemes()->size() != perNote; })) {
                state.SkipWithError("Edited phonemes were not imported");
                return;
            }
        }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count * perNote);
}

void BM_DiffScopeAttachClips(benchmark::State &state, bool batched) {
    const int count = static_cast<int>(state.range(0));
    Document document;
    Model model(&document);
    ClipSequence *sequence = nullptr;
    QList<Clip *> clips;
    withTransaction(document, [&] {
        auto *track = model.createTrack();
        model.tracks()->insertItem(0, track);
        sequence = track->clips();
        for (int i = 0; i < count; ++i) {
            auto *clip = model.createSingingClip();
            clip->setPosition(i * 480);
            clip->setClipLength(240);
            clips.append(clip);
        }
    });
    document.engine()->clearUndoHistory();
    for (auto _ : state) {
        bool succeeded = false;
        withTransaction(document, [&] {
            succeeded = submitDiffScopeBatch(document, batched, [&] {
                for (auto *clip : clips) if (!sequence->insertItem(clip)) return false;
                return true;
            });
        });
        state.PauseTiming();
        if (!succeeded || sequence->size() != count || sequence->singingClipCount() != count) {
            state.SkipWithError("Clips were not attached");
            return;
        }
        document.engine()->undo();
        document.engine()->clearUndoHistory();
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * count);
}

BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedNotes, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedNotes, Batched, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedClips, Immediate, false)->Args({4, 256, 512})->Args({16, 1024, 2432})->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedClips, Batched, true)->Args({4, 256, 512})->Args({16, 1024, 2432})->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedAnchors, Immediate, false)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedAnchors, Grouped, true)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedTracks, Immediate, false)->Args({4, 256, 512})->Args({16, 1024, 2432})->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeDeleteSelectedTracks, Grouped, true)->Args({4, 256, 512})->Args({16, 1024, 2432})->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveSelectedNotes, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveSelectedNotes, Batched, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeFillSelectedLyrics, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeFillSelectedLyrics, Batched, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeCopyAndMoveSelectedNotes, Immediate, false, false)->Arg(1)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeCopyAndMoveSelectedNotes, Coalesced, true, false)->Arg(1)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeCopyAndMoveSelectedNotes, ImmediateWithObserver, false, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeCopyAndMoveSelectedNotes, CoalescedWithObserver, true, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopePasteNotes, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopePasteNotes, Batched, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopePasteLabels, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopePasteLabels, Batched, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAdjustNoteLengths, Immediate, false, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAdjustNoteLengths, ImmediateChangedOnly, false, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAdjustNoteLengths, BatchedChangedOnly, true, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAdjustClipLengths, Immediate, false, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAdjustClipLengths, ImmediateChangedOnly, false, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAdjustClipLengths, BatchedChangedOnly, true, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveAnchors, Immediate, false, false, false)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveAnchors, ImmediateChangedOnly, false, true, false)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveAnchors, BatchedChangedOnly, true, true, false)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveAnchors, DirectCoalesced, true, true, true)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_AnchorContentObserver, Immediate, false)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_AnchorContentObserver, Coalesced, true)->Arg(64)->Arg(2432)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveDynamicMixingAnchors, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeMoveDynamicMixingAnchors, Coalesced, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeEditSelectedProperty, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeEditSelectedProperty, Batched, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeInsertTracks, Immediate, false)->Arg(8)->Arg(64)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeInsertTracks, Batched, true)->Arg(8)->Arg(64)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAttachNotes, Immediate, false, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAttachNotes, Coalesced, true, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAttachNotes, ImmediateWithObserver, false, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAttachNotes, CoalescedWithObserver, true, true)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK(BM_ImportEditedPhonemes)->Args({1024, 1})->Args({1024, 3})->Args({1024, 8})->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAttachClips, Immediate, false)->Arg(64)->Arg(1024)->UseRealTime();
BENCHMARK_CAPTURE(BM_DiffScopeAttachClips, Coalesced, true)->Arg(64)->Arg(1024)->UseRealTime();

} // namespace
