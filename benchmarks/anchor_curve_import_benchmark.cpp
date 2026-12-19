#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include <benchmark/benchmark.h>

#include <dini/engine.h>
#include <dini/transaction.h>

#include <opendspx/param.h>

#include <dspxmodelCore/Document.h>
#include <dspxmodelORM/AnchorNodeSequence.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Parameter.h>

namespace {

constexpr int segmentsPerLayer = 100;
constexpr int anchorCurvesPerLayer = 35;
constexpr int nodesPerCurve = 64;
constexpr int ticksPerSample = 5;
constexpr int nodesPerLayer = anchorCurvesPerLayer * nodesPerCurve;

std::vector<opendspx::ParamCurveRef> generateAnchorLayer(std::mt19937 &random) {
    // SixteenVoices1024 uses about 100 segments per layer, roughly 35% of
    // them 64-node anchor curves. Leave the intervening segments empty here
    // so the positions stay representative without importing free samples.
    std::array<bool, segmentsPerLayer> isAnchor {};
    std::fill_n(isAnchor.begin(), anchorCurvesPerLayer, true);
    std::shuffle(isAnchor.begin(), isAnchor.end(), random);

    std::uniform_int_distribution segmentSize(220, 540);
    std::uniform_int_distribution interpolation(0, 2);
    std::uniform_int_distribution value(3'800'000, 4'300'000);
    std::vector<opendspx::ParamCurveRef> curves;
    curves.reserve(anchorCurvesPerLayer);
    int start = 0;
    for (const bool anchor : isAnchor) {
        start += segmentSize(random);
        const int width = segmentSize(random);
        if (anchor) {
            std::vector<opendspx::AnchorNode> nodes;
            nodes.reserve(nodesPerCurve);
            const int intervals = nodesPerCurve - 1;
            for (int i = 0; i < nodesPerCurve; ++i) {
                using Interpolation = opendspx::AnchorNode::Interpolation;
                const auto interp = i == intervals ? Interpolation::None
                    : interpolation(random) == 0 ? Interpolation::Linear : Interpolation::Hermite;
                const int sample = (i * (width - 1) + intervals / 2) / intervals;
                nodes.push_back({.interp = interp, .x = sample * ticksPerSample, .y = value(random)});
            }
            curves.push_back(std::make_shared<opendspx::ParamCurveAnchor>(start * ticksPerSample, std::move(nodes)));
        }
        start += width;
    }
    return curves;
}

void importAnchorCurves(benchmark::State &state, bool batched) {
    const auto editedLayers = state.range(0);
    const auto transformLayers = state.range(1);
    std::mt19937 random(1218);
    std::vector<opendspx::Param> source(static_cast<std::size_t>(editedLayers));
    for (std::int64_t i = 0; i < editedLayers; ++i) {
        auto &parameter = source[static_cast<std::size_t>(i)];
        parameter.edited = generateAnchorLayer(random);
        if (i < transformLayers) {
            parameter.transform = generateAnchorLayer(random);
        }
    }

    for (auto _ : state) {
        state.PauseTiming();
        {
            dspx::Document document;
            dspx::Model model(&document);
            auto transaction = document.engine()->beginTransaction();
            document.setTransaction(&transaction);
            std::vector<dspx::Parameter *> parameters;
            parameters.reserve(source.size());
            for (std::size_t i = 0; i < source.size(); ++i) {
                parameters.push_back(model.createParameter());
            }

            state.ResumeTiming();
            if (batched) {
                transaction.beginBatch();
            }
            for (std::size_t i = 0; i < source.size(); ++i) {
                parameters[i]->fromOpenDSPX(source[i]);
            }
            if (batched) {
                transaction.applyBatch();
            }
            state.PauseTiming();

            for (std::size_t i = 0; i < source.size(); ++i) {
                const auto *parameter = parameters[i];
                const int expectedTransform = source[i].transform.empty() ? 0 : nodesPerLayer;
                if (parameter->anchorEdited()->size() != nodesPerLayer ||
                    parameter->anchorTransform()->size() != expectedTransform) {
                    state.SkipWithError("Anchor import did not create every expected node");
                    return;
                }
            }
            transaction.commit();
            document.setTransaction(nullptr);
        }
        state.ResumeTiming();
    }
    state.counters["anchor_nodes"] = static_cast<double>((editedLayers + transformLayers) * nodesPerLayer);
    state.SetItemsProcessed(state.iterations() * (editedLayers + transformLayers) * nodesPerLayer);
}

void BM_ImportAnchorCurves(benchmark::State &state) {
    importAnchorCurves(state, false);
}

void BM_ImportAnchorCurvesBatched(benchmark::State &state) {
    importAnchorCurves(state, true);
}

// The largest case matches the sample's 47 edited and 31 transform layers.
BENCHMARK(BM_ImportAnchorCurves)
    ->ArgNames({"edited_layers", "transform_layers"})
    ->Args({1, 0})
    ->Args({1, 1})
    ->Args({47, 31});
BENCHMARK(BM_ImportAnchorCurvesBatched)
    ->ArgNames({"edited_layers", "transform_layers"})
    ->Args({1, 0})
    ->Args({1, 1})
    ->Args({47, 31});

} // namespace
