#include "../src/lightingframes.h"
#include "lamplayout319.h"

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
#include <random>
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

static int hueDistance(QRgb a, QRgb b) {
    const int d = std::abs(QColor(a).hsvHue() - QColor(b).hsvHue());
    return std::min(d, 360 - d);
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

static void rainTests(const LampLayout &board, const LampLayout &zones) {
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(qRgb(30, 90, 160));
    const auto run = [&](const LampLayout &layout, int frames) {
        MotionHistory rain;
        rain.seconds = 1.0 / 30;
        QVector<QByteArray> shown;
        for (int i = 0; i < frames; ++i) shown << screenFrame(layout, image, LiveMode::RainGlass, &rain);
        return shown;
    };
    const auto rain = run(board, 240);
    check(rain == run(board, 240), "the rain repeats itself");
    int rear = 0, front = 0;
    for (int second = 1; second < 8; ++second) {
        bool wet = false;
        for (int frame = 30 * second; frame < 30 * second + 30; ++frame) {
            for (int lamp = 0; lamp < 102; ++lamp) wet |= QColor(lampColor(rain[frame], lamp)).value() > 200;
            for (int lamp = 102; lamp < 244; ++lamp) rear += QColor(lampColor(rain[frame], lamp)).value() > 200;
            for (int lamp = 244; lamp < 300; ++lamp) front += QColor(lampColor(rain[frame], lamp)).value() > 200;
        }
        check(wet, "a drop falls every second");
    }
    check(rear > 0 && front > 0, "drops start on the rear strip and splash on the front strip");
    QVector<int> order;
    for (const auto &frame : run(zones, 240))
        for (int zone = 0; zone < 4; ++zone)
            if (QColor(lampColor(frame, zone)).value() > 200 && (order.isEmpty() || order.last() != zone)) order << zone;
    check(order.size() >= 8, "zones flash");
    for (int i = 1; i < order.size(); ++i) check(order[i] == (order[i - 1] + 1) % 4, "zones flash in turn");
}

// Every scene of screeneffects.cpp draws on per-key and four-zone keyboards, stays apart from the others, and the
// three that hear the sound answer a beat.
static void sceneTests(const LampLayout &board, const LampLayout &zones) {
    QImage picture(64, 36, QImage::Format_RGB32);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x) picture.setPixel(x, y, QColor::fromHsv(x * 5, 230, y < 18 ? 255 : 120).rgb());
    const QImage turned = picture.mirrored(true, true);
    QVector<QByteArray> seen;
    for (int m = int(LiveMode::ColourRiver); m <= int(LiveMode::ScreenShockwave); ++m) {
        const auto mode = LiveMode(m);
        check(sceneEffect(mode), "scene modes form one block");
        for (const auto *layout : {&board, &zones}) {
            MotionHistory history;
            history.seconds = 1.0 / 12;
            int lit = 0;
            QByteArray frame;
            for (int i = 0; i < 48; ++i) {
                history.sound = {0.8, 0.5, 0.4, i % 6 ? 0.2 : 1.0, unsigned(i / 6)};
                frame = screenFrame(*layout, i / 6 % 2 ? turned : picture, mode, &history);
                check(frame.size() == layout->lamps.size() * 6 + 1, "a colour for every lamp");
                for (QRgb color : frameColors(frame)) lit = std::max(lit, QColor(color).value());
            }
            check(lit > 100, "the scene lights the keyboard");
            if (layout == &board) {
                check(!seen.contains(frame), "no two scenes look the same");
                seen << frame;
            }
        }
    }
    check(seen.size() == 15, "fifteen scenes");
    for (auto mode : {LiveMode::ScreenPulse, LiveMode::ScreenBars, LiveMode::ScreenShockwave}) {
        check(hearsSound(mode), "these hear the sound");
        MotionHistory quiet, loud;
        QByteArray still, beat;
        for (int i = 0; i < 6; ++i) {
            loud.sound = {1, 0.8, 0.8, 1, unsigned(i)};
            still = screenFrame(board, picture, mode, &quiet);
            beat = screenFrame(board, picture, mode, &loud);
        }
        check(still != beat, "a beat changes the frame");
    }
    check(!hearsSound(LiveMode::ColourRiver) && !sceneEffect(LiveMode::RainGlass), "the other effects stay as they were");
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
    roleTests(board);
    flashTests();
    earTests(board);
    const QJsonArray map{QJsonArray{2, 300, 200}, QJsonArray{0, 100, 200},
                         QJsonArray{3, 400, 200}, QJsonArray{1, 200, 200}};
    const auto lamps = streamLayout({{"lamps", 4}, {"layout", map}, {"min_update_us", 61800}});
    rainTests(board, lamps);
    sceneTests(board, lamps);
    soundTests(board, lamps);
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

    QImage image(64, 36, QImage::Format_RGB32);
    constexpr QRgb colors[4]{0xffff0000, 0xff00ff00, 0xff0000ff, 0xff808080};
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) image.setPixel(x, y, colors[x / 16]);
    const auto projection = screenFrame(lamps, image);
    const QColor neutral(lampColor(projection, 3));
    check(projection.left(18) == "ff000000ff000000ff" && neutral.saturation() == 0 && neutral.value() > 188,
          "screen sync projects all zones and lifts the midtone highlight");
    image.fill(Qt::black);
    for (int y = 0; y < 9; ++y)
        for (int x = 56; x < 64; ++x) image.setPixel(x, y, qRgb(1, 2, 3));
    const LampLayout perKey{{{1, 0}, {1, 1}, {0, 0}}};
    const auto corner = screenFrame(perKey, image);
    check(QColor(lampColor(corner, 0)).hsvHue() > 180 && QColor(lampColor(corner, 0)).hsvHue() < 240
          && corner.mid(6) == "3b3b3b3b3b3b\n", "per-key screen projection uses both axes");
    image.fill(Qt::black);
    check(screenFrame(lamps, image) == "3b3b3b3b3b3b3b3b3b3b3b3b\n", "a black screen leaves a neutral glow");
    image.fill(qRgb(0, 0, 10));
    const auto night = screenFrame(lamps, image);
    for (int lamp = 0; lamp < 4; ++lamp) {
        const QColor color(lampColor(night, lamp));
        check(color.value() >= 40 && color.blue() > 2 * color.red(), "a dark scene keeps the keys lit in its own colour");
    }
    check(screenFrame(lamps, {}).isEmpty(), "capture failure must not emit a black frame");

    // Two keys inside one tile see adjacent red and green patches of similar luminance.
    const LampLayout closeKeys{{{1.0 / 63, 0}, {6.0 / 63, 0}, {0, 1}, {0.5, 1}, {1, 1}}};
    image.fill(Qt::black);
    for (int y = 0; y < 9; ++y)
        for (int x = 0; x < 8; ++x)
            image.setPixel(x, y, x < 4 ? qRgb(255, 0, 0) : qRgb(0, 175, 0));
    const auto patches = screenFrame(closeKeys, image);
    check(qRed(lampColor(patches, 0)) > 2 * qGreen(lampColor(patches, 0))
          && qGreen(lampColor(patches, 1)) > 2 * qRed(lampColor(patches, 1)),
          "nearby keys resolve hues within the same tile");
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            image.setPixel(x, y, x % 2 ? qRgb(255, 0, 0) : qRgb(0, 175, 0));
    check(lit(lampColor(screenFrame(lamps, image, LiveMode::InkContour), 0)),
          "ink outlines chromatic boundaries at equal luminance");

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
    QImage edgeImage(64, 36, QImage::Format_RGB32);
    edgeImage.fill(Qt::blue);
    for (int y = 30; y < 36; ++y)
        for (int x = 0; x < 64; ++x) edgeImage.setPixelColor(x, y, Qt::red);
    check(screenFrame(lamps, edgeImage, LiveMode::ScreenEdge) == "ff0000ff0000ff0000ff0000\n", "edge glow isolates the bottom strip");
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

    MotionHistory motion;
    image.fill(Qt::black);
    const auto dark = screenFrame(lamps, image, LiveMode::MotionEmbers, &motion);
    check(QColor(lampColor(dark, 0)).value() < 35, "embers establish a dim coal bed");
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 16; ++x) image.setPixelColor(x, y, Qt::white);
    const auto spark = screenFrame(lamps, image, LiveMode::MotionEmbers, &motion);
    check((qRed(lampColor(spark, 0)) == 255 && qGreen(lampColor(spark, 0)) > 225) && spark.mid(6) == dark.mid(6), "moving highlight lights only its zone");
    const auto cooling = screenFrame(lamps, image, LiveMode::MotionEmbers, &motion);
    check(qBlue(lampColor(cooling, 0)) < qBlue(lampColor(spark, 0)) / 2 && qRed(lampColor(cooling, 0)) > 220, "stationary highlight leaves a warmer tail");
    for (int i = 0; i < 60; ++i) tail = screenFrame(lamps, image, LiveMode::MotionEmbers, &motion);
    check(tail == dark, "stationary screen settles to its original coal bed");
    MotionHistory switched;
    image.fill(Qt::white);
    screenFrame(lamps, image, LiveMode::PanCompass, &switched);
    image.fill(Qt::black);
    check(screenFrame(lamps, image, LiveMode::MotionEmbers, &switched) == dark,
          "switching modes does not read the last mode's frame as motion");

    image.fill(qRgb(80, 80, 80));
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 4; ++x) image.setPixelColor(x, y, Qt::red);
    const auto glass = screenFrame(lamps, image, LiveMode::StainedGlass);
    check(qRed(lampColor(glass, 0)) > 190 && qGreen(lampColor(glass, 0)) < 15
          && QColor(lampColor(glass, 1)).value() < 65 && glass.mid(6, 6) == glass.mid(18, 6),
          "stained glass sets a ruby accent against subdued neutral panes");
    const QColor accent(lampColor(screenFrame(lamps, image), 0));
    check(accent.red() > 4 * accent.green(), "screen sync lets a coloured detail lead a grey tile");
    image.fill(qRgb(150, 100, 100));
    const QColor muted(lampColor(screenFrame(lamps, image), 0));
    check(muted.hsvHue() < 10 && muted.hsvSaturation() > QColor(150, 100, 100).hsvSaturation() + 60
          && muted.value() >= 150, "screen sync saturates and brightens a muted colour");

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

    image.fill(Qt::red);
    MotionHistory curtain;
    check(screenFrame(lamps, image, LiveMode::SceneCurtain, &curtain) == "ff0000ff0000ff0000ff0000\n", "curtain opens on initial palette");
    image.fill(Qt::blue);
    check(screenFrame(lamps, image, LiveMode::SceneCurtain, &curtain) == "ff0000ff0000ff0000ff0000\n", "cut holds old palette before wipe");
    for (int i = 0; i < 5; ++i) tail = screenFrame(lamps, image, LiveMode::SceneCurtain, &curtain);
    check(tail.left(6) == "0000ff" && tail.mid(18, 6) == "ff0000", "the curtain crosses the keyboard in order");
    for (int i = 0; i < 14; ++i) tail = screenFrame(lamps, image, LiveMode::SceneCurtain, &curtain);
    check(tail == "0000ff0000ff0000ff0000ff\n", "curtain finishes on new palette");

    image.fill(Qt::white);
    check(QColor(lampColor(screenFrame(lamps, image, LiveMode::InkContour), 0)).value() < 35, "uniform screen has no ink edges");
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 32; ++x) image.setPixelColor(x, y, x % 2 ? Qt::white : Qt::black);
    const auto focus = screenFrame(lamps, image, LiveMode::DepthOfField);
    check(focus.mid(0, 6) > focus.mid(18, 6), "focus boosts detailed area");
    const auto shadow = screenFrame(lamps, image, LiveMode::ShadowTheatre);
    check(QColor(lampColor(shadow, 1)).value() < 60 && qRed(lampColor(shadow, 2)) > 240
          && qBlue(lampColor(shadow, 2)) < 70, "a plum silhouette borders a bright amber stage");
    const auto verticalInk = lampColor(screenFrame(lamps, image, LiveMode::InkContour), 0);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x) image.setPixelColor(x, y, y % 2 ? Qt::white : Qt::black);
    const auto horizontalInk = lampColor(screenFrame(lamps, image, LiveMode::InkContour), 0);
    check(qGreen(verticalInk) > 210 && qRed(verticalInk) < 25
          && qRed(horizontalInk) > 240 && qGreen(horizontalInk) < 55, "stroke orientation selects cyan or pink ink");
    for (int y = 0; y < 36; ++y) {
        for (int x = 0; x < 64; ++x) {
            const int gray = (x * x * 17 + y * y * 11 + x * y * 7) % 256;
            image.setPixel(x, y, qRgb(gray, gray, gray));
        }
    }
    MotionHistory pan;
    const auto restingPan = screenFrame(lamps, image, LiveMode::PanCompass, &pan);
    QImage shifted = image;
    for (int y = 0; y < 36; ++y)
        for (int x = 1; x < 64; ++x) shifted.setPixel(x, y, image.pixel(x - 1, y));
    const auto movingPan = screenFrame(lamps, shifted, LiveMode::PanCompass, &pan);
    check(pan.direction.x() > 0 && pan.strength > 0, "compass tracks rightward translation");

    check(qGreen(lampColor(movingPan, 0)) > 200 && qGreen(lampColor(movingPan, 1)) < 75,
          "a pan produces separated bright and dark bands on four zones");
    for (int i = 0; i < 60; ++i) tail = screenFrame(lamps, shifted, LiveMode::PanCompass, &pan);
    check(tail == restingPan, "directional bands settle when the image stops panning");

    const auto spill = screenFrame(keyboard, edgeImage, LiveMode::ScreenEdge);
    check(qRed(key(spill, 6, 0)) > 245 && qRed(key(spill, 6, 5)) < 130,
          "bottom-edge colours spill from the hinge and fade with keyboard depth");
    QImage bars(64, 36, QImage::Format_RGB32);
    bars.fill(qRgb(60, 8, 8));
    for (int y = 30; y < 36; ++y)
        for (int x = 0; x < 64; ++x) bars.setPixelColor(x, y, Qt::black);
    MotionHistory glow;
    const auto dimEdge = screenFrame(keyboard, bars, LiveMode::ScreenEdge, &glow);
    check(qRed(key(dimEdge, 6, 0)) > 140, "the active edge above a black bar lifts dim colours");
    bars.fill(Qt::blue);
    const auto crest = screenFrame(keyboard, bars, LiveMode::ScreenEdge, &glow);
    for (int i = 0; i < 8; ++i) tail = screenFrame(keyboard, bars, LiveMode::ScreenEdge, &glow);
    check(qRed(key(crest, 6, 0)) > 200 && qRed(key(crest, 6, 5)) < 100 && qRed(key(tail, 6, 5)) > 200,
          "a complementary pulse travels from hinge to space bar");
    for (int i = 0; i < 6; ++i) tail = screenFrame(keyboard, bars, LiveMode::ScreenEdge, &glow);
    check(!glow.edgeMoving && tail == screenFrame(keyboard, bars, LiveMode::ScreenEdge),
          "the edge pulse settles and stops requesting frames");
    bars.fill(qRgb(48, 8, 8));
    const auto cloth = screenFrame(keyboard, bars, LiveMode::SceneCurtain);
    check(qRed(key(cloth, 0, 0)) > 145 && qRed(key(cloth, 1, 0)) < 120,
          "dim fabric keeps bright ridges and dark folds");
    bars.fill(Qt::black);
    for (int y = 0; y < 36; ++y)
        for (int x = 32; x < 64; ++x) bars.setPixelColor(x, y, Qt::white);
    const auto silhouette = screenFrame(keyboard, bars, LiveMode::ShadowTheatre);
    check(qGreen(key(silhouette, 7, 2)) > 160 && qBlue(key(silhouette, 7, 2)) > 180
          && qRed(key(silhouette, 8, 2)) > 240 && qBlue(key(silhouette, 2, 2)) < 40,
          "a cool rim separates a dark silhouette from the warm light");

    MotionHistory focusPull;
    image.fill(Qt::gray);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 8; ++x) image.setPixelColor(x, y, x % 2 ? Qt::white : Qt::black);
    const auto near = screenFrame(keyboard, image, LiveMode::DepthOfField, &focusPull);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    image = image.flipped(Qt::Horizontal);
#else
    image = image.mirrored(true, false);
#endif
    const auto crossing = screenFrame(keyboard, image, LiveMode::DepthOfField, &focusPull);
    for (int i = 0; i < 16; ++i) tail = screenFrame(keyboard, image, LiveMode::DepthOfField, &focusPull);
    check(qGreen(key(near, 1, 1)) > 190 && qGreen(key(crossing, 6, 1)) > 190 && qGreen(key(tail, 14, 1)) > 190
          && qGreen(key(tail, 1, 1)) < 65, "focus pulls across the keys toward newly sharp texture");
    image.fill(Qt::gray);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 8; ++x) image.setPixelColor(x, y, x % 2 ? Qt::red : Qt::black);
    const auto redFocus = screenFrame(keyboard, image, LiveMode::DepthOfField);
    check(qRed(key(redFocus, 1, 1)) > 190 && qGreen(key(redFocus, 1, 1)) < 60,
          "the keys in focus show the colour of what is in focus");

    // A slow pan moves the picture by a fraction of a thumbnail pixel per frame.
    const auto panorama = [&](double shift) {
        for (int y = 0; y < 36; ++y)
            for (int x = 0; x < 64; ++x) {
                const double u = x - shift;
                const int gray = int(128 + 50 * std::sin(0.7 * u) + 40 * std::cos(0.9 * y + 0.3 * u));
                image.setPixel(x, y, qRgb(gray, gray, gray));
            }
        return image;
    };
    MotionHistory slowPan;
    screenFrame(lamps, panorama(0), LiveMode::PanCompass, &slowPan);
    screenFrame(lamps, panorama(0.4), LiveMode::PanCompass, &slowPan);
    check(slowPan.strength > 0.5 && slowPan.direction.x() > 0.95, "the compass follows a sub-pixel pan");
    MotionHistory object;
    for (int x = 0; x < 64; x += 2) {
        image.fill(Qt::black);
        for (int y = 16; y < 20; ++y)
            for (int dx = 0; dx < 4; ++dx) image.setPixelColor(std::min(63, x + dx), y, Qt::white);
        screenFrame(lamps, image, LiveMode::PanCompass, &object);
    }
    check(object.strength == 0, "a small object crossing a still picture is no pan");

    image.fill(Qt::black);
    for (int y = 13; y < 17; ++y)
        for (int x = 33; x < 37; ++x) image.setPixelColor(x, y, Qt::white);
    const auto spotlight = screenFrame(keyboard, image, LiveMode::ShadowTheatre);
    check(qRed(key(spotlight, 8, 2)) > 240 && QColor(key(spotlight, 3, 2)).value() < 60,
          "a small highlight in a dark scene steps onto the stage");

    image.fill(Qt::blue);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 32; ++x) image.setPixelColor(x, y, Qt::red);
    check(screenFrame(lamps, image, LiveMode::SceneCurtain) == "ff0000ff00000000ff0000ff\n",
          "each drape of the curtain keeps the colour of its side of the screen");

    // Rotate both strokes through the same angle, even when they sit on opposite ends of the keyboard.
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x) image.setPixelColor(x, y, (x < 32 ? x : y) % 2 ? Qt::white : Qt::black);
    for (const auto &layout : {lamps, keyboard}) {
        const int last = layout.lamps.size() - 1;
        const auto ink = screenFrame(layout, image, LiveMode::InkContour);
        const auto turned = screenFrame(layout, image, LiveMode::InkContour, nullptr, 0.25);
        const int separation = hueDistance(lampColor(ink, 0), lampColor(ink, last));
        check(separation > 90 && std::abs(separation - hueDistance(lampColor(turned, 0), lampColor(turned, last))) < 3
              && std::abs(hueDistance(lampColor(ink, 0), lampColor(turned, 0)) - 90) < 3,
              "palette rotation preserves the contrast between strokes on both layouts");
    }
    image.fill(Qt::black);
    for (int y = 0; y < 36; ++y) image.setPixelColor(1, y, Qt::white);
    const auto stroke = screenFrame(closeKeys, image, LiveMode::InkContour);
    check(qGreen(lampColor(stroke, 0)) > 200 && QColor(lampColor(stroke, 1)).value() < 35,
          "a thin contour lights only the nearby key within the same tile");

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
    // Hold the input fixed and sample one entire rotation, including its wrap point.
    image.fill(Qt::white);
    const auto verifyCycle = [](const auto &render) {
        const QColor first(lampColor(render(0.0), 0));
        for (int step = 1; step <= 12; ++step) {
            const QColor color(lampColor(render(step / 12.0), 0));
            const int expected = (first.hsvHue() + step * 30) % 360;
            const int error = std::abs(expected - color.hsvHue());
            check(std::min(error, 360 - error) <= 4 && color.saturation() > 140,
                  "a lamp traverses the full wheel on a steady input");
            check(color.value() == first.value(), "cycling maintains peak LED drive");
        }
    };
    verifyCycle([&](double turns) { return screenFrame(lamps, image, LiveMode::Screen, nullptr, turns); });
    check(hueDistance(lampColor(screenFrame(lamps, image, LiveMode::Screen, nullptr, 0), 0),
                      lampColor(screenFrame(lamps, image, LiveMode::Screen, nullptr, 0), 3)) > 120,
          "a uniform picture spans distinct colours across the keyboard");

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
