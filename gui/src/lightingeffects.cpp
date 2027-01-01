#include "lightingeffects.h"
#include "screeneffects.h"

#include <QCoreApplication>
#include <algorithm>
#include <iterator>

namespace lighting {

namespace {
constexpr LiveEffect Effects[] = {
    {LiveMode::Off, "off", QT_TRANSLATE_NOOP("ReactiveLighting", "Off"),
     nullptr},
    {LiveMode::Audio, "audio", QT_TRANSLATE_NOOP("ReactiveLighting", "Audio reactive"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Neon bars on black, the bass in the middle and treble at both ends. Each bar pushes a cap up, which falls slowly.")},
    {LiveMode::Screen, "screen", QT_TRANSLATE_NOOP("ReactiveLighting", "Screen color sync"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Every key takes the color of the part of the screen behind it. Black bars are left out, and a dark scene is lifted.")},
    {LiveMode::BassBloom, "bass-bloom", QT_TRANSLATE_NOOP("ReactiveLighting", "Bass bloom"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Every beat throws a ring in another color from the middle to the edges. The core in the middle glows with the bass.")},
    {LiveMode::ScreenEdge, "screen-edge", QT_TRANSLATE_NOOP("ReactiveLighting", "Screen edge glow"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "The bottom of the picture pours over the hinge and runs to the front in waves. Every change of color is a bright crest.")},
    {LiveMode::SpiralRainbow, "spiral-rainbow", QT_TRANSLATE_NOOP("ReactiveLighting", "Spiral rainbow"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A full rainbow turns around the middle and leaps a quarter turn on every beat.")},
    {LiveMode::SoundLoom, "sound-loom", QT_TRANSLATE_NOOP("ReactiveLighting", "Sound loom"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A waterfall of sound: the newest moment appears at the rear and falls toward you, from dark for quiet to white hot for loud.")},
    {LiveMode::StereoWings, "stereo-wings", QT_TRANSLATE_NOOP("ReactiveLighting", "Stereo wings"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A butterfly in two colors. Each channel moves its own wing, and every beat flaps them open.")},
    {LiveMode::MotionEmbers, "motion-embers", QT_TRANSLATE_NOOP("ReactiveLighting", "Motion embers"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A fire that burns movement: whatever moves on the screen goes up in flames, and a still picture leaves a bed of coals.")},
    {LiveMode::StainedGlass, "stained-glass", QT_TRANSLATE_NOOP("ReactiveLighting", "Stained glass"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A church window in the picture's colors, with dark lead between the panes. The sun stands behind it where the screen is brightest.")},
    {LiveMode::CrossEcho, "cross-echo", QT_TRANSLATE_NOOP("ReactiveLighting", "Cross echo"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Beats cross the keyboard in turns from the left and from the right, with echoes behind them. Claps fall across from the rear.")},
    {LiveMode::VinylGroove, "vinyl-groove", QT_TRANSLATE_NOOP("ReactiveLighting", "Vinyl groove"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A record under one lamp: its shine circles the keyboard and jumps on every beat, and claps scratch it back.")},
    {LiveMode::Pendulum, "pendulum", QT_TRANSLATE_NOOP("ReactiveLighting", "Pendulum"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A glowing ball swings from side to side and strikes a wall on every beat.")},
    {LiveMode::ChordGarden, "chord-garden", QT_TRANSLATE_NOOP("ReactiveLighting", "Chord garden"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Every note grows a stem with a flower in its own color. The beat makes them bloom.")},
    {LiveMode::RhythmWeave, "rhythm-weave", QT_TRANSLATE_NOOP("ReactiveLighting", "Rhythm weave"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A cloth of colored threads: one beat runs along the rows, the next one across them.")},
    {LiveMode::BeatWipe, "beat-wipe", QT_TRANSLATE_NOOP("ReactiveLighting", "Beat wipe"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Every beat sweeps a new color over the whole keyboard, each time from another side.")},
    {LiveMode::SoundWave, "sound-wave", QT_TRANSLATE_NOOP("ReactiveLighting", "Sound wave"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "One line of neon on black. The bass swings it up to the full height of the keyboard.")},
    {LiveMode::DiscoFloor, "disco-floor", QT_TRANSLATE_NOOP("ReactiveLighting", "Disco floor"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A dance floor of colored tiles. Every beat deals them anew, claps flash some of them.")},
    {LiveMode::Thunderstorm, "thunderstorm", QT_TRANSLATE_NOOP("ReactiveLighting", "Thunderstorm"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Rain runs down the keys, and every beat is a bolt of lightning that lights up the clouds.")},
    {LiveMode::Volcano, "volcano", QT_TRANSLATE_NOOP("ReactiveLighting", "Volcano"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Flames lick up from the front, as high as the bass. Every beat is an eruption that throws glowing stones.")},
    {LiveMode::NorthernLights, "northern-lights", QT_TRANSLATE_NOOP("ReactiveLighting", "Northern lights"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Slow curtains of green, blue and violet that flare up with the bass.")},
    {LiveMode::LavaLamp, "lava-lamp", QT_TRANSLATE_NOOP("ReactiveLighting", "Lava lamp"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Warm blobs rise, sink and melt together in a violet liquid. Every beat swells them.")},
    {LiveMode::Kaleidoscope, "kaleidoscope", QT_TRANSLATE_NOOP("ReactiveLighting", "Kaleidoscope"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Colored glass, mirrored on all sides. Every beat turns it into another pattern.")},
    {LiveMode::LaserShow, "laser-show", QT_TRANSLATE_NOOP("ReactiveLighting", "Laser show"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Five beams from the rear snap into another formation on every beat.")},
    {LiveMode::Fireworks, "fireworks", QT_TRANSLATE_NOOP("ReactiveLighting", "Fireworks"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Every beat bursts somewhere in the night sky, claps are small ones. The sparks sink and go out.")},
    {LiveMode::Heartbeat, "heartbeat", QT_TRANSLATE_NOOP("ReactiveLighting", "Heartbeat"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A heart that beats twice on every beat, with the line of a heart monitor on both sides.")},
    {LiveMode::DrumKit, "drum-kit", QT_TRANSLATE_NOOP("ReactiveLighting", "Drum kit"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Every drum has its place: bass drum in the middle, snares beside it, cymbals in the corners, voices behind them.")},
    {LiveMode::Ocean, "ocean", QT_TRANSLATE_NOOP("ReactiveLighting", "Ocean"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "The music is the tide. Every beat drops into the water, and its waves run to both shores.")},
    {LiveMode::Zigzag, "zigzag", QT_TRANSLATE_NOOP("ReactiveLighting", "Zigzag"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Broad colored arrows march sideways with the music and turn round on every beat.")},
    {LiveMode::Snake, "snake", QT_TRANSLATE_NOOP("ReactiveLighting", "Snake"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Two rainbow snakes crawl along the rows. The bass makes them longer, and every beat makes them lunge.")},
    {LiveMode::LightTunnel, "light-tunnel", QT_TRANSLATE_NOOP("ReactiveLighting", "Light tunnel"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A flight through frames of light. The bass is the speed.")},
    {LiveMode::DnaHelix, "dna-helix", QT_TRANSLATE_NOOP("ReactiveLighting", "DNA helix"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Two strands wind around each other along the keyboard. The rungs between them light up on the beat.")},
    {LiveMode::Glitch, "glitch", QT_TRANSLATE_NOOP("ReactiveLighting", "Glitch"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A television test card that every beat tears apart.")},
    {LiveMode::PanCompass, "panoramic-compass", QT_TRANSLATE_NOOP("ReactiveLighting", "Panoramic compass"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "When the camera pans, colored arrows march the same way, one color for every direction. Afterwards the compass needle still points there.")},
    {LiveMode::SceneCurtain, "scene-curtain", QT_TRANSLATE_NOOP("ReactiveLighting", "Scene curtain"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "The picture plays between red velvet curtains with gold hems, in a spotlight that follows the action. They fall at every cut and open on the new scene.")},
    {LiveMode::InkContour, "ink-contour", QT_TRANSLATE_NOOP("ReactiveLighting", "Neon contour"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "The outlines of the picture as neon tubes in the dark: upright lines in cyan, level ones in pink.")},
    {LiveMode::ShadowTheatre, "shadow-theatre", QT_TRANSLATE_NOOP("ReactiveLighting", "Shadow theatre"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "The bright parts of the picture are lantern light in amber, everything dark is a black silhouette in front of it. The lantern swings, and the shadows with it.")},
    {LiveMode::DepthOfField, "depth-of-field", QT_TRANSLATE_NOOP("ReactiveLighting", "Depth of field"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A round lens shows the true colors where something happens; around it the picture melts into dark blue.")},
    {LiveMode::RainGlass, "rain-glass", QT_TRANSLATE_NOOP("ReactiveLighting", "Rain glass"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A fogged window: raindrops wipe clear tracks through which you see the picture, until they mist over again. Movement brings more rain.")},
    {LiveMode::ColourRiver, "color-river", QT_TRANSLATE_NOOP("ReactiveLighting", "Color river"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "The four main colors of the picture as streams that wind along the keyboard, each as wide as its share. Movement makes the river run.")},
    {LiveMode::MotionComet, "motion-comet", QT_TRANSLATE_NOOP("ReactiveLighting", "Motion comet"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A comet hunts whatever moves on the screen, circles it and drags a rainbow tail.")},
    {LiveMode::PaintSplash, "paint-splash", QT_TRANSLATE_NOOP("ReactiveLighting", "Paint splash"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Every change on the screen throws paint of its own color, right where it happened: the bigger the change, the bigger the splash. It runs down and dries slowly.")},
    {LiveMode::RisingBubbles, "rising-bubbles", QT_TRANSLATE_NOOP("ReactiveLighting", "Rising bubbles"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Hollow soap bubbles rise through dark water from whatever catches the eye on the screen, in its color. They swell and burst at the hinge.")},
    {LiveMode::FlipMosaic, "flip-mosaic", QT_TRANSLATE_NOOP("ReactiveLighting", "Flip mosaic"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A split-flap board of large tiles in the picture's colors. A tile turns over when its part of the screen changes, and a cut sends a wave of opposite colors over the board.")},
    {LiveMode::RadarSweep, "radar-sweep", QT_TRANSLATE_NOOP("ReactiveLighting", "Radar sweep"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A green radar scope. The beam goes round and finds what stands out on the screen: amber echoes, red for what moves.")},
    {LiveMode::MirrorPrism, "mirror-prism", QT_TRANSLATE_NOOP("ReactiveLighting", "Prism"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "White light enters a glass prism and leaves it as a rainbow. Each band is as bright as its color is strong in the picture, and a colorful picture opens the fan wide.")},
    {LiveMode::HeatCamera, "heat-camera", QT_TRANSLATE_NOOP("ReactiveLighting", "Heat camera"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A thermal camera: fire, skin and lamps are hot and red, a blue sky and shadows are cold. What moves leaves a warm trail, and the hottest key blinks white.")},
    {LiveMode::WaterTank, "water-tank", QT_TRANSLATE_NOOP("ReactiveLighting", "Water tank"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A tank of water that a bright picture fills and a dark one drains. Movement makes waves that slosh from wall to wall.")},
    {LiveMode::FlashBolt, "flash-bolt", QT_TRANSLATE_NOOP("ReactiveLighting", "Plasma ball"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A plasma ball: violet arcs reach for the bright and moving parts of the picture, and a flash on the screen lets them all strike.")},
    {LiveMode::Fireflies, "fireflies", QT_TRANSLATE_NOOP("ReactiveLighting", "Fireflies"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Fireflies dance above dark grass, gather at the lights of the picture and blink in its colors. A flash or a cut startles them.")},
    {LiveMode::ColourVortex, "color-vortex", QT_TRANSLATE_NOOP("ReactiveLighting", "Color vortex"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "A black hole in the middle swallows the main colors of the picture in long spiral arms. It turns the way the camera pans, and movement spins it up.")},
    {LiveMode::ScreenPulse, "screen-pulse", QT_TRANSLATE_NOOP("ReactiveLighting", "Pop art"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Three prints of the picture side by side in loud, wrong colors. Every beat of the sound prints them anew.")},
    {LiveMode::ScreenBars, "screen-bars", QT_TRANSLATE_NOOP("ReactiveLighting", "Screen bars"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Sound bars that open from the middle row, painted in the picture's colors, bass in the center. In silence they dance to the light and the movement of the picture.")},
    {LiveMode::ScreenShockwave, "screen-shockwave", QT_TRANSLATE_NOOP("ReactiveLighting", "Screen shockwave"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "The keys are dark until something goes off: a flash or a cut on the screen sends a ring from its very place, and so does every beat of the sound.")},
    {LiveMode::FallingBlocks, "falling-blocks", QT_TRANSLATE_NOOP("ReactiveLighting", "Falling blocks"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Blocks in the picture's colors fall where something moves and pile up. A full row flashes and is gone, and a cut clears the lowest one.")},
    {LiveMode::KoiPond, "koi-pond", QT_TRANSLATE_NOOP("ReactiveLighting", "Koi pond"),
     QT_TRANSLATE_NOOP("ReactiveLighting", "Three koi swim in a dark pond. They come to where something moves, and a flash on the screen scares them away.")},
    {LiveMode::ResourceReactive, "resource-reactive", QT_TRANSLATE_NOOP("ReactiveLighting", "Resource Reactive"),
     nullptr},
};
}

QString LiveEffect::title() const { return QCoreApplication::translate("ReactiveLighting", name); }
QString LiveEffect::description() const { return QCoreApplication::translate("ReactiveLighting", about); }

std::span<const LiveEffect> liveEffects() { return Effects; }

const LiveEffect &liveEffect(LiveMode mode) {
    return *std::find_if(std::begin(Effects), std::end(Effects), [mode](const LiveEffect &e) { return e.mode == mode; });
}

const LiveEffect *liveEffect(const QString &id) {
    const auto *found = std::find_if(std::begin(Effects), std::end(Effects), [&id](const LiveEffect &e) { return id == QLatin1String(e.id); });
    return found == std::end(Effects) ? nullptr : found;
}

bool usesAudio(LiveMode mode) {
    return mode != LiveMode::Off && mode != LiveMode::ResourceReactive && !screenEffect(mode);
}

} // namespace lighting
