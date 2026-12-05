#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lsf {
struct MaterialModel;
struct MaterialAudio;
constexpr double rate = 48000;
constexpr size_t window = 2048, hop = 1024, dimensions = 24, components = 6;
using Features = std::array<double, dimensions>;
using Latent = std::array<double, components>;
inline constexpr std::array<const char*, dimensions> names{
    "rms_db", "low_db_20_180", "mid_db_180_3000", "high_db_3000_24000",
    "centroid_hz", "bandwidth_hz", "flux", "flatness", "onset_strength", "crest_db",
    "mfcc_1", "mfcc_2", "mfcc_3", "mfcc_4", "mfcc_5", "mfcc_6",
    "mfcc_7", "mfcc_8", "mfcc_9", "mfcc_10", "mfcc_11", "mfcc_12",
    "stereo_correlation", "side_mid_db"};
struct Observation { double seconds{}; Features x{}; Latent z{}; };
struct Track {
    std::string name;
    double smoothingSeconds{.12};
    uint64_t lastAudibleFrame{};
    std::vector<float> audio; // interleaved stereo, 48 kHz; immutable after publication
    std::vector<float> waveform;
    std::vector<Observation> observations;
    size_t frames() const { return audio.size() / 2; }
    double duration() const { return double(frames()) / rate; }
};
std::shared_ptr<Track> decode(const std::string& path);
void analyse(Track&, double smoothingSeconds = .12);
Features featuresAt(const Track&, double seconds);
struct Model {
    Features mean{}, scale{};
    std::array<Features, components> loadings{};
    Latent eigenvalues{}, variance{}, excursion{};
    size_t retained{};
    double reconstructionError{};
    Latent project(const Features&) const;
    Features reconstruct(const Latent&) const;
};
Model fit(const Track& a, const Track& b); // one duration-balanced basis
struct Session {
    std::array<std::shared_ptr<const Track>, 2> tracks;
    Model model;
    std::array<std::shared_ptr<const MaterialModel>, 2> materialModels;
    std::array<std::vector<Latent>, 2> paths;
    double smoothingSeconds{.12};
    bool ready{};
    std::string status{"Load two audio files to fit a shared PCA model."};
};
struct Coeff { double b0{1}, b1{}, b2{}, a1{}, a2{}; };
struct Filter {
    Coeff c{};
    double s1{}, s2{};
    float process(float x) noexcept;
    void reset() noexcept { s1 = s2 = 0; }
};
struct Parameters {
    std::array<Coeff, 5> filters{};
    std::array<double, 3> eqDb{};
    double hpHz{20}, lpHz{22000};
    bool valid{};
};
struct Control {
    Latent a{}, b{}, target{}, estimated{};
    Features targetFeatures{};
    Parameters parameters;
    double error{};
};
Control control(const Session&, double posA, double posB, double dj, double latent,
                bool excursion, double depth, bool enabled, bool audibleA = true, bool audibleB = true);
std::string report(const Session&);

enum class DeckState : uint8_t { stopped, paused, playing, ended };
enum class BridgeMode : uint8_t { granular, materialNeural, materialPca };
static_assert(std::atomic<DeckState>::is_always_lock_free);
static_assert(std::atomic<int>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);

// Fixed-size granular sequencer: only reads immutable, already decoded source audio.
// Every bar reorders the source slices; occasional half-speed/reverse grains add variation.
struct BridgeGenerator {
    struct Grain { double position{}, speed{1}; uint32_t age{}, length{}; bool active{}; };
    const Track* source{};
    int deck{-1};
    uint64_t beginFrame{}, endFrame{}, elapsed{}, step{}, untilNext{}, grainLength{};
    std::array<Grain, 4> grains{};
    bool begin(const Track*, int sourceDeck, uint64_t position, double bpm) noexcept;
    std::array<float, 2> next() noexcept;
    uint64_t readPosition() const noexcept;
    void reset() noexcept { *this = {}; }
};

// Single producer (control worker), single consumer (audio callback). Bounded snapshots.
template<class T, size_t N = 8> class Queue {
    std::array<T, N> data{};
    std::atomic<size_t> read{0}, write{0};
public:
    bool push(const T& value) noexcept {
        const auto w = write.load(std::memory_order_relaxed), next = (w + 1) % N;
        if (next == read.load(std::memory_order_acquire)) return false;
        data[w] = value; write.store(next, std::memory_order_release); return true;
    }
    bool pop(T& value) noexcept {
        const auto r = read.load(std::memory_order_relaxed);
        if (r == write.load(std::memory_order_acquire)) return false;
        value = data[r]; read.store((r + 1) % N, std::memory_order_release); return true;
    }
};
static_assert(std::atomic<float>::is_always_lock_free);
static_assert(std::atomic<double>::is_always_lock_free);
static_assert(std::atomic<uint64_t>::is_always_lock_free);
struct Renderer {
    Renderer();
    ~Renderer();
    // Owner changes tracks only after stopping/draining the AudioUnit callback.
    std::array<const Track*, 2> tracks{};
    std::array<const MaterialModel*, 2> materialModels{};
    std::unique_ptr<MaterialAudio> material;
    std::atomic<BridgeMode> bridgeMode{BridgeMode::granular}, bridgeRunningMode{BridgeMode::granular};
    std::array<std::atomic<uint64_t>, 2> positions{};
    std::array<std::atomic<uint64_t>, 2> seeks{UINT64_MAX, UINT64_MAX};
    std::array<std::atomic<DeckState>, 2> deckStates{DeckState::stopped, DeckState::stopped};
    std::atomic<bool> enabled{true};
    std::atomic<int> bridgeArmed{-1}, bridgeRequested{-1}, bridgeActive{-1};
    std::atomic<bool> bridgeStopRequested{false}, bridgePaused{false};
    std::atomic<bool> bridgeNoSignal{false};
    std::atomic<double> bridgeBpm{120};
    std::atomic<uint64_t> bridgeFrames{0}, bridgeReadFrame{0};
    std::atomic<double> dj{0}, masterDb{-6};
    std::atomic<float> peak{0}, cpu{0};
    std::atomic<uint64_t> clips{0};
    // Optional diagnostic capture, configured only while the callback is stopped.
    // Storage belongs to the caller and must outlive the stopped/drained AudioUnit.
    float* captureBuffer{};
    size_t captureCapacity{};
    std::atomic<size_t> capturedFrames{0};
    Queue<Parameters> queue;
    std::array<std::array<std::array<Filter, 5>, 2>, 2> filters{};
    Parameters desired;
    double gainA{1}, gainB{}, wet{}, master{.501187}, bridgeGain{};
    std::array<double, 2> transport{};
    BridgeGenerator bridge;
    bool bridgeEnding{};
    std::array<std::array<float, 2>, 2> last{}, seekFrom{};
    std::array<unsigned, 2> seekRamp{};
    void playDeck(size_t deck) noexcept;
    void pauseDeck(size_t deck) noexcept {
        DeckState expected = DeckState::playing;
        deckStates[deck].compare_exchange_strong(expected, DeckState::paused);
    }
    void stopDeck(size_t deck) noexcept { deckStates[deck].store(DeckState::stopped); }
    void generateBridge(int deck) noexcept {
        bridgePaused.store(false); bridgeStopRequested.store(false); bridgeRequested.store(deck);
    }
    void stopBridge() noexcept {
        bridgeArmed.store(-1); bridgeRequested.store(-1); bridgeStopRequested.store(true);
    }
    void render(float* interleavedStereo, size_t frames) noexcept;
};
} // namespace lsf
