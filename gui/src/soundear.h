#pragma once
// What the sound effects hear. Every new sample passes four filters (bass, mids, highs, treble), so a hit between two
// frames is never missed. Each band has its own automatic gain: a hi-hat fills its layer as well as a kick drum does.
// The bass drum sets the beat. The keyboard shows a frame about 0.2 s after the sound, so once the pattern of the
// drum repeats, the next beats are drawn Lead seconds early.
#include <QByteArrayView>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace lighting {

class SoundEar {
public:
    enum Band { Bass, Mid, High, Treble, Bands };
    static constexpr int Rate = 48000;
    static constexpr int Hop = 128;
    static constexpr double HopSeconds = double(Hop) / Rate;
    /// How early an expected beat is drawn.
    static constexpr double Lead = 0.17;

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

    /// Takes the newest samples (interleaved stereo, 16 bit). `seconds` have passed since the last call.
    void hear(QByteArrayView pcm, double seconds) {
        constexpr int frame = 2 * sizeof(qint16);
        const int samples = int(pcm.size() / frame);
        const double end = now_ + seconds;
        level.fill(0);
        for (int i = 0; i < samples; ++i) {
            for (int channel = 0; channel < 2; ++channel) {
                const double x = qFromLittleEndian<qint16>(pcm.data() + i * frame + channel * sizeof(qint16)) / 32768.0;
                for (int band = 0; band < Bands; ++band)
                    peak_[band] = std::max(peak_[band], std::abs(filter(band, channel, x)));
            }
            if (++filled_ < Hop) continue;
            filled_ = 0;
            now_ = end - double(samples - 1 - i) / Rate;
            hop();
        }
        now_ = end;
        if (samples == 0) quiet_ += seconds;
        foresee();
        // Treble without hits (strings, a held cymbal) glitters on its own.
        if (level[Treble] > 0.3 && age(hat) > 0.16) strike(hat, 0.75 * level[Treble], now_);
    }

private:
    struct Section {
        double b0, b1, b2, a1, a2;
    };
    // Second-order low or high pass (bilinear transform).
    static Section section(bool high, double frequency, double q) {
        const double w = 2 * std::numbers::pi * frequency / Rate, c = std::cos(w), alpha = std::sin(w) / (2 * q);
        const double edge = high ? (1 + c) / 2 : (1 - c) / 2, a0 = 1 + alpha;
        return {edge / a0, (high ? -2 : 2) * edge / a0, edge / a0, -2 * c / a0, (1 - alpha) / a0};
    }
    double filter(int band, int channel, double x) {
        static const std::array<std::array<Section, 2>, Bands> sections{{
            {section(false, 150, 0.541), section(false, 150, 1.307)},
            {section(true, 250, 0.707), section(false, 1800, 0.707)},
            {section(true, 1800, 0.707), section(false, 5500, 0.707)},
            {section(true, 6500, 0.541), section(true, 6500, 1.307)}}};
        for (int stage = 0; stage < 2; ++stage) {
            const Section &s = sections[band][stage];
            auto &z = memory_[band][channel][stage];
            const double y = s.b0 * x + z[0];
            z[0] = s.b1 * x - s.a1 * y + z[1];
            z[1] = s.b2 * x - s.a2 * y;
            x = y;
        }
        return x;
    }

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
            window[0] = std::exchange(peak_[band], 0.0);
            loud_[band] = *std::max_element(window.begin(), window.begin() + (band == Bass ? 5 : 2));
            reference_[band] = std::max(loud_[band], reference_[band] * sink);
            loudest = std::max(loudest, reference_[band]);
        }
        quiet_ = loudest > 0 && *std::max_element(loud_.begin(), loud_.end()) > Gate ? 0 : quiet_ + HopSeconds;
        for (int band = 0; band < Bands; ++band) {
            const double full = std::max({reference_[band], share[band] * loudest, 4 * Gate});
            const double now = std::max(0.0, loud_[band] - Gate) / full;
            level[band] = std::max(level[band], now);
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
    }

    static double strength(double rise) { return 0.3 + 0.8 * rise; }

    void hit(int band, double rise) {
        if (band == Bass) drum(rise);
        if (band == High) strike(snare, strength(rise), now_);
        if (band == Treble) strike(hat, strength(rise), now_);
        // Music without a bass drum still has a beat.
        if ((band == Mid || band == High) && now_ - drums_[0] > 1.5 && age(beat) > 0.25) {
            gap_ = std::clamp(age(beat), 0.3, 1.0);
            strike(beat, 0.8 * strength(rise), now_);
        }
    }

    // The peak of a hit already struck.
    void grow(int band, double rise) {
        Hit *const hit = band == Bass ? &beat : band == High ? &snare : band == Treble ? &hat : nullptr;
        if (hit && now_ - hit->at < Lead + 0.05) hit->power = std::max(hit->power, std::min(1.0, strength(rise)));
    }

    void drum(double rise) {
        std::move_backward(drums_.begin(), drums_.end() - 1, drums_.end());
        drums_[0] = now_;
        const double power = strength(rise);
        if (age(beat) < Slack || std::any_of(expected_.begin(), expected_.end(), [this](double due) { return std::abs(now_ - due) < Slack; })) {
            // It was drawn already, foreseen or by the click of this same hit.
            beat.power = std::max(beat.power, std::min(1.0, power));
        } else {
            gap_ = std::clamp(age(beat), 0.25, 1.0);
            strike(beat, power, now_);
        }
        usual_ += 0.3 * (std::min(1.0, power) - usual_);
        findPattern();
    }

    bool drumAt(double at) const {
        return std::any_of(drums_.begin(), drums_.end(), [at](double t) { return std::abs(t - at) < Slack / 2; });
    }

    // The shortest time after which the last hits of the drum repeat, 0 = none.
    void findPattern() {
        repeat_ = 0;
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
            // Averaged over two more repeats where the drum was there too.
            for (const double t : drums_)
                if (std::abs(now_ - t - 3 * length) < Slack) repeat_ = (now_ - t) / 3;
            return;
        }
    }

    void foresee() {
        if (repeat_ <= 0 || quiet_ > 0.1) return;
        double next = 1e9;
        for (const double t : drums_) {
            const double due = t + repeat_;
            if (due > now_ + Lead) next = std::min(next, due);
            else if (due > expected_[0] + Slack && due > now_ - Slack && due > drums_[0] + Slack) {
                std::move_backward(expected_.begin(), expected_.end() - 1, expected_.end());
                expected_[0] = due;
                // Drawn as if the sound were already as far as the light will be.
                strike(beat, usual_, due - Lead);
                ++foreseen;
            }
        }
        if (next < 1e9) gap_ = std::clamp(next - Lead - beat.at, 0.2, 1.5);
    }

    static constexpr double Slack = 0.06;
    std::array<std::array<std::array<std::array<double, 2>, 2>, 2>, Bands> memory_{};
    std::array<std::array<double, 5>, Bands> window_{};
    std::array<double, Bands> peak_{}, loud_{}, reference_{}, valley_{}, power_{}, top_{};
    std::array<double, Bands> struck_{-1000, -1000, -1000, -1000};
    int filled_ = 0;
    double now_ = 0, quiet_ = 1000;
    /// When the bass drum was heard, newest first; the length of its pattern; the last beats drawn ahead of it.
    std::array<double, 32> drums_ = [] { std::array<double, 32> t; t.fill(-1000); return t; }();
    std::array<double, 4> expected_{-1000, -1000, -1000, -1000};
    double repeat_ = 0, usual_ = 0.8, gap_ = 0.5;
};

} // namespace lighting
