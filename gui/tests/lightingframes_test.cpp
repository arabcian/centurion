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

using namespace lighting;

static void check(bool ok, const char *what) {
    if (ok) return;
    std::cerr << what << '\n';
    std::exit(1);
}

static QRgb lampColor(const QByteArray &frame, int lamp) {
    return 0xff000000u | frame.mid(lamp * 6, 6).toUInt(nullptr, 16);
}

// A key an effect leaves dark is not black: it shows the dim backdrop at AmbientLevel, which the
// LED curve lifts to about a fifth of full drive.
static bool faint(QRgb color) {
    const int value = QColor(color).value();
    return value >= 40 && value <= 64;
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

// The playback data the caller hands over: 100 ms that end at sample `end` of a generated signal.
template <class Signal>
static QByteArray history(int end, Signal signal) {
    QByteArray pcm(AudioHistoryBytes, 0);
    const int count = AudioHistoryBytes / AudioSampleBytes;
    for (int i = 0; i < count; ++i) {
        const auto value = qint16(32767 * std::clamp<double>(signal(end - count + i), -1, 1));
        auto *sample = pcm.data() + AudioSampleBytes * i;
        qToLittleEndian<qint16>(value, sample);
        qToLittleEndian<qint16>(value, sample + sizeof(qint16));
    }
    return pcm;
}

static double sine(double frequency, int sample) {
    return std::sin(2 * std::numbers::pi * frequency * sample / AudioRate);
}

// LT-07: a major chord lights its own three notes and no other.
static void chordTests(const LampLayout &lamps) {
    for (int root : {60, 65, 67, 72, 77, 79, 84}) {
        AudioLevels levels;
        for (int frame = 1; frame <= 20; ++frame) {
            audioFrame(lamps, history(frame * 1600, [&](int i) {
                double sum = 0;
                for (int step : {0, 4, 7}) sum += 0.12 * sine(440 * std::pow(2, (root + step - 69) / 12.0), i);
                return sum;
            }), nullptr, &levels, LiveMode::ChordGarden);
        }
        for (int note = 0; note < 12; ++note) {
            const int step = (note - root % 12 + 12) % 12;
            const bool played = step == 0 || step == 4 || step == 7;
            check((levels.notes[note] > 0.3 * levels.noteReference) == played, "chord garden lights the notes that sound");
        }
    }
}

// LT-08: a 4 ms click is seen wherever it falls between two frames.
static void clickTests(const LampLayout &lamps) {
    for (int phase = 0; phase < 1600; phase += 50) {
        AudioLevels levels;
        levels.fresh = 1600;
        double loudest = 0;
        for (int frame = 1; frame < 16; ++frame) {
            audioFrame(lamps, history(frame * 1600, [&](int i) {
                const int at = i - 8000 - phase;
                return at >= 0 && at < 192 ? 0.8 * sine(3000, at) : 0;
            }), nullptr, &levels);
            loudest = std::max(loudest, *std::max_element(levels.bands.begin(), levels.bands.end()));
        }
        check(loudest > 0.3, "a click between two frames is not missed");
    }
}

// LT-11: kicks over a steady bass line are found at every tempo, and the beat length is measured from them.
static void beatTests(const LampLayout &lamps) {
    for (int tempo : {90, 120, 150, 174}) {
        const double beat = 60.0 * AudioRate / tempo;
        AudioLevels levels;
        levels.fresh = 1600;
        levels.seconds = 1600.0 / AudioRate;
        int hits = 0;
        constexpr int seconds = 12;
        for (int frame = 1; frame <= seconds * 30; ++frame) {
            audioFrame(lamps, history(frame * 1600, [&](int i) {
                if (i < 0) return 0.0;
                const double since = std::fmod(i, beat) / AudioRate;
                return 0.6 * std::exp(-since * 18) * std::sin(2 * std::numbers::pi * 50 * since) + 0.15 * sine(65.4, i);
            }), nullptr, &levels, LiveMode::Pendulum);
            hits += levels.hit;
        }
        const int beats = seconds * tempo / 60;
        check(hits >= 0.95 * beats && hits <= beats + 1, "every kick over a bass line is found once");
        check(std::abs(levels.period * EffectTick * tempo / 60 - 1) < 0.03, "the beat length follows the tempo");
    }
}

// T-02: where a loud 55 Hz bass line cancels kicks, or hats play eighths, the beat goes on at the right tempo; it ends
// three beats after the music does.
static void beatGridTests(const LampLayout &lamps) {
    for (const bool hats : {false, true}) {
        for (int tempo : {90, 120, 128, 140, 160, 174}) {
            const double beat = 60.0 * AudioRate / tempo;
            constexpr int seconds = 12;
            unsigned noise = 1;
            QVector<double> hiss(seconds * AudioRate);
            for (double &value : hiss) {
                noise = noise * 1664525 + 1013904223;
                value = (noise >> 16) / 32768.0 - 1;
            }
            AudioLevels levels;
            levels.fresh = 1600;
            levels.seconds = 1600.0 / AudioRate;
            int beats = 0, late = 0;
            double latest = -1;
            for (int frame = 1; frame <= (seconds + 4) * 30; ++frame) {
                audioFrame(lamps, history(frame * 1600, [&](int i) {
                    if (i < 0 || i >= seconds * AudioRate) return 0.0;
                    const double since = std::fmod(i, beat) / AudioRate, t = i / double(AudioRate);
                    const double kick = 0.6 * std::exp(-since * 18) * std::sin(2 * std::numbers::pi * 50 * since);
                    if (hats) return kick + 0.15 * std::exp(-std::fmod(i, beat / 2) / AudioRate * 60) * hiss[i] + 0.12 * sine(49, i);
                    return kick + 0.25 * sine(55, i) * (0.8 + 0.2 * std::sin(2 * std::numbers::pi * 3 * t));
                }), nullptr, &levels, LiveMode::Pendulum);
                if (!levels.beat) continue;
                const double at = frame * 1600.0;
                if (at > (seconds + 0.2) * AudioRate) {
                    ++late;
                } else if (at > 3 * AudioRate) {
                    ++beats;
                    check(latest < 0 || std::abs((at - latest) / beat - 1) < 0.35, "the beat neither stumbles nor doubles");
                    latest = at;
                }
            }
            check(std::abs(beats - (seconds - 3) * tempo / 60.0) <= 2, "missing kicks are filled in");
            check(std::abs(levels.period * EffectTick * tempo / 60 - 1) < 0.03, "neither half nor double the tempo is measured");
            check(late <= 3 && levels.confidence == 0, "the beat ends soon after the music");
        }
    }
}

// 120 BPM kicks, with a chord under them where a test needs music between the beats.
static double beatSong(int i, bool chord = true) {
    if (i < 0) return 0;
    const double since = std::fmod(i, AudioRate / 2.0) / AudioRate;
    return 0.6 * std::exp(-since * 18) * std::sin(2 * std::numbers::pi * 50 * since)
        + (chord ? 0.05 * (sine(330, i) + sine(1200, i)) : 0);
}

// Runs an effect over the beat song at 30 frames/s and hands every frame after the first three seconds to `look`.
template <class Look>
static void playBeat(const LampLayout &layout, LiveMode mode, Look look, int seconds = 9) {
    AudioLevels levels;
    levels.fresh = 1600;
    levels.seconds = 1600.0 / AudioRate;
    for (int frame = 1; frame <= seconds * 30; ++frame) {
        const auto shown = audioFrame(layout, history(frame * 1600, [](int i) { return beatSong(i); }), nullptr, &levels, mode);
        if (frame > 90) look(shown, levels, frame * 1600.0 / AudioRate);
    }
}

// E-08: the pendulum turns on the beat and never goes out.
static void pendulumTests(const LampLayout &board, const LampLayout &zones) {
    for (const auto &layout : {board, zones}) {
        double last = -2, before = -2;
        int turns = 0;
        playBeat(layout, LiveMode::Pendulum, [&](const QByteArray &frame, const AudioLevels &state, double at) {
            int brightest = 0;
            for (int lamp = 0; lamp < std::min<int>(layout.lamps.size(), 102); ++lamp)
                brightest = std::max(brightest, QColor(lampColor(frame, lamp)).value());
            check(brightest > 90, "the pendulum is visible in every frame");
            const double end = std::cos(std::numbers::pi * state.swing);
            if (before > -2 && std::abs(last) > std::abs(before) && std::abs(last) >= std::abs(end) && std::abs(last) > 0.9) {
                ++turns;
                const double turned = std::fmod(at - 1.0 / 30, 0.5);
                check(std::min(turned, 0.5 - turned) <= 0.05, "the pendulum turns within 50 ms of the beat");
            }
            before = last;
            last = end;
        });
        check(turns >= 10, "the pendulum turns on every beat");
    }
}

// E-07: the needle goes round once in a measure (2 s at 120 BPM), and the record shows between the beats.
static void vinylTests(const LampLayout &board) {
    double first = -1, last = 0, turns = 0;
    playBeat(board, LiveMode::VinylGroove, [&](const QByteArray &frame, const AudioLevels &state, double at) {
        const double head = state.swing / 4;
        if (first < 0) first = at;
        else turns += head - last - std::floor(head - last);
        last = head;
        int visible = 0;
        for (int lamp = 0; lamp < 102; ++lamp) visible += lit(lampColor(frame, lamp));
        check(visible >= 95, "the record is visible in every frame");
        // The rim: one bright spot on the strips, wherever it is.
        int spot = 0;
        for (int lamp = 102; lamp < 300; ++lamp) spot = std::max(spot, QColor(lampColor(frame, lamp)).value());
        check(spot > 150, "the needle's light travels along the strips");
    });
    check(std::abs(turns / (6.0 - 1.0 / 30) * 2 - 1) < 0.05, "the needle takes two seconds for a turn at 120 BPM");
}

// E-06: a kick alone travels with three echoes behind it; a kick and a snare throw white sparks where they meet.
static void echoTests() {
    LampLayout row;
    for (int i = 0; i <= 200; ++i) row.lamps.append({i / 200.0, 0.5});
    const auto play = [&](bool snare, int frames) {
        AudioLevels levels;
        levels.fresh = 1600;
        levels.seconds = 1.0 / 30;
        QByteArray frame;
        for (int i = 1; i <= frames; ++i) {
            frame = audioFrame(row, history(i * 1600, [&](int at) {
                if (at < 0) return 0.0;
                const double t = at / double(AudioRate);
                return 0.6 * std::exp(-t * 18) * std::sin(2 * std::numbers::pi * 50 * t)
                    + (snare ? 0.4 * std::exp(-t * 22) * (sine(1500, at) + sine(2300, at)) / 2 : 0);
            }), nullptr, &levels, LiveMode::CrossEcho);
        }
        return frame;
    };
    const auto kick = play(false, 14);  // the front is at about 0.95 by now
    QVector<int> red;
    for (int i = 0; i <= 200; ++i) red << qRed(lampColor(kick, i));
    QVector<double> peaks;
    for (int i = 5; i < 196; ++i)
        if (red[i] > 60 && red[i] == *std::max_element(red.begin() + i - 5, red.begin() + i + 6) && red[i] > red[i - 5] + 8
            && (peaks.isEmpty() || i / 200.0 - peaks.last() > 0.05)) peaks << i / 200.0;
    check(peaks.size() >= 4, "a kick shows with three separate echoes");
    for (qsizetype i = peaks.size() - 3; i < peaks.size(); ++i)
        check(std::abs(peaks[i] - peaks[i - 1] - 0.16) < 0.04, "the echoes follow each other evenly");
    const auto meeting = play(true, 8);
    int white = 0;
    double at = 0;
    for (int i = 0; i <= 200; ++i)
        if (const QColor c(lampColor(meeting, i)); std::min({c.red(), c.green(), c.blue()}) > white)
            white = std::min({c.red(), c.green(), c.blue()}), at = i / 200.0;
    check(white > 150 && std::abs(at - 0.5) < 0.12, "a kick and a snare flash white where they meet");
}

// The largest mean change of brightness (0..1) between two frames.
static double meanStep(const QByteArray &from, const QByteArray &to) {
    double sum = 0;
    const int lamps = to.size() / 6;
    for (int lamp = 0; lamp < lamps; ++lamp)
        sum += std::abs(QColor(lampColor(to, lamp)).value() - QColor(lampColor(from, lamp)).value()) / 255.0;
    return sum / lamps;
}

// E-05: a sudden loud sound on the left opens the left wing without a jump; it swings past its rest and the right stays dark.
static void wingTests(const LampLayout &board) {
    QByteArray pcm(AudioBlockBytes, '\0');
    tone(pcm, 4, 28000);
    for (int i = 0; i < AudioSamples; ++i) qToLittleEndian<qint16>(0, pcm.data() + i * AudioSampleBytes + sizeof(qint16));
    AudioLevels levels;
    levels.seconds = 1.0 / 30;
    QByteArray last = audioFrame(board, QByteArray(AudioBlockBytes, '\0'), nullptr, &levels, LiveMode::StereoWings);
    double widest = 0;
    for (int i = 0; i < 45; ++i) {
        const auto frame = audioFrame(board, pcm, nullptr, &levels, LiveMode::StereoWings);
        check(meanStep(last, frame) <= 0.25, "a wing opens without a jump");
        for (int lamp = 0; lamp < 300; ++lamp)
            if (board.place(lamp).x() > 0.51) check(faint(lampColor(frame, lamp)), "the silent side stays dark");
        widest = std::max(widest, levels.wing[0]);
        last = frame;
    }
    check(widest > 1.05 * levels.wing[0] && std::abs(levels.wing[0] - levels.stereo[0]) < 0.02, "the wing sways and comes to rest");
}

// E-13: a cut does not flash the keyboard, heat rises, and a still screen keeps breathing coals.
static void emberTests(const LampLayout &board) {
    MotionHistory state;
    state.seconds = 1.0 / 30;
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(Qt::black);
    auto last = screenFrame(board, image, LiveMode::MotionEmbers, &state);
    image.fill(QColor(220, 200, 160));
    for (int i = 0; i < 20; ++i) {
        const auto frame = screenFrame(board, image, LiveMode::MotionEmbers, &state);
        check(meanStep(last, frame) <= 0.25, "a scene cut does not flash the whole keyboard");
        last = frame;
    }
    for (int i = 0; i < 90; ++i) screenFrame(board, image, LiveMode::MotionEmbers, &state);
    for (int i = 0; i < 300; ++i) {
        const auto frame = screenFrame(board, image, LiveMode::MotionEmbers, &state);
        int coals = 0;
        for (int lamp = 0; lamp < 102; ++lamp) coals += lit(lampColor(frame, lamp));
        check(coals >= 6 && coals <= 10, "six to ten coals breathe on a still screen");
        check(lit(lampColor(frame, 150)), "the rear strip keeps a warm glow");
    }
    // A spot flickers in the fourth of six rows for a moment; its heat is felt two rows up later.
    double upper = 0, lower = 0;
    for (int i = 0; i < 40; ++i) {
        for (int y = 19; y < 23; ++y)
            for (int x = 29; x < 35; ++x) image.setPixelColor(x, y, i % 2 && i < 30 ? Qt::black : Qt::white);
        screenFrame(board, image, LiveMode::MotionEmbers, &state);
        upper = std::max(upper, state.heat[2 * 16 + 8]);
        lower = std::max(lower, state.heat[4 * 16 + 8]);
    }
    check(upper > 0.1 && upper > 5 * lower, "heat rises from where something moved");
}

// E-15: the compass rests in the picture's colours, points where the picture goes and glides to a stop.
static void compassTests(const LampLayout &board) {
    QImage image(64, 36, QImage::Format_RGB32);
    const auto view = [&](double dx, double dy) {
        for (int y = 0; y < 36; ++y)
            for (int x = 0; x < 64; ++x) {
                const double u = x - dx, v = y - dy;
                const int level = int(128 + 45 * std::sin(0.5 * u + 0.2 * v) + 45 * std::cos(0.6 * v - 0.25 * u));
                image.setPixel(x, y, qRgb(level, level * 3 / 4, level / 2));
            }
        return image;
    };
    MotionHistory still;
    const auto resting = screenFrame(board, view(0, 0), LiveMode::PanCompass, &still);
    int dark = 0;
    for (int lamp = 0; lamp < 319; ++lamp) dark += QColor(lampColor(resting, lamp)).valueF() < 0.3;
    check(dark < 0.3 * 319, "without a pan the keys rest in the colours of the picture");
    check(screenFrame(board, view(0, 0), LiveMode::PanCompass, nullptr, 0.4) == resting, "the compass colours are never rotated");
    for (int degrees = 0; degrees < 360; degrees += 45) {
        const double angle = degrees * std::numbers::pi / 180;
        MotionHistory state;
        state.seconds = 1.0 / 30;
        QByteArray frame;
        for (int i = 0; i < 12; ++i) frame = screenFrame(board, view(0.7 * i * std::cos(angle), 0.7 * i * std::sin(angle)), LiveMode::PanCompass, &state);
        const double off = std::remainder(std::atan2(state.direction.y(), state.direction.x()) - angle, 2 * std::numbers::pi);
        check(state.strength > 0.5 && std::abs(off) < 15 * std::numbers::pi / 180, "the compass finds the direction of a pan");
        double needle = 0, weight = 0;
        for (int lamp : rearStripLamps(board)) {
            const double light = std::pow(QColor(lampColor(frame, lamp)).valueF(), 8);
            needle += light * (board.place(lamp).x() - 0.5);
            weight += light;
        }
        check(std::abs(needle / weight - 0.45 * std::cos(angle)) < 0.12, "the needle on the rear strip points along the pan");
        view(0, 0);
        const auto stop = image.copy();
        screenFrame(board, stop, LiveMode::PanCompass, &state);
        int frames = 0;
        while (state.strength > 0 && frames < 60) screenFrame(board, stop, LiveMode::PanCompass, &state), ++frames;
        check(frames >= 20 && frames <= 37, "the bands glide to a stop in about a second");
    }
}

// T-08, E-11: small changes arrive softly, noise does not show, a new shot is there at once and the drawing goes to rest.
static void screenSyncTests(const LampLayout &board) {
    MotionHistory state;
    state.seconds = 1.0 / 30;
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(QColor(150, 60, 40));
    const auto before = screenFrame(board, image, LiveMode::Screen, &state);
    image.fill(QColor(150, 90, 40));
    const auto soft = screenFrame(board, image, LiveMode::Screen, &state);
    const auto there = screenFrame(board, image, LiveMode::Screen);
    check(soft != before && soft != there && state.moving, "a small change of colour is followed softly");
    for (int i = 0; i < 40; ++i) screenFrame(board, image, LiveMode::Screen, &state);
    check(!state.moving, "the drawing rests once the colour has arrived");
    unsigned noise = 1;
    QByteArray last;
    for (int i = 0; i < 60; ++i) {
        for (int y = 0; y < 36; ++y)
            for (int x = 0; x < 64; ++x) {
                noise = noise * 1664525 + 1013904223;
                const int off = int((noise >> 16) % 5) - 2;
                image.setPixel(x, y, qRgb(150 + off, 90 + off, 40 + off));
            }
        const auto frame = screenFrame(board, image, LiveMode::Screen, &state);
        check(last.isEmpty() || meanStep(last, frame) < 0.01, "noise on a still picture does not show");
        last = frame;
    }
    image.fill(Qt::blue);
    check(screenFrame(board, image, LiveMode::Screen, &state) == screenFrame(board, image, LiveMode::Screen), "a new shot is shown at once");
}

// T-06, T-07: effects fade into each other, and the whole keyboard neither flashes in one frame nor too often.
static void easeTests() {
    constexpr int lamps = 100;
    const auto solid = [](const char *color, int count = 100) {
        return QByteArray(color).repeated(count) + QByteArray("000000").repeated(lamps - count) + '\n';
    };
    const auto level = [](const FrameHistory &history) {
        double sum = 0;
        for (QRgb color : history.shown) sum += QColor(color).valueF() / lamps;
        return sum;
    };
    FrameHistory history;
    auto frame = solid("ff0000");
    easeFrame(frame, history, 0.033);
    check(frame == solid("ff0000") && !history.moving, "the first frame passes");
    beginFade(history);
    double red = 255;
    int frames = 0;
    do {
        frame = solid("0000ff");
        easeFrame(frame, history, 0.033);
        const double now = qRed(lampColor(frame, 0));
        check(now < red && red - now < 32, "the next effect fades in evenly");
        red = now;
        ++frames;
    } while (history.moving && frames < 20);
    check(frames == 10 && frame == solid("0000ff"), "the fade takes 0.3 s and ends on the new effect");

    // A cut from black to white: spread over four frames. A few lamps may jump.
    history = {};
    for (const auto &[color, count] : {std::pair{"000000", lamps}, std::pair{"ffffff", 20}}) {
        frame = solid(color, count);
        easeFrame(frame, history, 0.033);
        check(frame == solid(color, count), "light in a small part of the keyboard passes unchanged");
    }
    history = {};
    frame = solid("000000");
    easeFrame(frame, history, 0.033);
    for (int i = 1; i <= 4; ++i) {
        const double before = level(history);
        frame = solid("ffffff");
        easeFrame(frame, history, 0.033);
        check(level(history) - before <= 0.2501, "one frame raises the mean brightness by a quarter at most");
    }
    for (int i = 0; i < 3 && history.moving; ++i) frame = solid("ffffff"), easeFrame(frame, history, 0.033);
    check(frame == solid("ffffff") && !history.moving, "the flash arrives");

    // Ten flashes a second for three seconds: at most three get through in any second.
    history = {};
    QVector<double> rises;
    double low = 0, high = 0;
    bool up = false;
    for (int i = 0; i < 90; ++i) {
        frame = solid(i % 3 ? "ffffff" : "000000");
        easeFrame(frame, history, 1.0 / 30);
        const double now = level(history);
        if (up) {
            high = std::max(high, now);
            if (now < high - 0.25) up = false, low = now;
        } else {
            low = std::min(low, now);
            if (now >= low + 0.25) up = true, high = now, rises << i / 30.0;
        }
    }
    for (qsizetype i = 3; i < rises.size(); ++i) check(rises[i] - rises[i - 3] > 0.99, "at most three flashes in a second");
    check(rises.size() >= 6, "flashes are spread, not swallowed");
}

// E-01: a cap falls faster and faster, lands within a second and never mixes with the bar under it.
static void capTests(const LampLayout &board) {
    QByteArray pcm(AudioBlockBytes, '\0');
    tone(pcm, 128, 28000);
    AudioLevels levels;
    levels.seconds = 1.0 / 30;
    const auto full = audioFrame(board, pcm, nullptr, &levels);
    int top = -1, below = -1;
    for (int lamp = 0; lamp < 102; ++lamp) {
        if (int(board.place(lamp).x() * AudioBands) != 13) continue;
        const double y = board.place(lamp).y();
        if (top < 0 || y < board.place(top).y()) top = lamp;
        if (y > 0.35 && (below < 0 || y < board.place(below).y())) below = lamp;
    }
    const QColor cap(lampColor(full, top)), bar(lampColor(full, below));
    check(std::max({std::abs(cap.red() - bar.red()), std::abs(cap.green() - bar.green()), std::abs(cap.blue() - bar.blue())}) >= 60,
          "the cap keeps its own colour over the bar");
    double last = levels.peaks[13], step = 0;
    int frames = 0;
    while (levels.peaks[13] > 0 && frames < 60) {
        audioFrame(board, QByteArray(AudioBlockBytes, '\0'), nullptr, &levels);
        if (levels.peaks[13] > levels.bands[13] + 0.02) {
            check(last - levels.peaks[13] >= step - 1e-9, "the cap accelerates");
            step = last - levels.peaks[13];
        }
        if (levels.peaks[13] < 0.05) break;
        last = levels.peaks[13];
        ++frames;
    }
    check(frames >= 15 && frames <= 30, "the cap lands within a second");
}

// E-02: a kick's ring leaves the centre with darkness around it and flashes the strips when it arrives.
static void bloomTests(const LampLayout &board) {
    AudioLevels levels;
    levels.fresh = 1600;
    levels.seconds = 1.0 / 30;
    bool flashed = false;
    for (int frame = 1; frame <= 24; ++frame) {
        const auto shown = audioFrame(board, history(frame * 1600, [](int i) { return i < 0 ? 0 : 0.7 * std::exp(-i / 2000.0) * sine(55, i); }),
                                      nullptr, &levels, LiveMode::BassBloom);
        int dark = 0, bright = -1;
        for (int lamp = 0; lamp < 102; ++lamp) {
            dark += !lit(lampColor(shown, lamp));
            if (bright < 0 || QColor(lampColor(shown, lamp)).value() > QColor(lampColor(shown, bright)).value()) bright = lamp;
        }
        if (frame == 10) {
            check(std::abs(board.place(bright).x() - 0.5) > 0.15, "the ring has left the centre after 0.3 s");
            check(dark >= 21, "dark keys lie between the rings");
        }
        flashed |= lit(lampColor(shown, 102)) && frame >= 18;
        check(frame >= 18 || !lit(lampColor(shown, 102)), "the strips wait for the ring");
    }
    check(flashed, "the ring flashes the strips");
}

// E-03: a kick turns the spiral on instead of making it jump.
static void spiralTests(const LampLayout &board) {
    double spin = 0, sway = 0, fastest = 0, slowest = 1;
    playBeat(board, LiveMode::SpiralRainbow, [&](const QByteArray &, const AudioLevels &levels, double time) {
        if (time > 3.1) {
            const double turn = levels.spin - spin + (levels.spin < spin);
            check(turn + 0.55 * 0.4 * std::abs(levels.sway - sway) <= 0.05, "the spiral never jumps");
            fastest = std::max(fastest, turn);
            slowest = std::min(slowest, turn);
        }
        spin = levels.spin;
        sway = levels.sway;
    });
    check(slowest > 0 && fastest > 1.5 * slowest, "beats push the spiral on");
}

// E-04: the threads are woven: a row between two of them changes colour at least four times.
static void loomTests() {
    LampLayout row;
    for (int x = 0; x < 64; ++x) row.lamps.append({(x + 0.5) / 64, 0.39});
    AudioLevels levels;
    levels.history.fill({0.8, 0.8, 0.8, 0.0});
    const auto shown = audioFrame(row, QByteArray(AudioBlockBytes, '\0'), nullptr, &levels, LiveMode::SoundLoom);
    int crossings = 0;
    for (int lamp = 8; lamp < 64; ++lamp) crossings += hueDistance(lampColor(shown, lamp), lampColor(shown, lamp - 1)) > 60;
    check(crossings >= 4, "the threads cross");
}

// E-09: a stem's height follows its note, and the strips show the root of the chord.
static void gardenTests(const LampLayout &board) {
    AudioLevels levels;
    levels.seconds = 0;
    levels.noteReference = 1;
    levels.notes[0] = 0.3;
    const auto stem = audioFrame(board, QByteArray(AudioBlockBytes, '\0'), nullptr, &levels, LiveMode::ChordGarden);
    for (int lamp = 0; lamp < 102; ++lamp) {
        const auto at = board.place(lamp);
        if (at.x() < 0.07 && at.y() < 0.3) check(!lit(lampColor(stem, lamp)), "a quiet note's stem stays below the middle");
        if (at.x() < 0.07 && at.y() > 0.7) check(lit(lampColor(stem, lamp)), "a quiet note has a stem");
    }
    for (const auto &[root, name] : {std::pair{0, "C"}, std::pair{5, "F"}, std::pair{7, "G"}}) {
        AudioLevels song;
        song.fresh = 1600;
        song.seconds = 1.0 / 30;
        const double base = 261.63 * std::pow(2, root / 12.0);
        for (int i = 1; i <= 60; ++i)
            audioFrame(board, history(i * 1600, [&](int at) { return 0.2 * (sine(base, at) + sine(base * 1.26, at) + sine(base * 1.4983, at)); }),
                       nullptr, &song, LiveMode::ChordGarden);
        check(song.root == root && song.chord > 0.9, name);
    }
}

// E-10: 120 beats per minute with a snare on 2 and 4 lands on the right rows and steps, and turns gold.
static void weaveTests(const LampLayout &board) {
    AudioLevels levels;
    levels.fresh = 1600;
    levels.seconds = 1.0 / 30;
    const auto song = [](int i) {
        if (i < 0) return 0.0;
        const int beat = i / (AudioRate / 2), since = i % (AudioRate / 2);
        return 0.6 * std::exp(-since / 2600.0) * sine(50, since) + (beat % 2 ? 0.2 * std::exp(-since / 3000.0) * sine(1800, since) : 0);
    };
    QByteArray shown;
    for (int frame = 1; frame <= 12 * 30; ++frame)
        shown = audioFrame(board, history(frame * 1600, song), nullptr, &levels, LiveMode::RhythmWeave);
    const auto recent = [&](int row, int index) { return levels.clock - levels.steps[row][index].at < 45; };
    int snares = 0;
    for (int index = 0; index < 16; ++index) {
        check(recent(0, index) == (index % 4 == 0), "kicks sit on the four beats");
        if (recent(1, index)) check(index % 4 == 0, "snares sit on beats"), ++snares;
    }
    check(snares == 2 && (recent(1, 0) == recent(1, 8)) && (recent(1, 4) == recent(1, 12)), "the snare plays every second beat");
    check(levels.steps[0][0].repeats >= 4, "a repeated step is counted");
}

static int colorGap(QRgb a, QRgb b) {
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
}

// E-12: a change in one column spreads to its neighbours as an arc.
static void edgeWaveTests(const LampLayout &board) {
    LampLayout grid;
    for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 16; ++x) grid.lamps.append({(x + 0.5) / 16, y / 5.0});
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(Qt::red);
    for (const auto &layout : {grid, board}) {
        MotionHistory edge;
        edge.seconds = 1.0 / 30;
        const auto still = frameColors(screenFrame(layout, image, LiveMode::ScreenEdge, &edge));
        QImage changed = image;
        for (int y = 0; y < 36; ++y)
            for (int x = 32; x < 36; ++x) changed.setPixelColor(x, y, Qt::blue);
        std::array<int, 16> arrival{};
        for (int frame = 1; frame < 30; ++frame) {
            const auto now = frameColors(screenFrame(layout, changed, LiveMode::ScreenEdge, &edge));
            if (layout.lamps.size() != grid.lamps.size()) continue;
            for (int x = 0; x < 16; ++x)
                if (!arrival[x] && colorGap(now[16 + x], still[16 + x]) > 60) arrival[x] = frame;
        }
        if (layout.lamps.size() == grid.lamps.size())
            check(arrival[8] && arrival[10] > arrival[8] && arrival[6] > arrival[8] && !arrival[12] && !arrival[4], "the wave's front is an arc");
        check(!edge.edgeMoving, "the wave ends");
    }
}

// E-14: lead lines on 15-30 % of the keys, soft colour changes and a sunbeam on a still picture.
static void glassTests(const LampLayout &board) {
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(Qt::red);
    MotionHistory glass;
    glass.seconds = 1.0 / 30;
    const auto first = frameColors(screenFrame(board, image, LiveMode::StainedGlass, &glass));
    int brightest = 0, lead = 0;
    for (int lamp = 0; lamp < 102; ++lamp) brightest = std::max(brightest, qRed(first[lamp]));
    for (int lamp = 0; lamp < 102; ++lamp) {
        lead += qRed(first[lamp]) < 0.85 * brightest;
        check(qRed(first[lamp]) >= 64, "the letters on lead keys stay readable");
    }
    check(lead >= 15 && lead <= 31, "the lead takes 15-30 % of the keys");
    check(glass.moving, "a still window keeps drawing for the sunbeam");
    double change = 0;
    const auto still = screenFrame(board, image, LiveMode::StainedGlass, &glass);
    auto before = still;
    for (int frame = 0; frame < 12 * 30; ++frame) {
        const auto now = screenFrame(board, image, LiveMode::StainedGlass, &glass);
        check(meanStep(before, now) <= 0.02, "the sunbeam moves softly");
        change = std::max(change, meanStep(still, now));
        before = now;
    }
    check(change > 0.01, "the sunbeam crosses the window");
    image.fill(Qt::blue);
    QVector<QRgb> last;
    const auto start = frameColors(screenFrame(board, image, LiveMode::StainedGlass, &glass));
    check(qRed(start[50]) > 90, "a pane does not change its colour at once");
    for (int frame = 0; frame < 9; ++frame) last = frameColors(screenFrame(board, image, LiveMode::StainedGlass, &glass));
    check(qBlue(last[50]) > 3 * qRed(last[50]), "a pane has its new colour after 0.3 s");
}

// E-16: on a still picture the drapes sway, softly.
static void curtainTests(const LampLayout &board) {
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(qRgb(40, 110, 200));
    MotionHistory curtain;
    curtain.seconds = 1.0 / 30;
    auto last = screenFrame(board, image, LiveMode::SceneCurtain, &curtain);
    const auto first = last;
    double most = 0;
    for (int frame = 0; frame < 13 * 30; ++frame) {
        const auto now = screenFrame(board, image, LiveMode::SceneCurtain, &curtain);
        check(meanStep(last, now) <= 0.02, "the drapes sway softly");
        most = std::max(most, meanStep(first, now));
        last = now;
    }
    check(most > 0.05, "the drapes sway on a still picture");
}

// E-17: an edge that moves on leaves drying ink behind, and a still picture stands still.
static void inkTests(const LampLayout &board) {
    const auto picture = [](int edge) {
        QImage image(64, 36, QImage::Format_RGB32);
        image.fill(qRgb(60, 70, 90));
        for (int y = 0; y < 36; ++y)
            for (int x = edge; x < 64; ++x) image.setPixel(x, y, qRgb(230, 220, 200));
        return image;
    };
    MotionHistory ink;
    ink.seconds = 1.0 / 30;
    screenFrame(board, picture(20), LiveMode::InkContour, &ink);
    const auto still = screenFrame(board, picture(20), LiveMode::InkContour, &ink);
    check(!ink.moving && still == screenFrame(board, picture(20), LiveMode::InkContour, &ink), "a still edge does not flicker");
    int dark = 0;
    for (QRgb color : frameColors(still)) dark += QColor(color).value() < 77;
    check(dark < 0.6 * board.lamps.size(), "most lamps are lit");
    const auto wet = screenFrame(board, picture(44), LiveMode::InkContour, &ink);
    int traces = 0;
    for (int lamp = 0; lamp < 102; ++lamp) traces += std::abs(board.place(lamp).x() * 63 - 20) < 2 && qGreen(lampColor(wet, lamp)) > 150;
    check(traces >= 3 && ink.moving, "the old edge is still wet");
    QByteArray dry;
    for (int frame = 0; frame < 75; ++frame) dry = screenFrame(board, picture(44), LiveMode::InkContour, &ink);
    MotionHistory fresh;
    check(!ink.moving && meanStep(dry, screenFrame(board, picture(44), LiveMode::InkContour, &fresh)) < 0.004, "the ink dries");
}

// N-01: it rains on a still picture too, the same way every time; four zones flash in turn.
static void rainTests(const LampLayout &board, const LampLayout &zones) {
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(qRgb(30, 90, 160));
    const auto run = [&](const LampLayout &layout, int frames) {
        MotionHistory rain;
        rain.seconds = 1.0 / 30;
        QVector<QByteArray> shown;
        for (int i = 0; i < frames; ++i) shown << screenFrame(layout, image, LiveMode::RainGlass, &rain);
        check(rain.moving, "the rain keeps falling");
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

// E-18: the rim light of a slowly moving silhouette glides, and comes to rest with it.
static void rimTests(const LampLayout &board) {
    const auto picture = [](int edge) {
        QImage image(64, 36, QImage::Format_RGB32);
        image.fill(Qt::black);
        for (int y = 0; y < 36; ++y)
            for (int x = edge; x < 64; ++x) image.setPixelColor(x, y, Qt::white);
        return image;
    };
    MotionHistory stage;
    stage.seconds = 1.0 / 30;
    screenFrame(board, picture(20), LiveMode::ShadowTheatre, &stage);
    check(!stage.moving, "a still stage stands still");
    auto last = stage.rims;
    for (int frame = 0; frame < 60; ++frame) {
        screenFrame(board, picture(20 + frame / 4), LiveMode::ShadowTheatre, &stage);
        for (int lamp = 0; lamp < 102; ++lamp) check(std::abs(stage.rims[lamp] - last[lamp]) < 0.45, "the rim light does not jump");
        last = stage.rims;
    }
    for (int frame = 0; frame < 40; ++frame) screenFrame(board, picture(34), LiveMode::ShadowTheatre, &stage);
    check(!stage.moving, "the rim light arrives");
}

// E-19: the focus overshoots once and a ring runs out from it once; even texture keeps it in place.
static void focusTests(const LampLayout &board) {
    const auto picture = [](int left) {
        QImage image(64, 36, QImage::Format_RGB32);
        image.fill(Qt::gray);
        for (int y = 12; y < 24; ++y)
            for (int x = left; x < left + 8; ++x) image.setPixelColor(x, y, x % 2 ? Qt::white : Qt::black);
        return image;
    };
    MotionHistory lens;
    lens.seconds = 1.0 / 30;
    screenFrame(board, picture(8), LiveMode::DepthOfField, &lens);
    double furthest = 0;
    int rings = 0;
    for (int frame = 0; frame < 45; ++frame) {
        const double before = lens.refocus;
        screenFrame(board, picture(48), LiveMode::DepthOfField, &lens);
        rings += lens.refocus < before;
        furthest = std::max(furthest, lens.focus->x());
        if (frame == 15) check(std::abs(lens.focus->x() - lens.focusTarget.x()) < 0.03, "the focus arrives within half a second");
    }
    const double way = lens.focusTarget.x() - 0.15;
    check(rings == 1, "one ring per new focus");
    check(furthest > lens.focusTarget.x() + 0.002 && furthest < lens.focusTarget.x() + 0.12 * way, "the focus overshoots a little");
    QImage even(64, 36, QImage::Format_RGB32);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x) even.setPixelColor(x, y, (x + y) % 2 ? Qt::white : Qt::black);
    MotionHistory calm;
    screenFrame(board, even, LiveMode::DepthOfField, &calm);
    const auto place = *calm.focus;
    for (int frame = 0; frame < 30; ++frame) screenFrame(board, even, LiveMode::DepthOfField, &calm);
    check(*calm.focus == place && calm.refocus > 1, "even texture does not move the focus");
}

// LT-12: colours arrive, a balanced picture is calm and a real cut still starts a wave.
static void colourTrackingTests(const LampLayout &lamps) {
    const double frameTime = 1.0 / 30;
    QImage image(64, 36, QImage::Format_RGB32);
    const QColor low(150, 40, 30), high(170, 60, 45);
    for (const auto &[from, to] : {std::pair{low, high}, std::pair{high, low}}) {
        MotionHistory moved, fresh;
        moved.seconds = fresh.seconds = frameTime;
        image.fill(from);
        screenFrame(lamps, image, LiveMode::SceneCurtain, &moved);
        image.fill(to);
        for (int i = 0; i < 150; ++i) screenFrame(lamps, image, LiveMode::SceneCurtain, &moved);
        screenFrame(lamps, image, LiveMode::SceneCurtain, &fresh);
        for (int channel = 0; channel < 3; ++channel)
            check(std::abs(moved.drapes[0][channel] - fresh.drapes[0][channel]) <= 1, "the curtain reaches the new colour from both sides");
    }

    MotionHistory edge;
    edge.seconds = frameTime;
    unsigned noise = 1;
    int flips = 0;
    QRgb last = 0;
    for (int frame = 0; frame < 300; ++frame) {
        for (int y = 0; y < 36; ++y) {
            for (int x = 0; x < 64; ++x) {
                noise = noise * 1664525 + 1013904223;
                const int level = 198 + int((noise >> 16) % 5);
                image.setPixel(x, y, x % 2 ? qRgb(level, 40, 40) : qRgb(40, 40, level));
            }
        }
        screenFrame(lamps, image, LiveMode::ScreenEdge, &edge);
        check(edge.wavePower[0] == 0, "noise on a still picture launches no wave");
        flips += frame && std::abs(qRed(last) - qRed(edge.edgeColors[0])) > 48;
        last = edge.edgeColors[0];
    }
    check(flips <= 1, "two balanced colours do not flicker");
    image.fill(Qt::green);
    int frames = 0;
    while (edge.wavePower[0] == 0 && frames < 30) {
        screenFrame(lamps, image, LiveMode::ScreenEdge, &edge);
        ++frames;
    }
    check(frames * frameTime <= 0.15, "a cut starts a wave at once");
}

// T-03: the strips of the real 319-lamp keyboard are told apart, and its keys span the whole field.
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

// A bar of the equalizer starts at the lowest key row and a loud one reaches the highest, whatever lies beyond the keys.
static void keyFieldTests(const LampLayout &board) {
    QByteArray pcm(AudioBlockBytes, '\0');
    const auto column = [&](int amplitude) {
        tone(pcm, 128, amplitude);  // 6 kHz: column 13, x = 0.81 .. 0.875
        const auto frame = audioFrame(board, pcm);
        std::array<int, 2> keys{};  // lit, all
        for (int lamp = 0; lamp < 102; ++lamp) {
            if (int(board.place(lamp).x() * AudioBands) != 13) continue;
            ++keys[1];
            keys[0] += lit(lampColor(frame, lamp));
        }
        return keys;
    };
    const auto quiet = column(60), loud = column(28000);
    check(quiet[0] >= 1 && quiet[0] < quiet[1], "a quiet band lights the lowest keys of its column");
    check(loud[0] == loud[1], "a loud band lights every key of its column");
}

int main() {
    const auto board = streamLayout(lamps319());
    roleTests(board);
    keyFieldTests(board);
    const QJsonArray map{QJsonArray{2, 300, 200}, QJsonArray{0, 100, 200},
                         QJsonArray{3, 400, 200}, QJsonArray{1, 200, 200}};
    const auto lamps = streamLayout({{"lamps", 4}, {"layout", map}, {"min_update_us", 61800}});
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
    check(lit(lampColor(wings, 1)) && backdrop(wings, 2), "stereo wings isolate the left channel");
    for (int i = 0; i < AudioSamples; ++i) {
        auto *sample = pcm.data() + AudioSampleBytes * i;
        std::swap_ranges(sample, sample + sizeof(qint16), sample + sizeof(qint16));
    }
    const auto rightWing = audioFrame(lamps, pcm, nullptr, nullptr, LiveMode::StereoWings);
    check(backdrop(rightWing, 0, 2) && lit(lampColor(rightWing, 2)), "stereo wings follow a pan");
    AudioLevels loom;
    const auto note = audioFrame(lamps, pcm, nullptr, &loom, LiveMode::SoundLoom);
    check(lit(lampColor(note, 0)) && backdrop(note, 1), "loom starts at left edge");
    QByteArray tail;
    for (int i = 0; i < 15; ++i) tail = audioFrame(lamps, silence, nullptr, &loom, LiveMode::SoundLoom);
    check(tail.mid(18, 6) == note.left(6) && backdrop(tail, 0, 3), "loom carries a note to far edge");
    check(backdrop(audioFrame(lamps, silence, nullptr, &loom, LiveMode::SoundLoom)), "loom clears after silence");

    // A per-key keyboard: 16 columns, 6 rows, row 0 at the top.
    QVector<QPointF> keys;
    for (int row = 0; row < 6; ++row)
        for (int column = 0; column < 16; ++column) keys.append({column / 15.0, row / 5.0});
    const LampLayout keyboard{keys, 50, 3.0};
    const auto key = [](const QByteArray &frame, int column, int row) { return lampColor(frame, row * 16 + column); };
    const QRgb black = qRgb(0, 0, 0);
    const auto still = audioFrame(keyboard, silence);
    int stillHues = 0;
    for (int i = 0; i < keys.size(); ++i) {
        const QColor color(lampColor(still, i));
        check(faint(color.rgb()) && color.hsvSaturation() > 150, "in silence every key glows in a saturated colour");
        stillHues |= 1 << (color.hsvHue() / 30);
    }
    check(std::popcount(unsigned(stillHues)) >= 6, "the silent backdrop spans the colour wheel");
    tone(pcm, 1, 300);
    const auto lowBar = audioFrame(keyboard, pcm);
    check(lit(key(lowBar, 0, 5)) && faint(key(lowBar, 0, 0)) && faint(key(lowBar, 8, 5)),
          "a quiet bass note raises a low bar at the left end of the equalizer");
    check(hueDistance(key(lowBar, 0, 4), key(lowBar, 0, 5)) > 120,
          "the empty key above a bar glows in the bar's complementary colour");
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
    QSet<QRgb> bottom;
    bool red = false, green = false, blue = false;
    for (int column = 0; column < 16; ++column) {
        const QColor color(key(spectrum, column, 5));
        bottom.insert(color.rgb());
        red |= color.red() > 2 * std::max(color.green(), color.blue());
        green |= color.green() > 2 * std::max(color.red(), color.blue());
        blue |= color.blue() > 2 * std::max(color.red(), color.green());
    }
    check(bottom.size() >= 14 && !bottom.contains(black) && red && green && blue,
          "every equalizer bar is lit in its own colour across the rainbow");
    const auto zones = audioFrame(lamps, pcm);
    check(QSet<QByteArray>{zones.left(6), zones.mid(6, 6), zones.mid(12, 6), zones.mid(18, 6)}.size() == 4
          && !zones.contains("000000"), "zone keyboards show four colours");
    tone(pcm, 128, 28000);
    AudioLevels eq;
    const auto loud = audioFrame(keyboard, pcm, nullptr, &eq);
    check(lit(key(loud, 13, 0)) && faint(key(loud, 12, 5)), "a loud band fills its bar to the top row");
    QByteArray falling;
    for (int i = 0; i < 6; ++i) falling = audioFrame(keyboard, silence, nullptr, &eq);
    check(lit(key(falling, 13, 5)) && faint(key(falling, 13, 3)) && faint(key(falling, 13, 2))
          && lit(key(falling, 13, 1)) && faint(key(falling, 13, 0)), "the peak cap floats above a falling bar");
    for (int i = 0; i < 40; ++i) audioFrame(keyboard, silence, nullptr, &eq);
    check(backdrop(audioFrame(keyboard, silence, nullptr, &eq)), "the equalizer empties after silence");
    AudioLevels turning;
    const auto first = audioFrame(keyboard, pcm, nullptr, &turning);
    for (int i = 0; i < 20; ++i) audioFrame(keyboard, pcm, nullptr, &turning);
    check(key(audioFrame(keyboard, pcm, nullptr, &turning), 13, 5) != key(first, 13, 5), "the palette turns with the music");
    tone(pcm, 2, 20000);
    const auto bloom = audioFrame(keyboard, pcm, nullptr, nullptr, LiveMode::BassBloom);
    const QColor core(key(bloom, 7, 2)), rim(key(bloom, 0, 0));
    check(core.value() > 200 && rim.value() > 0 && std::abs(core.hsvHue() - rim.hsvHue()) > 60,
          "bass bloom changes colour from its core to its rim");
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
    // A sustained note needs the caller's whole history: Chord garden looks at 85 ms of it.
    AudioLevels garden;
    for (int i = 1; i <= 15; ++i)
        audioFrame(lamps, history(i * 1600, [](int at) { return 0.67 * sine(440, at); }), nullptr, &garden, LiveMode::ChordGarden);
    check(garden.notes[9] > 0.2 && garden.notes[0] == 0, "garden recognizes sustained A");
    chordTests(lamps);
    clickTests(lamps);
    beatTests(lamps);
    beatGridTests(lamps);
    pendulumTests(board, lamps);
    vinylTests(board);
    echoTests();
    wingTests(board);
    emberTests(board);
    compassTests(board);
    capTests(board);
    bloomTests(board);
    spiralTests(board);
    loomTests();
    gardenTests(board);
    weaveTests(board);
    edgeWaveTests(board);
    glassTests(board);
    curtainTests(board);
    inkTests(board);
    rainTests(board, lamps);
    rimTests(board);
    focusTests(board);
    screenSyncTests(board);
    easeTests();
    colourTrackingTests(lamps);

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
    for (auto mode : {LiveMode::RhythmWeave, LiveMode::ChordGarden, LiveMode::BassBloom}) {
        AudioLevels quiet;
        QByteArray frame;
        for (int i = 0; i < 90; ++i) frame = audioFrame(keyboard, pcm, nullptr, &quiet, mode);
        int visible = 0;
        for (int i = 0; i < keys.size(); ++i)
            visible += lit(lampColor(frame, i));
        check(visible >= 12, "quiet sustained harmony remains visible across the keyboard");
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
    // White stays white (LT-16), so the wheel is shown on a colour; a white picture and a white beat keep their light.
    for (double turns : {0.0, 0.1, 0.35, 0.8})
        for (int lamp = 0; lamp < 4; ++lamp)
            check(QColor(lampColor(screenFrame(lamps, image, LiveMode::Screen, nullptr, turns), lamp)).saturationF() <= 0.15,
                  "rotating the colours leaves bright whites alone");
    image.fill(QColor(200, 60, 60));
    verifyCycle([&](double turns) { return screenFrame(lamps, image, LiveMode::Screen, nullptr, turns); });
    verifyCycle([&](double turns) { return audioFrame(lamps, pcm, nullptr, nullptr, LiveMode::Pendulum, turns); });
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
