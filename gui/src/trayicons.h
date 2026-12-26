#pragma once
// Pictures for the entries of the tray menu's pages (Experimental): SVG content on the 24x24 grid of tray.cpp's
// glyphIcon(), "@" is the colour of the picture. An entry with a name of its own gets a picture of that name.
#include <QByteArray>
#include <QString>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace trayicons {

struct Art { const char *name; int hue; const char *body; };  // hue -1: the quiet tone of the theme

/// The live lighting effects by their scene id (ReactiveLighting::sceneModes) and the two groups they stand in.
inline constexpr Art EFFECTS[] = {
    {"off", -1, "<circle cx='12' cy='12' r='9'/><path d='M5.6 5.6 18.4 18.4'/>"},
    {"audio-effects", 320, "<path d='M3 9h4l5-5v16l-5-5H3z' fill='@' fill-opacity='.3'/><path d='M16 8.5a5 5 0 0 1 0 7M19 5.5a9 9 0 0 1 0 13'/>"},
    {"screen-effects", 215, "<rect x='2' y='3.5' width='20' height='13.5' rx='2'/><path d='M12 17v4M7.5 21h9'/>"},
    {"audio", 140, "<path d='M3 10v4M7.5 6v12M12 2.5v19M16.5 7v10M21 10v4'/>"},
    {"screen", 200, "<rect x='2' y='3.5' width='20' height='13.5' rx='2'/><path d='M7.5 21h9'/><g stroke='none'><circle cx='7' cy='10.2' r='2.1' fill='#ff6b6b'/>"
                    "<circle cx='12' cy='10.2' r='2.1' fill='#6bdc7c'/><circle cx='17' cy='10.2' r='2.1' fill='#6ba8ff'/></g>"},
    {"bass-bloom", 330, "<g fill='@' fill-opacity='.3'><circle cx='12' cy='5.6' r='3.6'/><circle cx='18.1' cy='10' r='3.6'/><circle cx='15.8' cy='17.2' r='3.6'/>"
                        "<circle cx='8.2' cy='17.2' r='3.6'/><circle cx='5.9' cy='10' r='3.6'/></g><circle cx='12' cy='12' r='2.4' fill='@'/>"},
    {"screen-edge", 190, "<rect x='6' y='7' width='12' height='10' rx='1.5'/><path d='M8 2.5h8M8 21.5h8M1.8 9v6M22.2 9v6'/>"},
    {"spiral-rainbow", 280, "<path d='M12 12a2 2 0 0 1 4 0' stroke='#ff6b6b'/><path d='M16 12a4 4 0 0 1-8 0' stroke='#ffb454'/><path d='M8 12a6 6 0 0 1 12 0' stroke='#7fdc6b'/>"
                            "<path d='M20 12a8 8 0 0 1-16 0' stroke='#6ba8ff'/><path d='M4 12A9.4 9.4 0 0 1 13.4 2.4' stroke='#c58bff'/>"},
    {"sound-loom", 265, "<path d='M5 2.5v19M12 2.5v19M19 2.5v19' stroke-opacity='.5'/><path d='M1.5 12c2.6-7 4.4-7 7 0s4.4 7 7 0 4.4-7 7 0'/>"},
    {"stereo-wings", 195, "<path d='M10.5 19.5C4 18.5 1 12.5 2 4.5c3 3.5 7 3.5 8.5 7zM13.5 19.5c6.5-1 9.5-7 8.5-15-3 3.5-7 3.5-8.5 7z' fill='@' fill-opacity='.3'/>"},
    {"motion-embers", 16, "<path d='M12 22c-4 0-6.5-2.8-6.5-6.3 0-2.7 1.5-4.4 2.6-6 .5 1.6 1.3 2.3 2.2 2.6C9.8 8.5 11 5 14 2.5c0 4 4.5 6.5 4.5 12.5 0 4-2.5 7-6.5 7z' fill='@' fill-opacity='.3'/>"
                          "<g fill='@' stroke='none'><circle cx='4' cy='6' r='1.7'/><circle cx='20' cy='6' r='1.7'/></g>"},
    {"stained-glass", 45, "<g stroke='none' fill-opacity='.85'><path d='M12 4a7 7 0 0 0-7 7v2h7z' fill='#ff6b6b'/><path d='M12 4a7 7 0 0 1 7 7v2h-7z' fill='#ffc24d'/>"
                          "<path d='M5 13h7v9H5z' fill='#6ba8ff'/><path d='M12 13h7v9h-7z' fill='#6bdc7c'/></g>"
                          "<path d='M5 22V10.5a7 7 0 0 1 14 0V22zM12 3.5V22M5 13h14'/>"},
    {"cross-echo", 170, "<path d='M12 7.5v9M7.5 12h9'/><path d='M4.5 5a10.5 10.5 0 0 0 0 14M19.5 5a10.5 10.5 0 0 1 0 14' stroke-opacity='.7'/>"},
    {"vinyl-groove", 285, "<circle cx='12' cy='12' r='10'/><path d='M12 6.2A5.8 5.8 0 0 1 17.8 12M12 17.8A5.8 5.8 0 0 1 6.2 12'/><circle cx='12' cy='12' r='2.2' fill='@'/>"},
    {"pendulum", 45, "<path d='M5 2.5h14M12 2.5l5 12'/><circle cx='18' cy='17' r='3.2' fill='@'/><path d='M3 15.5c2 3.5 5 5.5 8.5 5.9' stroke-opacity='.55'/>"},
    {"chord-garden", 115, "<path d='M5 21v-7M12 21V9M19 21v-9M2 21.5h20'/><g fill='@' fill-opacity='.5'><circle cx='5' cy='11.5' r='2.8'/><circle cx='12' cy='5.5' r='2.8'/>"
                          "<circle cx='19' cy='9' r='2.8'/></g>"},
    {"rhythm-weave", 240, "<path d='M2 7c6 0 14 10 20 10' /><path d='M2 17c6 0 14-10 20-10' stroke-opacity='.6'/><path d='M2 12h3M19 12h3'/>"},
    {"beat-wipe", 300, "<path d='M13 3h8v18h-8z' fill='@' fill-opacity='.3' stroke='none'/><path d='M13 2v20'/><path d='M2.5 12H9M6 8.5 9.5 12 6 15.5'/>"},
    {"sound-wave", 175, "<path d='M1.5 12c2.5-11 5-11 7.5 0s5 11 7.5 0 4-9 6-3' stroke-width='2.4'/><path d='M1.5 12c2.5 6 5 6 7.5 0s5-6 7.5 0 4 5 6 2' stroke-opacity='.5'/>"},
    {"disco-floor", 310, "<g stroke='none'><path d='M3 3h5.4v5.4H3z' fill='#ff6b6b'/><path d='M9.3 3h5.4v5.4H9.3z' fill='#6ba8ff' fill-opacity='.45'/><path d='M15.6 3H21v5.4h-5.4z' fill='#ffc24d'/>"
                         "<path d='M3 9.3h5.4v5.4H3z' fill='#6bdc7c' fill-opacity='.45'/><path d='M9.3 9.3h5.4v5.4H9.3z' fill='#c58bff'/><path d='M15.6 9.3H21v5.4h-5.4z' fill='#ff6b6b' fill-opacity='.45'/>"
                         "<path d='M3 15.6h5.4V21H3z' fill='#6ba8ff'/><path d='M9.3 15.6h5.4V21H9.3z' fill='#ffc24d' fill-opacity='.45'/><path d='M15.6 15.6H21V21h-5.4z' fill='#6bdc7c'/></g>"},
    {"thunderstorm", 225, "<path d='M6.5 14.5a4.5 4.5 0 0 1 .3-9 5.5 5.5 0 0 1 10.4 1.6 3.8 3.8 0 0 1 .3 7.4' fill='@' fill-opacity='.25'/><path d='m13 10-4 6h4.5l-2.5 6' stroke='#ffc24d'/>"},
    {"volcano", 14, "<path d='M2 21.5 8.5 10h7L22 21.5z' fill='@' fill-opacity='.3'/><path d='M8.5 10c1.2 2 2.3 1 3.5 2.5S14.3 12 15.5 10M12 6.5V2M8 7 5.5 3.5M16 7l2.5-3.5'/>"},
    {"northern-lights", 155, "<path d='M3 15c2-6 4-1 6-5s4-1 6-4 4 0 6-3v7c-2 3-4 0-6 3s-4 0-6 4-4-1-6 4z' fill='@' fill-opacity='.35'/><path d='M3 21.5h18' stroke-opacity='.6'/>"},
    {"lava-lamp", 20, "<path d='M8 2h8l2 14H6zM6 16h12l1.5 6h-15z'/><g fill='@' stroke='none'><circle cx='11' cy='12' r='2.6'/><circle cx='13.2' cy='6.5' r='1.7'/></g>"},
    {"kaleidoscope", 325, "<path d='M12 2v20M3.3 7l17.4 10M20.7 7 3.3 17'/><path d='m12 6 5.2 3v6L12 18l-5.2-3V9z' fill='@' fill-opacity='.35'/>"},
    {"laser-show", 130, "<path d='M12 3 2.5 21' stroke='#ff6b6b'/><path d='M12 3 8 21.5' stroke='#ffc24d'/><path d='m12 3 4 18.5' stroke='#6bdc7c'/><path d='m12 3 9.5 18' stroke='#6ba8ff'/><circle cx='12' cy='3' r='1.4' fill='@'/>"},
    {"fireworks", 335, "<path d='M12 9V2.5M12 15v6.5M9 12H2.5M15 12h6.5'/><path d='M9.9 9.9 5.5 5.5M14.1 9.9l4.4-4.4M9.9 14.1l-4.4 4.4M14.1 14.1l4.4 4.4' stroke='#ffc24d'/>"},
    {"heartbeat", 350, "<path d='M12 21C5 16 2 12.5 2 8.3A5 5 0 0 1 12 6a5 5 0 0 1 10 2.3C22 12.5 19 16 12 21z' fill='@' fill-opacity='.3'/><path d='M4.5 12H9l1.8-3.5 2.7 6L15 12h4.5'/>"},
    {"drum-kit", 24, "<ellipse cx='12' cy='10.5' rx='8.5' ry='3.5' fill='@' fill-opacity='.35'/><path d='M3.5 10.500V17c0 2 3.8 3.7 8.5 3.700s8.5-1.7 8.5-3.700v-6.500M9 9 3 2.500M15 9l6-6.5'/>"},
    {"ocean", 200, "<path d='M2 12c3.3-7 7.5-8 10.5-4.5-3 0-3.5 4.5 0 4.500s5.5-2 9.5 0v9H2z' fill='@' fill-opacity='.3'/><path d='M2 17c3.3-2 6.7 2 10 0s6.7 2 10 0' stroke-opacity='.6'/>"},
    {"zigzag", 40, "<path d='m3 4 6 8-6 8M9 4l6 8-6 8M15 4l6 8-6 8'/>"},
    {"snake", 100, "<path d='M3 19.500h13a3.7 3.7 0 0 0 0-7.500H8a3.7 3.7 0 0 1 0-7.500h9.5' stroke-width='2.8'/><circle cx='19' cy='4.5' r='2.3' fill='@'/>"},
    {"light-tunnel", 270, "<rect x='2' y='3.5' width='20' height='17' rx='1.5'/><rect x='6' y='7' width='12' height='10' rx='1' stroke-opacity='.75'/><rect x='9.7' y='10.2' width='4.6' height='3.6' fill='@'/>"},
    {"dna-helix", 185, "<path d='M7 2c0 7 10 6.5 10 10s-10 3-10 10'/><path d='M17 2c0 7-10 6.5-10 10s10 3 10 10' stroke-opacity='.6'/><path d='M8 4.500h8M8 19.500h8M9.5 12h5'/>"},
    {"glitch", 180, "<path d='M4 5h11M7 9.500h14M2.5 14H14M9 18.500h11' stroke-width='2.6'/><path d='M18 5h2.500M2.5 9.500H4M17 14h4M4 18.500h2' stroke='#ff6b9d' stroke-width='2.6'/>"},
    {"panoramic-compass", 205, "<circle cx='12' cy='12' r='10'/><path d='m12 5 3 7H9z' fill='@'/><path d='m12 19 3-7H9z'/>"},
    {"scene-curtain", 350, "<path d='M2 3h20'/><path d='M3.5 3v18c4.5-2.5 7-9 7-18zM20.5 3v18c-4.5-2.5-7-9-7-18z' fill='@' fill-opacity='.35'/>"},
    {"ink-contour", 185, "<path d='M4 7v14M13 3v18M20 9v12' stroke='#5ce1ff' stroke-width='2.2'/><path d='M4 7h9M13 9h7M2.500 21h19' stroke='#ff6bc8' stroke-width='2.2'/>"},
    {"shadow-theatre", 262, "<path d='M12 5.3V22c4.5-1.5 8-5 8-10V4c-2.6.9-5.3 1.3-8 1.3z' fill='@' fill-opacity='.4' stroke='none'/>"
                            "<path d='M4 4c5 1.7 11 1.7 16 0v8c0 5-3.5 8.5-8 10-4.5-1.5-8-5-8-10zM8 10.2h1.5M14.5 10.2H16M8.5 15c2 1.8 5 1.8 7 0'/>"},
    {"depth-of-field", 30, "<circle cx='12' cy='12' r='10'/><path d='m14.3 8 5.7 10M9.7 8h11.5M7.4 12l5.7-9.9M9.7 16 4 6M14.3 16H2.8M16.6 12l-5.7 9.9'/>"},
    {"rain-glass", 210, "<rect x='2.5' y='2.5' width='19' height='19' rx='3'/><path d='M8 6.5v4M13 9v5M17.5 6v3M8 15v2.5M17 14v4'/>"},
    {"color-river", 185, "<path d='M2 7c4-4 7 4 11 0s6-2 9 0M2 12c4-4 7 4 11 0s6-2 9 0M2 17c4-4 7 4 11 0s6-2 9 0'/>"},
    {"motion-comet", 50, "<circle cx='17' cy='7' r='3.6' fill='@'/><path d='M14 9 3 20M12.5 6.5 6 13M17.5 11.5 11 18'/>"},
    {"paint-splash", 320, "<path d='M12 4c1 4 3 2 6 2s0 4 2 6-3 2-2 6-4 1-6 3-3-3-6-2 0-4-3-6 3-2 2-6 4 0 7-3z' fill='@' fill-opacity='.35'/><circle cx='21' cy='3.5' r='1.3'/>"},
    {"rising-bubbles", 200, "<circle cx='8' cy='16' r='5'/><circle cx='17' cy='10' r='3.6'/><circle cx='10' cy='5' r='2.2'/>"},
    {"flip-mosaic", 35, "<rect x='2.500' y='4' width='8.500' height='16' rx='1.500' fill='@' fill-opacity='.3'/><rect x='13' y='4' width='8.500' height='16' rx='1.500'/><path d='M2.500 12H11M13 12h8.500'/>"},
    {"radar-sweep", 140, "<circle cx='12' cy='12' r='10'/><circle cx='12' cy='12' r='5' stroke-opacity='.5'/><path d='M12 12 19 5M12 12l1.5-10a10 10 0 0 1 5.5 3z' fill='@' fill-opacity='.4'/>"},
    {"mirror-prism", 275, "<path d='M10 4 18 18.500H2z'/><path d='M1 13.500l6-2' stroke='#fff'/><path d='m13.500 9.500 9-3' stroke='#ff6b6b'/><path d='M14.800 12h7.700' stroke='#ffc24d'/><path d='m16 14.500 6.500 2' stroke='#6bdc7c'/><path d='m17.800 17.500 4.700 3.500' stroke='#6ba8ff'/>"},
    {"heat-camera", 10, "<path d='M10 14.5V5a2.5 2.5 0 0 1 5 0v9.5a4.5 4.5 0 1 1-5 0z'/><circle cx='12.5' cy='18' r='2.2' fill='@'/><path d='M12.5 16V9M18 6h3M18 10h3'/>"},
    {"water-tank", 210, "<path d='M4 3v18h16V3'/><path d='M4 11c3-2.5 5 2.5 8 0s5-2.500 8 0v10H4z' fill='@' fill-opacity='.35'/>"},
    {"flash-bolt", 290, "<circle cx='12' cy='10' r='8'/><circle cx='12' cy='10' r='1.6' fill='@'/><path d='m12 10-2-3 1-4M12 10l3.500-1 3.500 1.500M12 10l-3 2-3.500 2M12 10l1.500 3.500 2 2.500' stroke-width='1.3'/><path d='M7.500 21.500h9'/>"},
    {"fireflies", 75, "<g fill='@' stroke='none'><circle cx='6' cy='7' r='2.4'/><circle cx='17' cy='5' r='1.6'/><circle cx='18' cy='15' r='2.8'/><circle cx='8' cy='18' r='1.8'/></g><path d='M10 10c2 1 3 3 5 2' stroke-opacity='.5'/>"},
    {"color-vortex", 290, "<path d='M12 12a2 2 0 0 1 2 2c0 2-3 3-5 1s-1-6 2-7 8 0 8 5-4 9-9 9S2 18 2 12 7 2 13 2'/>"},
    {"screen-pulse", 345, "<g stroke='none'><path d='M2 3h6v18H2z' fill='#ff5fa8'/><path d='M9 3h6v18H9z' fill='#ffd84d'/><path d='M16 3h6v18h-6z' fill='#4fc3ff'/></g><path d='M5 15V9M12 15V9M19 15V9' stroke='#20202a' stroke-width='2.6'/>"},
    {"screen-bars", 165, "<rect x='2' y='3.5' width='20' height='14' rx='2'/><path d='M7.5 21h9M7 14v-3M10.3 14V7M13.700 14V9M17 14v-4'/>"},
    {"screen-shockwave", 25, "<rect x='2' y='3.5' width='20' height='14' rx='2'/><path d='M7.500 21h9'/><circle cx='12' cy='10.5' r='1.3' fill='@'/><path d='M8.8 7.500a4.500 4.500 0 0 0 0 6M15.2 7.500a4.500 4.500 0 0 1 0 6M6.5 6a8 8 0 0 0 0 9M17.5 6a8 8 0 0 1 0 9'/>"},
    {"falling-blocks", 215, "<g stroke='none'><path d='M9 2h9v3H15v3h-3V5H9z' fill='#c58bff'/><path d='M2 13h3v3h3v3H2z' fill='#ffc24d'/><path d='M9 16h6v6H9z' fill='#6bdc7c'/><path d='M16 13h6v3h-3v6h-3z' fill='#ff6b6b'/><path d='M2 20h6v2H2z' fill='#6ba8ff'/></g>"},
    {"koi-pond", 18, "<path d='M4 12c3-5.500 9-5.500 13 0-4 5.500-10 5.500-13 0z' fill='@' fill-opacity='.4'/><path d='m17 12 5-4v8z' fill='@' fill-opacity='.4'/><circle cx='7.500' cy='11.300' r='.7' fill='@'/><path d='M2 20c3-2 5 2 8 0s5 2 8 0' stroke='#6ba8ff' stroke-opacity='.7'/>"},
    {"resource-reactive", 95, "<path d='M4.5 19a10 10 0 1 1 15 0'/><path d='m12 13.5 4.5-5'/><circle cx='12' cy='13.5' r='1.7' fill='@'/>"},
};

inline constexpr const char *GAMEPAD = "<path d='M7 10h10a5 5 0 0 1 5 5.5l-.5 3a2.5 2.5 0 0 1-4.8.8L15.5 17.5h-7l-1.2 1.8a2.5 2.5 0 0 1-4.8-.8l-.5-3A5 5 0 0 1 7 10z'/>"
                                       "<path d='M6 13.7h3M15.5 13.7h1.5'/>";

/// The built-in Optimizations presets and the ones Autotune writes (autotune.rs, Goal), these with a spark. In lower case and
/// without "Intel": a preset that both vendors have is one picture.
inline constexpr Art PRESETS[] = {
    {"gaming x3d", 0, "<path d='m12 1.5 7 3-7 3-7-3z' fill='@' fill-opacity='.5'/>%gamepad"},  // the stacked cache over a gamepad
    {"gaming hybrid", 0, "<rect x='6' y='2' width='5' height='5' rx='1' fill='@' fill-opacity='.5'/><path d='M15 3v0M18 3v0M15 6v0M18 6v0'/>%gamepad"},  // large and small cores
    {"competitive", 45, "<path d='M7 3h10v6a5 5 0 0 1-10 0z' fill='@' fill-opacity='.3'/><path d='M7 5H3c0 4 2 5.5 4.5 5.8M17 5h4c0 4-2 5.5-4.5 5.8M12 14v6M7.5 21h9'/>"},
    {"low latency desktop", 190, "<rect x='2' y='3.5' width='20' height='13.5' rx='2'/><path d='M7.5 21h9'/><path d='m13 6-3.5 4.7h5L11 15'/>"},
    {"compile throughput", 28, "<path d='m7 6-5 6 5 6M17 6l5 6-5 6M14 4l-4 16'/>"},
    {"co validation", 160, "<path d='M3 2.5V21h18.5'/><path d='m7.5 11.5 4 4.5L20 6'/>"},
    {"quiet battery", 262, "<rect x='1.5' y='6' width='18' height='12' rx='2.5'/><path d='M22.5 10.5v3'/>"
                           "<path d='M11 8.8a3.4 3.4 0 1 0 2.8 5A3.6 3.6 0 0 1 11 8.8z' fill='@' stroke-width='1'/>"},
    {"auto desktop", 210, "<path d='M12.5 5.5H4a2 2 0 0 0-2 2V15a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-3M6.5 21h9'/>%spark"},
    {"auto gaming", 345, "%gamepad%spark"},
    {"auto power saving", 130, "<path d='M5 18.5C2.5 11 7 6.5 14 6.5c.5 1.5 2 3.5 3.5 4C18 17 12 21.5 5 18.5zM2.5 21.5l8.5-8.5'/>%spark"},
    {"auto throughput", 285, "<path d='M4 21v-5M11 21V11M18 21v-9' stroke-width='3.6'/>%spark"},
};

inline constexpr Art PRESET{"", 218, "<path d='M4 6h10M18 6h2M4 12h4M12 12h8M4 18h12'/><circle cx='16' cy='6' r='2'/><circle cx='10' cy='12' r='2'/><circle cx='18' cy='18' r='2'/>"};

inline constexpr const char *CURVE = "<path d='M3 2.5V21h18.5'/><path d='M7 16.5c5.5 0 5-9 13.5-10'/>",
    *NOTHING = "<circle cx='12' cy='12' r='9'/><path d='M12 11v5.5M12 7.3v.1'/>",
    *SOURCE = "<path d='M8 2v5M16 2v5M12 17v5'/><path d='M5.5 7h13v4a6.5 6 0 0 1-13 0z' fill='@' fill-opacity='.3'/>",
    *PAUSE = "<circle cx='12' cy='12' r='9.5'/><path d='M9.5 8.5v7M14.5 8.5v7'/>",
    *DISC = "<circle cx='12' cy='12' r='8.5' fill='@' stroke='none'/>",
    *LIGHTS_ON = "<path d='M9 18h6M10.5 21.5h3M8.5 15a6.5 6.5 0 1 1 7 0z' fill='@' fill-opacity='.35'/><path d='M12 .8v1M3 4l.8.8M21 4l-.8.8'/>",
    *LIGHTS_OFF = "<path d='M9 18h6M10.5 21.5h3M8.5 15a6.5 6.5 0 1 1 7 0'/><path d='m3 3 18 18'/>";

template <std::size_t N>
const Art *find(const Art (&list)[N], const QString &name) {
    // A plain loop: std::find_if asks for unrolling, which a PGO build refuses here with a warning at every link.
    for (const Art &art : list)
        if (name == QLatin1String(art.name)) return &art;
    return nullptr;
}

inline const Art &preset(const QString &name) {
    QString key = name.toLower();
    if (key.startsWith(QLatin1String("intel "))) key.remove(0, 6);
    const Art *art = find(PRESETS, key);
    return art ? *art : PRESET;
}

inline QByteArray body(const Art &art) {
    return QByteArray(art.body).replace("%gamepad", GAMEPAD)
        .replace("%spark", "<path d='m19 .5 1.3 3.2L23.5 5l-3.2 1.3L19 9.5l-1.3-3.2L14.5 5l3.2-1.3z' fill='@' stroke='none'/>");
}

/// A gauge at `share` (0-1) of its range, in eighths.
inline QByteArray gauge(double share) {
    const double angle = (std::round(std::clamp(share, 0.0, 1.0) * 8) / 8 * 220 - 200) * M_PI / 180;
    return "<path d='M4.5 19a10 10 0 1 1 15 0'/><circle cx='12' cy='13.5' r='1.5' fill='@'/><path d='M12 13.5 " + QByteArray::number(12 + 6.5 * std::cos(angle), 'f', 2) + ' '
           + QByteArray::number(13.5 + 6.5 * std::sin(angle), 'f', 2) + "'/>";
}

/// A sun with one ray for each step of brightness.
inline QByteArray sun(int level, int most) {
    QByteArray rays;
    for (int i = 0; i < level; ++i) {
        const double a = (360.0 * i / most - 90) * M_PI / 180;
        const auto at = [a](double r) { return QByteArray::number(12 + r * std::cos(a), 'f', 2) + ' ' + QByteArray::number(12 + r * std::sin(a), 'f', 2); };
        rays += 'M' + at(7.5) + 'L' + at(10.5);
    }
    return "<circle cx='12' cy='12' r='3.8' fill='@'/><path d='" + rays + "'/>";
}

}  // namespace trayicons
