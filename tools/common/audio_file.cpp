#include "audio_file.hpp"

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace xfade::tools {

namespace {

// Closes the libsndfile handle however the function exits.
struct SndFileCloser {
    SNDFILE* file;
    ~SndFileCloser() {
        if (file) sf_close(file);
    }
};

} // namespace

StereoAudio read_stereo_clip(const std::filesystem::path& path, double start_s, double length_s) {
    SF_INFO info{};
    SNDFILE* file = sf_open(path.c_str(), SFM_READ, &info);
    if (!file) throw std::runtime_error("cannot open " + path.string() + ": " + sf_strerror(nullptr));
    SndFileCloser closer{file};
    if (info.channels != 1 && info.channels != 2)
        throw std::runtime_error(path.string() + ": expected a mono or stereo file");

    const auto start = static_cast<sf_count_t>(std::llround(start_s * info.samplerate));
    const auto frames = static_cast<sf_count_t>(std::llround(length_s * info.samplerate));

    StereoAudio clip;
    clip.sample_rate = info.samplerate;
    clip.samples.assign(static_cast<std::size_t>(frames) * 2, 0.0f);

    // Frames requested before the file starts stay silent; read the rest from the file.
    const sf_count_t leading_silence = start < 0 ? std::min(-start, frames) : 0;
    const sf_count_t to_read = frames - leading_silence;
    if (to_read <= 0 || sf_seek(file, std::max<sf_count_t>(start, 0), SEEK_SET) < 0) return clip;

    std::vector<float> raw(static_cast<std::size_t>(to_read) * static_cast<std::size_t>(info.channels));
    const sf_count_t got = sf_readf_float(file, raw.data(), to_read);
    for (sf_count_t i = 0; i < got; ++i) {
        const auto src = static_cast<std::size_t>(i * info.channels);
        const auto dst = static_cast<std::size_t>((leading_silence + i) * 2);
        clip.samples[dst] = raw[src];
        clip.samples[dst + 1] = info.channels == 2 ? raw[src + 1] : raw[src];
    }
    return clip;
}

double audio_duration_s(const std::filesystem::path& path) {
    SF_INFO info{};
    SNDFILE* file = sf_open(path.c_str(), SFM_READ, &info);
    if (!file) throw std::runtime_error("cannot open " + path.string() + ": " + sf_strerror(nullptr));
    SndFileCloser closer{file};
    return static_cast<double>(info.frames) / info.samplerate;
}

void write_stereo_wav(const std::filesystem::path& path, const StereoAudio& audio) {
    SF_INFO info{};
    info.samplerate = audio.sample_rate;
    info.channels = 2;
    info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
    SNDFILE* file = sf_open(path.c_str(), SFM_WRITE, &info);
    if (!file) throw std::runtime_error("cannot write " + path.string());
    SndFileCloser closer{file};
    sf_writef_float(file, audio.samples.data(), static_cast<sf_count_t>(audio.frames()));
}

} // namespace xfade::tools
