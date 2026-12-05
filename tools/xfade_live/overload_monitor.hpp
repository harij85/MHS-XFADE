#pragma once

// OverloadMonitor — counts CoreAudio I/O-cycle overloads on one device (macOS).
//
// The HAL raises kAudioDeviceProcessorOverload when a device's I/O cycle misses its deadline:
// an xrun as the *system* experiences it, whatever caused it. This is the authoritative xrun source
// for gate G2; XFADE's own callback time alone cannot prove there were none (docs/ARCHITECTURE.md, Testing).
//
// The listener runs on a CoreAudio notification thread, never the audio thread.

#include <CoreAudio/CoreAudio.h>

#include <atomic>
#include <cstdint>

namespace xfade::live {

class OverloadMonitor {
public:
    // Starts listening; returns false if the device does not support the notification
    // (then the HAL xrun count must be reported as NOT RUN).
    bool start(AudioObjectID device) noexcept;
    void stop() noexcept;
    ~OverloadMonitor() { stop(); }

    std::uint64_t overloads() const noexcept { return overloads_.load(std::memory_order_relaxed); }
    bool active() const noexcept { return device_ != kAudioObjectUnknown; }

private:
    static OSStatus on_overload(AudioObjectID, UInt32, const AudioObjectPropertyAddress*, void* self);

    AudioObjectID device_ = kAudioObjectUnknown;
    std::atomic<std::uint64_t> overloads_{0};
};

} // namespace xfade::live
