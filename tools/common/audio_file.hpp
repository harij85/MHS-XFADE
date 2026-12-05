#pragma once

// Audio file I/O for the offline tools (libsndfile). Never used on an audio thread.

#include <cstddef>
#include <filesystem>
#include <vector>

namespace xfade::tools {

// Interleaved stereo audio (L, R, L, R, ...) at one sample rate.
struct StereoAudio {
    std::vector<float> samples;
    int sample_rate = 0;

    std::size_t frames() const { return samples.size() / 2; }
    float left(std::size_t frame) const { return samples[frame * 2]; }
    float right(std::size_t frame) const { return samples[frame * 2 + 1]; }
};

// Reads [start_s, start_s + length_s) of a mono or stereo file as stereo (mono is duplicated).
// Anything before the start of the file (negative start_s) or past its end is silence.
// Throws std::runtime_error if the file cannot be read.
StereoAudio read_stereo_clip(const std::filesystem::path& path, double start_s, double length_s);

// Length of a file in seconds. Throws std::runtime_error if it cannot be opened.
double audio_duration_s(const std::filesystem::path& path);

// Writes 32-bit float stereo WAV. Throws std::runtime_error on failure.
void write_stereo_wav(const std::filesystem::path& path, const StereoAudio& audio);

} // namespace xfade::tools
