#pragma once
// What the sound effects hear. Every new sample passes four filters (bass, mids, highs, treble), so a hit between two
// frames is never missed. Each band has its own automatic gain: a hi-hat fills its layer as well as a kick drum does.
// The bass drum sets the beat. The keyboard shows a frame some time after the sound, so what is known to come is
// drawn `lead` seconds early: the next beats of a drum that repeats exactly, else those BeatTracker expects,
// or UnevenBeat in aksak rhythms.
#include "unevenbeat.h"
#include <QByteArrayView>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace lighting {

class SoundEar {
public:
    enum Band { Bass, Mid, High, Treble, Bands };
    static constexpr int Rate = 48000;
    static constexpr int Hop = 128;
    static constexpr double HopSeconds = double(Hop) / Rate;
    /// How early an expected beat is drawn, unless the keyboard's own delay is known.
    static constexpr double Lead = 0.17;
    double lead = Lead;

    /// A drum hit: when it came, how strong it was (0..1), and how many there have been.
    struct Hit {
        double at = -1000, power = 0;
        unsigned count = 0;
    };

    /// Loudness of each band since the last frame, 0..1 of the loudest it has been lately.
    std::array<double, Bands> level{};
    /// The beat (the bass drum; without one the loudest other hits), snares and claps, hi-hats.
    Hit beat, snare, hat;
    /// How many beats were drawn before they were heard.
    unsigned foreseen = 0;

    /// Seconds heard so far.
    double now() const { return now_; }
    double age(const Hit &hit) const { return now_ - hit.at; }
    /// A hit's light: full for `hold` seconds, so that at least one frame on the keyboard has it, then fading.
    double pulse(const Hit &hit, double hold, double fade) const {
        const double past = age(hit) - hold;
        return hit.power * (past <= 0 ? 1.0 : std::exp(-past / fade));
    }
    /// The time from the last beat to the next one: from the pattern, else from the last two beats.
    double gap() const { return gap_; }
    /// Seconds without any sound.
    double quiet() const { return quiet_; }
    /// Beats a minute, and whether the next ones are known.
    double tempo() const { return 60 / (even_ ? repeat_ : tracker_.pace()); }
    bool locked() const { return quiet_ < 2 && (repeat_ > 0 || aksak() || tracker_.believed()); }
    /// When the bass drum was last heard.
    double kickAt() const { return drums_[0]; }
    /// Seconds until the next expected beat is to be drawn; Never when none is known.
    static constexpr double Never = 1000;
    double next() const {
        const double late = behind(), from = expected_[0] + Loose - now_ + late;  // later than the last one drawn
        double in = Never;
        if (aksak()) {
            if (quiet_ <= uneven_.gap()) in = uneven_.next(from) - late;
        } else if (repeat_ <= 0) {
            if (quiet_ <= tracker_.period()) in = tracker_.next(from) - late;
        } else if (quiet_ <= rest()) {
            for (const double t : drums_)
                if (const double due = t + repeat_; due > expected_[0] + Slack && due > drums_[0] + Slack && due > now_) in = std::min(in, due - now_);
        }
        return in >= Never - 1 ? Never : std::max(0.0, in - lead);
    }

    /// Another song: its beat has nothing to do with the last one's.
    void forgetRhythm() {
        tracker_ = {};
        uneven_ = {};
        tracked_.fill(0);
        drums_.fill(-1000);
        repeat_ = 0;
        even_ = false;
    }

    /// Takes the newest samples (interleaved stereo, 16 bit). `seconds` have passed since the last call.
    void hear(QByteArrayView pcm, double seconds) {
        constexpr int frame = 2 * sizeof(qint16);
        const int samples = int(pcm.size() / frame);
        const double end = now_ + seconds;
        level.fill(0);
        deliver(samples, seconds);
        const double heard = end - late_;
        for (int i = 0; i < samples;) {
            const int count = std::min(Hop - filled_, samples - i);
            filter(pcm.data() + i * frame, count);
            i += count;
            if ((filled_ += count) < Hop) continue;
            filled_ = 0;
            now_ = heard - double(samples - i) / Rate;
            hop();
        }
        now_ = end;
        if (const double silent = std::min(seconds, empty_ - Patience); silent > 0) {
            quiet_ += silent;
            for (missed_ += std::min(silent, Rest); missed_ >= BeatTracker::Step; missed_ -= BeatTracker::Step) track({});
        }
        foresee();
        // Treble without hits (strings, a held cymbal) glitters on its own.
        if (level[Treble] > 0.3 && age(hat) > 0.16) strike(hat, 0.75 * level[Treble], now_);
    }

private:
    /// One value for each band, counted with together (GCC and Clang, any processor): the four filters cost one.
    using Lanes = float __attribute__((vector_size(Bands * sizeof(float))));
    struct Section {
        Lanes b0, b1, b2, a1, a2;
        // Second-order low or high pass (bilinear transform).
        void set(int band, bool high, double frequency, double q) {
            const double w = 2 * std::numbers::pi * frequency / Rate, c = std::cos(w), alpha = std::sin(w) / (2 * q);
            const double edge = high ? (1 + c) / 2 : (1 - c) / 2, a0 = 1 + alpha;
            b0[band] = b2[band] = float(edge / a0);
            b1[band] = float((high ? -2 : 2) * edge / a0);
            a1[band] = float(-2 * c / a0);
            a2[band] = float((1 - alpha) / a0);
        }
    };
    struct Memory {
        Lanes z0{}, z1{};
    };
    static std::array<Section, 2> sections() {
        std::array<Section, 2> s;
        s[0].set(Bass, false, 150, 0.541), s[1].set(Bass, false, 150, 1.307);
        s[0].set(Mid, true, 250, 0.707), s[1].set(Mid, false, 1800, 0.707);
        s[0].set(High, true, 1800, 0.707), s[1].set(High, false, 5500, 0.707);
        s[0].set(Treble, true, 6500, 0.541), s[1].set(Treble, true, 6500, 1.307);
        return s;
    }
    // Takes `count` samples of both channels into the peaks.
    void filter(const char *pcm, int count) {
        static const std::array<Section, 2> both = sections();
        for (int channel = 0; channel < 2; ++channel) {
            auto memory = memory_[channel];
            Lanes peak = peak_;
            for (int i = 0; i < count; ++i) {
                const float sample = qFromLittleEndian<qint16>(pcm + (2 * i + channel) * sizeof(qint16)) / 32768.0f;
                Lanes x{sample, sample, sample, sample};
                for (int stage = 0; stage < 2; ++stage) {
                    const Section &s = both[stage];
                    Memory &z = memory[stage];
                    const Lanes y = s.b0 * x + z.z0;
                    z.z0 = s.b1 * x - s.a1 * y + z.z1;
                    z.z1 = s.b2 * x - s.a2 * y;
                    x = y;
                }
                const Lanes size = x < 0 ? -x : x;
                peak = size > peak ? size : peak;
            }
            // What fades out in silence would end as denormal numbers, which are slow to count with.
            for (auto &z : memory)
                for (int band = 0; band < Bands; ++band) {
                    if (std::abs(z.z0[band]) < 1e-15f) z.z0[band] = 0;
                    if (std::abs(z.z1[band]) < 1e-15f) z.z1[band] = 0;
                }
            memory_[channel] = memory;
            peak_ = peak;
        }
    }

    // Sound comes in pieces, and a frame for a beat is drawn between two of them. `late_`: how much of what has sounded
    // was not delivered yet, against the best delivery of the last seconds.
    void deliver(int samples, double seconds) {
        owed_ += seconds - double(samples) / Rate;
        if (samples > 0 && empty_ > Patience) owed_ = least_ = leastBefore_ = 0;  // the first sound, or the first after a pause
        empty_ = samples > 0 ? 0 : empty_ + seconds;
        least_ = std::min(least_, owed_);
        if ((sinceLeast_ += seconds) > 2) sinceLeast_ = 0, leastBefore_ = std::exchange(least_, owed_);
        late_ = std::clamp(owed_ - std::min(least_, leastBefore_), 0.0, Patience);
    }
    // A drum machine that only counts the beats leaves no doubt.
    bool aksak() const { return uneven_.sure() && !even_; }
    // How long a drum that repeats may be silent. One that beats time alone is silent between any two beats.
    double rest() const { return even_ ? repeat_ : 0.1; }
    // How long ago the tracker's last step was.
    double behind() const { return late_ + double(hops_ * Hop + filled_) / Rate; }

    static void strike(Hit &hit, double power, double at) { hit = {at, std::clamp(power, 0.0, 1.0), hit.count + 1}; }

    void hop() {
        static constexpr double Gate = 0.0012;
        // The loudest a band is taken to be at least, as a share of the loudest band: hiss alone lights nothing.
        static constexpr std::array share{0.15, 0.12, 0.06, 0.025};
        static const double sink = std::pow(0.5, HopSeconds / 5.0);
        double loudest = 0;
        for (int band = 0; band < Bands; ++band) {
            // The bass needs a window of one period of 75 Hz, or its own wave would look like hits.
            auto &window = window_[band];
            std::move_backward(window.begin(), window.end() - 1, window.end());
            window[0] = peak_[band];
            peak_[band] = 0;
            loud_[band] = *std::max_element(window.begin(), window.begin() + (band == Bass ? 5 : 2));
            reference_[band] = std::max(loud_[band], reference_[band] * sink);
            loudest = std::max(loudest, reference_[band]);
        }
        quiet_ = loudest > 0 && *std::max_element(loud_.begin(), loud_.end()) > Gate ? 0 : quiet_ + HopSeconds;
        for (int band = 0; band < Bands; ++band) {
            const double full = std::max({reference_[band], share[band] * loudest, 4 * Gate});
            const double now = std::max(0.0, loud_[band] - Gate) / full;
            level[band] = std::max(level[band], now);
            tracked_[band] = std::max(tracked_[band], now);
            // The valley follows a falling level at once and a rising one slowly: a hit stands out against it.
            const double rise = now - valley_[band];
            static constexpr std::array threshold{0.30, 0.35, 0.35, 0.30}, rest{0.12, 0.12, 0.16, 0.055};
            // Among strong hits a weak one is no drum: a bass line moves the bass, the bass drum the beat.
            static constexpr std::array weak{0.62, 0.50, 0.62, 0.40};
            const double since = now_ - struck_[band];
            top_[band] *= sink;
            if (since < 0.03) {
                // Still on its way up: the hit is as strong as its peak.
                if (rise > power_[band]) grow(band, power_[band] = rise);
                top_[band] = std::max(top_[band], power_[band]);
            } else if (rise > std::max(threshold[band], weak[band] * top_[band]) && since > rest[band]) {
                struck_[band] = now_;
                hit(band, power_[band] = rise);
            } else {
                static const double climb = 1 - std::exp(-HopSeconds / 0.06);
                valley_[band] = now < valley_[band] || since < 0.04 ? now : valley_[band] + (now - valley_[band]) * climb;
            }
        }
        if (++hops_ < TrackerHops) return;
        hops_ = 0;
        track(tracked_);
        tracked_.fill(0);
    }

    void track(const std::array<double, Bands> &levels) {
        if (quiet_ >= Rest) return;
        tracker_.step(levels);
        uneven_.step(tracker_);
    }

    static double strength(double rise) { return 0.3 + 0.8 * rise; }

    void hit(int band, double rise) {
        if (band == Bass) drum(rise);
        if (band == High) {
            tracker_.heard(BeatTracker::Snare, hops_ * HopSeconds);
            if (std::abs(now_ - expectedSnare_) > Loose) strike(snare, strength(rise), now_);
        }
        if (band == Treble) strike(hat, strength(rise), now_);
        // Music without a bass drum still has a beat.
        if ((band == Mid || band == High) && now_ - drums_[0] > 1.5 && age(beat) > 0.25 && !foreseenNear(Loose)) {
            gap_ = std::clamp(age(beat), 0.3, 1.0);
            strike(beat, 0.8 * strength(rise), now_);
        }
    }

    // The peak of a hit already struck.
    void grow(int band, double rise) {
        Hit *const hit = band == Bass ? &beat : band == High ? &snare : band == Treble ? &hat : nullptr;
        if (hit && now_ - hit->at < lead + 0.05) hit->power = std::max(hit->power, std::min(1.0, strength(rise)));
    }

    void drum(double rise) {
        std::move_backward(drums_.begin(), drums_.end() - 1, drums_.end());
        drums_[0] = now_;
        tracker_.heard(BeatTracker::Kick, hops_ * HopSeconds);
        const double power = strength(rise);
        if (age(beat) < Slack || foreseenNear(repeat_ > 0 && !aksak() ? Slack : Loose)) {
            // It was drawn already, foreseen or by the click of this same hit.
            beat.power = std::max(beat.power, std::min(1.0, power));
        } else {
            gap_ = std::clamp(age(beat), 0.25, 1.0);
            strike(beat, power, now_);
        }
        usual_ += 0.3 * (std::min(1.0, power) - usual_);
        findPattern();
    }

    bool foreseenNear(double slack) const {
        return std::any_of(expected_.begin(), expected_.end(), [&](double due) { return std::abs(now_ - due) < slack; });
    }

    bool drumAt(double at) const {
        return std::any_of(drums_.begin(), drums_.end(), [at](double t) { return std::abs(t - at) < Slack / 2; });
    }

    // The shortest time after which the last hits of the drum repeat, 0 = none.
    void findPattern() {
        repeat_ = 0;
        even_ = false;
        for (size_t i = 1; i < drums_.size(); ++i) {
            const double length = now_ - drums_[i];
            if (length < 0.28) continue;
            if (length > 4) return;
            // Every hit of the last two repeats has one a repeat earlier, and there are enough of them to be sure.
            int hits = 0;
            bool same = true;
            for (size_t k = 0; same && k < drums_.size() && (now_ - drums_[k] < 2 * length - Slack || hits < 4); ++k, ++hits)
                same = drumAt(drums_[k] - length);
            if (!same || hits < 4) continue;
            repeat_ = length;
            even_ = i == 1 && length < 0.75;
            // Averaged over two more repeats where the drum was there too.
            for (const double t : drums_)
                if (std::abs(now_ - t - 3 * length) < Slack) repeat_ = (now_ - t) / 3;
            return;
        }
    }

    void foresee() {
        BeatTracker::Due due;
        // In an aksak bar its groups are the beat; the even one is taken and dropped.
        const bool uneven = aksak();
        const double late = behind();
        while (tracker_.take(lead + late, due))
            if (!uneven) follow(due, tracker_.period(), late);
        while (uneven && uneven_.take(lead + late, due)) follow(due, uneven_.gap(), late);
        if (uneven || repeat_ <= 0 || quiet_ > rest()) return;
        double next = 1e9;
        for (const double t : drums_) {
            const double due = t + repeat_;
            if (due > now_ + lead) next = std::min(next, due);
            else if (due > expected_[0] + Slack && due > now_ - Slack && due > drums_[0] + Slack) {
                std::move_backward(expected_.begin(), expected_.end() - 1, expected_.end());
                expected_[0] = due;
                // Drawn as if the sound were already as far as the light will be.
                strike(beat, usual_, due - lead);
                ++foreseen;
            }
        }
        if (next < 1e9) gap_ = std::clamp(next - lead - beat.at, 0.2, 1.5);
    }

    // What the tracker expects, drawn as if the sound were already as far as the light will be.
    void follow(const BeatTracker::Due &due, double gap, double late) {
        if (quiet_ > gap) return;  // the music has stopped
        const double at = now_ + due.in - late;
        if (due.snare && std::abs(at - expectedSnare_) > Loose && at - lead - snare.at > Loose) {
            strike(snare, usual_ * due.power, at - lead);
            expectedSnare_ = at;
        }
        if ((repeat_ > 0 && !aksak()) || !(due.beat || due.kick) || std::abs(at - expected_[0]) < Loose) return;
        if (std::abs(at - drums_[0]) < Loose) return;  // it came early and was drawn when it was heard
        std::move_backward(expected_.begin(), expected_.end() - 1, expected_.end());
        expected_[0] = at;
        gap_ = std::clamp(gap, 0.2, 1.5);
        // A stray hit was drawn a moment ago: one light for both.
        if (at - lead - beat.at < 0.08) beat.at = at - lead, beat.power = std::max(beat.power, usual_ * due.power);
        else strike(beat, usual_ * due.power, at - lead);
        ++foreseen;
    }

    static constexpr double Slack = 0.06;
    /// People are not as exact as a drum machine.
    static constexpr double Loose = 0.09;
    /// After this many seconds of silence the tracker remembers nothing and is left alone.
    static constexpr double Rest = 8;
    /// Sound that has not come for this long is not late, there is none.
    static constexpr double Patience = 0.1;
    static constexpr int TrackerHops = 4;
    static_assert(TrackerHops * Hop / double(Rate) == BeatTracker::Step && Bands == BeatTracker::Voices);
    std::array<std::array<Memory, 2>, 2> memory_{};
    Lanes peak_{};
    BeatTracker tracker_;
    UnevenBeat uneven_;
    std::array<double, Bands> tracked_{};
    int hops_ = 0;
    double missed_ = 0, expectedSnare_ = -1000;
    std::array<std::array<double, 5>, Bands> window_{};
    std::array<double, Bands> loud_{}, reference_{}, valley_{}, power_{}, top_{};
    std::array<double, Bands> struck_{-1000, -1000, -1000, -1000};
    int filled_ = 0;
    double late_ = 0, owed_ = 0, least_ = 0, leastBefore_ = 0, sinceLeast_ = 0, empty_ = 1000;
    double now_ = 0, quiet_ = 1000;
    /// When the bass drum was heard, newest first; the length of its pattern; the last beats drawn ahead of it.
    std::array<double, 32> drums_ = [] { std::array<double, 32> t; t.fill(-1000); return t; }();
    std::array<double, 4> expected_{-1000, -1000, -1000, -1000};
    bool even_ = false;
    double repeat_ = 0, usual_ = 0.8, gap_ = 0.5;
};

} // namespace lighting
