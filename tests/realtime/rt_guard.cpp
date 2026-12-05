#include "rt_guard.hpp"

#include <cstdlib>
#include <new>

namespace {

thread_local int g_depth = 0;
thread_local std::size_t g_allocs = 0;
thread_local std::size_t g_frees = 0;

void* checked_alloc(std::size_t size) {
    if (g_depth > 0) ++g_allocs;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}

void checked_free(void* p) noexcept {
    if (p && g_depth > 0) ++g_frees;
    std::free(p);
}

} // namespace

void* operator new(std::size_t size) { return checked_alloc(size); }
void* operator new[](std::size_t size) { return checked_alloc(size); }
void operator delete(void* p) noexcept { checked_free(p); }
void operator delete[](void* p) noexcept { checked_free(p); }
void operator delete(void* p, std::size_t) noexcept { checked_free(p); }
void operator delete[](void* p, std::size_t) noexcept { checked_free(p); }

namespace xfade::test {

RtGuard::RtGuard() noexcept : start_alloc_(g_allocs), start_free_(g_frees) { ++g_depth; }
RtGuard::~RtGuard() { --g_depth; }
std::size_t RtGuard::allocations() const noexcept { return g_allocs - start_alloc_; }
std::size_t RtGuard::deallocations() const noexcept { return g_frees - start_free_; }

} // namespace xfade::test
