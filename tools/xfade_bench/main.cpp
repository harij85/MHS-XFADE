// xfade_bench — offline DSP timing proxy for gate G2, safe to run on cloud CI (synthetic audio only).
//
//   xfade_bench [--seconds 60] [--rate 48000] [--blocks 64,128,256] [--report bench.json]
//
// Runs the audio-thread side of the real XfadeEngine (strategy T02 forced, so both spectral EQs and the
// groove–timbre Bridge generator run in every timed block) on synthetic signals as fast as the CPU
// allows, timing every block with CallbackTimer, and checks p99 against 25% of each block's deadline.
// Analysis runs on a worker in real use, so it is not started here. It is a *regression proxy*: it catches DSP slowdowns early on any
// machine, but it has no audio device, so it can never pass G2 itself — G2 needs xfade_live on the
// demo interface (docs/ARCHITECTURE.md, Testing). Exit code 1 if any block size is over budget.

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fader_script.hpp"
#include "xfade/diagnostics/callback_timer.hpp"
#include "xfade/engine/xfade_engine.hpp"

using namespace xfade;

namespace {

struct Result {
    std::size_t block;
    std::uint64_t blocks_timed;
    double p50_us, p99_us, p999_us, max_us, budget_us;
    bool pass;
};

Result bench(double rate, std::size_t block, double seconds) {
    auto engine = std::make_unique<engine::XfadeEngine>();
    engine->set_strategy(transition::Strategy::T02);
    engine->prepare(rate, engine::AnalysisMode::Live, 1);
    auto timer = std::make_unique<diagnostics::CallbackTimer>();
    timer->prepare(rate, block);

    std::vector<float> al(block), ar(block), bl(block), br(block), ol(block), orr(block);
    std::uint64_t seed = 1;
    const auto noise = [&] {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<float>(static_cast<double>(seed >> 11) / 4503599627370496.0 - 1.0);
    };
    dsp::FaderCurve curve = dsp::FaderCurve::EqualPower;
    mixer::MixerMode mode = mixer::MixerMode::Manual;

    const auto total_blocks = static_cast<std::uint64_t>(seconds * rate / static_cast<double>(block));
    for (std::uint64_t n = 0; n < total_blocks; ++n) {
        // Loud, decorrelated synthetic programme so the limiter works hard, as in the real overlap.
        for (std::size_t i = 0; i < block; ++i) {
            const double t = static_cast<double>(n * block + i) / rate;
            al[i] = static_cast<float>(0.9 * std::sin(2.0 * 3.14159265358979 * 55.0 * t)) + 0.3f * noise();
            ar[i] = al[i];
            bl[i] = br[i] = 0.8f * noise();
        }
        const auto state = live::fader_script(n * block, rate);
        timer->begin();
        if (state.curve != curve) engine->set_curve(curve = state.curve);
        if (state.mode != mode) engine->mixer().set_mode(mode = state.mode);
        engine->set_fader_position(state.position);
        engine->process(al.data(), ar.data(), bl.data(), br.data(), ol.data(), orr.data(), block);
        engine->mixer().take_meters();
        timer->end();
    }

    const auto us = [](std::uint64_t ns) { return static_cast<double>(ns) / 1000.0; };
    Result r{block, timer->count(), us(timer->percentile_ns(0.50)), us(timer->percentile_ns(0.99)),
             us(timer->percentile_ns(0.999)), us(timer->max_ns()), 0.25 * us(timer->deadline_ns()), false};
    r.pass = r.p99_us <= r.budget_us;
    return r;
}

} // namespace

int main(int argc, char** argv) {
    double seconds = 60.0, rate = 48000.0;
    std::vector<std::size_t> blocks = {64, 128, 256};
    std::string report;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string arg = argv[i], value = argv[i + 1];
        if (arg == "--seconds") seconds = std::stod(value);
        else if (arg == "--rate") rate = std::stod(value);
        else if (arg == "--report") report = value;
        else if (arg == "--blocks") {
            blocks.clear();
            std::stringstream list(value);
            for (std::string item; std::getline(list, item, ',');) blocks.push_back(std::stoul(item));
        } else {
            std::cerr << "unknown option " << arg << "\n";
            return 2;
        }
    }

    bool all_pass = true;
    std::ostringstream json;
    json << "{\n  \"tool\": \"xfade_bench\",\n  \"note\": \"offline proxy; not a G2 result\",\n"
         << "  \"sample_rate\": " << rate << ",\n  \"audio_seconds_per_block_size\": " << seconds << ",\n  \"results\": [\n";
    for (std::size_t k = 0; k < blocks.size(); ++k) {
        const Result r = bench(rate, blocks[k], seconds);
        all_pass = all_pass && r.pass;
        std::cout << "block " << r.block << ": p50 " << r.p50_us << " us, p99 " << r.p99_us << " us, p99.9 "
                  << r.p999_us << " us, max " << r.max_us << " us (budget " << r.budget_us << " us) "
                  << (r.pass ? "OK" : "OVER BUDGET") << "\n";
        json << "    {\"block\": " << r.block << ", \"blocks_timed\": " << r.blocks_timed << ", \"p50_us\": " << r.p50_us
             << ", \"p99_us\": " << r.p99_us << ", \"p99_9_us\": " << r.p999_us << ", \"max_us\": " << r.max_us
             << ", \"budget_us\": " << r.budget_us << ", \"pass\": " << (r.pass ? "true" : "false") << "}"
             << (k + 1 < blocks.size() ? "," : "") << "\n";
    }
    json << "  ]\n}\n";
    if (!report.empty()) std::ofstream(report) << json.str();
    return all_pass ? 0 : 1;
}
