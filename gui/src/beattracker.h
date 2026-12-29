#pragma once
// Follows the rhythm of whatever plays, also when people play it: the tempo wanders, a hit comes early or late, a
// beat is left out. Takes the loudness of SoundEar's four bands 94 times a second and keeps
//  - the tempo: the distance at which the last seconds repeat best, looked for twice a second,
//  - the place of the beat: hits a beat apart add up, each next beat is planned half a beat ahead, and the hits near
//    a beat pull the place and the tempo after them,
//  - the pattern of the drums: sixteen steps over four beats, how often each has a hit and how early or late.
// Needs no library, allocates nothing, and one second of sound costs well under a millisecond.
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace lighting {

class BeatTracker {
public:
    static constexpr int Voices = 4;  // SoundEar::Band: bass, mids, highs, treble
    static constexpr double Step = 512 / 48000.0;
    enum Drum { Kick, Snare, Drums };

    /// Something that is about to sound: in how many seconds, how strong (0..1), and what it is.
    struct Due {
        double in = 0, power = 0;
        bool beat = false, kick = false, snare = false;
    };

    /// The loudness of every band (0..1 of its own loudest) over the next Step seconds.
    void step(const std::array<double, Voices> &level) {
        ++n_;
        double all = 0, main = 0;
        for (int v = 0; v < Voices; ++v) {
            const double loud = std::log1p(8 * level[v]), up = std::max(0.0, loud - before_[v]);
            before_[v] += (loud - before_[v]) * (loud > before_[v] ? 0.7 : 0.35);
            usual_[v] += (up - usual_[v]) * 0.012;
            const double hit = std::max(0.0, up - usual_[v]);
            all += Tempo[v] * hit;
            main += Beat[v] * hit;
        }
        spread_[0] += (all * all - spread_[0]) * 0.004;
        spread_[1] += (main * main - spread_[1]) * 0.004;
        all_[at(n_)] = float(std::min(4.0, all / (std::sqrt(spread_[0]) + 0.05)));
        main_[at(n_)] = float(std::min(4.0, main / (std::sqrt(spread_[1]) + 0.05)));
        score_[at(n_)] = float(0.13 * main_[at(n_)] + 0.87 * chain(n_));
        if (searched()) findTempo();
        if (!planned_ && n_ >= last_ + period_ / 2) plan();
        if (planned_ && n_ >= next_) {
            planned_ = false;
            const double gap = next_ - std::exchange(lastPlace_, next_);
            pace_ = std::abs(gap / pace_ - 1) > 0.12 ? period_ : pace_ + (gap - pace_) * 0.08;
            last_ = next_;
            beat_ = (beat_ + 1) % Beats;
        }
    }

    /// A drum was heard, `since` seconds after the last step().
    void heard(Drum drum, double since = 0) {
        const double now = n_ + since / Step;
        const int step = int(std::lround(4 * (now - last_) / period_));
        if (step < 0 || step > 4) return;
        Slot &slot = slotAt(drum, beat_ * 4 + step);
        slot.off += (std::clamp((now - last_) / period_ - step / 4.0, -0.125, 0.125) - slot.off) * 0.3;
        slot.hit = true;
    }

    /// The next thing that sounds within `lead` seconds, each one once.
    bool take(double lead, Due &due) {
        for (auto &event : events_) {
            const double in = (event.in - n_) * Step;
            if (event.power <= 0 || in > lead) continue;
            due = event;
            due.in = in;
            event.power = 0;
            return true;
        }
        return false;
    }

    /// Seconds until the first beat or kick that sounds more than `from` seconds from now; 1000 = none is expected.
    /// Before the next beat has been planned it is one period away.
    double next(double from) const {
        double in = 1000;
        for (const auto &event : events_)
            if (const double at = (event.in - n_) * Step; event.power > 0 && (event.beat || event.kick) && at > from) in = std::min(in, at);
        if (in < 1000 || !believed()) return in;
        const double at = ((planned_ ? next_ : last_) + period_ - n_) * Step;
        return at > std::max(0.0, from) ? at : 1000;
    }

    /// For UnevenBeat, in steps: the time, how strong the hit at step `i` was for the beat and in all bands together,
    /// whether the last step() looked for the tempo, and how much of the sound repeats after `lag` < longest() steps.
    static constexpr int Kept = 640;
    long now() const { return n_; }
    double beatHit(long i) const { return read(main_, n_, i); }
    double anyHit(long i) const { return read(all_, n_, i); }
    bool searched() const { return n_ % SearchEvery == 0; }
    double longest() const { return lags_ - 1; }
    double repeats(double lag) const {
        const int i = int(lag);
        return i + 1 >= lags_ ? 0.0 : std::max(0.0, std::lerp(double(same_[i]), double(same_[i + 1]), lag - i));
    }

    /// Seconds from one beat to the next.
    double period() const { return period_ * Step; }
    /// The same, evened out over the last beats.
    double pace() const { return pace_ * Step; }
    /// How sure the next beat is, 0..1.
    double sure() const { return sure_; }
    /// Below this people talking would light beats too.
    static constexpr double Sure = 0.4;
    bool believed() const { return sure_ >= Sure; }

private:
    static constexpr int N = Kept, SearchEvery = 47, Beats = 4, Slots = 4 * Beats, Tempi = 101;
    using Ring = std::array<float, N>;
    static constexpr std::array Tempo{1.0, 0.7, 0.8, 0.6}, Beat{1.4, 0.5, 1.0, 0.12};
    static constexpr double Shortest = 0.34 / Step, Longest = 1.0 / Step;

    struct Slot {
        double often = 0, off = 0;  // `off` in beats
        bool hit = false;
    };
    Slot &slotAt(int drum, int step) { return pattern_[drum][size_t(step + turned_ + 2 * Slots) % Slots]; }
    static size_t at(long i) { return size_t(i % N); }
    static double read(const Ring &ring, long now, long i) { return i <= 0 || i > now || i <= now - N ? 0 : ring[at(i)]; }

    // The best score a beat at step i would continue, about one period back.
    double chain(long i) const {
        double best = 0;
        for (long back = std::max(i - n_, long(0.7 * period_)); back <= long(1.4 * period_); ++back) {
            const double off = 5 * std::log(back / period_);
            best = std::max(best, read(score_, n_, i - back) * std::exp(-0.5 * off * off));
        }
        return best;
    }

    void plan() {
        planned_ = true;
        follow();
        gather();
        const double due = last_ + period_;
        double best = -1, near = -1;
        long bestAt = 0, nearAt = 0;
        for (long i = n_ + 1; i <= n_ + long(period_); ++i) {
            const double value = chain(i), off = (i - due) / (0.27 * period_);
            if (value > best) best = value, bestAt = i;
            if (std::abs(off) < 2 && value * std::exp(-0.5 * off * off) > near) near = value * std::exp(-0.5 * off * off), nearAt = i;
        }
        // Another place must be better for four beats before the beat moves there.
        const bool move = near < 0 || (best > 1.12 * near && ++elsewhere_ >= 4);
        if (move || best <= 1.12 * near) elsewhere_ = 0;
        next_ = move ? bestAt : nearAt;
        learn();
        // The pattern keeps its place in the music when the beat moves.
        if (move) turned_ = (turned_ + int(std::lround(4 * (next_ - due) / period_)) + Slots) % Slots;
        clear_ += ((best > 0 ? std::max(0.0, near) / best : 0) - clear_) * 0.15;
        // Weighed on recordings of drummers, guitarists and people talking.
        sure_ = 1 / (1 + std::exp(4.95 - 2.7 * repeats_ - 2.55 * met_ - 1.35 * clear_ - 1.05 * even(0) - 1.1 * even(1)));
        expect();
    }

    // The hits near the last beat pull the place of the next one, and less so the tempo.
    void follow() {
        double nearest = 0;
        const int reach = int(0.17 * period_);
        const long mid = std::lround(last_);
        double weight = 0, sum = 0;
        for (long i = mid - reach; i <= mid + reach; ++i) {
            const double z = double(i - mid) / reach, hit = read(main_, n_, i), w = hit * hit * (1 - z * z);
            weight += w;
            nearest = std::max(nearest, hit * (1 - z * z));
            sum += w * (i - mid);
        }
        met_ += (std::min(nearest, 2.0) / 2 - met_) * 0.15;
        if (weight < 0.5) return;
        last_ += 0.6 * sum / weight;
        period_ = std::clamp(period_ + 0.22 * sum / weight, Shortest, Longest);
    }

    // Music puts its hits on the halves and quarters of a beat, speech puts them anywhere.
    void gather() {
        for (auto &sum : sums_) sum *= 0.88;
        const double from = last_ - period_;
        for (long i = long(std::ceil(from)); i < last_; ++i) {
            const double hit = read(all_, n_, i), weight = hit * hit, turn = 4 * std::numbers::pi * (i - from) / period_;
            sums_[0] += weight;
            sums_[1] += weight * std::cos(turn), sums_[2] += weight * std::sin(turn);
            sums_[3] += weight * std::cos(2 * turn), sums_[4] += weight * std::sin(2 * turn);
        }
    }
    // How exactly the hits of the last beats sit on halves (0) or quarters (1).
    double even(int which) const { return std::hypot(sums_[1 + 2 * which], sums_[2 + 2 * which]) / (sums_[0] + 1e-6); }

    // The steps of the beat before the last one are complete: how often does each of them have a drum?
    void learn() {
        for (int drum = 0; drum < Drums; ++drum)
            for (int step = 0; step < 4; ++step) {
                Slot &slot = slotAt(drum, (beat_ + Beats - 1) * 4 + step);
                slot.often += ((slot.hit ? 1 : 0) - slot.often) * 0.35;
                slot.hit = false;
            }
    }

    // Everything from the next beat to the one after it.
    void expect() {
        const double shown = believed() ? std::min(1.0, 0.5 + 2.5 * (sure_ - Sure)) : 0;
        for (auto &event : events_)
            if (event.in > next_ - period_ / 8) event.power = 0;
        size_t free = 0;
        const auto add = [&](const Due &event) {
            while (free < events_.size() && events_[free].power > 0) ++free;
            if (free < events_.size()) events_[free] = event;
        };
        if (shown <= 0) return;
        for (int step = 0; step < 4; ++step) {
            const Slot &kick = slotAt(Kick, (beat_ + 1) * 4 + step), &snare = slotAt(Snare, (beat_ + 1) * 4 + step);
            const bool kicks = kick.often > 0.5, snares = snare.often > 0.5;
            const double at = next_ + step * period_ / 4;
            if (step == 0) add({next_, shown * (kicks ? 1 : 0.8), true, kicks, snares});
            else if (kicks) add({at + kick.off * period_, shown * kick.often, false, true, snares});
            else if (snares) add({at + snare.off * period_, shown * snare.often, false, false, true});
        }
    }

    void findTempo() {
        const int have = int(std::min<long>(n_, N - 1)), lags = std::min(int(4.2 / Step), have - 100);
        if (lags < int(1.2 / Step)) return;
        lags_ = lags;
        std::array<float, N> hits;
        double mean = 0, energy = 1e-6;
        for (int i = 0; i < have; ++i) mean += all_[at(n_ - i)];
        mean /= have;
        for (int i = 0; i < have; ++i) {
            // A little wider than it was, so that a hit a few milliseconds off still meets the one before.
            const double wide = 0.5 * all_[at(n_ - i)] + 0.25 * (read(all_, n_, n_ - i + 1) + read(all_, n_, n_ - i - 1));
            hits[i] = float((wide - mean) * std::exp(-i * Step / 4));
            energy += hits[i] * hits[i];
        }
        for (int lag = int(0.16 / Step); lag < lags; ++lag) {
            float sum = 0;
            for (int i = 0; i + lag < have; ++i) sum += hits[i] * hits[i + lag];
            same_[lag] = float(sum / energy * std::exp(lag * Step / 4) * 0.8);
        }
        std::array<float, Tempi> now{};
        double most = 0;
        int best = 0;
        for (int i = 0; i < Tempi; ++i) {
            const double period = Shortest * std::pow(Longest / Shortest, i / 100.0), off = std::log2(period * Step / 0.49) / 0.7;
            const double fits = (repeats(period) + 0.9 * repeats(2 * period) + 0.5 * repeats(3 * period) + 0.8 * repeats(4 * period)) / 3.2 * std::exp(-0.5 * off * off);
            double from = 0;
            for (int j = 0; j < Tempi; ++j) from = std::max(from, tempi_[j] * (0.02 + std::exp(-0.08 * (i - j) * (i - j))));
            now[i] = float((fits + 0.004) * from);
            if (now[i] > most) most = now[i], best = i;
        }
        for (int i = 0; i < Tempi; ++i) tempi_[i] = std::max(1e-3f, float(now[i] / most));
        period_ = Shortest * std::pow(Longest / Shortest, best / 100.0);
        repeats_ = std::max({repeats(period_), repeats(2 * period_), repeats(4 * period_)});
    }

    long n_ = 0;
    std::array<double, Voices> before_{}, usual_{};
    std::array<double, 2> spread_{};
    std::array<double, 5> sums_{};
    Ring all_{}, main_{}, score_{}, same_{};  // same_ by lag
    int lags_ = 0;
    std::array<float, Tempi> tempi_ = [] { std::array<float, Tempi> t; t.fill(1); return t; }();
    double period_ = 0.5 / Step, last_ = -1000, next_ = 0;
    double pace_ = 0.5 / Step, lastPlace_ = -1000;
    bool planned_ = false;
    int elsewhere_ = 0;
    int beat_ = 0, turned_ = 0;
    double repeats_ = 0, sure_ = 0, met_ = 0, clear_ = 1;
    std::array<std::array<Slot, Slots>, Drums> pattern_{};
    std::array<Due, 10> events_{};  // `in` holds the step they fall on
};

} // namespace lighting
