#include "reactivelighting.h"
#include "pageparts.h"
#include "glyphs.h"
#include "onscreen.h"
#include "lighting.h"
#include "lightingpages.h"
#include "consolelog.h"
#include "lampcanvas.h"
#include "lightingaccess.h"
#include "privileged.h"
#include "screenpicture.h"
#include "scenes.h"
#include "screenportal.h"
#include "simulationguard.h"
#include "soundoutput.h"
#include "syncdialog.h"
#include "soundeffects.h"
#include "theme.h"

#include <QActionGroup>
#include <QApplication>
#include <QGridLayout>
#include <QGroupBox>
#include <QScrollArea>
#include <QToolButton>
#include <QCheckBox>
#include <QDBusConnection>
#include <QColorDialog>
#include <QComboBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QWidget>
#include <utility>
#include <algorithm>
#include <cmath>
#include <iterator>
#ifdef CENTURION_SCREEN_CAPTURE
#include <QMediaCaptureSession>
#include <QScreenCapture>
#include <QVideoFrame>
#include <QVideoSink>
#endif

namespace {
bool usesAudio(lighting::LiveMode mode) {
    return mode == lighting::LiveMode::Audio || mode == lighting::LiveMode::SpiralRainbow || mode == lighting::LiveMode::BassBloom
        || mode == lighting::LiveMode::SoundLoom || mode == lighting::LiveMode::StereoWings
        || mode == lighting::LiveMode::CrossEcho || mode == lighting::LiveMode::VinylGroove
        || mode == lighting::LiveMode::Pendulum || mode == lighting::LiveMode::ChordGarden
        || mode == lighting::LiveMode::RhythmWeave || mode == lighting::LiveMode::BeatWipe
        || mode == lighting::LiveMode::SoundWave || mode == lighting::LiveMode::DiscoFloor
        || mode == lighting::LiveMode::Thunderstorm || mode == lighting::LiveMode::Volcano
        || mode == lighting::LiveMode::NorthernLights || mode == lighting::LiveMode::LavaLamp
        || mode == lighting::LiveMode::Kaleidoscope || mode == lighting::LiveMode::LaserShow
        || mode == lighting::LiveMode::Fireworks || mode == lighting::LiveMode::Heartbeat
        || mode == lighting::LiveMode::DrumKit || mode == lighting::LiveMode::Ocean
        || mode == lighting::LiveMode::Zigzag || mode == lighting::LiveMode::Snake
        || mode == lighting::LiveMode::LightTunnel || mode == lighting::LiveMode::DnaHelix
        || mode == lighting::LiveMode::Glitch;
}

bool usesScreen(lighting::LiveMode mode) { return lighting::screenEffect(mode); }

// What an effect does, in one sentence (its tile's tooltip).
QString description(lighting::LiveMode mode) {
    using Mode = lighting::LiveMode;
    switch (mode) {
    case Mode::Audio: return ReactiveLighting::tr("Neon bars on black, the bass in the middle and treble at both ends. Each bar pushes a cap up, which falls slowly.");
    case Mode::BassBloom: return ReactiveLighting::tr("Every beat throws a ring in another color from the middle to the edges. The core in the middle glows with the bass.");
    case Mode::SpiralRainbow: return ReactiveLighting::tr("A full rainbow turns around the middle and leaps a quarter turn on every beat.");
    case Mode::SoundLoom: return ReactiveLighting::tr("A waterfall of sound: the newest moment appears at the rear and falls toward you, from dark for quiet to white hot for loud.");
    case Mode::StereoWings: return ReactiveLighting::tr("A butterfly in two colors. Each channel moves its own wing, and every beat flaps them open.");
    case Mode::CrossEcho: return ReactiveLighting::tr("Beats cross the keyboard in turns from the left and from the right, with echoes behind them. Claps fall across from the rear.");
    case Mode::VinylGroove: return ReactiveLighting::tr("A record under one lamp: its shine circles the keyboard and jumps on every beat, and claps scratch it back.");
    case Mode::Pendulum: return ReactiveLighting::tr("A glowing ball swings from side to side and strikes a wall on every beat.");
    case Mode::ChordGarden: return ReactiveLighting::tr("Every note grows a stem with a flower in its own color. The beat makes them bloom.");
    case Mode::RhythmWeave: return ReactiveLighting::tr("A cloth of colored threads: one beat runs along the rows, the next one across them.");
    case Mode::BeatWipe: return ReactiveLighting::tr("Every beat sweeps a new color over the whole keyboard, each time from another side.");
    case Mode::SoundWave: return ReactiveLighting::tr("One line of neon on black. The bass swings it up to the full height of the keyboard.");
    case Mode::DiscoFloor: return ReactiveLighting::tr("A dance floor of colored tiles. Every beat deals them anew, claps flash some of them.");
    case Mode::Thunderstorm: return ReactiveLighting::tr("Rain runs down the keys, and every beat is a bolt of lightning that lights up the clouds.");
    case Mode::Volcano: return ReactiveLighting::tr("Flames lick up from the front, as high as the bass. Every beat is an eruption that throws glowing stones.");
    case Mode::NorthernLights: return ReactiveLighting::tr("Slow curtains of green, blue and violet that flare up with the bass.");
    case Mode::LavaLamp: return ReactiveLighting::tr("Warm blobs rise, sink and melt together in a violet liquid. Every beat swells them.");
    case Mode::Kaleidoscope: return ReactiveLighting::tr("Colored glass, mirrored on all sides. Every beat turns it into another pattern.");
    case Mode::LaserShow: return ReactiveLighting::tr("Five beams from the rear snap into another formation on every beat.");
    case Mode::Fireworks: return ReactiveLighting::tr("Every beat bursts somewhere in the night sky, claps are small ones. The sparks sink and go out.");
    case Mode::Heartbeat: return ReactiveLighting::tr("A heart that beats twice on every beat, with the line of a heart monitor on both sides.");
    case Mode::DrumKit: return ReactiveLighting::tr("Every drum has its place: bass drum in the middle, snares beside it, cymbals in the corners, voices behind them.");
    case Mode::Ocean: return ReactiveLighting::tr("The music is the tide. Every beat drops into the water, and its waves run to both shores.");
    case Mode::Zigzag: return ReactiveLighting::tr("Broad colored arrows march sideways with the music and turn round on every beat.");
    case Mode::Snake: return ReactiveLighting::tr("Two rainbow snakes crawl along the rows. The bass makes them longer, and every beat makes them lunge.");
    case Mode::LightTunnel: return ReactiveLighting::tr("A flight through frames of light. The bass is the speed.");
    case Mode::DnaHelix: return ReactiveLighting::tr("Two strands wind around each other along the keyboard. The rungs between them light up on the beat.");
    case Mode::Glitch: return ReactiveLighting::tr("A television test card that every beat tears apart.");
    case Mode::Screen: return ReactiveLighting::tr("Every key takes the color of the part of the screen behind it. Black bars are left out, and a dark scene is lifted.");
    case Mode::MotionEmbers: return ReactiveLighting::tr("A fire that burns movement: whatever moves on the screen goes up in flames, and a still picture leaves a bed of coals.");
    case Mode::StainedGlass: return ReactiveLighting::tr("A church window in the picture's colors, with dark lead between the panes. The sun stands behind it where the screen is brightest.");
    case Mode::PanCompass: return ReactiveLighting::tr("When the camera pans, colored arrows march the same way, one color for every direction. Afterwards the compass needle still points there.");
    case Mode::InkContour: return ReactiveLighting::tr("The outlines of the picture as neon tubes in the dark: upright lines in cyan, level ones in pink.");
    case Mode::DepthOfField: return ReactiveLighting::tr("A round lens shows the true colors where something happens; around it the picture melts into dark blue.");
    case Mode::RainGlass: return ReactiveLighting::tr("A fogged window: raindrops wipe clear tracks through which you see the picture, until they mist over again. Movement brings more rain.");
    case Mode::ColourRiver: return ReactiveLighting::tr("The four main colors of the picture as streams that wind along the keyboard, each as wide as its share. Movement makes the river run.");
    case Mode::MotionComet: return ReactiveLighting::tr("A comet hunts whatever moves on the screen, circles it and drags a rainbow tail.");
    case Mode::PaintSplash: return ReactiveLighting::tr("Every change on the screen throws paint of its own color, right where it happened: the bigger the change, the bigger the splash. It runs down and dries slowly.");
    case Mode::RisingBubbles: return ReactiveLighting::tr("Hollow soap bubbles rise through dark water from whatever catches the eye on the screen, in its color. They swell and burst at the hinge.");
    case Mode::FlipMosaic: return ReactiveLighting::tr("A split-flap board of large tiles in the picture's colors. A tile turns over when its part of the screen changes, and a cut sends a wave of opposite colors over the board.");
    case Mode::RadarSweep: return ReactiveLighting::tr("A green radar scope. The beam goes round and finds what stands out on the screen: amber echoes, red for what moves.");
    case Mode::MirrorPrism: return ReactiveLighting::tr("White light enters a glass prism and leaves it as a rainbow. Each band is as bright as its color is strong in the picture, and a colorful picture opens the fan wide.");
    case Mode::HeatCamera: return ReactiveLighting::tr("A thermal camera: fire, skin and lamps are hot and red, a blue sky and shadows are cold. What moves leaves a warm trail, and the hottest key blinks white.");
    case Mode::WaterTank: return ReactiveLighting::tr("A tank of water that a bright picture fills and a dark one drains. Movement makes waves that slosh from wall to wall.");
    case Mode::FlashBolt: return ReactiveLighting::tr("A plasma ball: violet arcs reach for the bright and moving parts of the picture, and a flash on the screen lets them all strike.");
    case Mode::Fireflies: return ReactiveLighting::tr("Fireflies dance above dark grass, gather at the lights of the picture and blink in its colors. A flash or a cut startles them.");
    case Mode::ColourVortex: return ReactiveLighting::tr("A black hole in the middle swallows the main colors of the picture in long spiral arms. It turns the way the camera pans, and movement spins it up.");
    case Mode::ScreenPulse: return ReactiveLighting::tr("Three prints of the picture side by side in loud, wrong colors. Every beat of the sound prints them anew.");
    case Mode::ScreenBars: return ReactiveLighting::tr("Sound bars that open from the middle row, painted in the picture's colors, bass in the center. In silence they dance to the light and the movement of the picture.");
    case Mode::ScreenShockwave: return ReactiveLighting::tr("The keys are dark until something goes off: a flash or a cut on the screen sends a ring from its very place, and so does every beat of the sound.");
    case Mode::ScreenEdge: return ReactiveLighting::tr("The bottom of the picture pours over the hinge and runs to the front in waves. Every change of color is a bright crest.");
    case Mode::SceneCurtain: return ReactiveLighting::tr("The picture plays between red velvet curtains with gold hems, in a spotlight that follows the action. They fall at every cut and open on the new scene.");
    case Mode::ShadowTheatre: return ReactiveLighting::tr("The bright parts of the picture are lantern light in amber, everything dark is a black silhouette in front of it. The lantern swings, and the shadows with it.");
    case Mode::FallingBlocks: return ReactiveLighting::tr("Blocks in the picture's colors fall where something moves and pile up. A full row flashes and is gone, and a cut clears the lowest one.");
    case Mode::KoiPond: return ReactiveLighting::tr("Three koi swim in a dark pond. They come to where something moves, and a flash on the screen scares them away.");
    default: return {};
    }
}

// The last choice, saved by name in gui.ini so a reordered enum cannot pick another effect.
constexpr auto RotateColorsKey = "lighting/rotate_colors";  // sound effects; screen effects too until they had their own
constexpr auto RotateScreenKey = "lighting/rotate_screen_colors";
constexpr auto SaveOnBatteryKey = "lighting/save_power_on_battery";
/// The lamp layout of the last live stream, so the previews show the keyboard before the next one starts.
constexpr auto LayoutKey = "lighting/lamp_layout";
constexpr auto LiveAreaKey = "lighting/live_area", LettersKey = "lighting/live_letters", WasdKey = "lighting/live_wasd";

constexpr auto SavedModeKey = "lighting/live_mode";
/// Stream brightness (0-8) saved with the effect it set; absent = full brightness.
constexpr auto SavedBrightnessKey = "lighting/live_brightness";
constexpr std::pair<lighting::LiveMode, const char *> ModeNames[] = {
    {lighting::LiveMode::Off, "off"}, {lighting::LiveMode::Audio, "audio"}, {lighting::LiveMode::Screen, "screen"},
    {lighting::LiveMode::BassBloom, "bass-bloom"}, {lighting::LiveMode::ScreenEdge, "screen-edge"},
    {lighting::LiveMode::SpiralRainbow, "spiral-rainbow"}, {lighting::LiveMode::SoundLoom, "sound-loom"},
    {lighting::LiveMode::StereoWings, "stereo-wings"}, {lighting::LiveMode::MotionEmbers, "motion-embers"},
    {lighting::LiveMode::StainedGlass, "stained-glass"}, {lighting::LiveMode::CrossEcho, "cross-echo"},
    {lighting::LiveMode::VinylGroove, "vinyl-groove"}, {lighting::LiveMode::Pendulum, "pendulum"},
    {lighting::LiveMode::ChordGarden, "chord-garden"}, {lighting::LiveMode::RhythmWeave, "rhythm-weave"},
    {lighting::LiveMode::PanCompass, "panoramic-compass"}, {lighting::LiveMode::SceneCurtain, "scene-curtain"},
    {lighting::LiveMode::InkContour, "ink-contour"}, {lighting::LiveMode::ShadowTheatre, "shadow-theatre"},
    {lighting::LiveMode::DepthOfField, "depth-of-field"}, {lighting::LiveMode::RainGlass, "rain-glass"},
    {lighting::LiveMode::ColourRiver, "color-river"},
    {lighting::LiveMode::MotionComet, "motion-comet"},
    {lighting::LiveMode::PaintSplash, "paint-splash"},
    {lighting::LiveMode::RisingBubbles, "rising-bubbles"},
    {lighting::LiveMode::FlipMosaic, "flip-mosaic"},
    {lighting::LiveMode::RadarSweep, "radar-sweep"},
    {lighting::LiveMode::MirrorPrism, "mirror-prism"},
    {lighting::LiveMode::HeatCamera, "heat-camera"},
    {lighting::LiveMode::WaterTank, "water-tank"},
    {lighting::LiveMode::FlashBolt, "flash-bolt"},
    {lighting::LiveMode::Fireflies, "fireflies"},
    {lighting::LiveMode::ColourVortex, "color-vortex"},
    {lighting::LiveMode::ScreenPulse, "screen-pulse"},
    {lighting::LiveMode::ScreenBars, "screen-bars"},
    {lighting::LiveMode::ScreenShockwave, "screen-shockwave"},
    {lighting::LiveMode::FallingBlocks, "falling-blocks"},
    {lighting::LiveMode::KoiPond, "koi-pond"},
    {lighting::LiveMode::ResourceReactive, "resource-reactive"},
    {lighting::LiveMode::BeatWipe, "beat-wipe"}, {lighting::LiveMode::SoundWave, "sound-wave"},
    {lighting::LiveMode::DiscoFloor, "disco-floor"}, {lighting::LiveMode::Thunderstorm, "thunderstorm"},
    {lighting::LiveMode::Volcano, "volcano"}, {lighting::LiveMode::NorthernLights, "northern-lights"},
    {lighting::LiveMode::LavaLamp, "lava-lamp"}, {lighting::LiveMode::Kaleidoscope, "kaleidoscope"},
    {lighting::LiveMode::LaserShow, "laser-show"}, {lighting::LiveMode::Fireworks, "fireworks"},
    {lighting::LiveMode::Heartbeat, "heartbeat"}, {lighting::LiveMode::DrumKit, "drum-kit"},
    {lighting::LiveMode::Ocean, "ocean"}, {lighting::LiveMode::Zigzag, "zigzag"},
    {lighting::LiveMode::Snake, "snake"}, {lighting::LiveMode::LightTunnel, "light-tunnel"},
    {lighting::LiveMode::DnaHelix, "dna-helix"}, {lighting::LiveMode::Glitch, "glitch"}};

QSettings guiSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}

QRgb savedColor(const char *key, QRgb fallback) {
    const QColor c(guiSettings().value(QLatin1String(key)).toString());
    return c.isValid() ? c.rgb() : fallback;
}

// The sound server or capture portal can still be starting when lighting is unlocked.
// It gets this many more tries, this far apart, before the failure is reported.
constexpr int RestoreRetries = 5;
constexpr int RestoreDelayMs = 1000, RestoreRetryMs = 3000;
// A running effect that lost its keyboard or sound source is tried again after these delays, then given up.
constexpr int RecoverDelaysMs[] = {2000, 5000, 10000};
constexpr int RecoverTries = int(std::size(RecoverDelaysMs));
// A stream that ran this long was a working one: losing it later gets all tries again.
constexpr int RecoverResetMs = 30000;
// A frame may go out this much before the controller's interval has passed: the helper holds it
// until the controller is ready, while waiting for the next timer tick would cost a whole interval.
constexpr int FrameSlackMs = 4;
// SoundEar::Lead without what it assumes for the wait for a frame (48 ms) and for sending one (66 ms): capturing the
// sound and the controller's own share. A frame on a beat does not wait, and the helper measures how long it takes.
constexpr double CaptureSeconds = 0.056;
// The light against the sound (ms) is saved under the name of the output.
QString syncKey(const QString &output) {
    return QStringLiteral("lighting/sync/") + (output.isEmpty() ? QStringLiteral("any") : QString(output).replace('/', '_'));
}
// So long without sound, and the effect rests until something plays.
constexpr double RestAfterSeconds = 10;
// How often a running effect looks where the power comes from ("Save power on battery").
constexpr int BatteryReadMs = 10000;
// `streamSession_` of a launch restore's helper: no lighting access session authorized it, and it needs no start signal.
constexpr quint64 RestoreSession = ~quint64(0);

#ifdef CENTURION_SCREEN_CAPTURE
constexpr bool QtScreenCapture = true;
#else
constexpr bool QtScreenCapture = false;
#endif

bool waylandSession() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))
        || qEnvironmentVariable("XDG_SESSION_TYPE") == QStringLiteral("wayland");
}

// On Wayland the portal client is preferred: it remembers the screen choice, which Qt's QScreenCapture
// cannot. CENTURION_SCREEN_BACKEND=qt keeps Qt's own capture (where it is built in) instead.
bool portalCapture() {
    return waylandSession() && qEnvironmentVariable("CENTURION_SCREEN_BACKEND") != QStringLiteral("qt")
        && ScreenPortal::toolFound();
}

// Qt's own capture works only where Qt itself runs on Wayland (not offscreen, not XWayland).
bool qtCaptureUsable() {
    return QtScreenCapture && QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
}
}

struct ReactiveLighting::ScreenCapture {
#ifdef CENTURION_SCREEN_CAPTURE
    QMediaCaptureSession session;
    QScreenCapture capture;
    QVideoSink sink;
    QVideoFrame pending;
#endif
};

ReactiveLighting::ReactiveLighting(LightingAccess &access, QObject *parent)
    : QObject(parent), access_(access), sources_(new LightingSources(this)),
      resource_(new ResourceReactive(access, *sources_, this)), sound_(new SoundSource(this)), songs_(new SongWatch(this)),
      output_(new SoundOutput(this)),
      rotateColors_(guiSettings().value(QLatin1String(RotateColorsKey), true).toBool()),
      // Screen effects show the picture's own colours, unless the user had chosen rotation for every effect.
      rotateScreen_(guiSettings().value(QLatin1String(RotateScreenKey),
                                        guiSettings().value(QLatin1String(RotateColorsKey), false)).toBool()),
      saveOnBattery_(guiSettings().value(QLatin1String(SaveOnBatteryKey), false).toBool()) {
    rearOnly_ = guiSettings().value(QLatin1String(LiveAreaKey)).toString() == QStringLiteral("rear");
    lettersColor_ = savedColor(LettersKey, lettersColor_);
    wasdColor_ = savedColor(WasdKey, wasdColor_);
    previewLayout_ = lighting::streamLayout(QJsonDocument::fromJson(guiSettings().value(QLatin1String(LayoutKey)).toByteArray()).object());
    // The Resource Reactive page previews the stream's frames while that effect is on the keyboard.
    connect(this, &ReactiveLighting::changed, resource_, [this] {
        resource_->setRunning(mode_ == Mode::ResourceReactive && !layout_.lamps.isEmpty());
    });
    startup_.setSingleShot(true);
    stopTimer_.setSingleShot(true);
    restore_.setSingleShot(true);
    beat_.setSingleShot(true);
    beat_.setTimerType(Qt::PreciseTimer);
    connect(&beat_, &QTimer::timeout, this, [this] {
        if (usesAudio(mode_)) renderAudio(true);
        else if (lighting::hearsSound(mode_)) renderScreen(true);
    });
    connect(output_, &SoundOutput::changed, this, [this] {
        offset_.reset();
        if (sync_) sync_->setOutput(output_->title(), syncOffset());
    });
    tick_.setTimerType(Qt::PreciseTimer);
    tick_.setInterval(25);
    consolelog::watch(helper_);
    helper_->setStandardErrorFile(QProcess::nullDevice());

    connect(&startup_, &QTimer::timeout, this, [this] { stop(tr("Lighting source or keyboard did not respond.")); });
    connect(&stopTimer_, &QTimer::timeout, this, [this] {
        if (helper_->state() == QProcess::NotRunning) return;
        if (stopTimer_.interval() == 1500) {
            helper_->terminate();
            stopTimer_.start(1000);
        } else {
            helper_->kill();
            status_ = tr("Keyboard restoration could not be confirmed.");
            Q_EMIT failed(status_);
            Q_EMIT changed();
        }
    });
    connect(&restore_, &QTimer::timeout, this, [this] {
        if (restoreAttempts_ <= 0 || mode_ != Mode::Off) return;
        if (stopping()) {
            restore_.start(500);  // the previous attempt's helper is still putting the keyboard back
            return;
        }
        --restoreAttempts_;
        if (recovering_) ++recoverTries_;
        restoreStart_ = true;
        start(saved_);
        restoreStart_ = false;
    });
    connect(&access_, &LightingAccess::changed, this, [this] {
        if (!access_.granted()) {
            restore_.stop();
            // Once start has been sent, the helper may already have dropped its
            // privileges. Let its bounded startup handshake finish before deciding.
            if (mode_ != Mode::Off && !userStream_ && !restoreStream_ && (!streamSession_ || !layout_.lamps.isEmpty())) stop({});
            if (restoreAttempts_ > 0) status_ = tr("Unlock keyboard lighting to resume the saved effect.");
        } else if (restoreAttempts_ > 0 && mode_ == Mode::Off && !restore_.isActive()) {
            status_ = tr("Starting the saved live lighting effect…");
            restore_.start(RestoreDelayMs);
        }
        Q_EMIT changed();
    });
    // Emitted before Qt deletes the screen: a picture of it may still be on its way.
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this] { grabs_.waitForDone(); });
    // The tick draws the frames. Sound that PipeWire delivers waits for it; parec's draws one as soon as it arrives.
    connect(&tick_, &QTimer::timeout, this, [this] {
        if (usesAudio(mode_)) renderAudio();
        else if (usesScreen(mode_)) captureScreen();
        else if (mode_ == Mode::ResourceReactive && frameDue()) {
            lastRender_.start();
            submitFrame(resource_->compose());
        }
    });
    connect(sound_, &SoundSource::ready, this, [this] {
        if (usesAudio(mode_)) startHelper();
    });
    connect(sound_, &SoundSource::arrived, this, [this] {
        if (usesAudio(mode_)) renderAudio();  // a screen effect takes the samples with its next frame
    });
    connect(sound_, &SoundSource::heard, this, &ReactiveLighting::wake);
    connect(sound_, &SoundSource::lost, this, [this](bool started) {
        if (usesAudio(mode_)) {
            if (started) recover(tr("The audio monitor disconnected."));
            else stop(tr("Could not start the audio monitor."));
        } else {
            // A screen effect that hears sound keeps its picture; the monitor is started again, a few times.
            if (usesScreen(mode_) && lighting::hearsSound(mode_)) {
                if (monitorRetries_ > 0) { --monitorRetries_; QTimer::singleShot(MonitorRetryMs, this, &ReactiveLighting::syncMonitor); }
                else status_ = tr("The audio monitor disconnected. The effect follows the screen only.");
            }
            Q_EMIT changed();
        }
        startPending();
    });
    connect(sound_, &SoundSource::stopped, this, [this] {
        Q_EMIT changed();
        startPending();
    });
    // The players speak of what the computer plays, not of what the microphone hears.
    connect(songs_, &SongWatch::songChanged, this, [this] {
        if (sound_->input() == SoundSource::Input::Playback) levels_.ear.forgetRhythm();
    });
    connect(songs_, &SongWatch::paused, this, [this](bool on) {
        levels_.paused = on && sound_->input() == SoundSource::Input::Playback;
        pausedAt_.start();
    });
    // Any choice may change the calm picture of an effect at rest.
    connect(this, &ReactiveLighting::changed, this, &ReactiveLighting::wake);
    connect(helper_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (mode_ != Mode::Off && error == QProcess::FailedToStart) stop(tr("Could not start the lighting helper."));
    });
    connect(helper_, &QProcess::readyReadStandardOutput, this, &ReactiveLighting::readHelper);
    connect(helper_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exitStatus) {
        readHelper();
        stopTimer_.stop();
        if (mode_ != Mode::Off) {
            if (restoreStream_ && restoreAttempts_ > 0 && (code == 126 || code == 127)) {
                // Not authorized (dialog dismissed, not allowed): the saved effect waits for the unlock instead.
                stop({});
                status_ = tr("Unlock keyboard lighting to resume the saved effect.");
            } else if ((!streamSession_ || restoreStream_) && (code == 126 || code == 127)) {
                restoreAttempts_ = 0;
                stop(tr("Live lighting authorization was cancelled or denied."));
            } else {
                recover(tr("The lighting helper disconnected."));
            }
        }
        else if (streamSession_ && (code != 0 || exitStatus != QProcess::NormalExit)) {
            if (status_.isEmpty()) {
                status_ = tr("Keyboard restoration could not be confirmed.");
                Q_EMIT failed(status_);
            }
        }
        Q_EMIT changed();
        startPending();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &ReactiveLighting::finishShutdown);
    QDBusConnection::systemBus().connect(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
                                         QStringLiteral("org.freedesktop.login1.Manager"), QStringLiteral("PrepareForSleep"), this,
                                         SLOT(prepareForSleep(bool)));
}

ReactiveLighting::~ReactiveLighting() {
    finishShutdown();
    if (helper_->state() == QProcess::NotRunning) {
        delete helper_;
    } else {
        // A helper started by pkexec cannot be killed by the GUI. Its stdin
        // has been closed, so let it exit and restore the keyboard on EOF.
        disconnect(helper_, nullptr, this, nullptr);
        connect(helper_, &QProcess::finished, helper_, &QObject::deleteLater);
    }
}

bool ReactiveLighting::screenAvailable() const {
    const auto platform = QGuiApplication::platformName();
    if (platform == QStringLiteral("xcb") && qEnvironmentVariable("XDG_SESSION_TYPE") != QStringLiteral("wayland"))
        return QGuiApplication::primaryScreen() != nullptr;
    if (portalCapture() && pipewire_ != Plugin::Missing) return true;
    return qtCaptureUsable();
}

// Before a screen effect replaces anything on Wayland: is the portal client's GStreamer element there?
// True while that is being checked (the effect starts from the answer, unless another choice came first).
bool ReactiveLighting::awaitPortalCheck(Mode mode, bool choice, bool fromScene) {
    if (!usesScreen(mode) || !portalCapture() || pipewire_ == Plugin::Found || pipewire_ == Plugin::Missing) return false;
    probeFor_ = mode;
    probeChoice_ = choice;
    probeScene_ = fromScene;
    status_ = tr("Checking screen capture support…");
    Q_EMIT changed();
    if (pipewire_ == Plugin::Checking) return true;
    pipewire_ = Plugin::Checking;
    ScreenPortal::checkPlugin(this, [this](bool found) {
        const Mode wanted = std::exchange(probeFor_, Mode::Off);
        // Another choice came in meanwhile: the answer is dropped and starts nothing.
        if (wanted == Mode::Off) {
            pipewire_ = Plugin::Unknown;
            return;
        }
        pipewire_ = found ? Plugin::Found : Plugin::Missing;
        if (!screenAvailable()) {
            // The running effect and the saved choice stay as they are.
            if (!probeChoice_) restoreAttempts_ = 0;
            status_ = tr("Screen capture on Wayland needs the GStreamer PipeWire plugin (pipewiresrc).");
            // A scene's request ends here: report it like a stream that failed to start.
            if (std::exchange(probeScene_, false)) Q_EMIT failed(status_);
            Q_EMIT changed();
            return;
        }
        status_.clear();
        const bool fromSceneRequest = std::exchange(probeScene_, false);
        if (probeChoice_) {
            select(wanted, fromSceneRequest);
        } else {
            restoreStart_ = !fromSceneRequest;
            start(wanted, fromSceneRequest);
            restoreStart_ = false;
        }
        Q_EMIT changed();
    });
    return true;
}

QList<QPair<ReactiveLighting::Mode, QString>> ReactiveLighting::modes() const {
    return {{Mode::Off, tr("Off")}, {Mode::Audio, tr("Audio reactive")},
            {Mode::Screen, tr("Screen color sync")}, {Mode::BassBloom, tr("Bass bloom")},
            {Mode::ScreenEdge, tr("Screen edge glow")}, {Mode::SpiralRainbow, tr("Spiral rainbow")},
            {Mode::SoundLoom, tr("Sound loom")}, {Mode::StereoWings, tr("Stereo wings")},
            {Mode::MotionEmbers, tr("Motion embers")}, {Mode::StainedGlass, tr("Stained glass")},
            {Mode::CrossEcho, tr("Cross echo")},
            {Mode::VinylGroove, tr("Vinyl groove")},
            {Mode::Pendulum, tr("Pendulum")},
            {Mode::ChordGarden, tr("Chord garden")},
            {Mode::RhythmWeave, tr("Rhythm weave")},
            {Mode::BeatWipe, tr("Beat wipe")}, {Mode::SoundWave, tr("Sound wave")},
            {Mode::DiscoFloor, tr("Disco floor")}, {Mode::Thunderstorm, tr("Thunderstorm")},
            {Mode::Volcano, tr("Volcano")}, {Mode::NorthernLights, tr("Northern lights")},
            {Mode::LavaLamp, tr("Lava lamp")}, {Mode::Kaleidoscope, tr("Kaleidoscope")},
            {Mode::LaserShow, tr("Laser show")}, {Mode::Fireworks, tr("Fireworks")},
            {Mode::Heartbeat, tr("Heartbeat")}, {Mode::DrumKit, tr("Drum kit")},
            {Mode::Ocean, tr("Ocean")}, {Mode::Zigzag, tr("Zigzag")},
            {Mode::Snake, tr("Snake")}, {Mode::LightTunnel, tr("Light tunnel")},
            {Mode::DnaHelix, tr("DNA helix")}, {Mode::Glitch, tr("Glitch")},
            {Mode::PanCompass, tr("Panoramic compass")},
            {Mode::SceneCurtain, tr("Scene curtain")},
            {Mode::InkContour, tr("Neon contour")},
            {Mode::ShadowTheatre, tr("Shadow theatre")},
            {Mode::DepthOfField, tr("Depth of field")}, {Mode::RainGlass, tr("Rain glass")},
            {Mode::ColourRiver, tr("Color river")},
            {Mode::MotionComet, tr("Motion comet")},
            {Mode::PaintSplash, tr("Paint splash")},
            {Mode::RisingBubbles, tr("Rising bubbles")},
            {Mode::FlipMosaic, tr("Flip mosaic")},
            {Mode::RadarSweep, tr("Radar sweep")},
            {Mode::MirrorPrism, tr("Prism")},
            {Mode::HeatCamera, tr("Heat camera")},
            {Mode::WaterTank, tr("Water tank")},
            {Mode::FlashBolt, tr("Plasma ball")},
            {Mode::Fireflies, tr("Fireflies")},
            {Mode::ColourVortex, tr("Color vortex")},
            {Mode::ScreenPulse, tr("Pop art")},
            {Mode::ScreenBars, tr("Screen bars")},
            {Mode::ScreenShockwave, tr("Screen shockwave")},
            {Mode::FallingBlocks, tr("Falling blocks")},
            {Mode::KoiPond, tr("Koi pond")},
            {Mode::ResourceReactive, tr("Resource Reactive")}};
}

// Whether this computer can run the effect at all. Switching between effects that need another input
// (audio, screen, Resource Reactive) stops the running one first (select, startPending).
bool ReactiveLighting::modeAvailable(Mode mode) const {
    if (mode == Mode::Off || mode == mode_) return true;
    if (usesAudio(mode)) return SoundSource::available();
    if (usesScreen(mode)) return screenAvailable();
    return true;
}

bool ReactiveLighting::canSelect(Mode mode) const {
    if (stopping()) return mode == Mode::Off && (pending_ != Mode::Off || probeFor_ != Mode::Off || restoreAttempts_ > 0);
    if (mode == Mode::Off && (mode_ != Mode::Off || restoreAttempts_ > 0 || probeFor_ != Mode::Off)) return true;
    return access_.granted() && modeAvailable(mode);
}

// "● Running · Bass bloom": a dot in the state's colour and the status line.
QWidget *ReactiveLighting::statusLine(QWidget *parent) {
    auto *line = theme::experimentalEnabled() ? new pageparts::Note(420) : new QLabel(parent);
    line->setParent(parent);
    line->setObjectName(QStringLiteral("liveStatus"));
    line->setTextFormat(Qt::RichText);
    line->setWordWrap(true);
    const auto refresh = [this, line] {
        const auto all = modes();
        // While the capture check runs nothing has started yet: the effect waiting for it is named.
        const Mode shown = mode_ != Mode::Off ? mode_ : probeFor_;
        const auto named = std::find_if(all.cbegin(), all.cend(), [shown](const auto &m) { return m.first == shown; });
        const QString name = named != all.cend() ? named->second : QString();
        const bool lockedStream = !access_.granted() && userStream_;
        QString state, color;
        if (mode_ != Mode::Off && !layout_.lamps.isEmpty()) {
            state = tr("Running: %1").arg(name);
            color = QString::fromLatin1(theme::OK);
        } else if (shown != Mode::Off || pending_ != Mode::Off || stopping()) {
            state = shown != Mode::Off ? tr("Starting: %1").arg(name) : tr("Switching…");
            color = QString::fromLatin1(theme::WARN);
        } else {
            state = tr("Off: the keyboard shows its stored effect");
            color = QString::fromLatin1(theme::MUTED);
        }
        QString detail = lockedStream ? tr("Live lighting is running with keyboard-only access.") : status_;
        // Red is for what went wrong for good; an effect still waiting for another try is not.
        if (shown == Mode::Off && !status_.isEmpty() && pending_ == Mode::Off && !stopping())
            color = QString::fromLatin1(restoreAttempts_ > 0 ? theme::WARN : theme::DANGER);
        line->setText(QStringLiteral("<span style='color:%1;font-size:14px'>●</span>&nbsp; <b>%2</b>%3")
                          .arg(color, state.toHtmlEscaped(),
                               detail.isEmpty() ? QString() : QStringLiteral(" &nbsp;·&nbsp; ") + detail.toHtmlEscaped()));
    };
    connect(this, &ReactiveLighting::changed, line, refresh);
    refresh();
    return line;
}

QWidget *ReactiveLighting::rhythmLine(QWidget *parent) {
    auto *line = new QWidget(parent);
    auto *row = new QHBoxLayout(line);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(theme::GAP_S);
    auto *tempo = new QLabel(line);
    tempo->setObjectName(QStringLiteral("rhythm"));
    tempo->setProperty("role", "muted");
    tempo->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    tempo->setToolTip(tr("The tempo the light follows. Locked: the next beats are known and drawn on time."));
    const QString locked = tr("%1 BPM · locked"), searching = tr("Finding the rhythm…");
    // The longest text's width, so that the row stands still while the number changes.
    tempo->setMinimumWidth(std::max(tempo->fontMetrics().horizontalAdvance(locked.arg(888)), tempo->fontMetrics().horizontalAdvance(searching)) + 4);
    auto *sync = new QPushButton(tr("Sync…"), line);
    sync->setObjectName(QStringLiteral("liveSync"));
    sync->setToolTip(tr("Set the light against the sound, for example for wireless headphones. Needs a running sound effect."));
    row->addWidget(tempo);
    row->addWidget(sync);
    connect(sync, &QPushButton::clicked, this, [this, line] { openSync(line->window()); });
    const auto state = [this, sync] {
        sync->setEnabled(usesAudio(mode_) && !layout_.lamps.isEmpty() && sound_->input() == SoundSource::Input::Playback);
    };
    connect(this, &ReactiveLighting::changed, sync, state);
    state();
    const auto show = [this, tempo, locked, searching, shown = 0.0, since = QElapsedTimer()]() mutable {
        if (!onscreen::visible(tempo) || (hearing() && since.isValid() && since.elapsed() < 400)) return;
        since.start();
        const auto &ear = levels_.ear;
        // A number that wavers between two neighbours stays.
        if (ear.locked() && std::abs(ear.tempo() - shown) > 0.7) shown = ear.tempo();
        const bool running = hearing() && !layout_.lamps.isEmpty() && ear.quiet() < 2;
        const QString text = !running ? QString() : ear.locked() ? locked.arg(std::lround(shown)) : searching;
        if (tempo->text() != text) tempo->setText(text);
    };
    connect(this, &ReactiveLighting::frameShown, tempo, show);
    onscreen::whenShown(tempo, show);
    return line;
}

void ReactiveLighting::openSync(QWidget *parent) {
    if (sync_ || !usesAudio(mode_) || layout_.lamps.isEmpty()) return;
    sync_ = new SyncDialog(parent);
    sync_->setAttribute(Qt::WA_DeleteOnClose);
    offset_ = syncOffset();
    sync_->setOutput(output_->title(), *offset_);
    // Whatever played before says nothing about the click.
    levels_ = {};
    connect(sync_, &SyncDialog::moved, this, [this](int offset) { offset_ = offset; });
    connect(this, &ReactiveLighting::frameShown, sync_, [this] { if (sync_) sync_->setFollowing(levels_.ear.locked()); });
    connect(sync_, &QDialog::finished, this, [this](int result) {
        if (result == QDialog::Accepted && offset_)
            guiSettings().setValue(syncKey(output_->name()), *offset_);
        offset_.reset();
        sync_ = nullptr;
        levels_ = {};
        wake();
    });
    sync_->open();
}

QWidget *ReactiveLighting::liveEffectsPage(QWidget *parent) {
    auto *scroll = new QScrollArea(parent);
    QWidget *result = scroll;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto *page = new QWidget(scroll);
    scroll->setWidget(page);
    auto *root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(theme::GAP_S);

    // ── status, rotation and off ──
    const bool studio = theme::experimentalEnabled();
    auto *head = new QGroupBox(tr("Live lighting"), page);
    glyphs::title(head, studio ? "sliders" : "pulse");
    auto *headRow = studio ? nullptr : new QHBoxLayout(head);
    auto *status = statusLine(head);
    if (headRow) {
        headRow->setSpacing(theme::GAP_S);
        headRow->addWidget(status, 1);
    }
    auto *rotate = new QCheckBox(tr("Rotate colors"), head);
    rotate->setObjectName(QStringLiteral("rotateColors"));
    rotate->setToolTip(tr("Sound effects change to another set of colors every 14 seconds, on a beat. Screen effects go through the full color wheel every 16 seconds. Turn off to keep the original colors. Sound and screen effects each keep their own choice."));
    auto *thrifty = new QCheckBox(tr("Save power on battery"), head);
    thrifty->setObjectName(QStringLiteral("saveOnBattery"));
    thrifty->setToolTip(tr("On battery, sound effects light the keyboard on every beat and twice between two beats, not all the time. Movement is less smooth."));
    thrifty->setChecked(saveOnBattery_);
    connect(thrifty, &QCheckBox::toggled, this, [this](bool enabled) {
        saveOnBattery_ = enabled;
        guiSettings().setValue(QLatin1String(SaveOnBatteryKey), enabled);
    });
    // Not kept for the next start: Centurion never opens the microphone on its own.
    auto *input = studio ? new pageparts::Choice(head) : new QComboBox(head);
    input->setObjectName(QStringLiteral("soundInput"));
    input->setAccessibleName(tr("Sound source"));
    input->addItem(tr("Sound of the computer"));
    input->addItem(tr("Microphone or line input"));
    input->setToolTip(tr("What the sound effects follow. For music in the room choose the microphone or line input: the default input of your system settings. It is never recorded, and after a restart Centurion follows the sound of the computer again."));
    connect(input, &QComboBox::activated, this, [this](int index) {
        chooseInput(index ? SoundSource::Input::Microphone : SoundSource::Input::Playback);
    });
    auto *screenRotate = studio ? new QCheckBox(tr("Rotate screen colors"), page) : nullptr;
    if (screenRotate) {
        screenRotate->setObjectName(QStringLiteral("rotateScreenColors"));
        screenRotate->setToolTip(rotate->toolTip());
        rotate->setText(tr("Rotate sound colors"));
    }
    auto *brightness = new QSlider(Qt::Horizontal, head);
    brightness->setObjectName(QStringLiteral("liveBrightness"));
    brightness->setRange(0, lighting::MAX_BRIGHTNESS);
    brightness->setPageStep(1);
    brightness->setAccessibleName(tr("Brightness"));
    brightness->setToolTip(tr("Adjust the running effect only. The stored keyboard profile stays unchanged."));
    auto *caption = new QLabel(brightness->accessibleName(), head);
    caption->setProperty("role", "muted");
    caption->setBuddy(brightness);
    auto *level = new QLabel(head);
    auto *light = new QHBoxLayout;
    light->addWidget(caption);
    light->addWidget(brightness, 1);
    light->addWidget(level);
    const auto canDim = [this] {
        return access_.granted() && !stopping() && !layout_.lamps.isEmpty() && (usesAudio(mode_) || usesScreen(mode_));
    };
    connect(brightness, &QSlider::valueChanged, this, [this, canDim](int value) {
        if (canDim()) {
            streamBrightness_ = value;
            screenDirty_ = true;
            remember(mode_);
        }
        Q_EMIT changed();
    });
    auto *off = new QPushButton(tr("Live effects off"), head);
    off->setObjectName(QStringLiteral("liveOff"));
    off->setToolTip(tr("Stop the live effect: the keyboard shows its stored effect again."));
    if (headRow) {
        headRow->addLayout(light);
        headRow->addWidget(rhythmLine(head));
        headRow->addWidget(rotate);
        headRow->addWidget(thrifty);
        headRow->addWidget(input);
        headRow->addWidget(off);
        root->addWidget(head);
    }
    connect(off, &QPushButton::clicked, this, [this] { select(Mode::Off); });
    const auto setRotation = [this](bool screen, bool enabled) {
        if (!access_.granted() || stopping()) {
            Q_EMIT changed();
            return;
        }
        // Until it is saved the screen effects' choice follows this one: fix it before they part.
        if (!screen) guiSettings().setValue(QLatin1String(RotateScreenKey), rotateScreen_);
        (screen ? rotateScreen_ : rotateColors_) = enabled;
        guiSettings().setValue(QLatin1String(screen ? RotateScreenKey : RotateColorsKey), enabled);
        screenDirty_ = true;
        Q_EMIT changed();
    };
    connect(rotate, &QCheckBox::toggled, this, [this, studio, setRotation](bool on) {
        setRotation(!studio && usesScreen(shownMode()), on);
    });
    if (screenRotate) connect(screenRotate, &QCheckBox::toggled, this, [setRotation](bool on) { setRotation(true, on); });

    // The studio uses the profile editor's effect lists. Classic keeps its five-column gallery.
    const QString captureText = tr("The last active effect resumes at launch. Screen effects use screen sharing. Your desktop may mute notifications while the screen is shared.");
    auto *galleries = studio ? nullptr : new QHBoxLayout;
    if (galleries) galleries->setSpacing(theme::GAP_S);
    QList<QPair<QToolButton *, Mode>> tiles;
    QGroupBox *soundBox = nullptr, *screenBox = nullptr;
    QList<QPair<QListWidget *, bool>> lists;
    constexpr int across = 5;
    for (const bool sound : {true, false}) {
        auto *box = new QGroupBox(sound ? tr("Sound effects") : tr("Screen effects"), page);
        box->setObjectName(sound ? QStringLiteral("soundEffects") : QStringLiteral("screenEffects"));
        (sound ? soundBox : screenBox) = box;
        if (studio) {
            glyphs::title(box, sound ? "audio" : "display");
            box->setProperty("tint", "purple");
            auto *column = new QVBoxLayout(box);
            column->setSpacing(theme::GAP_S);
            auto *list = LightingPages::effectList();
            lists.append({list, sound});
            list->setAccessibleName(box->title());
            // Arrow keys browse without starting capture. Only the controller selects the running row.
            list->setSelectionMode(QAbstractItemView::NoSelection);
            for (const auto &[mode, name] : modes()) {
                if (sound ? !usesAudio(mode) : !usesScreen(mode)) continue;
                auto *item = new QListWidgetItem(name, list);
                item->setData(Qt::UserRole, int(mode));
                item->setToolTip(description(mode));
            }
            const auto activate = [this](QListWidgetItem *item) {
                const auto mode = Mode(item->data(Qt::UserRole).toInt());
                if (mode != shownMode()) select(mode);
            };
            connect(list, &QListWidget::itemClicked, this, activate);
            connect(list, &QListWidget::itemActivated, this, activate);
            column->addWidget(list, 1);
            auto *why = new QLabel(box);
            why->setObjectName(QStringLiteral("whyNot"));
            why->setProperty("role", "muted");
            why->setAlignment(Qt::AlignCenter);
            why->setWordWrap(true);
            column->addWidget(why);
            continue;
        }
        auto *grid = new QGridLayout(box);
        grid->setHorizontalSpacing(theme::GAP_S);
        grid->setVerticalSpacing(theme::GAP_XS);
        theme::setLiveSheet(box, [] {
            return QStringLiteral(
                       "QToolButton#effectTile{background:%1;border:1px solid %2;border-radius:8px;padding:3px 6px;color:%3}"
                       "QToolButton#effectTile:hover{background:%4}"
                       "QToolButton#effectTile:checked{background:%4;border:2px solid %5;color:%3;font-weight:bold}"
                       "QToolButton#effectTile:disabled{color:%6;background:%7}")
                .arg(theme::BG2, theme::BORDER_SOFT, theme::FG, theme::BG3, theme::ACCENT, theme::MUTED, theme::BG1);
        });
        int index = 0;
        for (const auto &[mode, name] : modes()) {
            if (sound ? !usesAudio(mode) : !usesScreen(mode)) continue;
            auto *tile = new QToolButton(box);
            tile->setObjectName(QStringLiteral("effectTile"));
            const auto *key = std::find_if(std::begin(ModeNames), std::end(ModeNames), [mode](const auto &m) { return m.first == mode; });
            tile->setProperty("effect", QLatin1String(key->second));
            tile->setText(name);
            tile->setAccessibleName(name);
            tile->setCheckable(true);
            tile->setToolButtonStyle(Qt::ToolButtonTextOnly);
            tile->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            tile->setMinimumHeight(30);  // the natural size hint still grows with the font
            grid->addWidget(tile, index / across, index % across);
            ++index;
            tiles.append({tile, mode});
            connect(tile, &QToolButton::clicked, this, [this, mode] {
                if (mode != mode_) select(mode);
                Q_EMIT changed();  // a click on the running effect leaves it checked
            });
        }
        for (int c = 0; c < across; ++c) grid->setColumnStretch(c, 1);
        grid->setRowStretch(index / across + 1, 1);
        galleries->addWidget(box, 1);
    }
    if (galleries) root->addLayout(galleries);
    if (waylandSession() && !studio) {
        auto *captureNote = new QLabel(captureText, page);
        captureNote->setWordWrap(true);
        captureNote->setProperty("role", QStringLiteral("muted"));
        root->addWidget(captureNote);
    }

    // ── where screen effects show (LampArray keyboards report each lamp's key, so the rear strip is known) ──
    auto *area = new QGroupBox(tr("Screen effect area"), page);
    glyphs::title(area, "table");
    auto *areaRow = studio ? new QHBoxLayout : new QHBoxLayout(area);
    areaRow->setSpacing(theme::GAP_S);
    auto *areaChoice = studio ? new pageparts::Choice(area) : new QComboBox(area);
    areaChoice->setObjectName(QStringLiteral("liveArea"));
    areaChoice->addItem(tr("Whole keyboard"), QStringLiteral("all"));
    areaChoice->addItem(tr("Rear strip only"), QStringLiteral("rear"));
    areaChoice->setToolTip(tr("Rear strip only: the screen colours go to the light strip behind the keys; letter keys and "
                              "W A S D take the fixed colours beside, every other key and the front strip stay off."));
    areaChoice->setCurrentIndex(rearOnly_ ? 1 : 0);
    const auto colorButton = [this, area](const QString &text, QRgb *target, const char *key) {
        auto *b = new QToolButton(area);
        b->setText(text);
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        const auto paint = [b, target] {
            const bool round = theme::experimentalEnabled();
            QPixmap swatch = round ? LightingPages::colorDisc(QColor(*target)) : QPixmap(18, 12);
            if (round) b->setIconSize(swatch.size());
            else swatch.fill(QColor(*target));
            b->setIcon(QIcon(swatch));
            b->setToolTip(QColor(*target).name());
        };
        paint();
        connect(this, &ReactiveLighting::changed, b, [paint, b, target] {
            if (b->toolTip() != QColor(*target).name()) paint();
        });
        connect(b, &QToolButton::clicked, this, [this, b, target, key, text] {
            const QColor c = QColorDialog::getColor(QColor(*target), b, text);
            if (!c.isValid() || !access_.granted()) return;
            *target = c.rgb();
            guiSettings().setValue(QLatin1String(key), c.name());
            screenDirty_ = true;
            Q_EMIT changed();
        });
        return b;
    };
    auto *letters = colorButton(tr("Letters"), &lettersColor_, LettersKey);
    auto *wasd = colorButton(tr("WASD"), &wasdColor_, WasdKey);
    letters->setObjectName(QStringLiteral("liveLetters"));
    wasd->setObjectName(QStringLiteral("liveWasd"));
    auto *areaNote = studio ? new pageparts::Note(460) : new QLabel(area);
    areaNote->setParent(area);
    areaNote->setProperty("role", "muted");
    areaNote->setWordWrap(true);
    if (!studio) areaRow->addWidget(areaChoice);
    areaRow->addWidget(letters);
    areaRow->addWidget(wasd);
    if (!studio) {
        areaRow->addWidget(areaNote, 1);
        root->addWidget(area);
    }
    connect(areaChoice, &QComboBox::activated, this, [this, areaChoice] {
        if (!access_.granted()) { Q_EMIT changed(); return; }
        rearOnly_ = areaChoice->currentData().toString() == QStringLiteral("rear");
        guiSettings().setValue(QLatin1String(LiveAreaKey), areaChoice->currentData().toString());
        screenDirty_ = true;
        Q_EMIT changed();
    });

    // ── the keyboard as the running effect lights it ──
    auto *keyboard = new QGroupBox(studio ? QString() : tr("Keyboard colors"), page);
    if (!studio) glyphs::title(keyboard, "keyboard");
    auto *keyboardLayout = new QVBoxLayout(keyboard);
    auto *preview = new LampCanvas(keyboard);
    preview->setObjectName(QStringLiteral("lampPreview"));
    preview->setPlaceholder(tr("The key layout is read when a live effect starts."));
    keyboardLayout->addWidget(preview, 1);
    if (studio) {
        using namespace pageparts;
        // Keep the same zoom row and pinned action bar as the profile editor.
        keyboard->setAccessibleName(tr("Keyboard colors"));
        keyboard->setProperty("bare", true);
        auto *zoomOut = new QPushButton(QStringLiteral("−")), *zoomIn = new QPushButton(QStringLiteral("+")), *fit = new QPushButton(tr("Fit"));
        zoomOut->setToolTip(tr("Zoom out (Ctrl+wheel)"));
        zoomIn->setToolTip(tr("Zoom in (Ctrl+wheel)"));
        fit->setToolTip(tr("Show the whole keyboard (double click beside the keys)"));
        connect(zoomOut, &QPushButton::clicked, preview, [preview] { preview->zoomBy(1 / 1.2); });
        connect(zoomIn, &QPushButton::clicked, preview, [preview] { preview->zoomBy(1.2); });
        connect(fit, &QPushButton::clicked, preview, &LampCanvas::fit);
        areaNote->setAlignment(Qt::AlignCenter);
        keyboardLayout->insertWidget(0, (new ActionBar(nullptr, areaNote, strip({zoomOut, zoomIn, fit})))->bare(HEAD_ROW));
        auto *options = new QVBoxLayout(head);
        options->addLayout(light);
        options->addWidget(rotate);
        options->addWidget(thrifty);
        options->addWidget(input);
        auto *screen = new QVBoxLayout(area);
        screen->addWidget(areaChoice);
        screen->addLayout(areaRow);
        screen->addWidget(screenRotate);
        new EqualHeight(head, area);
        even(scroll);
        root->addWidget(new Flanks(LightingPages::side(soundBox, head), keyboard, LightingPages::side(screenBox, area),
                                   KEYBOARD_SIDE, KEYBOARD_MIDDLE), 1);
        auto *host = new QWidget(parent);
        auto *layout = new QVBoxLayout(host);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(theme::GAP_S);
        layout->addWidget(scroll, 1);
        layout->addWidget(new ActionBar(status, off, rhythmLine(host)));
        result = host;
    } else {
        root->addWidget(keyboard, 1);
        root->addStretch(0);
    }
    // The colours are decoded only while they can be seen; shown again, it catches up with the keyboard.
    const auto paint = [this, preview] {
        preview->setLampLayout(previewLayout_);
        if (onscreen::visible(preview)) preview->setColors(lighting::frameColors(previousFrame_));
    };
    connect(this, &ReactiveLighting::frameShown, preview, paint);
    onscreen::whenShown(preview, paint);

    const auto refresh = [this, rotate, input, screenRotate, brightness, level, canDim, off, lists, tiles, soundBox, screenBox,
                          areaChoice, letters, wasd, areaNote, studio, captureText] {
        const QSignalBlocker blockRotation(rotate);
        input->setCurrentIndex(sound_->input() == SoundSource::Input::Microphone);
        areaChoice->setCurrentIndex(rearOnly_ ? 1 : 0);
        areaChoice->setEnabled(access_.granted());
        letters->setEnabled(access_.granted() && rearOnly_);
        wasd->setEnabled(access_.granted() && rearOnly_);
        const bool known = !layout_.lamps.isEmpty();
        areaNote->setText(!rearOnly_ ? (studio ? tr("The keyboard as the running effect lights it") : QString())
                          : known && lighting::rearStripLamps(layout_).isEmpty()
                              ? tr("This keyboard reports no rear strip: the whole keyboard shows the effect.")
                              : tr("Applies to screen effects."));
        if (studio) areaNote->setVisible(!areaNote->text().isEmpty());
        const QSignalBlocker blockBrightness(brightness);
        brightness->setEnabled(canDim());
        brightness->setValue(mode_ == Mode::Off || streamBrightness_ < 0 ? lighting::MAX_BRIGHTNESS : streamBrightness_);
        level->setText(QString::number(brightness->value()));
        rotate->setChecked(studio ? rotateColors_ : rotates(shownMode()));
        rotate->setEnabled(access_.granted() && !stopping() && mode_ != Mode::ResourceReactive);
        off->setEnabled(canSelect(Mode::Off) && (mode_ != Mode::Off || restoreAttempts_ > 0 || pending_ != Mode::Off || probeFor_ != Mode::Off));
        for (const auto &[tile, mode] : tiles) {
            tile->setChecked(probeFor_ != Mode::Off ? mode == probeFor_ : mode == mode_ || mode == pending_);
            tile->setEnabled(canSelect(mode));
            tile->setToolTip(!modeAvailable(mode) && usesAudio(mode) ? tr("Needs PipeWire or parec.")
                             : !modeAvailable(mode) && usesScreen(mode) ? tr("Needs X11 or Wayland screen capture support.")
                             : !access_.granted() ? tr("Unlock keyboard lighting to choose an effect.")
                             : description(mode));
        }
        // Why a whole group is unavailable, where it shows.
        if (studio) {
            const QSignalBlocker blockScreen(screenRotate);
            screenRotate->setChecked(rotateScreen_);
            screenRotate->setEnabled(rotate->isEnabled());
            for (const auto &[list, sound] : lists) {
                list->setEnabled(access_.granted() && !stopping() && (sound ? SoundSource::available() : screenAvailable()));
                auto *selection = list->selectionModel();
                const auto matches = list->model()->match(list->model()->index(0, 0), Qt::UserRole, int(shownMode()), 1, Qt::MatchExactly);
                if (matches.isEmpty()) selection->clearSelection();
                else if (!selection->isSelected(matches.first())) {
                    selection->select(matches.first(), QItemSelectionModel::ClearAndSelect);
                    list->scrollTo(matches.first());
                }
                list->setToolTip(access_.granted() ? QString() : tr("Unlock keyboard lighting to choose an effect."));
            }
            const auto say = [](QGroupBox *box, const QString &text) {
                auto *why = box->findChild<QLabel *>(QStringLiteral("whyNot"));
                why->setText(text);
                why->setVisible(!text.isEmpty());
            };
            say(soundBox, !SoundSource::available() ? tr("Needs PipeWire or parec.") : QString());
            say(screenBox, !screenAvailable() ? tr("Needs X11 or Wayland screen capture support.")
                           : waylandSession() ? captureText : tr("The last active effect resumes at launch."));
            return;
        }
        soundBox->setTitle(!SoundSource::available() ? tr("Sound effects · needs PipeWire or parec") : tr("Sound effects"));
        screenBox->setTitle(screenAvailable() ? tr("Screen effects") : tr("Screen effects · needs X11 or Wayland screen capture"));
    };
    connect(this, &ReactiveLighting::changed, page, refresh);
    refresh();
    result->setObjectName(QStringLiteral("liveEffectsPage"));
    return result;
}

QWidget *ReactiveLighting::resourcePage(QWidget *parent) {
    auto *header = new QWidget(parent);
    auto *row = new QHBoxLayout(header);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(theme::GAP_M);
    // The accent marks the action open to take: starting. Stopping is an ordinary button.
    auto *start = new QPushButton(header), *stop = new QPushButton(tr("Stop"), header);
    start->setObjectName(QStringLiteral("btnAccent"));
    start->setProperty("rrRun", QStringLiteral("start"));
    stop->setObjectName(QStringLiteral("rrStop"));
    for (auto *b : {start, stop}) {
        b->setMinimumWidth(170);
        row->addWidget(b);
    }
    // Experimental: the page's bar takes the state on the left and these keys in the middle.
    QWidget *state = statusLine(header);
    if (theme::experimentalEnabled()) {
        start->setProperty("primary", true);
        state->setProperty("rrState", true);
    } else {
        row->addWidget(state, 1);
    }
    connect(start, &QPushButton::clicked, this, [this] { select(Mode::ResourceReactive); });
    connect(stop, &QPushButton::clicked, this, [this] { select(Mode::Off); });
    const auto refresh = [this, start, stop] {
        const bool on = mode_ == Mode::ResourceReactive || pending_ == Mode::ResourceReactive;
        start->setVisible(!on);
        stop->setVisible(on);
        start->setText(mode_ != Mode::Off ? tr("Switch to Resource Reactive") : tr("Start Resource Reactive"));
        start->setEnabled(canSelect(Mode::ResourceReactive));
        stop->setEnabled(canSelect(Mode::Off));
    };
    connect(this, &ReactiveLighting::changed, start, refresh);
    refresh();
    return resource_->page(parent, header);
}

void ReactiveLighting::addMenuActions(QMenu *menu) {
    auto *off = menu->addAction(tr("Live effects off"), this, [this] { select(Mode::Off); });
    menu->addSeparator();
    auto *audio = menu->addMenu(QIcon::fromTheme(QStringLiteral("audio-volume-high")), tr("Audio effects"));
    auto *screen = menu->addMenu(QIcon::fromTheme(QStringLiteral("video-display")), tr("Screen effects"));
    // The tray knows an entry by its data and draws its picture.
    audio->menuAction()->setData(QStringLiteral("audio-effects"));
    screen->menuAction()->setData(QStringLiteral("screen-effects"));
    auto *group = new QActionGroup(menu);
    const auto bind = [this, group](QAction *action, Mode mode) {
        group->addAction(action);
        action->setCheckable(true);
        for (const auto &[value, key] : ModeNames) if (value == mode) action->setData(QLatin1String(key));
        const auto refresh = [this, action, mode] {
            action->setChecked(mode == mode_);
            action->setEnabled(canSelect(mode));
        };
        connect(this, &ReactiveLighting::changed, action, refresh);
        refresh();
    };
    bind(off, Mode::Off);
    for (const auto &[mode, name] : modes()) {
        if (mode == Mode::Off) continue;
        auto *category = usesAudio(mode) ? audio : usesScreen(mode) ? screen : menu;
        bind(category->addAction(name, this, [this, mode] { select(mode); }), mode);
    }
}

void ReactiveLighting::restoreSaved() {
    // Fixture shells, profile training and screenshot runs never drive the keyboard on their own.
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")
        || qEnvironmentVariableIsSet("CENTURION_SCREENSHOT")) return;
    const QString name = guiSettings().value(QLatin1String(SavedModeKey)).toString();
    const auto *saved = std::find_if(std::begin(ModeNames), std::end(ModeNames),
                                     [&](const auto &entry) { return name == QLatin1String(entry.second); });
    if (saved == std::end(ModeNames) || saved->first == Mode::Off || mode_ != Mode::Off) return;
    saved_ = saved->first;
    // The brightness the effect last streamed with comes back with it. A scene applied at login selects its own
    // effect afterwards (select() cancels this pending restore, or replaces the restored stream): the scene wins.
    bool ok = false;
    const int brightness = guiSettings().value(QLatin1String(SavedBrightnessKey)).toInt(&ok);
    savedBrightness_ = ok && brightness >= 0 && brightness < lighting::MAX_BRIGHTNESS ? brightness : -1;
    restoreAttempts_ = RestoreRetries + 1;
    // No unlock needed: only the stream is authorized (startHelper). Where pkexec refuses it, the effect
    // waits for the unlock (the helper's finished handler).
    status_ = tr("Starting the saved live lighting effect…");
    restore_.start(RestoreDelayMs);
    Q_EMIT changed();
}

QList<QPair<QString, QString>> ReactiveLighting::sceneModes() const {
    QList<QPair<QString, QString>> out;
    for (const auto &[mode, label] : modes())
        for (const auto &[value, key] : ModeNames)
            if (value == mode) out.append(qMakePair(QString::fromLatin1(key), label));
    return out;
}

QString ReactiveLighting::streamingMode() const {
    if (mode_ == Mode::Off || layout_.lamps.isEmpty()) return {};
    for (const auto &[mode, key] : ModeNames)
        if (mode == mode_) return QString::fromLatin1(key);
    return {};
}

QString ReactiveLighting::requestedMode() const {
    const Mode mode = shownMode();
    if (mode == Mode::Off) return {};
    for (const auto &[value, key] : ModeNames)
        if (value == mode) return QString::fromLatin1(key);
    return {};
}

QString ReactiveLighting::captureInput(const QString &id) {
    for (const auto &[mode, key] : ModeNames)
        if (id == QLatin1String(key))
            return usesScreen(mode) ? QStringLiteral("screen") : usesAudio(mode) ? QStringLiteral("audio") : QString();
    return {};
}

bool ReactiveLighting::selectSceneMode(const QString &id, QString *error, int brightness) {
    auto reject = [error](const QString &reason) {
        if (error) *error = reason;
        return false;
    };
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")
        || qEnvironmentVariableIsSet("CENTURION_SCREENSHOT"))
        return reject(tr("Live lighting is disabled in simulation or training."));
    for (const auto &[mode, key] : ModeNames) {
        if (id != QLatin1String(key)) continue;
        if (!modeAvailable(mode))
            return reject(usesAudio(mode) ? tr("Sound effects need PipeWire or parec.")
                                          : tr("Screen capture support is unavailable."));
        if (mode != Mode::Off && mode != mode_ && privileged::pkexecPath().isEmpty())
            return reject(tr("Live lighting requires pkexec to authorize the keyboard stream."));
        requestedBrightness_ = std::clamp(brightness, -1, lighting::MAX_BRIGHTNESS);
        select(mode, true);
        return true;
    }
    return reject(tr("Unknown live effect: %1").arg(id));
}

// A scene can request a stream like launch restore. Only the helper authorizes
// device access. This never grants a LightingAccess session for stored settings.
void ReactiveLighting::select(Mode mode, bool fromScene) {
    if (!fromScene && !canSelect(mode)) return;
    restore_.stop();
    restoreAttempts_ = 0;
    recovering_ = false;
    recoverTries_ = 0;
    pending_ = Mode::Off;
    pendingScene_ = false;
    probeFor_ = Mode::Off;  // a later choice wins over one still waiting for the capture check
    if (mode != mode_ && awaitPortalCheck(mode, true, fromScene)) return;
    if (fromScene && stopping() && mode != Mode::Off) {
        pending_ = mode;
        pendingScene_ = true;
        Q_EMIT changed();
        return;
    }
    // Another input: the running effect stops (the keyboard gets its stored effect back for a moment) and
    // the new one starts once the helper has exited.
    const bool sameInput = (usesAudio(mode_) && usesAudio(mode)) || (usesScreen(mode_) && usesScreen(mode));
    if (mode != Mode::Off && mode_ != Mode::Off && mode != mode_ && !sameInput) {
        pending_ = mode;
        pendingScene_ = fromScene;
        const auto all = modes();
        const auto name = std::find_if(all.cbegin(), all.cend(), [mode](const auto &m) { return m.first == mode; });
        stop({});
        status_ = tr("Switching to %1…").arg(name != all.cend() ? name->second : QString());
        Q_EMIT changed();
        startPending();  // nothing to wait for when the helper had not started yet
        return;
    }
    start(mode, fromScene);
    if (mode == Mode::Off) {
        status_.clear();  // of a pending restore, switch or capture check, or an earlier failure
        Q_EMIT changed();
    }
    if (mode == mode_ && (mode == Mode::Off || !layout_.lamps.isEmpty())) remember(mode);
}

void ReactiveLighting::startPending() {
    if (pending_ == Mode::Off || stopping() || mode_ != Mode::Off) return;
    const Mode mode = pending_;
    pending_ = Mode::Off;
    const bool fromScene = std::exchange(pendingScene_, false);
    if (!fromScene && !access_.granted()) {
        status_.clear();
        Q_EMIT changed();
        return;
    }
    start(mode, fromScene);
}

void ReactiveLighting::remember(Mode mode) {
    const auto *entry = std::find_if(std::begin(ModeNames), std::end(ModeNames),
                                     [mode](const auto &named) { return named.first == mode; });
    if (entry == std::end(ModeNames)) return;
    auto settings = guiSettings();
    settings.setValue(QLatin1String(SavedModeKey), QLatin1String(entry->second));
    // Saved together, so a restart restores the effect as it last streamed (a scene's dimmed stream included).
    if (mode != Mode::Off && streamBrightness_ >= 0 && streamBrightness_ < lighting::MAX_BRIGHTNESS)
        settings.setValue(QLatin1String(SavedBrightnessKey), streamBrightness_);
    else settings.remove(QLatin1String(SavedBrightnessKey));
}

void ReactiveLighting::start(Mode mode, bool fromScene) {
    if (mode == Mode::Off) {
        probeFor_ = Mode::Off;
        streamBrightness_ = -1;  // Off ends the choice: the next effect starts at full brightness
        if (mode_ != Mode::Off) stop({});
        return;
    }
    // Launch restore and scene selection can use stream-only authorization.
    if ((!access_.granted() && !restoreStart_ && !fromScene) || simulationguard::active.load()
        || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) return;
    // Another effect chosen by hand keeps the brightness. Resource Reactive has no control to raise it again: full.
    const int brightness = fromScene ? requestedBrightness_ : restoreStart_ ? savedBrightness_
        : mode == Mode::ResourceReactive ? -1 : streamBrightness_;
    if (mode_ != Mode::Off || stopping()) {
        if (!stopping() && streamBrightness_ != brightness) {
            streamBrightness_ = brightness;
            screenDirty_ = true;
        }
        const bool sameInput = (usesAudio(mode_) && usesAudio(mode)) || (usesScreen(mode_) && usesScreen(mode));
        if (!stopping() && mode != mode_ && sameInput && modeAvailable(mode)) {
            screenDirty_ = true;
            mode_ = mode;
            // The new sound effect starts afresh but keeps the beat it has learned.
            lighting::AudioLevels levels;
            levels.ear = levels_.ear;
            levels.paused = levels_.paused;
            levels_ = levels;
            motion_ = {};
            syncMonitor();
        }
        Q_EMIT changed();
        return;
    }
    if (awaitPortalCheck(mode, false, fromScene)) return;
    // A missing tool or capture support does not come back by retrying a restore.
    if (usesAudio(mode) && !SoundSource::available()) {
        if (!SoundSource::mayAppear()) restoreAttempts_ = 0;
        stop(tr("Sound effects need PipeWire or parec."));
        return;
    }
    if (usesScreen(mode) && !screenAvailable()) {
        restoreAttempts_ = 0;
        stop(tr("Screen color sync requires X11 or Wayland screen capture support."));
        return;
    }
    // The portal client needs GStreamer's PipeWire element; without it Qt's capture is the fallback.
    const bool portal = usesScreen(mode) && portalCapture() && pipewire_ == Plugin::Found;
    if (usesScreen(mode) && portalCapture() && !portal && !qtCaptureUsable()) {
        restoreAttempts_ = 0;
        stop(tr("Screen capture on Wayland needs the GStreamer PipeWire plugin (pipewiresrc)."));
        return;
    }
    paletteClock_.start();
    streamBrightness_ = brightness;
    mode_ = mode;
    restoreStream_ = !access_.granted();
    streamSession_ = 0;
    status_ = tr("Starting live lighting…");
    startup_.start(usesScreen(mode) ? 90000 : 10000);
    tick_.start(25);
    Q_EMIT changed();
    if (usesAudio(mode)) {
        sound_->start();
        output_->start();
        return;
    }
    syncMonitor();
    if (mode == Mode::ResourceReactive) {
        startHelper();
        return;
    }
    if (portal) {
        startPortal();
        return;
    }
#ifdef CENTURION_SCREEN_CAPTURE
    if (QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))) {
        if (!screen_) {
            screen_ = std::make_unique<ScreenCapture>();
            screen_->session.setScreenCapture(&screen_->capture);
            screen_->session.setVideoSink(&screen_->sink);
            // A retry would open the desktop's screen chooser again: report these at once.
            connect(&screen_->capture, &QScreenCapture::errorOccurred, this, [this](QScreenCapture::Error, const QString &error) {
                if (!usesScreen(mode_)) return;
                restoreAttempts_ = 0;
                stop(tr("Screen capture unavailable: %1").arg(error));
            });
            connect(&screen_->capture, &QScreenCapture::activeChanged, this, [this](bool active) {
                if (active || !usesScreen(mode_)) return;
                restoreAttempts_ = 0;
                stop(tr("Screen capture ended."));
            });
            connect(&screen_->sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
                if (!usesScreen(mode_) || !frame.isValid()) return;
                screen_->pending = frame;
                captureScreen();
            });
        }
        screen_->capture.start();
    }
#endif
}

void ReactiveLighting::startHelper() {
    if ((!access_.granted() && !restoreStream_) || helper_->state() != QProcess::NotRunning || mode_ == Mode::Off) return;
    const auto pkexec = privileged::pkexecPath();
    if (pkexec.isEmpty()) {
        restoreAttempts_ = 0;
        stop(tr("Live lighting requires local access to the LampArray device."));
        return;
    }
    startup_.start(90000);
    status_ = tr("Waiting for authorization to use live lighting…");
    QStringList arguments{QStringLiteral("--disable-internal-agent"), privileged::helperPath(QStringLiteral("lighting-helper")),
                          QStringLiteral("stream"), QStringLiteral("--layout")};
    // With keyboard lighting unlocked the helper waits for a start signal, sent only while that session is still
    // open. A locked scene or launch restore has no session: the stream starts as soon as pkexec has authorized it.
    if (restoreStream_) streamSession_ = RestoreSession;
    else arguments << QStringLiteral("--wait-start");
    helper_->start(pkexec, arguments);
    Q_EMIT changed();
}

void ReactiveLighting::readHelper() {
    reply_.append(helper_->readAllStandardOutput());
    constexpr qsizetype maxReply = 65536;
    while (true) {
        const qsizetype newline = reply_.indexOf('\n');
        if (newline < 0) break;
        if (newline > maxReply) {
            reply_.clear();
            if (mode_ != Mode::Off) stop(tr("The lighting helper returned an invalid lamp layout."));
            return;
        }
        const auto reply = QJsonDocument::fromJson(reply_.left(newline)).object();
        reply_.remove(0, newline + 1);
        if (reply.value("ready").toBool()) {
            if (mode_ != Mode::Off && access_.granted() && !streamSession_ && helper_->state() == QProcess::Running) {
                if (helper_->write("start\n", 6) == 6) streamSession_ = access_.session();
                startup_.start(10000);
            }
            continue;
        }
        if (mode_ == Mode::Off) {
            if (streamSession_ && !reply.value("ok").toBool() && status_.isEmpty()) {
                status_ = tr("Keyboard restoration could not be confirmed.");
                Q_EMIT failed(status_);
                Q_EMIT changed();
            }
            continue;
        }
        if (!reply.value("ok").toBool()) {
            const auto error = reply.value("error").toString();
            if (reply.value("denied").toBool()) stop(tr("Live lighting requires local access to the LampArray device."));
            else if (error.isEmpty()) stop(tr("The lighting helper returned an invalid lamp layout."));
            else recover(tr("Lighting helper: %1").arg(error));
            continue;
        }
        if (const double beat = reply.value("beat_us").toDouble(); beat > 0) {
            beatSeconds_ = std::clamp(beat / 1e6, 0.001, 0.2);
            continue;
        }
        if (streamSession_ && reply.value("streaming").toBool()) {
            layout_ = lighting::streamLayout(reply);
            if (layout_.lamps.isEmpty()) stop(tr("The lighting helper returned an invalid lamp layout."));
            else {
                userStream_ = reply.value("user_stream").toBool();
                beatFrames_ = reply.value("beats").toBool();
                if (!userStream_ && streamSession_ != access_.session()) {
                    stop({});
                    continue;
                }
                const QJsonObject keep{{"lamps", reply.value("lamps")}, {"layout", reply.value("layout")},
                                       {"min_update_us", reply.value("min_update_us")}};
                guiSettings().setValue(QLatin1String(LayoutKey), QJsonDocument(keep).toJson(QJsonDocument::Compact));
                previewLayout_ = layout_;
                resource_->setLayout(layout_);
                tick_.setInterval(std::min(layout_.intervalMs, 250));
                startup_.stop();
                restoreAttempts_ = 0;
                streamedSince_.start();
                remember(mode_);
                status_.clear();
                if (usesScreen(mode_)) captureScreen();
                Q_EMIT changed();
                if (const QString id = streamingMode(); !id.isEmpty()) Q_EMIT streaming(id);
            }
        }
    }
    if (reply_.size() > maxReply) {
        reply_.clear();
        if (mode_ != Mode::Off) stop(tr("The lighting helper returned an invalid lamp layout."));
    }
}

bool ReactiveLighting::frameDue(bool beat) const {
    return !layout_.lamps.isEmpty() && helper_->state() == QProcess::Running && helper_->bytesToWrite() == 0
        && (beat || !lastRender_.isValid() || lastRender_.elapsed() + FrameSlackMs >= layout_.intervalMs);
}

// The time the effect advances by in this frame: the real time since the previous one.
double ReactiveLighting::frameSeconds() {
    // In nanoseconds: rounded down to whole milliseconds, the ear's clock would lose a second a minute.
    const double seconds = lastRender_.isValid() ? lastRender_.nsecsElapsed() / 1e9 : lighting::EffectTick;
    lastRender_.start();
    return seconds;
}

bool ReactiveLighting::hearing() const { return usesAudio(mode_) || lighting::hearsSound(mode_); }

int ReactiveLighting::syncOffset() const {
    return std::clamp(guiSettings().value(syncKey(output_->name()), 0).toInt(),
                      SyncDialog::Earliest, SyncDialog::Latest);
}

void ReactiveLighting::setLead() {
    if (!offset_) offset_ = syncOffset();
    // The setting belongs to the output. What the microphone hears has sounded already.
    const int offset = sound_->input() == SoundSource::Input::Microphone ? 0 : *offset_;
    const double lead = (beatFrames_ && beatSeconds_ > 0 ? CaptureSeconds + beatSeconds_ : lighting::SoundEar::Lead) - offset / 1000.0;
    levels_.ear.lead = std::max(0.0, lead);
    held_ = std::max(0.0, -lead);
}

void ReactiveLighting::awaitBeat() {
    // Further ahead than a frame takes, and near enough that another frame corrects it.
    const double next = levels_.ear.next();
    if (next > 0.3) {
        beat_.stop();
        return;
    }
    const int ms = int(std::ceil(next * 1000));
    beat_.start(ms);
    if (beatFrames_) helper_->write(QByteArray("n" + QByteArray::number(ms) + '\n'));
}

bool ReactiveLighting::rotates(Mode mode) const { return usesScreen(mode) ? rotateScreen_ : rotateColors_; }

std::optional<double> ReactiveLighting::paletteTurns() const {
    if (!rotates(mode_)) return {};
    constexpr int cycleMs = 16000;
    return double(paletteClock_.elapsed() % cycleMs) / cycleMs;
}

// The samples to hear now: those that came since the last call, and before them older ones up to `atLeast` bytes. The
// newest `held_` seconds wait for a later frame. Empty while nothing flows.
QByteArray ReactiveLighting::freshSound(qsizetype atLeast) {
    const qsizetype held = qsizetype(held_ * lighting::AudioRate) * lighting::AudioSampleBytes;
    if (const QByteArray came = sound_->take(); !came.isEmpty()) {
        if (monitorRetries_ == 0 && usesScreen(mode_)) {  // heard again: the warning is over
            status_.clear();
            Q_EMIT changed();
        }
        monitorRetries_ = MonitorRetries;
        unheard_ = std::min(unheard_ + came.size(), held + lighting::AudioRate / 4 * lighting::AudioSampleBytes);
        pcm_ = (pcm_ + came).right(std::max(unheard_, held + lighting::AudioBlockBytes));
        lastAudio_.start();
    }
    levels_.fresh = 0;
    if (!lastAudio_.isValid() || lastAudio_.elapsed() >= 75) return {};
    const auto waiting = std::min(pcm_.size(), held), fresh = std::max<qsizetype>(0, std::min(unheard_, pcm_.size()) - waiting);
    unheard_ = std::min(unheard_, waiting);
    levels_.fresh = int(fresh / lighting::AudioSampleBytes);
    if (pcm_.size() - waiting < atLeast) return {};
    return pcm_.chopped(waiting).right(std::max(atLeast, fresh));
}

void ReactiveLighting::renderAudio(bool beat) {
    if (!usesAudio(mode_) || resting_ || !frameDue(beat)) return;
    setLead();
    // While playback is flowing: everything new since the last frame, and at least the newest 1024 samples (21 ms).
    const QByteArray block = freshSound(lighting::AudioBlockBytes);
    levels_.seconds = frameSeconds();
    undrawn_ += levels_.seconds;
    bool hasSignal;
    const unsigned beats = levels_.ear.beat.count;
    lighting::hearAudio(layout_, block, levels_, mode_, rotates(mode_), &hasSignal);
    awaitBeat();
    if (hasSignal) lastSignal_.start();
    if (hasSignal && levels_.paused && pausedAt_.elapsed() > 2000) levels_.paused = false;  // something else plays
    const bool sounds = lastSignal_.isValid() && lastSignal_.elapsed() < 750;
    const QString status = sound_->input() == SoundSource::Input::Microphone
        ? (sounds ? tr("Following the microphone or line input.") : tr("Waiting for sound from the microphone or line input…"))
        : (sounds ? tr("System playback detected.") : tr("Waiting for sound from the default playback output…"));
    if (status_ != status) {
        status_ = status;
        Q_EMIT changed();
    }
    if (!sync_ && onBattery() && !lighting::thriftyFrame(levels_, drawnBeats_, undrawn_)) return;
    drawnBeats_ = levels_.beats[0].count;
    auto frame = sync_ ? lighting::syncFrame(layout_, levels_) : lighting::drawSound(layout_, mode_, levels_);
    lighting::limitFlashes(frame, flashes_, std::exchange(undrawn_, 0));
    const bool shown = submitFrame(frame, levels_.ear.beat.count != beats);
    if (shown && !flashes_.held && levels_.idle >= 1 && levels_.colorBlend >= 1 && (levels_.paused || levels_.ear.quiet() >= RestAfterSeconds)) rest();
}

void ReactiveLighting::chooseInput(SoundSource::Input input) {
    if (input == sound_->input()) return;
    sound_->setInput(input);
    levels_.ear.forgetRhythm();
    levels_.paused = false;
    pcm_.clear();
    unheard_ = 0;
    Q_EMIT changed();
}

// The calm picture is on the keyboard and the helper keeps it there. Until something plays there is nothing to do.
void ReactiveLighting::rest() {
    resting_ = true;
    tick_.stop();
    beat_.stop();
    sound_->rest(true);
}

void ReactiveLighting::wake() {
    if (!std::exchange(resting_, false)) return;
    sound_->rest(false);
    tick_.start();
    renderAudio();
}

// Whether to save power now. The adapter is looked at every few seconds, and only while an effect runs.
bool ReactiveLighting::onBattery() {
    if (!saveOnBattery_) return false;
    if (!batteryRead_.isValid() || batteryRead_.elapsed() >= BatteryReadMs) {
        batteryRead_.start();
        battery_ = scenes::onAc(true) == std::optional(false);
    }
    return battery_;
}

void ReactiveLighting::startPortal() {
    if (!portal_) {
        portal_ = new ScreenPortal(this);
        // Every picture replaces the last one kept: it is drawn at once when the controller is ready, and
        // by the tick otherwise, so the final picture of a change is never lost to the rate limit.
        connect(portal_, &ScreenPortal::frame, this, [this](const QImage &image) {
            if (usesScreen(mode_)) screenImage(image);
        });
        // A restore at login tries again when the portal itself was not reachable yet. An answer of the
        // desktop (dialog dismissed, refused) is final: a retry would only open the chooser again.
        connect(portal_, &ScreenPortal::failed, this, [this](const QString &error, bool retryable) {
            if (!usesScreen(mode_)) return;
            if (!retryable) restoreAttempts_ = 0;
            // An ended capture is not tried again on its own: the user may have stopped the screen sharing.
            if (retryable) recover(error);
            else stop(error);
        });
    }
    portal_->start();
}

void ReactiveLighting::captureScreen() {
    if (portal_ && portal_->running()) {
        renderScreen();  // the portal pushes pictures; the tick keeps the animated effects going
        return;
    }
    if (QGuiApplication::platformName() == QStringLiteral("xcb") && !grabbing_ &&
        (!screenRate_.isValid() || screenRate_.elapsed() + FrameSlackMs >= layout_.intervalMs)) {
        screenRate_.start();
        grabbing_ = true;
        // A full screen takes tens of milliseconds to copy and shrink. Qt allows pixmaps off the GUI thread on xcb.
        grabs_.start([this, screen = QGuiApplication::primaryScreen(), stream = stream_] {
            const QImage image = screen ? lighting::screenPicture(screen->grabWindow(0).toImage()) : QImage{};
            QMetaObject::invokeMethod(this, [this, image, stream] {
                grabbing_ = false;
                if (stream != stream_) return; // stopped meanwhile
                if (image.isNull()) stop(tr("Screen capture ended."));
                else screenImage(image);
            }, Qt::QueuedConnection);
        });
    }
#ifdef CENTURION_SCREEN_CAPTURE
    // Keep only the latest portal frame while the controller is busy. The timer also
    // consumes it if the desktop stops producing frames immediately after a change.
    const bool starting = layout_.lamps.isEmpty() &&
        (!screenRate_.isValid() || screenRate_.elapsed() >= layout_.intervalMs);
    if (screen_ && screen_->pending.isValid() && (starting || frameDue())) {
        screenRate_.start();
        const QImage image = screen_->pending.toImage();
        screen_->pending = {};
        screenImage(image);
        return;
    }
#endif
    renderScreen();
}

void ReactiveLighting::screenImage(const QImage &image) {
    if (image.isNull()) return;
    screenDirty_ = true;
    captured_ = lighting::screenPicture(image);
    startHelper();
    // Show a new picture at once instead of at the next tick.
    renderScreen();
}

void ReactiveLighting::renderScreen(bool beat) {
    if (captured_.isNull() || !frameDue(beat)) return;
    // An effect that has come to rest on a still picture has nothing new to show.
    const bool animated = rotates(mode_) || flashes_.held || !motion_.show || !motion_.show->resting();
    if (!beat && !screenDirty_ && !animated) return;
    motion_.seconds = frameSeconds();
    const unsigned beats = levels_.ear.beat.count;
    listen(motion_.seconds);
    auto frame = lighting::screenFrame(layout_, captured_, mode_, &motion_, paletteTurns());
    lighting::limitFlashes(frame, flashes_, motion_.seconds);
    if (rearOnly_) lighting::overlay(frame, lighting::rearOnlyOverlay(layout_, lettersColor_, wasdColor_));
    if (submitFrame(frame, levels_.ear.beat.count != beats)) screenDirty_ = false;
    if (lighting::hearsSound(mode_)) awaitBeat();
}

// What the screen and sound effects hear: every sample since the last frame goes through the same ear as the sound
// effects. Without a monitor they stay at zero and the effect follows the picture alone.
void ReactiveLighting::listen(double seconds) {
    motion_.sound = {};
    if (!lighting::hearsSound(mode_)) return;
    setLead();
    const QByteArray block = freshSound(0);
    auto &ear = levels_.ear;
    ear.hear(block, std::clamp(seconds, 0.0, 0.5));
    motion_.sound = {ear.level[lighting::SoundEar::Bass], ear.level[lighting::SoundEar::Mid], ear.level[lighting::SoundEar::Treble],
                     ear.pulse(ear.beat, 0.07, 0.12), ear.beat.count};
}

// A change between screen effects keeps the capture; only the monitor is started or stopped.
void ReactiveLighting::syncMonitor() {
    if (!usesScreen(mode_)) return;
    if (!lighting::hearsSound(mode_)) {
        sound_->stop();
        output_->stop();
        beat_.stop();
        pcm_.clear();
    } else if (SoundSource::available() && !sound_->running()) {
        sound_->start();
        output_->start();
    }
}

// The helper shows the newest frame at the controller's pace and drops older ones, so a frame is
// written whenever the pipe is drained. The previews draw exactly the frame the keyboard was sent.
bool ReactiveLighting::submitFrame(const QByteArray &source, bool beat) {
    if (!userStream_ && !access_.granted()) return false;
    if (source.isEmpty()) return false;
    if (helper_->state() != QProcess::Running || helper_->bytesToWrite() != 0) return false;
    // Frames contain six hex digits per lamp and a final newline. Scale
    // encoded RGB only, without touching the controller's stored brightness.
    // One pass into a buffer that keeps its capacity (lighting::scaleFrame).
    const bool scaled = streamBrightness_ >= 0 && streamBrightness_ < lighting::MAX_BRIGHTNESS;
    if (scaled) {
        lighting::scaleFrame(source, streamBrightness_, lighting::MAX_BRIGHTNESS, scaled_);
        if (scaled_.isEmpty()) return false;
    }
    const QByteArray &frame = scaled ? scaled_ : source;
    if (frame == previousFrame_) return true;
    if (beat && beatFrames_) helper_->write("!", 1);
    if (helper_->write(frame) == frame.size()) {
        // Swapped, not copied: the scaled buffer then holds the older frame's storage for the next one.
        if (scaled) previousFrame_.swap(scaled_);
        else previousFrame_ = source;
        Q_EMIT frameShown();
        if (mode_ == Mode::ResourceReactive) resource_->shown(previousFrame_);
        return true;
    }
    return false;
}

void ReactiveLighting::stop(const QString &status) {
    const bool retry = !status.isEmpty() && restoreAttempts_ > 0;
    mode_ = Mode::Off;
    ++stream_;
    userStream_ = false;
    restoreStream_ = false;
    status_ = retry ? tr("%1 Trying again…").arg(status) : status;
    startup_.stop();
    tick_.stop();
    beat_.stop();
    beatFrames_ = false;
    beatSeconds_ = held_ = 0;
    output_->stop();
    if (sync_) sync_->reject();
    layout_ = {};
    pcm_.clear();
    unheard_ = 0;
    resting_ = false;
    undrawn_ = 0;
    captured_ = {};
    previousFrame_.clear();
    Q_EMIT frameShown();
    resource_->shown({});
    reply_.clear();
    screenRate_.invalidate();
    lastRender_.invalidate();
    lastAudio_.invalidate();
    lastSignal_.invalidate();
    levels_ = {};
    motion_ = {};
    flashes_ = {};
    if (portal_) portal_->stop();
#ifdef CENTURION_SCREEN_CAPTURE
    if (screen_) {
        screen_->capture.stop();
        screen_->pending = {};
    }
#endif
    sound_->stop();
    if (helper_->state() != QProcess::NotRunning && !stopTimer_.isActive()) {
        helper_->closeWriteChannel();
        stopTimer_.start(1500);
    }
    if (retry) restore_.start(recovering_ ? RecoverDelaysMs[std::min(recoverTries_, RecoverTries - 1)] : RestoreRetryMs);
    else if (!status_.isEmpty()) Q_EMIT failed(status_);
    Q_EMIT changed();
}

void ReactiveLighting::recover(const QString &reason) {
    // One that never reached the keyboard has the attempts it was started with.
    if (mode_ != Mode::Off && !layout_.lamps.isEmpty()) {
        if (streamedSince_.hasExpired(RecoverResetMs)) recoverTries_ = 0;
        saved_ = mode_;
        savedBrightness_ = streamBrightness_;
        recovering_ = true;
        restoreAttempts_ = RecoverTries - recoverTries_;
    }
    stop(reason);
}

void ReactiveLighting::prepareForSleep(bool sleeping) {
    if (sleeping) return;
    if (mode_ != Mode::Off && !layout_.lamps.isEmpty()) {
        saved_ = mode_;
        savedBrightness_ = streamBrightness_;
        stop({});
    } else if (!recovering_ || restoreAttempts_ <= 0) {
        return;  // nothing ran, or it is only starting
    }
    recovering_ = true;
    recoverTries_ = 0;
    restoreAttempts_ = RecoverTries;
    status_ = tr("Restarting the live effect after sleep…");
    restore_.start(RestoreDelayMs);
    Q_EMIT changed();
}

void ReactiveLighting::finishShutdown() {
    grabs_.waitForDone();
    if (mode_ != Mode::Off) stop({});
    if (helper_->state() != QProcess::NotRunning) helper_->waitForFinished(1000);
    sound_->waitForEnd(1000);
}
