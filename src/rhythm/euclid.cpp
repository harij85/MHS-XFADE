// Bjorklund in fixed-size storage. Same recursion as Rhythmic Bridge's rb-rhythm::bjorklund (and so
// Tidal / Strudel), written without vectors: a "group" is a short bit string held in one word.

#include "xfade/rhythm/euclid.hpp"

#include <array>
#include <cstddef>

namespace xfade::rhythm {
namespace {

struct Group {
    std::uint64_t bits = 0;  // LSB first
    int length = 0;
};

// Append `tail` to `head`. Total length never exceeds n <= 64 and tail is at least one step,
// so head.length <= 63 and the shift is defined.
Group concat(Group head, Group tail) noexcept {
    head.bits |= tail.bits << head.length;
    head.length += tail.length;
    return head;
}

std::uint64_t step_mask(int n) noexcept { return n >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << n) - 1u; }

} // namespace

EuclidPattern bjorklund(int k, int n, int rotation) noexcept {
    if (n < 1 || n > kMaxSteps || k < 0 || k > n) return {};

    // xs: groups that start with a pulse; ys: the remainder groups. Both start as single steps.
    std::array<Group, kMaxSteps> xs{};
    std::array<Group, kMaxSteps> ys{};
    int ons = k;
    int offs = n - k;
    for (int i = 0; i < ons; ++i) xs[static_cast<std::size_t>(i)] = {1u, 1};
    for (int i = 0; i < offs; ++i) ys[static_cast<std::size_t>(i)] = {0u, 1};

    while ((ons < offs ? ons : offs) > 1) {
        if (ons > offs) {
            // The first `offs` groups absorb the remainders; the leftover xs become the new remainders.
            for (int i = 0; i < offs; ++i)
                xs[static_cast<std::size_t>(i)] = concat(xs[static_cast<std::size_t>(i)], ys[static_cast<std::size_t>(i)]);
            for (int i = 0; i < ons - offs; ++i) ys[static_cast<std::size_t>(i)] = xs[static_cast<std::size_t>(offs + i)];
            const int left = ons - offs;
            ons = offs;
            offs = left;
        } else {
            // Every group absorbs one of the first `ons` remainders; the rest stay remainders.
            for (int i = 0; i < ons; ++i)
                xs[static_cast<std::size_t>(i)] = concat(xs[static_cast<std::size_t>(i)], ys[static_cast<std::size_t>(i)]);
            for (int i = 0; i < offs - ons; ++i) ys[static_cast<std::size_t>(i)] = ys[static_cast<std::size_t>(ons + i)];
            offs -= ons;
        }
    }

    std::uint64_t bits = 0;
    int position = 0;
    for (int i = 0; i < ons; ++i) {
        const Group& g = xs[static_cast<std::size_t>(i)];
        bits |= g.bits << position;
        position += g.length;
    }
    for (int i = 0; i < offs; ++i) {
        const Group& g = ys[static_cast<std::size_t>(i)];
        bits |= g.bits << position;
        position += g.length;
    }

    // Rotate right within n bits. 64-bit arithmetic so INT_MIN reduces without overflow.
    long long r = static_cast<long long>(rotation) % n;
    if (r < 0) r += n;
    if (r != 0) bits = ((bits << r) | (bits >> (n - r))) & step_mask(n);

    return {bits, k, n};
}

} // namespace xfade::rhythm
