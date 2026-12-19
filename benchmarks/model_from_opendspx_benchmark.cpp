#include <cstdint>
#include <sstream>
#include <string>

#include <benchmark/benchmark.h>

#include <dini/engine.h>
#include <dini/transaction.h>

#include <opendspx/serializer/serializer.h>

#include <dspxmodelCore/Document.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/TrackList.h>

namespace {

constexpr std::uint8_t bigDspxData[] = {
#include "big_dspx.inc"
};

void importModel(benchmark::State &state, bool batched) {
    std::istringstream input(
        std::string(reinterpret_cast<const char *>(bigDspxData), sizeof(bigDspxData)),
        std::ios::binary | std::ios::in);
    opendspx::SerializationErrorList errors;
    const auto openDspxModel = opendspx::Serializer::deserialize(input, errors);

    if (!errors.empty()) {
        state.SkipWithError("Failed to deserialize big_dspx.inc");
        return;
    }

    for (auto _ : state) {
        state.PauseTiming();
        {
            dspx::Document document;
            dspx::Model model(&document);
            auto transaction = document.engine()->beginTransaction();
            document.setTransaction(&transaction);

            state.ResumeTiming();
            if (batched) {
                transaction.beginBatch();
            }
            model.fromOpenDSPX(openDspxModel);
            if (batched) {
                transaction.applyBatch();
            }
            state.PauseTiming();

            if (model.tracks()->size() != static_cast<int>(openDspxModel.content.tracks.size())) {
                state.SkipWithError("Imported track count differs from the source");
                return;
            }
            benchmark::DoNotOptimize(model.tracks()->size());
            benchmark::ClobberMemory();

            transaction.commit();
            document.setTransaction(nullptr);
        }
        state.ResumeTiming();
    }
}

void BM_ModelFromOpenDspx(benchmark::State &state) {
    importModel(state, false);
}

void BM_ModelFromOpenDspxBatched(benchmark::State &state) {
    importModel(state, true);
}

BENCHMARK(BM_ModelFromOpenDspx);
BENCHMARK(BM_ModelFromOpenDspxBatched);

} // namespace
