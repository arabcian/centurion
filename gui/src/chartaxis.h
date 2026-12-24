#pragma once
// Presentation-only finite axis math. Long double avoids overflow when the
// endpoints are opposite extreme doubles and preserves subnormal ranges.
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

namespace chartaxis {
struct Range {
    double low, high;
    static std::optional<Range> make(double a, double b) {
        if (!std::isfinite(a) || !std::isfinite(b)) return {};
        return Range{std::min(a,b), std::max(a,b)};
    }
    double fraction(double v) const {
        if (!std::isfinite(v)) return std::numeric_limits<double>::quiet_NaN();
        if (high == low) return v < low ? 0.0 : v > high ? 1.0 : 0.5;
        if (v <= low) return 0;
        if (v >= high) return 1;
        return double((static_cast<long double>(v)-low)/(static_cast<long double>(high)-low));
    }
    std::vector<double> ticks(unsigned divisions = 4) const {
        if (low == high) return {low};
        divisions = std::clamp(divisions, 1u, 12u);
        std::vector<double> out{low};
        for (unsigned i=1; i<divisions; ++i) {
            const auto x = double(std::lerp(static_cast<long double>(low), static_cast<long double>(high),
                                            static_cast<long double>(i)/divisions));
            if (x > out.back() && x < high) out.push_back(x);
        }
        out.push_back(high);
        return out;
    }
    /// This range widened to round marks (1, 2, 2.5 or 5 times a power of ten apart), about `divisions` steps of
    /// them. The first and the last mark are its ends. A range too odd for that is returned as ticks() has it.
    std::vector<double> roundTicks(unsigned divisions = 4) const {
        const long double span = static_cast<long double>(high) - low;
        divisions = std::clamp(divisions, 1u, 12u);
        if (!(span > 0) || !(span < 1e15L) || !(span > 1e-12L)
            || std::max(std::fabs(static_cast<long double>(low)), std::fabs(static_cast<long double>(high))) / span > 1e9L) return ticks(divisions);
        const long double rough = span / divisions, power = std::pow(10.0L, std::floor(std::log10(rough)));
        long double step = 10 * power;
        for (const long double nice : {1.0L, 2.0L, 2.5L, 5.0L}) if (nice * power >= rough * 0.999L) { step = nice * power; break; }
        const long double first = std::floor(low / step + 1e-9L), last = std::ceil(high / step - 1e-9L);
        std::vector<double> out;
        for (long double i = first; i <= last; ++i) out.push_back(double(i * step));
        return out;
    }
};
}
