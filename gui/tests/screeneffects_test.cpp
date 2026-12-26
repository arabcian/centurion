#include "../src/lightingframes.h"
#include "lamplayout319.h"

#include <QColor>
#include <QImage>
#include <QJsonArray>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>

using namespace lighting;

static void check(bool ok, const char *what) {
    if (ok) return;
    std::cerr << what << '\n';
    std::exit(1);
}

static constexpr LiveMode screenModes[] = {
    LiveMode::Screen, LiveMode::ScreenEdge, LiveMode::MotionEmbers, LiveMode::StainedGlass, LiveMode::PanCompass, LiveMode::SceneCurtain,
    LiveMode::InkContour, LiveMode::ShadowTheatre, LiveMode::DepthOfField, LiveMode::RainGlass, LiveMode::ColourRiver, LiveMode::MotionComet,
    LiveMode::PaintSplash, LiveMode::RisingBubbles, LiveMode::FlipMosaic, LiveMode::RadarSweep, LiveMode::MirrorPrism, LiveMode::HeatCamera,
    LiveMode::WaterTank, LiveMode::FlashBolt, LiveMode::Fireflies, LiveMode::ColourVortex, LiveMode::ScreenPulse, LiveMode::ScreenBars,
    LiveMode::ScreenShockwave, LiveMode::FallingBlocks, LiveMode::KoiPond};

using Colors = QVector<QRgb>;

// The mean over the lamps [first, end) of the largest change of a channel, 0..1.
static double apart(const Colors &a, const Colors &b, int first, int end) {
    double sum = 0;
    for (int i = first; i < end; ++i)
        sum += std::max({std::abs(qRed(a[i]) - qRed(b[i])), std::abs(qGreen(a[i]) - qGreen(b[i])), std::abs(qBlue(a[i]) - qBlue(b[i]))});
    return sum / 255 / (end - first);
}

static double light(const Colors &frame, int first, int end) {
    double sum = 0;
    for (int i = first; i < end; ++i) sum += QColor(frame[i]).valueF();
    return sum / (end - first);
}

static int hueDistance(QRgb a, QRgb b) {
    const int d = std::abs(QColor(a).hsvHue() - QColor(b).hsvHue());
    return std::min(d, 360 - d);
}

using Painter = std::function<QColor(int x, int y, double t)>;

static QImage paint(const Painter &painter, double t = 0) {
    QImage image(64, 36, QImage::Format_RGB32);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x) image.setPixelColor(x, y, painter(x, y, t));
    return image;
}

/// An effect at the pace of the keyboard, a frame every 0.05 s.
struct Player {
    const LampLayout &layout;
    LiveMode mode;
    MotionHistory history{};
    double time = 0;
    Colors last{};

    const Colors &show(const QImage &image, double seconds = 0, std::optional<double> turns = {}) {
        for (double end = time + seconds; time <= end + 1e-9; time += EffectTick) {
            const auto frame = screenFrame(layout, image, mode, &history, turns);
            check(frame.size() == layout.lamps.size() * 6 + 1 && frame.endsWith('\n'), "a frame has six digits for every lamp");
            last = frameColors(frame);
        }
        return last;
    }
};

// Moving pictures of three kinds: a colourful scene, a dark game with a few lights, a pale page in one colour.
static const std::array<Painter, 3> pictures{
    [](int x, int y, double t) {
        const double dx = x - 32 - 20 * std::sin(1.5 * t), dy = y - 18 - 8 * std::cos(2.1 * t);
        if (dx * dx + 2 * dy * dy < 60) return QColor(255, 120, 20);
        return y < 14 ? QColor(60, 130, 235) : x < 24 ? QColor(170, 40, 60) : QColor(70, 160 + 2 * (y % 7), 40);
    },
    [](int x, int y, double t) {
        const int u = (x + int(9 * t)) % 40;
        if (u > 6 && u < 12 && y > 6 && y < 10) return QColor(255, 30, 120);
        if (u > 24 && u < 33 && y > 20 && y < 24) return QColor(0, 220, 255);
        return QColor(14, 14, 26 + y / 3);
    },
    [](int x, int y, double t) { return (y + int(4 * t)) % 6 == 0 && x > 12 && x < 50 ? QColor(120, 120, 130) : x < 8 ? QColor(60, 90, 160) : QColor(236, 238, 244); }};

static void everyEffect(const LampLayout &board, const LampLayout &zones, const LampLayout &keyboard) {
    const bool verbose = qEnvironmentVariableIsSet("CENTURION_TEST_VERBOSE");
    check(!screenEffect(LiveMode::Off) && !screenEffect(LiveMode::Audio) && !screenEffect(LiveMode::ResourceReactive), "the other effects do not follow the screen");
    std::vector<std::vector<Colors>> shots;
    for (const LiveMode mode : screenModes) {
        check(screenEffect(mode), "this effect follows the screen");
        check(hearsSound(mode) == (mode == LiveMode::ScreenPulse || mode == LiveMode::ScreenBars || mode == LiveMode::ScreenShockwave), "three effects also hear the sound");
        auto &own = shots.emplace_back();
        int held = 0, runs = 0;
        for (const Painter &picture : pictures) {
            for (const LampLayout *layout : {&board, &zones, &keyboard}) {
                Player player{*layout, mode};
                FlashHistory flashes;
                double most = 0;
                for (int i = 0; i < (layout == &board ? 150 : 50); ++i) {
                    const double t = i * EffectTick;
                    const double beat = std::fmod(t, 0.5);
                    player.history.sound = {0.2 + 0.8 * std::exp(-beat / 0.15), 0.5, 0.3, std::exp(-beat / 0.12), unsigned(t / 0.5) + 1};
                    const Colors &frame = player.show(paint(picture, t));
                    auto limited = QByteArray();
                    for (QRgb color : frame) limited += QByteArray::number(color & 0xffffff, 16).rightJustified(6, '0');
                    limited += '\n';
                    limitFlashes(limited, flashes, EffectTick);
                    if (layout == &board) held += flashes.held;
                    for (int lamp = 0; lamp < frame.size(); ++lamp) {
                        check(QColor(frame[lamp]).value() >= 8, "no lamp goes out");
                        most = std::max(most, double(QColor(frame[lamp]).valueF()));
                    }
                    if (layout == &board && i >= 30 && i % 6 == 0) own.push_back(frame);
                    if (layout != &board) continue;
                    int changes = 1;
                    for (int lamp = 103; lamp < 319; ++lamp) changes += frame[lamp] != frame[lamp - 1];
                    runs = std::max(runs, changes);
                }
                if (verbose && most < 0.6) std::cerr << int(mode) << " reaches only " << most << " on " << layout->lamps.size() << " lamps\n";
                check(most > (layout == &zones ? 0.3 : 0.5), "every effect shines somewhere");
            }
        }
        // A still picture does not leave a still keyboard, except for the picture itself.
        double alive = 0;
        for (const Painter &picture : pictures) {
            Player player{board, mode};
            const QImage image = paint(picture, 1);
            player.show(image, 3);
            const Colors before = player.last;
            double most = 0;
            for (int i = 0; i < 30; ++i) most = std::max(most, apart(player.show(image), before, 0, 102) / light(before, 0, 102));
            alive += most / pictures.size();
        }
        if (verbose) std::cerr << int(mode) << " strip runs " << runs << ", held " << held << ", moves on a still picture " << alive << '\n';
        check(runs <= 14, "the strips are drawn in a few blocks of one colour, so they arrive with the keys");
        check(held <= 2, "an effect needs no protection from flashes: it is not swallowed");
        check(mode == LiveMode::Screen ? alive < 0.01 : alive > 0.06, "an effect goes on moving on a still picture");
    }
    for (size_t a = 0; a < shots.size(); ++a)
        for (size_t b = 0; b < a; ++b) {
            double sum = 0, level = 0;
            for (size_t i = 0; i < shots[a].size(); ++i) {
                sum += apart(shots[a][i], shots[b][i], 0, 102);
                level += std::max(light(shots[a][i], 0, 102), light(shots[b][i], 0, 102));
            }
            if (verbose && sum / level < 0.75) std::cerr << int(screenModes[a]) << " and " << int(screenModes[b]) << " are " << sum / level << " apart\n";
            check(sum / level > 0.5, "no two effects show the same picture");
        }
    // A black, a white and a grey screen leave no key out either.
    for (const LiveMode mode : screenModes)
        for (const QColor &color : {QColor(Qt::black), QColor(Qt::white), QColor(90, 90, 90)}) {
            Player player{board, mode};
            QImage image(64, 36, QImage::Format_RGB32);
            image.fill(color);
            for (QRgb lamp : player.show(image, 1)) check(QColor(lamp).value() >= 8, "a plain screen leaves every key lit");
        }
}

static void screenReactive(const LampLayout &zones) {
    QImage image(64, 36, QImage::Format_RGB32);
    constexpr QRgb colors[4]{0xffff0000, 0xff00ff00, 0xff0000ff, 0xff808080};
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x) image.setPixel(x, y, colors[x / 16]);
    const Colors projection = frameColors(screenFrame(zones, image));
    for (int zone = 0; zone < 3; ++zone) check(hueDistance(projection[zone], colors[zone]) < 12 && QColor(projection[zone]).value() > 180, "each zone shows its part of the screen");
    check(QColor(projection[3]).saturation() < 40 && QColor(projection[3]).value() > 60, "a grey part stays grey");
    check(screenFrame(zones, {}).isEmpty(), "capture failure must not emit a black frame");

    // Neighbouring keys see neighbouring patches; a small accent is not lost in the grey around it.
    const LampLayout keys{{{1.0 / 63, 0}, {6.0 / 63, 0}, {0, 1}, {0.5, 1}, {1, 1}}};
    image.fill(Qt::black);
    for (int y = 0; y < 9; ++y)
        for (int x = 0; x < 8; ++x) image.setPixel(x, y, x < 4 ? qRgb(255, 0, 0) : qRgb(0, 175, 0));
    const Colors patches = frameColors(screenFrame(keys, image));
    check(qRed(patches[0]) > 2 * qGreen(patches[0]) && qGreen(patches[1]) > 2 * qRed(patches[1]), "nearby keys resolve their own hues");
    image.fill(qRgb(150, 100, 100));
    const QColor muted(frameColors(screenFrame(keys, image))[0]);
    check(muted.hsvHue() < 10 && muted.hsvSaturation() > QColor(150, 100, 100).hsvSaturation() + 40, "a muted colour is saturated for the LEDs");

    // "Rotate colors" takes a lamp round the whole wheel at the same drive level.
    image.fill(Qt::white);
    const QColor first(frameColors(screenFrame(keys, image, LiveMode::Screen, nullptr, 0.0))[0]);
    for (int step = 1; step <= 12; ++step) {
        const QColor color(frameColors(screenFrame(keys, image, LiveMode::Screen, nullptr, step / 12.0))[0]);
        const int error = std::abs((first.hsvHue() + step * 30) % 360 - color.hsvHue());
        check(std::min(error, 360 - error) <= 25 && color.saturation() > 140 && color.value() == first.value(), "a lamp goes round the wheel on a steady picture");
    }
    const Colors spread = frameColors(screenFrame(zones, image, LiveMode::Screen, nullptr, 0.0));
    check(hueDistance(spread[0], spread[3]) > 90, "a picture of one colour spans several across the keyboard");
}

static void whatEachFollows(const LampLayout &keyboard) {
    const auto key = [](const Colors &frame, int column, int row) { return QColor(frame[row * 16 + column]); };
    const auto rows = [&](const Colors &frame, int row) { return light(frame, row * 16, row * 16 + 16); };
    QImage image(64, 36, QImage::Format_RGB32);

    // Edge light: a new colour at the bottom edge arrives at the hinge first and runs to the front.
    const auto edge = [&](const QColor &color) { return paint([&](int, int y, double) { return y < 28 ? QColor(Qt::darkGray) : color; }); };
    Player spill{keyboard, LiveMode::ScreenEdge};
    spill.show(edge(Qt::blue), 1);
    check(rows(spill.last, 0) + rows(spill.last, 1) + rows(spill.last, 2) > 1.6 * (rows(spill.last, 3) + rows(spill.last, 4) + rows(spill.last, 5)) && std::max(key(spill.last, 6, 0).blue(), key(spill.last, 6, 1).blue()) > 150, "the edge shines at the hinge and fades towards the front");
    const auto red = [&](int row) { return key(spill.last, 6, row).red() > key(spill.last, 6, row).blue(); };
    spill.show(edge(Qt::red), 0.12);
    check(red(0) && !red(4), "the new colour starts at the hinge");
    spill.show(edge(Qt::red), 0.8);
    check(red(0) && red(3), "and runs to the front");

    // Motion embers: movement burns where it happens.
    image.fill(Qt::black);
    Player embers{keyboard, LiveMode::MotionEmbers};
    embers.show(image, 1);
    const double coals = key(embers.last, 2, 2).valueF();
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 14; ++x) image.setPixelColor(x, y, Qt::white);
    embers.show(image);
    check(key(embers.last, 1, 2).green() > 120 && key(embers.last, 12, 2).valueF() < 0.4 && coals < 0.4, "a moving part burns, the rest glows");
    embers.show(image, 4);
    check(key(embers.last, 1, 2).valueF() < 0.4, "the fire dies when nothing moves");

    // Pan compass: arrows for a pan, in the colour of its direction; a small moving object is no pan.
    const auto panorama = [&](double shift) {
        return paint([&](int x, int y, double) {
            const double u = x - shift;
            const int grey = int(128 + 50 * std::sin(0.7 * u) + 40 * std::cos(0.9 * y + 0.3 * u));
            return QColor(grey, grey, grey);
        });
    };
    std::array<QColor, 2> heading;
    for (const int way : {0, 1}) {
        Player pan{keyboard, LiveMode::PanCompass};
        for (int i = 0; i < 12; ++i) pan.show(panorama((way ? -0.8 : 0.8) * i));
        const auto brightest = std::max_element(pan.last.cbegin(), pan.last.cend(), [](QRgb a, QRgb b) { return QColor(a).value() < QColor(b).value(); });
        heading[size_t(way)] = QColor(*brightest);
        check(heading[size_t(way)].value() > 200, "a pan draws bright arrows");
    }
    check(hueDistance(heading[0].rgb(), heading[1].rgb()) > 120, "the two directions have opposite colours");
    Player object{keyboard, LiveMode::PanCompass}, resting{keyboard, LiveMode::PanCompass};
    for (int x = 0; x < 60; x += 2) {
        image.fill(Qt::black);
        for (int y = 16; y < 20; ++y)
            for (int dx = 0; dx < 4; ++dx) image.setPixelColor(x + dx, y, Qt::white);
        object.show(image);
        image.fill(Qt::black);
        resting.show(image);
    }
    check(object.last == resting.last, "a small object crossing a still picture is no pan");

    // Scene curtain: gold and velvet frame the stage; at a cut the velvet covers it for a moment.
    Player curtain{keyboard, LiveMode::SceneCurtain};
    const auto stage = [&] { return hueDistance(key(curtain.last, 8, 2).rgb(), qRgb(255, 0, 0)) > 20 || key(curtain.last, 8, 2).saturation() < 120; };
    image.fill(Qt::green);
    curtain.show(image, 2);
    check(stage() && key(curtain.last, 0, 2).red() > 3 * key(curtain.last, 0, 2).green(), "the picture plays between two red curtains");
    image.fill(Qt::blue);
    curtain.show(image, 0.32);
    check(!stage(), "the curtain falls at a cut");
    curtain.show(image, 2);
    check(stage() && key(curtain.last, 8, 2).blue() > 60, "and opens on the new scene");

    // Neon contour: cyan for upright edges, pink for level ones, next to nothing without edges.
    image.fill(Qt::white);
    check(light(Player{keyboard, LiveMode::InkContour}.show(image, 0.5), 0, 96) < 0.15, "a plain screen has no edges");
    const Colors ink = Player{keyboard, LiveMode::InkContour}.show(paint([](int x, int y, double) { return x < 30 ? QColor(x % 8 < 4 ? Qt::white : Qt::black) : x > 34 ? QColor(y % 8 < 4 ? Qt::white : Qt::black) : QColor(Qt::black); }), 0.5);
    double cyan = 0, pink = 0;
    for (int row = 0; row < 6; ++row)
        for (int column = 0; column < 16; ++column) (column < 7 ? cyan : pink) += column < 7 ? key(ink, column, row).green() - key(ink, column, row).red() : column > 8 ? key(ink, column, row).red() - key(ink, column, row).green() : 0;
    check(cyan > 1500 && pink > 1500, "the direction of an edge chooses cyan or pink ink");

    // Shadow theatre and heat camera: light parts burn amber and red, dark parts are black and blue.
    const QImage half = paint([](int x, int, double) { return QColor(x < 32 ? Qt::black : Qt::white); });
    const Colors shadow = Player{keyboard, LiveMode::ShadowTheatre}.show(half, 1), heat = Player{keyboard, LiveMode::HeatCamera}.show(half, 1);
    check(key(shadow, 13, 2).red() > 120 && key(shadow, 13, 2).blue() < key(shadow, 13, 2).red() / 3 && key(shadow, 2, 2).valueF() < 0.2, "a puppet is dark in front of the amber light");
    check(key(heat, 13, 1).red() > 200 && key(heat, 2, 2).blue() > 2 * key(heat, 2, 2).red(), "bright is hot and dark is cold");

    // Depth of field: the lens pulls to a place that comes alive and shows its true colour there.
    Player lens{keyboard, LiveMode::DepthOfField};
    image.fill(Qt::gray);
    for (int i = 0; i < 30; ++i) {
        for (int y = 8; y < 28; ++y)
            for (int x = 48; x < 62; ++x) image.setPixelColor(x, y, (x + y + i) % 4 < 2 ? Qt::red : Qt::black);
        lens.show(image);
    }
    check(key(lens.last, 13, 2).red() > 120 && key(lens.last, 1, 2).blue() > key(lens.last, 1, 2).red(), "the place in focus shows its colour, the rest is blue");

    // Radar sweep is green, water tank fills with the light of the picture.
    const Colors scope = Player{keyboard, LiveMode::RadarSweep}.show(half, 1);
    check(std::count_if(scope.cbegin(), scope.cend(), [](QRgb c) { return qGreen(c) >= qRed(c) && qGreen(c) > qBlue(c); }) > 70, "the scope is green");
    std::array<int, 2> wet{};
    for (const bool bright : {false, true}) {
        image.fill(bright ? Qt::white : Qt::black);
        const Colors tank = Player{keyboard, LiveMode::WaterTank}.show(image, 4);
        wet[size_t(bright)] = int(std::count_if(tank.cbegin(), tank.cend(), [](QRgb c) { return qBlue(c) > 70; }));
    }
    check(wet[1] > wet[0] + 30, "a bright picture fills the tank and a dark one drains it");

    // Another effect starts afresh, whatever ran before.
    Player switched{keyboard, LiveMode::Fireflies};
    switched.show(half, 1);
    switched.mode = LiveMode::HeatCamera;
    switched.show(half, 1);
    check(switched.last == heat, "a change of the effect leaves nothing of the last one");

    // "Rotate colors" turns an effect's colours together: pink and cyan stay as far apart as they are.
    const auto turned = [&](std::optional<double> by) {
        Player player{keyboard, LiveMode::InkContour};
        return player.show(paint([](int x, int y, double) { return QColor((x < 32 ? x : y) % 8 < 4 ? Qt::white : Qt::black); }), 0.3, by);
    };
    const Colors plain = turned({}), quarter = turned(0.25);
    int compared = 0;
    for (int i = 0; i < plain.size(); ++i)
        if (QColor(plain[i]).value() > 60) check(std::abs(hueDistance(plain[i], quarter[i]) - 90) < 12, "every colour turns by the same angle"), ++compared;
    check(compared > 20, "the drawing has strokes to compare");
}

static void beats(const LampLayout &board) {
    const QImage image = paint(pictures[0], 1);
    for (const LiveMode mode : {LiveMode::ScreenPulse, LiveMode::ScreenBars, LiveMode::ScreenShockwave}) {
        Player loud{board, mode}, quiet{board, mode};
        double changed = 0;
        for (int i = 0; i < 40; ++i) {
            const double t = i * EffectTick, beat = std::fmod(t, 0.5);
            loud.history.sound = {std::exp(-beat / 0.15), 0.3, 0.3, std::exp(-beat / 0.12), unsigned(t / 0.5) + 1};
            const Colors before = loud.last;
            loud.show(image);
            quiet.show(image);
            if (i > 10 && beat < 0.2) changed = std::max(changed, apart(loud.last, before, 0, 102));
        }
        check(changed > 0.08, "a beat changes the keys");
        check(loud.last != quiet.last, "the sound makes a difference");
    }
}

int main() {
    const auto board = streamLayout(lamps319());
    const QJsonArray map{QJsonArray{0, 100, 200}, QJsonArray{1, 200, 200}, QJsonArray{2, 300, 200}, QJsonArray{3, 400, 200}};
    const auto zones = streamLayout({{"lamps", 4}, {"layout", map}, {"min_update_us", 61800}});
    // A keyboard without strips: 16 columns and 6 rows, row 0 at the rear.
    QVector<QPointF> keys;
    for (int row = 0; row < 6; ++row)
        for (int column = 0; column < 16; ++column) keys.append({column / 15.0, row / 5.0});
    const LampLayout keyboard{keys, 50, 3.0};
    screenReactive(zones);
    whatEachFollows(keyboard);
    beats(board);
    everyEffect(board, zones, keyboard);
}
