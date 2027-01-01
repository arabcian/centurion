#pragma once

#include <QtGlobal>

#include <algorithm>
#include <cmath>

/// The colour and noise arithmetic shared by the effects that follow the sound and the screen.
namespace lighting {

/// A light, 0..1 per colour as the eye sees it. More than 1 burns towards white.
struct Light {
    double r = 0, g = 0, b = 0;
    constexpr Light operator+(const Light &o) const { return {r + o.r, g + o.g, b + o.b}; }
    constexpr Light operator*(double k) const { return {r * k, g * k, b * k}; }
    Light &operator+=(const Light &o) { return *this = *this + o; }
    double peak() const { return std::max({r, g, b}); }
    double chroma() const { return peak() - std::min({r, g, b}); }
    double luma() const { return 0.3 * r + 0.59 * g + 0.11 * b; }
};
inline constexpr Light White{1, 1, 1};

inline Light mix(const Light &a, const Light &b, double t) { return a * (1 - t) + b * t; }
// The brighter of two lights, colour by colour.
inline Light lighten(const Light &a, const Light &b) { return {std::max(a.r, b.r), std::max(a.g, b.g), std::max(a.b, b.b)}; }
// `top` covers `bottom` as far as it is lit.
inline Light cover(const Light &top, const Light &bottom) { return top + bottom * std::pow(1 - std::min(1.0, top.peak()), 2); }

inline double unit(double v) { return std::clamp(v, 0.0, 1.0); }
inline double smooth(double v) { v = unit(v); return v * v * (3 - 2 * v); }
inline double bump(double distance, double width) { distance /= width; return std::exp(-distance * distance); }
inline double wrap(double turns) { return turns - std::floor(turns); }
inline double fade(double age, double time) { return std::exp(-std::max(0.0, age) / time); }

// A repeatable random value in [0, 1).
inline double chance(unsigned a, unsigned b = 0) {
    quint32 x = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u) * 0x85ebca6bu;
    x ^= x >> 15;
    x *= 0x2c1b3c6du;
    x ^= x >> 12;
    x *= 0x297a2d39u;
    x ^= x >> 15;
    return x / 4294967296.0;
}
// Smooth noise, 0..1, one hill or valley per unit.
inline double noise(double x, double y) {
    const double left = std::floor(x), top = std::floor(y), fx = smooth(x - left), fy = smooth(y - top);
    const auto at = [&](int dx, int dy) { return chance(unsigned(int(left) + dx + 4096), unsigned(int(top) + dy + 4096)); };
    return std::lerp(std::lerp(at(0, 0), at(1, 0), fx), std::lerp(at(0, 1), at(1, 1), fx), fy);
}

} // namespace lighting
