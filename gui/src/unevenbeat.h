#pragma once
// Follows aksak rhythms, whose beats are not equally long: 5/8 is 2+3 quick steps, 7/8 2+2+3, 9/8 2+2+2+3, 10/8 3+2+2+3
// and 11/8 2+2+3+2+2, each starting anywhere in its bar. Works on what BeatTracker has already heard. Twice a second it
// looks for a bar that repeats, holds such a number of quick steps, and has its hits where the groups start. One such
// bar is kept running, pulled along by the hits. It is believed once the search keeps finding the same bar; until then,
// and in even music, BeatTracker sets the beat.
#include "beattracker.h"

namespace lighting {

class UnevenBeat {
public:
    /// Call after every BeatTracker::step().
    void step(const BeatTracker &heard) {
        now_ = heard.now();
        if (meter_ && now_ >= next_ + 0.9 * quick_) follow(heard);
        if (heard.searched()) search(heard);
    }

    /// The next group that starts within `lead` seconds, each one once.
    bool take(double lead, BeatTracker::Due &due) {
        if (!sure_) return false;
        double at = next_;
        for (int i = 0, group = group_; i < 3; ++i) {
            const double in = (at - now_) * BeatTracker::Step;
            if (in > lead) return false;
            if (in >= 0 && at > drawn_ + quick_) {
                drawn_ = at;
                gap_ = meter_->length[group] * quick_ * BeatTracker::Step;
                due = {in, group == 0 ? 1 : 0.85, true, false, false};
                return true;
            }
            at += meter_->length[group] * quick_;
            group = (group + 1) % meter_->groups;
        }
        return false;
    }

    /// Seconds until the first group that starts more than `from` seconds from now; 1000 = none is expected.
    double next(double from) const {
        if (!sure_) return 1000;
        double at = next_;
        for (int i = 0, group = group_; i < 4; ++i, group = (group + 1) % meter_->groups) {
            if (const double in = (at - now_) * BeatTracker::Step; in > from && at > drawn_ + quick_) return in;
            at += meter_->length[group] * quick_;
        }
        return 1000;
    }

    /// Whether the music is aksak.
    bool sure() const { return sure_; }
    /// Seconds from the group last taken to the one after it.
    double gap() const { return gap_; }

private:
    struct Meter {
        int steps, groups;
        std::array<int, 5> length;
    };
    static constexpr std::array<Meter, 5> Meters{{{5, 2, {2, 3}}, {7, 3, {2, 2, 3}}, {9, 4, {2, 2, 2, 3}}, {10, 4, {3, 2, 2, 3}}, {11, 5, {2, 2, 3, 2, 2}}}};
    static constexpr double Shortest = 0.095 / BeatTracker::Step, Longest = 0.34 / BeatTracker::Step;

    /// A bar that would explain what was heard: it last began `ago` tracker steps before now.
    struct Bar {
        const Meter *meter = nullptr;
        double quick = 0, ago = 0, fits = -100, evenly = 0;
    };

    // The hits near the group that just started pull the bar after them.
    void follow(const BeatTracker &heard) {
        const int reach = std::max(3, int(0.55 * quick_));
        const long mid = std::lround(next_);
        double weight = 0, sum = 0, nearest = 0;
        for (long i = mid - reach; i <= mid + reach; ++i) {
            const double z = (i - next_) / reach, near = std::max(0.0, 1 - z * z), hit = heard.beatHit(i);
            weight += hit * hit * near;
            sum += hit * hit * near * (i - next_);
            nearest = std::max(nearest, hit * near);
        }
        met_ += (std::min(nearest, 2.0) / 2 - met_) * 0.1;
        const int length = meter_->length[group_];
        next_ += length * quick_;
        group_ = (group_ + 1) % meter_->groups;
        if (weight < 0.5) return;
        next_ += 0.6 * sum / weight;
        quick_ = std::clamp(quick_ + 0.2 * sum / weight / length, Shortest, Longest);
    }

    void search(const BeatTracker &heard) {
        const Bar bar = best(heard);
        if (!bar.meter) return;
        const bool same = meter_ == bar.meter && apart(bar) < 0.6;
        agrees_ += ((same ? 1 : 0) - agrees_) * 0.15;
        evenly_ += (bar.evenly - evenly_) * 0.15;
        inside_ += (inside(bar) - inside_) * 0.15;
        if (same) {
            others_ = std::max(0, others_ - 1);
        } else if (!meter_ || ++others_ >= 8) {
            agrees_ *= 0.7;
            others_ = group_ = 0;
            meter_ = bar.meter;
            quick_ = bar.quick;
            for (next_ = now_ - bar.ago; next_ <= now_; group_ = (group_ + 1) % meter_->groups) next_ += meter_->length[group_] * quick_;
        }
        // Weighed on aksak and even music, and on people talking. Once believed, a few doubtful bars change nothing.
        // An even beat speaks against it, except one that is simply the whole bar, or half of a bar of ten. A bar shorter
        // than 0.75 s is no such thing: it is the one beat of plain music, split into quick steps that are not there.
        const double length = meter_->steps * quick_, beat = heard.period() / BeatTracker::Step, bars = beat / length;
        const bool whole = length * BeatTracker::Step >= 0.75
                           && (std::abs(bars - 1) < 0.03 || (meter_->steps == 10 && std::abs(bars - 0.5) < 0.015));
        // Sound that repeats after every beat as it does after the bar is even: the "bar" is only a row of equal beats.
        const double again = repeats(heard, beat);
        const bool even = !whole && again > 0.55 && again > 0.85 * repeats(heard, length);
        const double believed = -4 + 5.6 * agrees_ + 2.2 * met_ - (whole ? 0 : 3 * heard.sure()) + 4.4 * evenly_;
        // Without hits inside the bar it is an even beat seen as a bar of its own.
        sure_ = !even && believed > (sure_ ? -1.6 : 0.6) && inside_ > (sure_ ? 0.12 : 0.28);
    }

    // How much stronger the hits are where the groups after the first one start than on the steps between, -1..1.
    double inside(const Bar &bar) const {
        double starts = 0, startCount = 1e-9, between = 0, betweenCount = 1e-9;
        for (int turn = 0; turn < 4; ++turn) {
            double at = bar.ago + turn * bar.meter->steps * bar.quick;
            if (at >= have_) break;
            for (int group = 0; group < bar.meter->groups; ++group)
                for (int step = 0; step < bar.meter->length[group]; ++step, at -= bar.quick) {
                    if (at < 0 || (group == 0 && step == 0)) continue;
                    const double hit = starts_[size_t(at + 0.5)];
                    (step ? between : starts) += hit * hit;
                    (step ? betweenCount : startCount) += 1;
                }
        }
        starts /= startCount, between /= betweenCount;
        return (starts - between) / (starts + between + 0.1);
    }

    // How far the running bar and `bar` are apart, in quick steps.
    double apart(const Bar &bar) const {
        double start = next_;
        for (int group = group_; group != 0; group = (group + 1) % meter_->groups) start += meter_->length[group] * quick_;
        const double length = meter_->steps * quick_, off = std::abs(std::remainder(now_ - bar.ago - start, length));
        return off / quick_;
    }

    static double repeats(const BeatTracker &heard, double lag) {
        double most = 0;
        for (int i = -2; i <= 2; ++i) most = std::max(most, heard.repeats(lag * (1 + 0.008 * i)));
        return most;
    }

    Bar best(const BeatTracker &heard) {
        have_ = int(std::min<long>(now_, BeatTracker::Kept - 3));
        if (have_ < 390) return {};
        for (int i = 0; i < have_; ++i) {
            // A hit counts a little also when it is up to 20 ms off, and a soft stroke that BeatTracker leaves aside does too.
            double hit = 0;
            for (int d = -2; d <= 2; ++d)
                hit = std::max(hit, (heard.beatHit(now_ - i + d) + 0.1 * heard.anyHit(now_ - i + d)) * (1 - 0.12 * d * d));
            starts_[i] = float(std::min(3.0, hit));
            const double any = std::min(3.0, heard.anyHit(now_ - i));
            energy_[i] = float(any * any);
        }
        // Bars of any metre that repeat.
        std::array<Bar, 8> bars;
        for (const Meter &meter : Meters)
            for (double quick = Shortest; quick < Longest && meter.steps * quick < heard.longest(); quick *= 1.02) {
                const double length = meter.steps * quick, once = heard.repeats(length);
                if (once < heard.repeats(length * 1.02) || once < heard.repeats(length / 1.02)) continue;
                const double twice = 2 * length < heard.longest() ? repeats(heard, 2 * length) : 0.8 * once;
                const Bar bar{&meter, quick, 0, 3 * (0.5 * (once + twice) + 0.075 * (repeats(heard, 2 * quick) + repeats(heard, 3 * quick))), 0};
                const auto least = std::min_element(bars.begin(), bars.end(), [](const Bar &a, const Bar &b) { return a.fits < b.fits; });
                if (bar.fits > least->fits) *least = bar;
            }
        Bar found;
        for (Bar &bar : bars) {
            if (!bar.meter) continue;
            const double length = bar.meter->steps * bar.quick;
            const double uneven = std::max(split(length, bar.meter->steps), 0.8 * split(length, 2 * bar.meter->steps));
            double even = 0;
            for (const int steps : {4, 6, 8, 12, 16}) even = std::max(even, split(length, steps));
            bar.evenly = uneven - even;
            const double fits = bar.fits + bar.evenly;
            for (double ago = 0; ago < length; ago += 2)
                if (const double value = fits + accents(*bar.meter, bar.quick, ago); value > found.fits)
                    found = {bar.meter, bar.quick, ago, value, bar.evenly};
        }
        // Then more exactly: `fits` only ranks the accents here.
        Bar exact = found;
        exact.fits = -100;
        for (const double stretch : {0.99, 1.0, 1.01})
            for (double ago = std::max(0.0, found.ago - 2); found.meter && ago <= found.ago + 2; ++ago)
                if (const double value = accents(*found.meter, found.quick * stretch, ago); value > exact.fits)
                    exact.quick = found.quick * stretch, exact.ago = ago, exact.fits = value;
        return exact;
    }

    // How well the hits of the last bars sit on `steps` equal parts of a bar, 0..1.
    double split(double length, int steps) const {
        const double c = std::cos(2 * std::numbers::pi * steps / length), s = std::sin(2 * std::numbers::pi * steps / length);
        double sum = 0, weight = 0, share = 1;
        for (int bar = 0; bar < 4 && (bar + 1) * length <= have_; ++bar, share *= 0.75) {
            double x = 1, y = 0, sx = 0, sy = 0, all = 1e-3;
            for (int i = int(bar * length); i < int((bar + 1) * length); ++i) {
                sx += energy_[i] * x, sy += energy_[i] * y, all += energy_[i];
                const double turned = x * c - y * s;
                y = x * s + y * c;
                x = turned;
            }
            sum += share * std::hypot(sx, sy) / all, weight += share;
        }
        return weight > 0 ? sum / weight : 0;
    }

    // Hits where the groups start speak for a bar, hits between them a little against it.
    double accents(const Meter &meter, double quick, double ago) const {
        double on = 0, onWeight = 1e-9, between = 0, betweenWeight = 1e-9, share = 1;
        for (int bar = 0; bar < 4; ++bar, share *= 0.75) {
            double at = ago + bar * meter.steps * quick;
            if (at >= have_) break;
            for (int group = 0; group < meter.groups; ++group)
                for (int step = 0; step < meter.length[group]; ++step, at -= quick) {
                    if (at < 0) continue;
                    (step ? between : on) += share * starts_[size_t(at + 0.5)];
                    (step ? betweenWeight : onWeight) += share;
                }
        }
        return 0.25 * on / onWeight - 0.05 * between / betweenWeight;
    }

    long now_ = 0;
    const Meter *meter_ = nullptr;
    int group_ = 0, others_ = 0, have_ = 0;  // group_ starts at next_
    double quick_ = 0, next_ = 0, drawn_ = -1000, gap_ = 0.5;
    double agrees_ = 0, met_ = 0, evenly_ = -0.3, inside_ = 0;
    bool sure_ = false;
    std::array<float, BeatTracker::Kept> starts_{}, energy_{};  // by steps ago
};

} // namespace lighting
