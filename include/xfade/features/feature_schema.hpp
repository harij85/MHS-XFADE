#pragma once

// FeatureSchema — the one definition of what a listener measures (version 1).
//
// Every listener emits the same vector: same dimension, order, units and timing. The PCA latent
// layer is fitted offline on these vectors and runs live on them, so the schema is versioned and
// checked at every boundary (model files, CSV dumps, snapshots). Changing a feature means a new
// version, never an in-place edit.
//
// Version 1: 35 values per frame, one frame per 512-sample hop over a 2048-sample Hann window.
//   Energy     rms_db, peak_db, crest_db
//   Bands      band_low_db .. band_high_db   (splits at 180 / 500 / 3000 Hz, matching the EQ)
//   Spectral   centroid_hz, spread_hz, flux, contrast_db
//   Rhythm     onset_strength, onset_density (onsets per second over the last 4 s)
//   Timbre     mfcc_1 .. mfcc_8               (26 mel bands, 20 Hz – 16 kHz, DCT-II; c0 excluded)
//   Stereo     lr_correlation, side_mid_db
//   Harmonic   chroma_c .. chroma_b           (55 Hz – 5 kHz, normalised to sum 1)

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace xfade::features {

inline constexpr std::uint32_t kSchemaVersion = 1;
inline constexpr std::size_t kWindowSize = 2048;
inline constexpr std::size_t kHopSize = 512;

enum Feature : std::size_t {
    kRmsDb,
    kPeakDb,
    kCrestDb,
    kBandLowDb,     // 20 – 180 Hz
    kBandLowMidDb,  // 180 – 500 Hz
    kBandHighMidDb, // 500 – 3000 Hz
    kBandHighDb,    // 3000 Hz – Nyquist
    kCentroidHz,
    kSpreadHz,
    kFlux,
    kContrastDb,
    kOnsetStrength,
    kOnsetDensity,
    kMfcc1,
    kMfcc8 = kMfcc1 + 7,
    kLrCorrelation,
    kSideMidDb,
    kChroma0,       // C
    kChroma11 = kChroma0 + 11,
    kFeatureCount
};
static_assert(kFeatureCount == 35, "FeatureSchema v1 has 35 dimensions");

inline constexpr std::size_t kCoreFeatureCount = kChroma0; // 23: everything except chroma

inline constexpr std::array<std::string_view, kFeatureCount> kFeatureNames = {
    "rms_db", "peak_db", "crest_db",
    "band_low_db", "band_lowmid_db", "band_highmid_db", "band_high_db",
    "centroid_hz", "spread_hz", "flux", "contrast_db",
    "onset_strength", "onset_density",
    "mfcc_1", "mfcc_2", "mfcc_3", "mfcc_4", "mfcc_5", "mfcc_6", "mfcc_7", "mfcc_8",
    "lr_correlation", "side_mid_db",
    "chroma_c", "chroma_cs", "chroma_d", "chroma_ds", "chroma_e", "chroma_f",
    "chroma_fs", "chroma_g", "chroma_gs", "chroma_a", "chroma_as", "chroma_b"};

// The band edges shared by the listener and the spectral processor.
inline constexpr std::array<double, 3> kBandSplitsHz = {180.0, 500.0, 3000.0};

// Floor for every dB feature, so silence is a finite value rather than -inf.
inline constexpr float kSilenceDb = -120.0f;

struct FeatureFrame {
    std::uint32_t schema_version = kSchemaVersion;
    std::uint8_t source = 0;             // 0 = A, 1 = B
    std::uint64_t position = 0;          // sample position of the end of the analysis window
    bool signal_present = false;
    std::array<float, kFeatureCount> values{};
};

} // namespace xfade::features
