#pragma once
#include <algorithm>
#include <cstdlib>
#include <span>
#include <vector>

namespace vflive {
// NVML gives MHz only. Retain all equally close readback points, including
// disjoint matches on non-monotonic curves. Never extrapolate to an endpoint.
inline std::vector<int> candidates(std::span<const int> mhz, unsigned clock) {
    if (!clock || mhz.empty()) return {};
    const auto [low, high] = std::minmax_element(mhz.begin(), mhz.end());
    if (*low <= 0 || clock < unsigned(*low) || clock > unsigned(*high)) return {};
    std::vector<int> result;
    int best = *high;
    for (int i = 0; i < int(mhz.size()); ++i) {
        const int delta = std::abs(mhz[i] - int(clock));
        if (delta > best) continue;
        if (delta < best) { best = delta; result.clear(); }
        result.push_back(i);
    }
    return result;
}
}
