#include "track_analysis.hpp"

#include <algorithm>
#include <memory>

#include "audio_file.hpp"
#include "xfade/features/listener.hpp"
#include "xfade/ingest/ingest_port.hpp"

namespace xfade::setmap {

TrackAnalysis analyse_track(const std::filesystem::path& file, std::size_t block) {
    return analyse_audio(tools::read_stereo_clip(file, 0.0, tools::audio_duration_s(file)), file, block);
}

tools::StereoAudio mix_stems(const std::vector<StemSpec>& stems, std::vector<std::string>& warnings) {
    tools::StereoAudio mix;
    for (const auto& stem : stems) {
        tools::StereoAudio audio;
        try {
            audio = tools::read_stereo_clip(stem.file, 0.0, tools::audio_duration_s(stem.file));
        } catch (const std::exception& e) {
            warnings.push_back("stem " + stem.name + " left out: " + e.what());
            continue;
        }
        if (mix.sample_rate == 0) mix.sample_rate = audio.sample_rate;
        if (audio.sample_rate != mix.sample_rate) {
            warnings.push_back("stem " + stem.name + " left out: " + std::to_string(audio.sample_rate) + " Hz, the song is at " +
                               std::to_string(mix.sample_rate) + " Hz");
            continue;
        }
        const auto offset = static_cast<std::size_t>(std::max(0.0, stem.offset_s) * mix.sample_rate + 0.5);
        const std::size_t needed = 2 * (offset + audio.frames());
        if (mix.samples.size() < needed) mix.samples.resize(needed, 0.0f);
        for (std::size_t i = 0; i < audio.samples.size(); ++i) mix.samples[2 * offset + i] += audio.samples[i];
    }
    if (mix.sample_rate == 0) throw std::runtime_error("no usable stem");
    return mix;
}

TrackAnalysis analyse_audio(const tools::StereoAudio& audio, const std::filesystem::path& label, std::size_t block) {
    TrackAnalysis result;
    result.file = label;
    const double rate = audio.sample_rate;
    result.sample_rate = rate;
    result.duration_s = static_cast<double>(audio.frames()) / rate;
    result.frames.reserve(audio.frames() / features::kHopSize + 1);

    // Same objects and order as xfade_features: ingest port -> listener -> edge tracker.
    auto port = std::make_unique<ingest::IngestPort>();
    auto listener = std::make_unique<features::Listener>();
    listener->prepare(rate, 0);
    features::EdgeTracker edges;
    edges.prepare(rate);

    const auto on_output = [&](const features::ListenerOutput& o) {
        FrameRecord f;
        f.time_s = (static_cast<double>(o.features.position) - features::kWindowSize / 2.0) / rate;
        f.values = o.features.values;
        f.section = edges.update(o.features).section;
        f.tempo_valid = o.tempo.valid;
        f.bpm = o.tempo.bpm;
        result.frames.push_back(f);
    };

    std::vector<float> left(block), right(block);
    ingest::AudioBlock received;
    for (std::size_t start = 0; start < audio.frames(); start += block) {
        const std::size_t n = std::min(block, audio.frames() - start);
        for (std::size_t k = 0; k < n; ++k) {
            left[k] = audio.left(start + k);
            right[k] = audio.right(start + k);
        }
        port->push(ingest::Source::A, left.data(), right.data(), n, static_cast<double>(start) / rate, false);
        while (port->pop(ingest::Source::A, received)) listener->feed(received, on_output);
    }
    return result;
}

} // namespace xfade::setmap
