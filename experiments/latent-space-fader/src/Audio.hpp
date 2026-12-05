#pragma once
#include "Core.hpp"
#include <AudioToolbox/AudioToolbox.h>
#include <mutex>
#include <thread>

namespace lsf {
class Engine {
    AudioUnit unit{};
    std::atomic<bool> rendering{false}, quit{false};
    std::atomic<unsigned> callbacks{0};
    std::thread controller;
    mutable std::mutex mutex; // used ONLY by GUI/control worker, never by callback
    std::shared_ptr<const Session> session{std::make_shared<Session>()};
    Control display;
    static OSStatus callback(void*, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32, AudioBufferList*);
    void stop();
public:
    Renderer renderer;
    std::atomic<double> latent{0}, depth{.65};
    std::atomic<bool> excursion{false};
    Engine();
    ~Engine();
    std::string start();
    void install(std::shared_ptr<const Session>, int replacedDeck);
    std::shared_ptr<const Session> snapshot() const;
    Control current() const;
};
std::shared_ptr<Session> prepareSession(std::shared_ptr<const Session> previous,
                                      std::shared_ptr<Track> track, int deck, double smoothing, bool neuralTraining = true, double neuralBpm = 120);
} // namespace lsf
