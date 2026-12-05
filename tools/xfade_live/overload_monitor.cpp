#include "overload_monitor.hpp"

namespace xfade::live {

namespace {

constexpr AudioObjectPropertyAddress kOverloadAddress = {
    kAudioDeviceProcessorOverload, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

} // namespace

bool OverloadMonitor::start(AudioObjectID device) noexcept {
    stop();
    if (device == kAudioObjectUnknown || !AudioObjectHasProperty(device, &kOverloadAddress)) return false;
    if (AudioObjectAddPropertyListener(device, &kOverloadAddress, &OverloadMonitor::on_overload, this) != noErr)
        return false;
    device_ = device;
    return true;
}

void OverloadMonitor::stop() noexcept {
    if (device_ == kAudioObjectUnknown) return;
    AudioObjectRemovePropertyListener(device_, &kOverloadAddress, &OverloadMonitor::on_overload, this);
    device_ = kAudioObjectUnknown;
}

OSStatus OverloadMonitor::on_overload(AudioObjectID, UInt32, const AudioObjectPropertyAddress*, void* self) {
    static_cast<OverloadMonitor*>(self)->overloads_.fetch_add(1, std::memory_order_relaxed);
    return noErr;
}

} // namespace xfade::live
