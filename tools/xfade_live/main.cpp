// xfade_live — standalone real-time host (PortAudio / CoreAudio) for gate G2 (docs/ARCHITECTURE.md, Testing).
//
//   xfade_live --list-devices
//   xfade_live --stress [--device <name part>]   (default: the demo interface, "xfade_beta1") [--rate 48000] [--block 128] [--duration 600]
//              [--warmup 30] [--fixture benchmarks/T03/spec.ini] [--root .] [--report <file.json>]
//              [--audible]
//
// --stress loops the fixture through the real MixerCore with a scripted performer, times every
// callback, counts xruns (CoreAudio overloads + PortAudio status flags) and writes a JSON report with
// a PASS / FAIL / NOT RUN verdict. Output is silent unless --audible is given: the full chain still
// runs, only the samples sent to the device are zeroed.

#include <portaudio.h>
#include <pa_mac_core.h>
#include <sys/sysctl.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

#include "benchmark_spec.hpp"
#include "overload_monitor.hpp"
#include "stress_session.hpp"

#ifndef XFADE_BUILD_TYPE
#define XFADE_BUILD_TYPE "unknown"
#endif

namespace fs = std::filesystem;
using namespace xfade;

namespace {

// The demo interface (user decision, 2026-12-05). G2 counts only when measured on this device;
// any other --device gives a provisional result.
constexpr const char* kDemoInterface = "xfade_beta1";

struct Options {
    bool list_devices = false;
    bool stress = false;
    std::string device = kDemoInterface;
    double rate = 48000.0;
    std::size_t block = 128;
    double duration_s = 600.0;
    double warmup_s = 30.0;
    fs::path fixture = "benchmarks/T03/spec.ini";
    fs::path root = fs::current_path();
    fs::path report;
    bool audible = false;
    bool analysis = true;
    bool continuation = false;
};

Options parse_options(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw std::runtime_error(arg + " needs a value");
            return argv[++i];
        };
        if (arg == "--list-devices") o.list_devices = true;
        else if (arg == "--stress") o.stress = true;
        else if (arg == "--device") o.device = value();
        else if (arg == "--rate") o.rate = std::stod(value());
        else if (arg == "--block") o.block = std::stoul(value());
        else if (arg == "--duration") o.duration_s = std::stod(value());
        else if (arg == "--warmup") o.warmup_s = std::stod(value());
        else if (arg == "--fixture") o.fixture = value();
        else if (arg == "--root") o.root = value();
        else if (arg == "--report") o.report = value();
        else if (arg == "--audible") o.audible = true;
        else if (arg == "--no-analysis") o.analysis = false;
        else if (arg == "--continuation") o.continuation = true;
        else throw std::runtime_error("unknown option " + arg);
    }
    return o;
}

// --- host description for the report ------------------------------------------------------------

std::string sysctl_string(const char* name) {
    char buf[256] = {};
    std::size_t size = sizeof buf;
    return sysctlbyname(name, buf, &size, nullptr, 0) == 0 ? std::string(buf) : "unknown";
}

std::uint64_t sysctl_u64(const char* name) {
    std::uint64_t v = 0;
    std::size_t size = sizeof v;
    return sysctlbyname(name, &v, &size, nullptr, 0) == 0 ? v : 0;
}

std::string git_commit(const fs::path& root) {
    const std::string cmd = "git -C '" + root.string() + "' rev-parse --short HEAD 2>/dev/null";
    std::string out;
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[64];
        while (fgets(buf, sizeof buf, p)) out += buf;
        pclose(p);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out.empty() ? "unknown" : out;
}

std::string timestamp() {
    char buf[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", std::localtime(&now));
    return buf;
}

// --- PortAudio ------------------------------------------------------------------------------------

void list_devices() {
    const PaDeviceIndex default_out = Pa_GetDefaultOutputDevice();
    for (PaDeviceIndex i = 0; i < Pa_GetDeviceCount(); ++i) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
        if (info->maxOutputChannels < 2) continue;
        std::cout << (i == default_out ? "* " : "  ") << info->name << "  (out " << info->maxOutputChannels
                  << " ch, in " << info->maxInputChannels << " ch, default " << info->defaultSampleRate << " Hz)\n";
    }
}

PaDeviceIndex find_output_device(const std::string& name_part) {
    if (name_part.empty()) return Pa_GetDefaultOutputDevice();
    for (PaDeviceIndex i = 0; i < Pa_GetDeviceCount(); ++i) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
        if (info->maxOutputChannels >= 2 && std::string(info->name).find(name_part) != std::string::npos) return i;
    }
    if (name_part == kDemoInterface)
        throw std::runtime_error(std::string("demo interface '") + kDemoInterface +
                                 "' not found. Create it in Audio MIDI Setup (+ > Create Aggregate Device, rename it " +
                                 kDemoInterface + ", tick the demo hardware), or pass --device <name> for a provisional run");
    throw std::runtime_error("no output device matching '" + name_part + "' (see --list-devices)");
}

int audio_callback(const void*, void* output, unsigned long frames, const PaStreamCallbackTimeInfo*,
                   PaStreamCallbackFlags flags, void* user) {
    auto* session = static_cast<live::StressSession*>(user);
    session->note_host_flags(flags & paInputOverflow, flags & paInputUnderflow, flags & paOutputOverflow,
                             flags & paOutputUnderflow);
    auto** channels = static_cast<float**>(output); // non-interleaved stereo
    session->process(channels[0], channels[1], frames);
    return paContinue;
}

// --- stress run -----------------------------------------------------------------------------------

int run_stress(const Options& o) {
    const auto spec = tools::load_benchmark_spec(o.fixture, o.root);
    live::StressConfig config;
    config.sample_rate = o.rate;
    config.max_block = o.block;
    config.warmup_s = o.warmup_s;
    config.audible = o.audible;
    config.analysis = o.analysis;
    config.continuation = o.continuation;
    config.latent_dir = o.fixture.parent_path() / "latent";

    auto session = std::make_unique<live::StressSession>();
    session->load(spec, config); // all file I/O and allocation happens here, before audio starts

    const PaDeviceIndex device = find_output_device(o.device);
    const PaDeviceInfo* device_info = Pa_GetDeviceInfo(device);
    PaStreamParameters out{};
    out.device = device;
    out.channelCount = 2;
    out.sampleFormat = paFloat32 | paNonInterleaved;
    out.suggestedLatency = device_info->defaultLowOutputLatency;

    PaStream* stream = nullptr;
    PaError err = Pa_OpenStream(&stream, nullptr, &out, o.rate, o.block, paClipOff | paDitherOff, audio_callback,
                                session.get());
    if (err != paNoError) throw std::runtime_error(std::string("Pa_OpenStream: ") + Pa_GetErrorText(err));

    live::OverloadMonitor overloads;
    const bool hal_counter = overloads.start(PaMacCore_GetStreamOutputDevice(stream));

    std::cout << "G2 stress: " << device_info->name << ", " << o.rate << " Hz / " << o.block << ", fixture "
              << spec.name << ", warm-up " << o.warmup_s << " s + " << o.duration_s << " s"
              << (o.audible ? " (audible)" : " (muted)") << "\n"
              << "HAL overload counter: " << (hal_counter ? "active" : "UNAVAILABLE (xrun part will be NOT RUN)") << "\n";

    session->start_analysis();
    if ((err = Pa_StartStream(stream)) != paNoError)
        throw std::runtime_error(std::string("Pa_StartStream: ") + Pa_GetErrorText(err));
    // Overloads during warm-up (stream start, CPU ramp) are reported separately; the verdict only
    // counts those inside the measured window, exactly like the callback timings.
    const auto warmup_frames = static_cast<std::uint64_t>(o.warmup_s * o.rate);
    std::uint64_t warmup_overloads = 0;
    bool measuring = false;
    const auto total = std::chrono::duration<double>(o.warmup_s + o.duration_s);
    const auto started = std::chrono::steady_clock::now();
    for (int tick = 1; std::chrono::steady_clock::now() - started < total; ++tick) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!measuring && session->frames_processed() >= warmup_frames) {
            measuring = true;
            warmup_overloads = overloads.overloads();
        }
        if (tick % 300 == 0)
            std::cout << "  " << tick / 10 << " s: " << session->timer().count() << " timed callbacks, p99 "
                      << session->timer().percentile_ns(0.99) / 1000.0 << " us, misses "
                      << session->timer().deadline_misses() << ", HAL overloads "
                      << overloads.overloads() - warmup_overloads << "\n"
                      << std::flush;
    }
    const PaStreamInfo* stream_info = Pa_GetStreamInfo(stream);
    const double output_latency_ms = stream_info ? stream_info->outputLatency * 1000.0 : -1.0;
    Pa_StopStream(stream);
    const double analysis_cpu = session->analysis_busy_fraction();
    session->stop_analysis();
    overloads.stop();
    Pa_CloseStream(stream);

    // --- verdict (docs/ARCHITECTURE.md, Testing) ---
    const auto& t = session->timer();
    const double deadline_ms = t.deadline_ns() / 1e6;
    const double budget_ms = 0.25 * deadline_ms;
    const double p99_ms = t.percentile_ns(0.99) / 1e6;
    const std::uint64_t pa_xruns = session->output_underflows() + session->output_overflows();
    const std::uint64_t measured_overloads = overloads.overloads() - warmup_overloads;
    std::string failures;
    if (measured_overloads > 0) failures += "HAL overloads; ";
    if (pa_xruns > 0) failures += "PortAudio output xruns; ";
    if (t.deadline_misses() > 0) failures += "deadline misses; ";
    if (p99_ms > budget_ms) failures += "p99 over budget; ";
    if (session->non_finite_output_samples() > 0) failures += "non-finite output; ";
    if (session->output_samples_over_ceiling() > 0) failures += "output over ceiling; ";
    if (t.count() == 0) failures += "no timed callbacks; ";
    const bool on_demo_interface = std::string(device_info->name) == kDemoInterface;
    const std::string result = !failures.empty() ? "FAIL"
                               : !hal_counter     ? "NOT RUN (timing passed; HAL xrun counter unavailable)"
                               : on_demo_interface ? "PASS"
                                                   : "PASS (provisional: not the demo interface)";

    fs::path report = o.report;
    if (report.empty()) {
        char name[64];
        std::snprintf(name, sizeof name, "%s-%gk-%zu.json", timestamp().substr(0, 10).c_str(), o.rate / 1000.0, o.block);
        report = o.root / "benchmarks" / "g2" / name;
    }
    fs::create_directories(report.parent_path());
    std::ofstream json(report);
    const auto us = [](std::uint64_t ns) { return ns / 1000.0; };
    json << "{\n"
         << "  \"gate\": \"G2\",\n"
         << "  \"result\": \"" << result << "\",\n"
         << "  \"failures\": \"" << failures << "\",\n"
         << "  \"date\": \"" << timestamp() << "\",\n"
         << "  \"commit\": \"" << git_commit(o.root) << "\",\n"
         << "  \"hardware\": \"" << sysctl_string("machdep.cpu.brand_string") << ", "
         << sysctl_u64("hw.memsize") / (1024 * 1024 * 1024) << " GB\",\n"
         << "  \"macos\": \"" << sysctl_string("kern.osproductversion") << "\",\n"
         << "  \"host\": \"xfade_live (" << Pa_GetVersionText() << ", CoreAudio)\",\n"
         << "  \"device\": \"" << device_info->name << "\",\n"
         << "  \"demo_interface\": " << (std::string(device_info->name) == kDemoInterface ? "true" : "false") << ",\n"
         << "  \"build\": \"" << XFADE_BUILD_TYPE << "\",\n"
         << "  \"sample_rate\": " << o.rate << ",\n"
         << "  \"block_size\": " << o.block << ",\n"
         << "  \"callback_frames_min_max\": [" << session->min_callback_frames() << ", "
         << session->max_callback_frames() << "],\n"
         << "  \"reported_output_latency_ms\": " << output_latency_ms << ",\n"
         << "  \"fixture\": \"" << spec.name << "\",\n"
         << "  \"fader_script\": \"v1 (60 s cycle)\",\n"
         << "  \"load\": \"" << (o.analysis ? "XfadeEngine (Auto strategy): ingest + 2 listeners + edges + correlation (worker), transition controller, spectral EQ, Bridge generators, adaptive mixer" : "MixerCore only (strategy None)")
         << (session->latent_loaded() ? "; latent layer ON (V4: DJ-informed, calibrated, depth 0.75; output listener + controller on the worker)" : "; latent layer off")
         << "\",\n"
         << "  \"analysis\": {\"worker_cpu_percent_of_one_core\": " << 100.0 * analysis_cpu
         << ", \"ingest_blocks_dropped\": [" << session->ingest().health(ingest::Source::A).blocks_dropped << ", "
         << session->ingest().health(ingest::Source::B).blocks_dropped << "]"
         << ", \"misaligned_blocks\": " << session->analyzer().misaligned_blocks()
         << ", \"listener_gaps\": [" << session->analyzer().listener(ingest::Source::A).gaps() << ", "
         << session->analyzer().listener(ingest::Source::B).gaps() << "]"
         << ", \"bridge_audible_callbacks\": " << session->bridge_callbacks()
         << ", \"latent_active_callbacks\": " << session->latent_callbacks()
         << ", \"continuation\": " << (o.continuation ? "true" : "false")
         << ", \"continuation_generating_callbacks\": " << session->continuation_callbacks()
         << ", \"callbacks_manual_adaptive_fallback\": [" << session->adaptive_callbacks(0) << ", "
         << session->adaptive_callbacks(1) << ", " << session->adaptive_callbacks(2) << "]},\n"
         << "  \"audible\": " << (o.audible ? "true" : "false") << ",\n"
         << "  \"warmup_s\": " << o.warmup_s << ",\n"
         << "  \"duration_s\": " << o.duration_s << ",\n"
         << "  \"timed_callbacks\": " << t.count() << ",\n"
         << "  \"deadline_ms\": " << deadline_ms << ",\n"
         << "  \"budget_ms\": " << budget_ms << ",\n"
         << "  \"callback_us\": {\"p50\": " << us(t.percentile_ns(0.50)) << ", \"p95\": " << us(t.percentile_ns(0.95))
         << ", \"p99\": " << us(t.percentile_ns(0.99)) << ", \"p99_9\": " << us(t.percentile_ns(0.999))
         << ", \"max\": " << us(t.max_ns()) << "},\n"
         << "  \"p99_percent_of_deadline\": " << 100.0 * p99_ms / deadline_ms << ",\n"
         << "  \"deadline_misses\": " << t.deadline_misses() << ",\n"
         << "  \"xruns\": {\"hal_overload\": " << (hal_counter ? std::to_string(measured_overloads) : "\"NOT RUN\"")
         << ", \"hal_overload_during_warmup\": " << warmup_overloads
         << ", \"pa_flags_during_warmup\": " << session->warmup_flags()
         << ", \"pa_output_underflow\": " << session->output_underflows()
         << ", \"pa_output_overflow\": " << session->output_overflows() << "},\n"
         << "  \"output_non_finite_samples\": " << session->non_finite_output_samples() << ",\n"
         << "  \"output_samples_over_ceiling\": " << session->output_samples_over_ceiling() << "\n"
         << "}\n";

    std::cout << "Result: " << result << (failures.empty() ? "" : " — " + failures) << "\n"
              << "  p50/p95/p99/p99.9/max = " << us(t.percentile_ns(0.50)) << " / " << us(t.percentile_ns(0.95)) << " / "
              << us(t.percentile_ns(0.99)) << " / " << us(t.percentile_ns(0.999)) << " / " << us(t.max_ns())
              << " us  (budget " << budget_ms * 1000.0 << " us, deadline " << deadline_ms * 1000.0 << " us)\n"
              << "  misses " << t.deadline_misses() << ", HAL overloads "
              << (hal_counter ? std::to_string(measured_overloads) : "NOT RUN") << " (+" << warmup_overloads
              << " during warm-up), PA output xruns " << pa_xruns
              << "\n  analysis worker " << 100.0 * analysis_cpu << "% of one core, ingest drops "
              << session->ingest().health(ingest::Source::A).blocks_dropped + session->ingest().health(ingest::Source::B).blocks_dropped
              << ", adaptive/fallback callbacks " << session->adaptive_callbacks(1) << "/" << session->adaptive_callbacks(2)
              << ", Bridge audible in " << session->bridge_callbacks() << " callbacks, latent active in "
              << session->latent_callbacks() << " callbacks, continuation generating in "
              << session->continuation_callbacks() << " callbacks"
              << "\n  report: " << report.string() << "\n";
    return failures.empty() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parse_options(argc, argv);
        if (Pa_Initialize() != paNoError) throw std::runtime_error("PortAudio failed to initialise");
        int rc = 0;
        if (options.list_devices) list_devices();
        else if (options.stress) rc = run_stress(options);
        else std::cerr << "usage: xfade_live --list-devices | --stress [options]  (see header of main.cpp)\n", rc = 2;
        Pa_Terminate();
        return rc;
    } catch (const std::exception& e) {
        std::cerr << "xfade_live: " << e.what() << "\n";
        Pa_Terminate();
        return 1;
    }
}
