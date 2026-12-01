#pragma once

// Nanosecond-resolution timing for per-operation latency percentiles.
// std::chrono::steady_clock is too coarse on some platforms (100 ns ticks on
// Windows), so on x86 we read the time-stamp counter and calibrate it
// against steady_clock once.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#define LOB_HAVE_TSC 1
#elif defined(__x86_64__) || defined(__i386__)
#include <x86intrin.h>
#define LOB_HAVE_TSC 1
#else
#define LOB_HAVE_TSC 0
#endif

namespace lob::bench {

inline std::uint64_t now_ticks() noexcept {
#if LOB_HAVE_TSC
    _mm_lfence();
    const std::uint64_t ticks = __rdtsc();
    _mm_lfence();
    return ticks;
#else
    return static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

struct CycleTimer {
    double ns_per_tick = 1.0;
    double overhead_ticks = 0.0;

    static CycleTimer calibrate() {
        CycleTimer timer;
#if LOB_HAVE_TSC
        const auto wall_start = std::chrono::steady_clock::now();
        const std::uint64_t tick_start = now_ticks();
        while (std::chrono::steady_clock::now() - wall_start <
               std::chrono::milliseconds(200)) {
        }
        const std::uint64_t tick_end = now_ticks();
        const double elapsed_ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - wall_start)
                .count());
        timer.ns_per_tick = elapsed_ns / static_cast<double>(tick_end - tick_start);
#else
        using period = std::chrono::steady_clock::period;
        timer.ns_per_tick = 1e9 * static_cast<double>(period::num) /
                            static_cast<double>(period::den);
#endif
        // Median cost of an empty measurement, subtracted from every sample.
        std::vector<std::uint64_t> empty(10'001);
        for (auto& sample : empty) {
            const std::uint64_t start = now_ticks();
            sample = now_ticks() - start;
        }
        std::nth_element(empty.begin(), empty.begin() + 5'000, empty.end());
        timer.overhead_ticks = static_cast<double>(empty[5'000]);
        return timer;
    }

    [[nodiscard]] double to_ns(std::uint64_t ticks) const noexcept {
        return std::max(0.0, (static_cast<double>(ticks) - overhead_ticks) *
                                 ns_per_tick);
    }
};

struct Percentiles {
    double p50 = 0;
    double p99 = 0;
    double p999 = 0;
    double mean = 0;
};

inline Percentiles summarize(std::vector<double>& samples_ns) {
    Percentiles out;
    if (samples_ns.empty()) return out;
    std::sort(samples_ns.begin(), samples_ns.end());
    const auto at = [&](double fraction) {
        const auto index = static_cast<std::size_t>(
            fraction * static_cast<double>(samples_ns.size() - 1));
        return samples_ns[index];
    };
    out.p50 = at(0.50);
    out.p99 = at(0.99);
    out.p999 = at(0.999);
    double total = 0;
    for (double sample : samples_ns) total += sample;
    out.mean = total / static_cast<double>(samples_ns.size());
    return out;
}

}  // namespace lob::bench
