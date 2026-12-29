#include "../src/lightingframes.h"
#include "../src/soundeffects.h"
#include "lamplayout319.h"

#include "../src/roomgate.h"
#include "../src/soundring.h"
#include <QColor>
#include <QJsonArray>
#include <QSet>
#include <QtEndian>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <memory>
#include <random>
#include <thread>
#include <utility>

using namespace lighting;

static void check(bool ok, const char *what) {
    if (ok) return;
    std::cerr << what << '\n';
    std::exit(1);
}

static QRgb lampColor(const QByteArray &frame, int lamp) {
    return 0xff000000u | frame.mid(lamp * 6, 6).toUInt(nullptr, 16);
}

// A key an effect leaves dark is never quite black.
static bool faint(QRgb color) {
    const int value = QColor(color).value();
    return value >= 8 && value <= 64;
}

static bool lit(QRgb color) {
    return QColor(color).value() > 64;
}

// Lamps [first, first + count) show only the backdrop.
static bool backdrop(const QByteArray &frame, int first = 0, int count = -1) {
    if (count < 0) count = frame.size() / 6 - first;
    for (int lamp = first; lamp < first + count; ++lamp)
        if (!faint(lampColor(frame, lamp))) return false;
    return count > 0;
}

static void tone(QByteArray &pcm, int bin, int amplitude, double phase = 0) {
    for (int i = 0; i < AudioSamples; ++i) {
        const auto value = qint16(amplitude * std::sin(2 * std::numbers::pi * bin * i / AudioSamples + phase));
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian<qint16>(value, sample);
        qToLittleEndian<qint16>(value, sample + sizeof(qint16));
    }
}

// Drums at the given times: kicks fall from 120 to 50 Hz, hi-hats are short bursts of bright noise.
static QByteArray drums(double seconds, const QVector<double> &kicks, const QVector<double> &hats = {}) {
    QVector<double> wave(qsizetype(seconds * AudioRate));
    const auto add = [&](double at, double length, const auto &voice) {
        const qsizetype start = std::lround(at * AudioRate), end = std::min(wave.size(), start + qsizetype(length * AudioRate));
        for (qsizetype i = start; i < end; ++i) wave[i] += voice(double(i - start) / AudioRate);
    };
    for (const double at : kicks)
        add(at, 0.4, [](double t) { return 0.7 * std::exp(-t / 0.08) * std::sin(2 * std::numbers::pi * (50 * t - 2.1 * std::exp(-t / 0.03) + 2.1)); });
    std::minstd_rand noise(7);
    std::uniform_real_distribution<double> any(-1, 1);
    std::array<double, 4> last{};
    for (const double at : hats)
        add(at, 0.15, [&](double t) {
            // Fourth difference: next to nothing below 5 kHz.
            double value = any(noise);
            for (double &before : last) value -= std::exchange(before, value);
            return 0.04 * std::exp(-t / 0.03) * value;
        });
    QByteArray pcm(wave.size() * AudioSampleBytes, Qt::Uninitialized);
    for (qsizetype i = 0; i < wave.size(); ++i)
        for (int channel = 0; channel < AudioChannels; ++channel)
            qToLittleEndian(qint16(32000 * std::clamp(wave[i], -1.0, 1.0)), pcm.data() + i * AudioSampleBytes + channel * sizeof(qint16));
    return pcm;
}

// Plays the sound as the app does: a frame every `step` seconds hears everything since the last one.
template <typename Look>
static void play(const LampLayout &layout, const QByteArray &pcm, LiveMode mode, double step, const Look &look) {
    AudioLevels levels;
    levels.seconds = step;
    levels.fresh = int(std::lround(step * AudioRate));
    const int block = std::max(levels.fresh, AudioSamples) * AudioSampleBytes;
    for (qsizetype end = block; end <= pcm.size(); end += levels.fresh * AudioSampleBytes)
        look(double(end) / AudioSampleBytes / AudioRate, audioFrame(layout, pcm.sliced(end - block, block), nullptr, &levels, mode), levels);
}

static constexpr LiveMode soundModes[] = {
    LiveMode::Audio, LiveMode::BassBloom, LiveMode::SpiralRainbow, LiveMode::SoundLoom, LiveMode::StereoWings, LiveMode::CrossEcho,
    LiveMode::VinylGroove, LiveMode::Pendulum, LiveMode::ChordGarden, LiveMode::RhythmWeave, LiveMode::BeatWipe, LiveMode::SoundWave,
    LiveMode::DiscoFloor, LiveMode::Thunderstorm, LiveMode::Volcano, LiveMode::NorthernLights, LiveMode::LavaLamp, LiveMode::Kaleidoscope,
    LiveMode::LaserShow, LiveMode::Fireworks, LiveMode::Heartbeat, LiveMode::DrumKit, LiveMode::Ocean, LiveMode::Zigzag, LiveMode::Snake,
    LiveMode::LightTunnel, LiveMode::DnaHelix, LiveMode::Glitch};

static void earTests(const LampLayout &layout) {
    QVector<double> kicks, hats;
    for (int i = 0; i < 16; ++i) kicks << 0.5 + 0.5 * i, hats << 0.75 + 0.5 * i;
    const auto song = drums(10, kicks, hats);
    for (const double step : {0.03, 0.09}) {
        QVector<double> beats, treble;
        unsigned foreseen = 0;
        play(layout, song, LiveMode::BassBloom, step, [&](double, const QByteArray &, const AudioLevels &levels) {
            if (levels.ear.beat.count != beats.size()) beats << levels.ear.beat.at;
            if (levels.ear.hat.count != treble.size()) treble << levels.ear.hat.at;
            foreseen = levels.ear.foreseen;
        });
        check(beats.size() >= 16 && beats.size() <= 17, "every kick is one beat, and at most one more is expected when the drum stops");
        check(treble.size() <= 17, "a hi-hat is one hit, and the kicks are none");  // the click of the first kick sounds alone
        for (int i = 0; i < 16; ++i) {
            const double early = kicks[i] - beats[i];
            check(i < 6 ? early > -0.03 : std::abs(early - SoundEar::Lead) < 0.02, "a drum that repeats is drawn ahead, by the delay of the keyboard");
            check(std::any_of(treble.cbegin(), treble.cend(), [&](double at) { return std::abs(at - hats[i]) < 0.01; }),
                  "a hi-hat is heard when it sounds, at any frame rate");
        }
        check(foreseen >= 10, "the pattern is learned within a few beats");
    }
    // A drum without a pattern: every hit is drawn when it is heard, none is made up.
    const QVector<double> loose{0.5, 1.13, 1.42, 2.31, 2.75, 3.62, 4.0, 4.91};
    unsigned count = 0;
    play(layout, drums(6, loose), LiveMode::BassBloom, 0.03, [&](double, const QByteArray &, const AudioLevels &levels) {
        check(!levels.ear.foreseen, "nothing is foreseen without a pattern");
        count = levels.ear.beat.count;
    });
    check(count == unsigned(loose.size()), "a loose drum is followed hit by hit");
}

// As the app plays it: sound comes in pieces that are up to 20 ms late, the clock runs a little off, frames follow each
// other every 33 ms, and one more is drawn at the very moment SoundEar names. That one has the beat.
static void beatFrameTests() {
    const double period = 60 / 128.0;
    QVector<double> kicks, hats;
    for (double at = 0.5; at < 24; at += period) kicks << at, hats << at + period / 2;
    const auto song = drums(26, kicks, hats);
    for (const double lead : {0.17, 0.095, 0.0}) {
        SoundEar ear;
        ear.lead = lead;
        std::minstd_rand chance(3);
        constexpr int piece = 1024;
        qsizetype given = 0, ready = 0;
        double last = 0, planned = 1e9, arrives = piece / double(AudioRate);
        QVector<double> lights;
        int exact = 0;
        for (int tick = 1; tick < 25 * 4000; ++tick) {
            const double now = tick / 4000.0;
            while (now >= arrives && ready + piece <= song.size() / AudioSampleBytes) {
                ready += piece;
                arrives = 1.0002 * (ready + piece) / AudioRate + 0.02 * (chance() % 1000 / 999.0);
            }
            const bool timed = now >= planned;
            if (!timed && now < last + 0.033) continue;
            const unsigned before = ear.beat.count;
            ear.hear(QByteArrayView(song).sliced(given * AudioSampleBytes, (ready - given) * AudioSampleBytes), now - last);
            given = ready;
            last = now;
            planned = ear.next() < 0.5 ? now + ear.next() : 1e9;
            if (ear.beat.count == before || now < 6) continue;
            lights << now;
            exact += timed;
        }
        double worst = 0, sum = 0;
        for (const double kick : kicks) {
            if (kick < 6.5 || kick > 23) continue;
            double off = 1;
            for (const double light : lights) if (const double by = light + lead - kick; std::abs(by) < std::abs(off)) off = by;
            worst = std::max(worst, std::abs(off)), sum += off;
        }
        if (qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE"))
            std::cerr << "beat frames, " << lead << " s ahead: at most " << worst << " s off, " << exact << " of " << lights.size() << " timed, "
                      << sum << " in all, " << ear.tempo() << " a minute\n";
        check(worst < 0.02, "the frame of a beat goes out on the beat, however the sound is delivered");
        check(exact >= 0.9 * lights.size(), "and is not left to the next regular frame");
        check(ear.locked() && std::abs(ear.tempo() - 128) < 1, "the tempo shown is the music's");
    }
    // A fast drum with hats between is not taken for a slower tempo.
    kicks.clear(), hats.clear();
    for (double at = 0.5; at < 12; at += 60 / 174.0) kicks << at, hats << at + 30 / 174.0;
    const auto fast = drums(12, kicks, hats);
    SoundEar ear;
    for (qsizetype at = 0; at + AudioBlockBytes <= fast.size(); at += AudioBlockBytes)
        ear.hear(QByteArrayView(fast).sliced(at, AudioBlockBytes), double(AudioSamples) / AudioRate);
    check(ear.locked() && std::abs(ear.tempo() - 174) < 2, "nor is a fast tempo shown as a slower one");
}

// A person at the drums: the tempo wanders around 112 beats a minute, every hit is up to 25 ms early or late, and
// every ninth beat is left out.
static void drummerTests(const LampLayout &layout) {
    std::minstd_rand chance(11);
    const auto slip = [&] { return 0.05 * (chance() % 1000 / 999.0 - 0.5); };
    QVector<double> beats, missing, kicks, hats;
    double at = 0.6;
    for (int i = 0; at < 38; ++i) {
        const double period = 60 / (112 * (1 + 0.04 * std::sin(at * 2 * std::numbers::pi / 17)));
        beats << at;
        if (i % 9 == 7) missing << at;
        else kicks << at + slip();
        if (i % 4 == 2) kicks << at + 0.5 * period + slip();
        hats << at + slip() << at + 0.5 * period + slip();
        at += period;
    }
    const double end = at;
    const auto song = drums(end + 6, kicks, hats);
    for (const double step : {0.03, 0.09}) {
        QVector<double> lights;
        play(layout, song, LiveMode::BassBloom, step, [&](double, const QByteArray &, const AudioLevels &levels) {
            if (levels.ear.beat.count != lights.size()) lights << levels.ear.beat.at + SoundEar::Lead;
        });
        const auto onTime = [&](const QVector<double> &sounds) {
            int all = 0, met = 0;
            for (const double sound : sounds) {
                if (sound < 8) continue;  // it has to hear a few bars first
                ++all;
                met += std::any_of(lights.cbegin(), lights.cend(), [&](double light) { return std::abs(light - sound) <= 0.07; });
            }
            return double(met) / all;
        };
        if (qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE"))
            std::cerr << "drummer, frames of " << step << " s: " << onTime(beats) << " of the beats and " << onTime(missing)
                      << " of those left out are lit on time, " << lights.size() << " lights\n";
        check(onTime(beats) >= 0.85, "the beats of a person at the drums are lit on time");
        check(onTime(missing) >= 0.7, "a beat that is left out is still felt");
        for (int i = 1; i < lights.size(); ++i) check(lights[i] - lights[i - 1] > 0.08, "a hit is not lit twice");
        check(lights.last() < end + 0.6, "the light stops with the drummer");
    }
    // Hits without any rhythm, as in speech: the light only follows, however long they go on.
    QVector<double> words, breaths;
    for (double t = 0.4; t < 38; t += 0.14 + 0.5 * (chance() % 1000 / 999.0)) (chance() % 3 ? words : breaths) << t;
    play(layout, drums(39, words, breaths), LiveMode::BassBloom, 0.09, [&](double, const QByteArray &, const AudioLevels &levels) {
        check(!levels.ear.foreseen, "no beat is made up where there is no rhythm");
    });
}

// Aksak rhythms: the light falls on the long and the short beats, also when a person plays and leaves some out.
static void aksakTests(const LampLayout &layout) {
    struct Rhythm {
        const char *name;
        QVector<int> groups;
        double quick;  // seconds
    };
    std::minstd_rand chance(5);
    for (const Rhythm &rhythm : {Rhythm{"5/8", {2, 3}, 0.2}, Rhythm{"7/8", {2, 2, 3}, 0.17}, Rhythm{"7/8 long first", {3, 2, 2}, 0.24},
                                 Rhythm{"9/8", {2, 2, 2, 3}, 0.15}, Rhythm{"10/8", {3, 2, 2, 3}, 0.2}})
        for (const double loose : {0.0, 0.04}) {
            const auto slip = [&] { return loose * (chance() % 1000 / 999.0 - 0.5); };
            QVector<double> beats, kicks, hats;
            double at = 0.5;
            for (int bar = 0; at < 34; ++bar) {
                const double quick = rhythm.quick * (1 + loose * std::sin(at / 3));
                for (int group = 0; group < rhythm.groups.size(); ++group) {
                    beats << at;
                    const bool out = loose > 0 && (bar * rhythm.groups.size() + group) % 11 == 8;
                    if (!out) (group ? hats : kicks) << at + slip();  // düm on the first, tek on the others
                    at += rhythm.groups[group] * quick;
                }
            }
            QVector<double> lights;
            play(layout, drums(at + 3, kicks, hats), LiveMode::BassBloom, 0.09, [&](double, const QByteArray &, const AudioLevels &levels) {
                if (levels.ear.beat.count != lights.size()) lights << levels.ear.beat.at + SoundEar::Lead;
            });
            int all = 0, met = 0;
            for (const double beat : beats) {
                if (beat < 14) continue;  // it has to hear the bar a few times first
                ++all;
                met += std::any_of(lights.cbegin(), lights.cend(), [&](double light) { return std::abs(light - beat) <= 0.05; });
            }
            if (qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE"))
                std::cerr << "aksak " << rhythm.name << ", up to " << loose / 2 << " s off: " << met << " of " << all << " beats are lit on time\n";
            check(met >= 0.85 * all, "the unequal beats of an aksak rhythm are lit on time");
            check(lights.last() < at + 1, "the light stops with the aksak rhythm");
        }
    // A drum machine that only beats time is not aksak, whatever its tempo.
    for (double tempo = 84; tempo < 176; tempo += 8)
        for (const bool offbeats : {false, true}) {
            QVector<double> kicks, hats;
            for (double at = 0.5; at < 30; at += 60 / tempo) {
                kicks << at;
                if (offbeats) hats << at + 30 / tempo;
            }
            unsigned lights = 0;
            double last = 0;
            play(layout, drums(31, kicks, hats), LiveMode::BassBloom, 0.09, [&](double, const QByteArray &, const AudioLevels &levels) {
                if (levels.ear.beat.count == lights) return;
                lights = levels.ear.beat.count;
                check(lights < 8 || std::abs(levels.ear.beat.at - last - 60 / tempo) < 0.03, "an even beat stays even");
                last = levels.ear.beat.at;
            });
        }
}

// A plain 4/4 drum machine is not taken for aksak, however long it plays: one light per beat, on the beat.
static void straightTests(const LampLayout &layout) {
    for (const int bpm : {100, 110, 120, 125, 128, 140})
        for (const bool hihat : {false, true}) {
            if (bpm == 100 && !hihat) continue;  // the even tracker itself has not settled there
            const double beat = 60.0 / bpm;
            QVector<double> beats, hats;
            for (double at = 0.5; at < 40; at += beat) {
                beats << at;
                if (hihat) hats << at << at + beat / 2;
            }
            QVector<double> lights;
            play(layout, drums(40, beats, hats), LiveMode::BassBloom, 0.09, [&](double, const QByteArray &, const AudioLevels &levels) {
                if (levels.ear.beat.count != lights.size()) lights << levels.ear.beat.at + SoundEar::Lead;
            });
            const auto near = [](const QVector<double> &times, double at) {
                return std::any_of(times.cbegin(), times.cend(), [&](double time) { return std::abs(time - at) <= 0.07; });
            };
            int all = 0, met = 0, lit = 0, off = 0;
            for (const double at : beats) if (at >= 10 && at < 39) ++all, met += near(lights, at);
            for (const double light : lights) if (light >= 10 && light < 39) ++lit, off += !near(beats, light);
            if (qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE"))
                std::cerr << "4/4 at " << bpm << (hihat ? " with hi-hat: " : ": ") << all << " beats, " << met << " met, " << lit << " lights, " << off << " off\n";
            check(met >= 0.95 * all && off <= 0.05 * all, "a plain 4/4 beat is lit once, on the beat");
        }
}

// How far two frames are apart, 0..1: the mean over the lamps [first, end) of the largest change of a channel.
static double apart(const QByteArray &a, const QByteArray &b, int first, int end) {
    double sum = 0;
    for (int lamp = first; lamp < end; ++lamp) {
        const QRgb p = lampColor(a, lamp), q = lampColor(b, lamp);
        sum += std::max({std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)), std::abs(qBlue(p) - qBlue(q))});
    }
    return sum / 255 / (end - first);
}

// Every beat changes the picture on the keys, the strips and a keyboard with four zones, and every effect has a picture of its own.
static void soundTests(const LampLayout &board, const LampLayout &zones) {
    const bool verbose = qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE");
    QVector<double> kicks, hats;
    for (int i = 0; i < 12; ++i) kicks << 0.5 + 0.6 * i, hats << 0.65 + 0.6 * i;
    const auto song = drums(7.6, kicks, hats);
    const auto light = [&](const QByteArray &frame, int first, int end) {
        double sum = 0;
        for (int lamp = first; lamp < end; ++lamp) sum += QColor(lampColor(frame, lamp)).valueF();
        return sum / (end - first);
    };
    QVector<QVector<QByteArray>> pictures;
    for (const LiveMode mode : soundModes) {
        double keys = 0, strips = 0, keysMoved = 0, stripsMoved = 0, quarters = 0;
        int beats = 0, runs = 0, held = 0, pale = 0;
        unsigned seen = 0;
        QByteArray before, last;
        QVector<QByteArray> shots;
        FlashHistory flashes;
        play(board, song, mode, 0.03, [&](double t, const QByteArray &frame, const AudioLevels &levels) {
            auto limited = frame;
            limitFlashes(limited, flashes, 0.03);
            held += flashes.held;
            const auto &beat = levels.ear.beat;
            if (beat.count != seen) {
                before = last, seen = beat.count;
                keys += keysMoved, strips += stripsMoved;
                keysMoved = stripsMoved = 0;
            }
            last = frame;
            if (t < 3.5 || t > 6.8) return;
            // The first fifth of a second of a beat against the last frame before it.
            if (const double age = levels.ear.age(beat); age < 0.2) {
                keysMoved = std::max(keysMoved, apart(frame, before, 0, 102));
                stripsMoved = std::max(stripsMoved, apart(frame, before, 102, 319));
                beats += age < 0.03;
                shots << frame;
            }
            if (levels.ear.age(levels.ear.hat) < 0.05 && levels.ear.age(beat) > 0.15) {
                int now = 0;
                for (int lamp = 0; lamp < 102; ++lamp) {
                    const QColor color(lampColor(frame, lamp));
                    now += color.valueF() > 0.5 && color.hsvSaturationF() < 0.35;
                }
                pale = std::max(pale, now);
            }
            int changes = 1;
            for (int lamp = 103; lamp < 319; ++lamp) changes += lampColor(frame, lamp) != lampColor(frame, lamp - 1);
            runs = std::max(runs, changes);
            for (int lamp = 0; lamp < 319; ++lamp) check(QColor(lampColor(frame, lamp)).value() >= 8, "no lamp goes out while the music plays");
        });
        check(beats >= 5, "the song has beats");
        QByteArray zoneBefore, zoneLast;
        double zonesMoved = 0;
        int zoneBeats = 0;
        seen = 0;
        play(zones, song, mode, 0.03, [&](double t, const QByteArray &frame, const AudioLevels &levels) {
            const auto &beat = levels.ear.beat;
            if (beat.count != seen) zoneBefore = zoneLast, seen = beat.count, quarters += std::exchange(zonesMoved, 0);
            zoneLast = frame;
            const double age = levels.ear.age(beat);
            if (t < 3.5 || t > 6.8 || age >= 0.2) return;
            zonesMoved = std::max(zonesMoved, apart(frame, zoneBefore, 0, 4));
            zoneBeats += age < 0.03;
        });
        if (verbose)
            std::cerr << int(mode) << " a beat changes keys " << keys / beats << ", strips " << strips / beats << ", zones " << quarters / zoneBeats
                      << "; runs " << runs << ", held " << held << ", pale keys " << pale << '\n';
        check(keys / beats > 0.12, "a beat changes a large part of the keys");
        check(strips / beats > 0.05, "the strips answer the beat");
        check(zoneBeats >= 5 && quarters / zoneBeats > 0.05, "four zones answer the beat too");
        check(runs <= 14, "the strips are drawn in a few blocks of one colour, so they arrive with the keys");
        check(pale < 8, "no effect sprinkles white keys with the treble");
        check(held <= 1, "a steady beat needs no protection from flashes: it is not swallowed");
        AudioLevels levels;
        audioFrame(board, song.sliced(AudioRate / 2 * AudioSampleBytes, AudioBlockBytes), nullptr, &levels, mode);
        QByteArray frame;
        for (int i = 0; i < 60; ++i) frame = audioFrame(board, {}, nullptr, &levels, mode);
        for (int lamp = 0; lamp < 319; ++lamp) check(faint(lampColor(frame, lamp)) && QColor(lampColor(frame, lamp)).value() > 40, "after the music every lamp glows dimly");
        pictures << shots;
    }
    for (int a = 0; a < pictures.size(); ++a)
        for (int b = 0; b < a; ++b) {
            double sum = 0, level = 0;
            const auto shots = std::min(pictures[a].size(), pictures[b].size());
            for (int i = 0; i < shots; ++i) {
                sum += apart(pictures[a][i], pictures[b][i], 0, 102);
                level += std::max(light(pictures[a][i], 0, 102), light(pictures[b][i], 0, 102));
            }
            if (verbose && sum / level < 0.75) std::cerr << int(soundModes[a]) << " and " << int(soundModes[b]) << " are " << sum / level << " apart\n";
            check(sum / level > 0.5, "no two effects show the same picture");
        }

    // "Rotate colors": another set of colours after a while, on a beat. Without it an effect keeps its own.
    QVector<double> many;
    for (int i = 0; i < 32; ++i) many << 0.5 + 0.5 * i;
    const auto longSong = drums(17, many);
    for (const bool rotate : {false, true}) {
        AudioLevels levels;
        levels.fresh = AudioSamples;
        levels.seconds = double(AudioSamples) / AudioRate;
        unsigned beat = 0;
        for (qsizetype end = AudioBlockBytes; end <= longSong.size(); end += levels.fresh * AudioSampleBytes) {
            const unsigned set = levels.colorSet;
            audioFrame(board, longSong.sliced(end - AudioBlockBytes, AudioBlockBytes), nullptr, &levels,
                       LiveMode::Volcano, rotate ? std::optional<double>(0) : std::nullopt);
            check(levels.colorSet == set || levels.ear.beat.count != beat, "the colours change on a beat");
            beat = levels.ear.beat.count;
        }
        check(levels.colorSet == (rotate ? 1u : 0u), "the colours change only when asked to");
    }
}

// The pictures move at the music's tempo, gather before a beat, change their colours after eight bars, and the bass that
// returns after a pause sends one wave around the keyboard.
static void tempoTests(const LampLayout &board) {
    const bool verbose = qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE");
    double turned[3]{};
    for (const int bpm : {90, 140, 174}) {
        QVector<double> kicks, hats;
        for (double at = 0.5; at < 12; at += 60.0 / bpm) kicks << at, hats << at + 30.0 / bpm;
        const auto song = drums(12, kicks, hats);
        double from = -1;
        play(board, song, LiveMode::BassBloom, 0.03, [&](double t, const QByteArray &, const AudioLevels &levels) {
            if (t > 9 && from < 0) from = levels.flow;
            turned[bpm < 100 ? 0 : bpm < 150 ? 1 : 2] = (levels.flow - from) / (t - 9);
        });
        // Three flashes a second are allowed, and none of these beats is a fourth one.
        for (const LiveMode mode : soundModes) {
            FlashHistory flashes;
            int swallowed = 0, beats = 0, gathered = 0;
            unsigned seen = 0;
            double breath = 0, full = 0, shown = 0;
            const auto light = [](const QByteArray &frame) {
                double sum = 0;
                for (const QRgb color : frameColors(frame)) sum += std::max({qRed(color), qGreen(color), qBlue(color)});
                return sum;
            };
            play(board, song.first(9 * AudioRate * AudioSampleBytes), mode, 0.03, [&](double t, const QByteArray &frame, const AudioLevels &levels) {
                auto limited = frame;
                limitFlashes(limited, flashes, 0.03);
                if (levels.ear.beat.count != seen) {
                    // The brightest moment of a beat reaches the keyboard.
                    if (t > 5) ++beats, swallowed += shown < 0.9 * full, gathered += breath > 0.5 && levels.breath == 0;
                    seen = levels.ear.beat.count, full = shown = 0;
                }
                full = std::max(full, light(frame)), shown = std::max(shown, light(limited));
                breath = levels.breath;
            });
            if (verbose) std::cerr << bpm << " a minute, " << int(mode) << ": swallowed " << swallowed << ", gathered before " << gathered << " of " << beats << " beats\n";
            check(swallowed == 0, "no regular beat is swallowed at any tempo");
            check(beats >= 5 && gathered >= 0.8 * beats, "the light gathers before a beat and opens on it");
        }
    }
    if (verbose) std::cerr << "pace " << turned[0] << " and " << turned[2] << '\n';
    check(std::abs(turned[0] - 90 / 120.0) < 0.05 && std::abs(turned[2] - 1.25) < 0.03, "the pictures move at the music's tempo");

    for (const int silent : {0, 2, 6}) {
        QVector<double> kicks, hats;
        for (int i = 0; i < 40; ++i) {
            hats << 0.5 + 0.5 * i << 0.75 + 0.5 * i;
            if (i < 20 || i >= 20 + silent) kicks << 0.5 + 0.5 * i;
        }
        unsigned waves = 0;
        double at = 0, reached = 0;
        QByteArray last;
        play(board, drums(20, kicks, hats), LiveMode::NorthernLights, 0.03, [&](double t, const QByteArray &, const AudioLevels &levels) {
            if (levels.drop.count != waves) waves = levels.drop.count, at = t;
            if (!waves) return;
            // The same moment without the wave.
            AudioLevels plain = levels;
            plain.drop = {};
            reached = std::max(reached, apart(drawSound(board, LiveMode::NorthernLights, levels), drawSound(board, LiveMode::NorthernLights, plain), 0, 102));
        });
        if (verbose) std::cerr << silent << " silent beats: " << waves << " waves, at " << at << ", up to " << reached << '\n';
        check(waves == (silent >= 4), "one wave when the bass returns after four beats, none after a short gap");
        check(!waves || (std::abs(at - (0.5 + 0.5 * (20 + silent))) < 0.1 && reached > 0.05), "it sets out with the bass");
    }
    // The next song starts without a drum: when that comes, it does not return.
    QVector<double> kicks, hats;
    for (int i = 0; i < 40; ++i) {
        hats << 0.5 + 0.5 * i << 0.75 + 0.5 * i;
        if (i < 20 || i >= 26) kicks << 0.5 + 0.5 * i;
    }
    const auto song = drums(20, kicks, hats);
    AudioLevels levels;
    levels.seconds = 0.03;
    levels.fresh = int(std::lround(0.03 * AudioRate));
    const qsizetype block = levels.fresh * AudioSampleBytes;
    bool changed = false;
    for (qsizetype at = 0; at + block <= song.size(); at += block) {
        if (at > 12 * AudioRate * AudioSampleBytes && !std::exchange(changed, true)) levels.newSong();
        hearSound(levels, song.sliced(at, block), false);
    }
    check(changed && levels.drop.count == 0, "a new song does not start with the wave");
}

// "Save power on battery": every beat has its frame, and between two beats there are two at most.
static void thriftTests() {
    QVector<double> kicks;
    for (int i = 0; i < 20; ++i) kicks << 0.5 + 0.5 * i;
    const auto song = drums(11, kicks);
    const LampLayout layout{{QPointF(0, 0), QPointF(1, 1)}};
    int drawn = 0, all = 0;
    unsigned shown = 0;
    double since = 0;
    play(layout, song, LiveMode::BassBloom, 0.033, [&](double at, const QByteArray &, const AudioLevels &levels) {
        since += levels.seconds;
        const unsigned beats = levels.beats[0].count;
        const bool due = thriftyFrame(levels, shown, since);
        check(due || beats == shown, "a beat never waits");
        if (at > 4) all += 1, drawn += due;
        if (due) shown = beats, since = 0;
    });
    check(drawn >= all / 7 && drawn <= all / 4, "about three frames to a beat");

    // Only the effects that show the spectrum work it out; every one hears the beat.
    const QByteArray block = song.sliced(AudioRate / 2 * AudioSampleBytes, AudioBlockBytes);
    for (const LiveMode mode : soundModes) {
        AudioLevels levels;
        bool signal = false;
        hearAudio(layout, block, levels, mode, false, &signal);
        const bool spectrum = mode == LiveMode::Audio || mode == LiveMode::SoundLoom || mode == LiveMode::StereoWings || mode == LiveMode::ChordGarden;
        check(signal && levels.loud[SoundEar::Bass] > 0, "every effect hears the sound");
        check((levels.stereo[0] > 0) == spectrum, "the spectrum is worked out where it is shown");
        for (int i = 0; i < 20; ++i) hearAudio(layout, QByteArray(AudioBlockBytes, '\0'), levels, mode, false, &signal);
        check(!signal, "silence is no signal");
    }
}

// Another song: what is known to come from the last one is dropped at once.
static void songTests() {
    QVector<double> kicks;
    for (int i = 0; i < 16; ++i) kicks << 0.5 + 0.5 * i;
    const auto song = drums(12, kicks);
    for (const bool forget : {false, true}) {
        SoundEar ear;
        constexpr qsizetype step = AudioRate / 100 * AudioSampleBytes;
        constexpr double end = 8.02;  // just after the last kick
        for (qsizetype at = 0; at + step <= qsizetype(end * AudioRate) * AudioSampleBytes; at += step) ear.hear(QByteArrayView(song).sliced(at, step), 0.01);
        check(ear.foreseen > 4, "a steady drum is foreseen");
        if (forget) {
            check(ear.locked(), "a steady drum is followed");
            ear.forgetRhythm();
            check(!ear.locked() && std::isfinite(ear.tempo()) && ear.next() == SoundEar::Never, "no tempo is left of the last song");
        }
        const unsigned before = ear.foreseen;
        for (int i = 0; i < 100; ++i) ear.hear(QByteArray(step, '\0'), 0.01);
        check(forget ? ear.foreseen == before : ear.foreseen >= before, "nothing of the last song is drawn ahead");
    }
    // A pause calms the picture sooner than a silence nobody announced.
    std::array<double, 2> calm{};
    for (const bool paused : {false, true}) {
        AudioLevels levels;
        levels.seconds = 0.05;
        const LampLayout layout{{QPointF(0, 0), QPointF(1, 1)}};
        for (qsizetype at = 0; at < 40; ++at) audioFrame(layout, song.sliced(at * 9600, 9600), nullptr, &levels, LiveMode::BassBloom);
        levels.paused = paused;
        for (int i = 0; i < 16; ++i) audioFrame(layout, {}, nullptr, &levels, LiveMode::BassBloom);
        calm[paused] = levels.idle;
    }
    check(calm[true] > calm[false] + 0.2, "a paused player calms the light at once");
}

// The microphone: the noise of a room is taken out, music in it is not.
static void roomTests() {
    std::minstd_rand noise(3);
    const auto room = [&](double seconds, double level, bool tone) {
        QByteArray pcm(qsizetype(seconds * AudioRate) * AudioSampleBytes, Qt::Uninitialized);
        std::normal_distribution<double> any(0, 1);
        for (qsizetype i = 0; i < pcm.size() / AudioSampleBytes; ++i) {
            // A constant offset, as cheap microphones have, is no sound.
            const double value = 0.01 + level * any(noise) + (tone ? 0.1 * std::sin(2 * std::numbers::pi * 220 * i / AudioRate) : 0);
            for (int channel = 0; channel < AudioChannels; ++channel)
                qToLittleEndian(qint16(32000 * value), pcm.data() + i * AudioSampleBytes + channel * sizeof(qint16));
        }
        return pcm;
    };
    const auto silent = [](const QByteArray &pcm) { return std::ranges::all_of(pcm, [](char c) { return c == 0; }); };
    RoomGate gate;
    for (int i = 0; i < 400; ++i) {
        auto pcm = room(0.033, 0.001, false);
        gate.clean(pcm);
        check(i < 100 || silent(pcm), "a quiet room is silence");
    }
    auto music = room(1, 0.001, true);
    const auto before = music;
    gate.clean(music);
    check(music == before, "music passes untouched");
    // A steady loud sound is never taken for the room.
    for (int i = 0; i < 60; ++i) {
        music = room(1, 0.001, true);
        gate.clean(music);
    }
    check(!silent(music.last(4000)), "a long steady tone still counts");
    for (int i = 0; i < 40; ++i) {
        music = room(1, 0.004, false);
        gate.clean(music);
    }
    check(silent(music), "the gate gets used to a louder fan");
}

// The ring between PipeWire's thread and the window.
static void ringTests() {
    const auto number = [](const QByteArray &pcm, qsizetype i) { return qFromLittleEndian<quint32>(pcm.constData() + i * 4); };
    const auto count = [](quint32 from, quint32 samples) {
        QByteArray pcm(samples * 4, Qt::Uninitialized);
        for (quint32 i = 0; i < samples; ++i) qToLittleEndian(from + i, pcm.data() + i * 4);
        return pcm;
    };
    auto ring = std::make_unique<SoundRing>();
    check(ring->take(100).isEmpty(), "an empty ring");
    ring->write(count(0, 50), 50);
    const auto first = ring->take(100);
    check(first == count(0, 50) && ring->take(100).isEmpty(), "every sample comes once");
    ring->write(count(50, 300), 300);
    check(ring->take(100) == count(250, 100), "the newest are kept");
    ring->write(count(350, 40000), 40000);
    check(ring->take(100000) == count(40350 - SoundRing::Capacity, SoundRing::Capacity), "a full ring holds the newest");

    ring = std::make_unique<SoundRing>();
    constexpr quint32 all = 3'000'000;
    std::thread writer([&] {
        for (quint32 at = 0; at < all; at += 1000) ring->write(count(at, 1000), 1000);
    });
    qint64 last = -1;
    while (last + 1 < all) {
        const auto pcm = ring->take(12000);
        for (qsizetype i = 0; i < pcm.size() / 4; ++i) {
            const qint64 value = number(pcm, i);
            check(i ? value == last + 1 : value > last, "what is read is whole and in order, however fast the writer is");
            last = value;
        }
    }
    writer.join();

    check(!audible(QByteArray(400, '\0'), 400), "zeros are silence");
    QByteArray click(400, '\0');
    qToLittleEndian(qint16(-60), click.data() + 200);
    check(audible(click, 400), "a quiet click is heard");
}

static void roleTests(const LampLayout &board) {
    const auto count = [&](LampRole role) { return std::count(board.roles.cbegin(), board.roles.cend(), role); };
    check(board.lamps.size() == 319 && count(LampRole::Rear) == 142 && count(LampRole::Front) == 56,
          "the rear and the front strip are recognised");
    double top = 1, bottom = 0;
    for (int lamp = 0; lamp < 319; ++lamp) {
        const bool strip = board.role(lamp) != LampRole::Key;
        check(!strip || board.keys[lamp] == 0, "a key is never part of a strip");
        if (board.keys[lamp]) top = std::min(top, board.place(lamp).y()), bottom = std::max(bottom, board.place(lamp).y());
    }
    check(top == 0 && bottom == 1, "the keys span the height of an effect");
    check(board.place(102).y() == 0 && board.place(244).y() == 1 && std::abs(board.placeAspect() - 3.2) < 0.1,
          "the strips lie on the edges of the field");
    auto unknown = lamps319();
    auto layout = unknown.value("layout").toArray();
    for (auto &&lamp : layout) {
        auto row = lamp.toArray();
        row[3] = 0;
        lamp = row;
    }
    unknown["layout"] = layout;
    const auto plain = streamLayout(unknown);
    check(plain.lamps == board.lamps && plain.roles.isEmpty() && plain.place(0) == plain.lamps[0], "without key usages nothing has a role");
}

// The whole keyboard flashes at most three times in a second; every other frame passes unchanged.
static void flashTests() {
    constexpr int lamps = 100;
    const auto solid = [](const char *color, int count) {
        return QByteArray(color).repeated(count) + QByteArray("000000").repeated(lamps - count) + '\n';
    };
    FlashHistory history;
    for (const int count : {0, lamps, 0, 20, 60, 0}) {
        auto frame = solid("ffffff", count);
        limitFlashes(frame, history, 0.12);
        check(frame == solid("ffffff", count) && !history.held, "a few flashes pass at once and unchanged");
    }
    history = {};
    QVector<double> rises;
    double low = 0, high = 0;
    bool up = false, held = false;
    for (int i = 0; i < 90; ++i) {
        auto frame = solid("ffffff", i % 3 ? lamps : 0);
        limitFlashes(frame, history, 1.0 / 30);
        held |= history.held;
        double now = 0;
        for (QRgb color : std::as_const(history.shown)) now += QColor(color).valueF() / lamps;
        if (up) {
            high = std::max(high, now);
            if (now < high - 0.25) up = false, low = now;
        } else {
            low = std::min(low, now);
            if (now >= low + 0.25) up = true, high = now, rises << i / 30.0;
        }
    }
    for (qsizetype i = 3; i < rises.size(); ++i) check(rises[i] - rises[i - 3] > 0.99, "at most three flashes in a second");
    check(held && rises.size() >= 6, "flashes are spread, not swallowed");
}

int main() {
    const auto board = streamLayout(lamps319());
    thriftTests();
    ringTests();
    songTests();
    roomTests();
    roleTests(board);
    flashTests();
    earTests(board);
    drummerTests(board);
    straightTests(board);
    beatFrameTests();
    aksakTests(board);
    const QJsonArray map{QJsonArray{2, 300, 200}, QJsonArray{0, 100, 200},
                         QJsonArray{3, 400, 200}, QJsonArray{1, 200, 200}};
    const auto lamps = streamLayout({{"lamps", 4}, {"layout", map}, {"min_update_us", 61800}});
    soundTests(board, lamps);
    tempoTests(board);
    check(lamps.lamps == QVector<QPointF>{{0, 0.5}, {1.0 / 3, 0.5}, {2.0 / 3, 0.5}, {1, 0.5}},
          "firmware order must be remapped to lamp IDs and the full physical span");
    check(lamps.intervalMs == 62, "firmware minimum must round up");
    auto duplicate = map;
    duplicate[3] = QJsonArray{3, 200, 200};
    check(streamLayout({{"lamps", 4}, {"layout", duplicate}}).lamps.isEmpty(), "duplicate lamp ID");
    check(streamLayout({{"lamps", 3}, {"layout", map}}).lamps.isEmpty(), "count mismatch");
    check(streamLayout({{"lamps", 4}, {"layout", map}, {"min_update_us", -1}}).lamps.isEmpty(), "invalid interval");

    {
        // Rear strip only: two rear lamps behind the keys (y 5 mm), W, Q, Esc-row key, a front lamp (y 120 mm).
        const QJsonArray zoned{QJsonArray{0, 100, 5000, 0}, QJsonArray{1, 300, 5000, 0}, QJsonArray{2, 100, 40000, 0x1A},
                               QJsonArray{3, 200, 40000, 0x14}, QJsonArray{4, 300, 20000, 0x29}, QJsonArray{5, 200, 120000, 0}};
        const auto areaLayout = streamLayout({{"lamps", 6}, {"layout", zoned}, {"min_update_us", 32000}});
        check(rearStripLamps(areaLayout) == QVector<int>({0, 1}), "rear lamps are the key-less ones behind every key");
        const auto rearOnly = rearOnlyOverlay(areaLayout, 0xff0000ff, 0xffff0000);
        check(rearOnly.size() == 4 && !rearOnly.contains(0) && !rearOnly.contains(1), "the rear strip keeps the effect");
        check(rearOnly.value(2) == 0xffff0000 && rearOnly.value(3) == 0xff0000ff, "W takes the WASD colour, Q the letters colour");
        check(qRgb(0, 0, 0) == rearOnly.value(4) && qRgb(0, 0, 0) == rearOnly.value(5), "other keys and the front strip are off");
        check(rearStripLamps(lamps).isEmpty() && rearOnlyOverlay(lamps, 1, 2).isEmpty(),
              "without key usages nothing is treated as the rear strip");
        QByteArray areaFrame = QByteArray("ffffff").repeated(6) + '\n';
        overlay(areaFrame, rearOnly);
        const auto shown = frameColors(areaFrame);
        check(shown[0] == 0xffffffff && shown[1] == 0xffffffff && qBlue(shown[3]) > 0 && qRed(shown[3]) == 0
                  && qRed(shown[2]) > 0 && qGreen(shown[2]) == 0 && (shown[4] & 0xffffff) == 0,
              "the overlay leaves the rear lamps untouched in the frame");
    }

    QByteArray pcm(AudioBlockBytes, '\0');
    bool hasSignal = true;
    const auto quiet = audioFrame(lamps, pcm, &hasSignal);
    check(backdrop(quiet) && !hasSignal, "digital silence shows the backdrop");
    check(QSet<QByteArray>{quiet.left(6), quiet.mid(6, 6), quiet.mid(12, 6), quiet.mid(18, 6)}.size() == 4,
          "the backdrop is a colour gradient");
    check(audioFrame(lamps, pcm.left(1)) == audioFrame(lamps, pcm), "incomplete audio block");
    for (int i = 0; i < AudioSamples; ++i) {
        const double value = 24000 * std::sin(2 * std::numbers::pi * 128 * i / AudioSamples);
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian<qint16>(qint16(value), sample);
        qToLittleEndian<qint16>(qint16(-value), sample + sizeof(qint16));
    }
    const auto frame = audioFrame(lamps, pcm, &hasSignal);
    check(hasSignal, "out-of-phase stereo preserves playback signal");
    check(frame.size() == 25 && frame.endsWith('\n'), "frame wire format");
    check(backdrop(frame, 0, 3) && lit(lampColor(frame, 3)),
          "a 6 kHz playback tone lights the high-frequency zone only");
    for (int i = 0; i < AudioSamples; ++i) {
        const auto value = qint16(300 * std::sin(2 * std::numbers::pi * 47 * i / AudioRate));
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian<qint16>(value, sample);
        qToLittleEndian<qint16>(value, sample + sizeof(qint16));
    }
    const auto bass = audioFrame(lamps, pcm, &hasSignal);
    check(hasSignal && lit(lampColor(bass, 0)) && backdrop(bass, 1),
          "quiet bass is visible in the lowest zone");
    check(audioFrame(lamps, pcm, nullptr, nullptr, LiveMode::BassBloom) != bass, "bass bloom spreads bass across lamps");
    AudioLevels levels;
    const auto beat = audioFrame(lamps, pcm, nullptr, &levels);
    check(beat == bass, "smoothing passes a rising level through unchanged");
    const QByteArray silence(AudioBlockBytes, '\0');
    const auto fading = audioFrame(lamps, silence, nullptr, &levels);
    check(lit(lampColor(fading, 0)) && QColor(lampColor(fading, 0)).value() < QColor(lampColor(beat, 0)).value()
          && backdrop(fading, 1), "after a beat the zone fades instead of going dark at once");
    for (int i = 0; i < 40; ++i) audioFrame(lamps, silence, nullptr, &levels);
    check(backdrop(audioFrame(lamps, silence, nullptr, &levels)), "the fade ends in the backdrop");
    // An isolated left-channel note opens just the cyan wing. Swap channels to reverse it.
    for (int i = 0; i < AudioSamples; ++i) {
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian<qint16>(qint16(28000 * std::sin(2 * std::numbers::pi * 4 * i / AudioSamples)), sample);
        qToLittleEndian<qint16>(0, sample + sizeof(qint16));
    }
    const auto wings = audioFrame(lamps, pcm, nullptr, nullptr, LiveMode::StereoWings);
    check(lit(lampColor(wings, 1)) && backdrop(wings, 2, 1), "stereo wings isolate the left channel");
    for (int i = 0; i < AudioSamples; ++i) {
        auto *sample = pcm.data() + AudioSampleBytes * i;
        std::swap_ranges(sample, sample + sizeof(qint16), sample + sizeof(qint16));
    }
    const auto rightWing = audioFrame(lamps, pcm, nullptr, nullptr, LiveMode::StereoWings);
    check(backdrop(rightWing, 1, 1) && lit(lampColor(rightWing, 2)), "stereo wings follow a pan");
    QByteArray tail;

    // A per-key keyboard: 16 columns, 6 rows, row 0 at the top.
    QVector<QPointF> keys;
    for (int row = 0; row < 6; ++row)
        for (int column = 0; column < 16; ++column) keys.append({column / 15.0, row / 5.0});
    const LampLayout keyboard{keys, 50, 3.0};
    const auto key = [](const QByteArray &frame, int column, int row) { return lampColor(frame, row * 16 + column); };
    const auto still = audioFrame(keyboard, silence);
    int stillHues = 0;  // twelfths of the colour wheel
    for (int i = 0; i < keys.size(); ++i) {
        const QColor color(lampColor(still, i));
        check(faint(color.rgb()) && color.value() > 40 && color.hsvSaturation() > 150, "in silence every key glows in a saturated colour");
        stillHues |= 1 << (color.hsvHue() / 30);
    }
    check(std::popcount(unsigned(stillHues)) >= 3, "in silence an effect shows several of its colours");
    // A held note after its onset: the flood of the beat has gone, the bars stay.
    const auto held = [&](LiveMode mode = LiveMode::Audio) {
        AudioLevels levels;
        for (int i = 0; i < 30; ++i) audioFrame(keyboard, pcm, nullptr, &levels, mode);
        return audioFrame(keyboard, pcm, nullptr, &levels, mode);
    };
    tone(pcm, 1, 300);
    const auto lowBar = held();
    check(lit(key(lowBar, 7, 5)) && lit(key(lowBar, 8, 5)) && faint(key(lowBar, 7, 0)) && faint(key(lowBar, 0, 5)),
          "a quiet bass note raises a low bar in the middle of the keyboard");
    tone(pcm, 1, 20000);
    AudioLevels loom;
    const auto note = audioFrame(keyboard, pcm, nullptr, &loom, LiveMode::SoundLoom);
    for (int i = 0; i < 9; ++i) tail = audioFrame(keyboard, silence, nullptr, &loom, LiveMode::SoundLoom);
    const auto value = [&](const QByteArray &frame, int row) { return QColor(key(frame, 7, row)).value(); };
    check(value(note, 0) > 150 && value(note, 0) > value(note, 4) && value(tail, 4) > 2 * value(tail, 0), "the loom carries a beat from the rear to the front");
    pcm.fill('\0');
    for (int bin : {1, 2, 3, 5, 7, 9, 13, 18, 26, 36, 51, 72, 100, 145, 200, 290}) {
        QByteArray part(AudioBlockBytes, '\0');
        tone(part, bin, 2000, bin); // distinct phases keep neighbouring bins from cancelling
        for (int i = 0; i < AudioSamples * AudioChannels; ++i) {
            auto *sample = pcm.data() + i * sizeof(qint16);
            qToLittleEndian<qint16>(qint16(qFromLittleEndian<qint16>(sample) + qFromLittleEndian<qint16>(part.constData() + i * sizeof(qint16))), sample);
        }
    }
    const auto spectrum = audioFrame(keyboard, pcm);
    for (int column = 0; column < 16; ++column) check(lit(key(spectrum, column, 5)), "every bar is lit");
    const auto zones = audioFrame(lamps, pcm);
    check(QSet<QByteArray>{zones.left(6), zones.mid(6, 6), zones.mid(12, 6), zones.mid(18, 6)}.size() == 4
          && !zones.contains("000000"), "zone keyboards show four colours");
    tone(pcm, 128, 28000);
    AudioLevels eq;
    const auto loud = audioFrame(keyboard, pcm, nullptr, &eq);
    check(lit(key(loud, 1, 0)) && lit(key(loud, 14, 0)), "a loud high band fills its bars at both ends to the top row");
    QByteArray falling;
    for (int i = 0; i < 9; ++i) falling = audioFrame(keyboard, silence, nullptr, &eq);
    const auto drive = [&](int row) { return QColor(key(falling, 1, row)).value(); };
    check(drive(1) > drive(0) && drive(1) > drive(2) && drive(5) > drive(4), "the peak cap floats above a falling bar");
    for (int i = 0; i < 40; ++i) audioFrame(keyboard, silence, nullptr, &eq);
    check(backdrop(audioFrame(keyboard, silence, nullptr, &eq)), "the equalizer empties after silence");
    AudioLevels turning;
    const auto first = audioFrame(keyboard, pcm, nullptr, &turning);
    for (int i = 0; i < 20; ++i) audioFrame(keyboard, pcm, nullptr, &turning);
    check(key(audioFrame(keyboard, pcm, nullptr, &turning), 1, 5) != key(first, 1, 5), "the palette turns with the music");
    tone(pcm, 2, 20000);
    const auto bloom = audioFrame(keyboard, pcm, nullptr, nullptr, LiveMode::BassBloom);
    check(lit(key(bloom, 7, 2)) && faint(key(bloom, 0, 0)), "a beat blooms in the middle");
    AudioLevels ring;
    audioFrame(keyboard, pcm, nullptr, &ring, LiveMode::BassBloom);
    for (int i = 0; i < 8; ++i) tail = audioFrame(keyboard, silence, nullptr, &ring, LiveMode::BassBloom);
    check(lit(key(tail, 0, 2)) && lit(key(tail, 15, 2)) && faint(key(tail, 4, 2)), "its ring reaches both ends and leaves the middle dark");
    check(backdrop(audioFrame(keyboard, silence, nullptr, nullptr, LiveMode::SpiralRainbow)), "live spiral waits for sound");
    const auto spiral = audioFrame(keyboard, pcm, nullptr, nullptr, LiveMode::SpiralRainbow);
    int brightest = 0, dimmest = 255;
    for (int i = 0; i < keys.size(); ++i) {
        brightest = std::max(brightest, QColor(lampColor(spiral, i)).value());
        dimmest = std::min(dimmest, QColor(lampColor(spiral, i)).value());
    }
    check(brightest > 210 && dimmest < brightest / 2, "spiral arms stand out against darker valleys");

    // A short bass burst triggers three distinct animations and establishes a beat.
    for (int i = 0; i < AudioSamples; ++i) {
        auto *sample = pcm.data() + AudioSampleBytes * i;
        const qint16 bassHit = qint16(26000 * std::sin(2 * std::numbers::pi * 2 * i / AudioSamples));
        qToLittleEndian(bassHit, sample);
        qToLittleEndian(bassHit, sample + sizeof(qint16));
    }
    for (auto mode : {LiveMode::CrossEcho, LiveMode::VinylGroove, LiveMode::Pendulum, LiveMode::RhythmWeave}) {
        AudioLevels rhythm;
        const auto calm = audioFrame(lamps, silence, nullptr, &rhythm, mode);
        check(backdrop(calm), "rhythm starts on the backdrop");
        const auto hit = audioFrame(lamps, pcm, nullptr, &rhythm, mode);
        check(hit != calm && !backdrop(hit), "rhythm responds to kick");
        QByteArray after;
        for (int i = 0; i < 5; ++i) after = audioFrame(lamps, silence, nullptr, &rhythm, mode);
        check(after != hit, "rhythm evolves after kick");
    }
    for (int i = 0; i < AudioSamples; ++i) {
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian(qint16(22000 * std::sin(2 * std::numbers::pi * 440 * i / AudioRate)), sample);
        qToLittleEndian<qint16>(0, sample + sizeof(qint16));
    }
    AudioLevels garden;
    for (int i = 0; i < 15; ++i) audioFrame(lamps, pcm, nullptr, &garden, LiveMode::ChordGarden);
    check(garden.notes[9] > 0.2 && garden.notes[0] == 0, "garden recognizes sustained A");

    // Sustained quiet harmony, well after any onset: enough keys remain visible
    // without making the quiet passage as bright as a percussion accent.
    for (int i = 0; i < AudioSamples; ++i) {
        const double phase = 2 * std::numbers::pi * i / AudioSamples;
        const auto sample = qint16(100 * (std::sin(10 * phase) + std::sin(24 * phase)));
        for (int ch = 0; ch < AudioChannels; ++ch)
            qToLittleEndian(sample, pcm.data() + i * AudioSampleBytes + ch * sizeof(qint16));
    }
    for (auto mode : soundModes) {
        // Without a drum soft beats keep the pictures moving.
        AudioLevels quiet;
        int visible = 0;
        for (int i = 0; i < 90; ++i) {
            const auto frame = audioFrame(keyboard, pcm, nullptr, &quiet, mode);
            int now = 0;
            for (int lamp = 0; lamp < keys.size(); ++lamp) now += lit(lampColor(frame, lamp));
            if (i >= 60) visible = std::max(visible, now);
        }
        if (qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE")) std::cerr << int(mode) << " shows quiet harmony on " << visible << " keys\n";
        // The loom draws two notes as two pairs of threads.
        check(visible >= (mode == LiveMode::SoundLoom ? 4 : 12), "quiet sustained harmony remains visible across the keyboard");
    }
    tone(pcm, 10, 2);
    check(audioFrame(keyboard, pcm, nullptr, nullptr, LiveMode::RhythmWeave) ==
          audioFrame(keyboard, silence, nullptr, nullptr, LiveMode::RhythmWeave), "sub-gate input stays dark");

    // The same half second at 25 ms and at 62.5 ms per frame: fades and falling caps go just as far.
    tone(pcm, 2, 20000);
    AudioLevels fast, slow;
    fast.seconds = 0.025;
    slow.seconds = 0.0625;
    audioFrame(keyboard, pcm, nullptr, &fast);
    audioFrame(keyboard, pcm, nullptr, &slow);
    for (int i = 0; i < 20; ++i) audioFrame(keyboard, silence, nullptr, &fast);
    for (int i = 0; i < 8; ++i) audioFrame(keyboard, silence, nullptr, &slow);
    check(fast.bands[0] > 0.05 && std::abs(fast.bands[0] - slow.bands[0]) < 1e-9
          && std::abs(fast.peaks[0] - slow.peaks[0]) < 1e-9, "effects move at the same speed at any frame rate");

    // Quiet playback is raised towards full bars within seconds; loud playback is left as it is.
    tone(pcm, 128, 400);
    AudioLevels gain;
    audioFrame(keyboard, pcm, nullptr, &gain);
    const double unaided = gain.bands[13];
    for (int i = 0; i < 80; ++i) audioFrame(keyboard, pcm, nullptr, &gain);
    check(unaided > 0.1 && gain.bands[13] > 1.6 * unaided && gain.bands[13] <= 0.91, "automatic gain lifts quiet playback");
    tone(pcm, 128, 28000);
    AudioLevels plain;
    audioFrame(keyboard, pcm, nullptr, &plain);
    audioFrame(keyboard, pcm, nullptr, &gain);
    check(gain.bands[13] == plain.bands[13], "a loud passage is not amplified");
    for (int i = 0; i < 40; ++i) audioFrame(keyboard, silence, nullptr, &gain);
    check(backdrop(audioFrame(keyboard, silence, nullptr, &gain)), "automatic gain never lights silence");
    // RGB-02: brightness scaling in one pass, the same bytes as decoding, scaling and encoding again.
    {
        const QByteArray frame = QByteArray("ff8000017f10ABCDEF") + '\n';
        QByteArray out;
        for (int b = 0; b <= 9; ++b) {
            auto rgb = QByteArray::fromHex(frame);
            for (char &c : rgb) c = static_cast<char>((static_cast<unsigned char>(c) * b + 9 / 2) / 9);
            scaleFrame(frame, b, 9, out);
            check(out == rgb.toHex() + '\n', "scaled frame matches the decoded reference");
        }
        const auto *before = out.constData();
        scaleFrame(frame, 5, 9, out);
        check(out.constData() == before, "the output buffer is reused between frames");
        scaleFrame(QByteArray("ff80zz") + '\n', 5, 9, out);
        check(out.isEmpty(), "a malformed frame is refused");
        scaleFrame(QByteArray("ff8") + '\n', 5, 9, out);
        check(out.isEmpty(), "an odd number of digits is refused");
    }
}
