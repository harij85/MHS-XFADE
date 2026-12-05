#pragma once

// Real-time safety harness for tests. While an RtGuard is alive on a thread, any global
// operator new / delete on that thread is counted (rt_guard.cpp replaces the global operators,
// so link it only into realtime test binaries). Tests assert allocations() == 0.

#include <cstddef>

namespace xfade::test {

class RtGuard {
public:
    RtGuard() noexcept;
    ~RtGuard();
    RtGuard(const RtGuard&) = delete;
    RtGuard& operator=(const RtGuard&) = delete;

    std::size_t allocations() const noexcept;
    std::size_t deallocations() const noexcept;

private:
    std::size_t start_alloc_;
    std::size_t start_free_;
};

} // namespace xfade::test
