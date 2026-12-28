#include "theme.h"
#include "palettecontrast.h"
#include "dither.h"
#include "dials.h"
#include "glyphs.h"
#include <QElapsedTimer>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFontMetrics>
#include <QFontDatabase>
#include <algorithm>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPixmap>
#include <cmath>
#include <utility>
#include <QPalette>
#include <QPointer>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMenu>
#include <QVBoxLayout>
#include <QProxyStyle>
#include <QSettings>
#include <QScopedValueRollback>
#include <QSet>
#include <QStandardPaths>
#include <QRegularExpression>
#include <array>
#include <iterator>
#include <span>
#include <QStyleFactory>
#include <QThread>
#include <QTimer>

namespace theme {

namespace {
struct Palette {
    const char *id, *name;
    //          BG0  BG1  BG2  BG3  BG4  WELL BORDER BORDER_SOFT FG  FG_DIM MUTED ACCENT ACCENT_SOFT
    //          OK   WARN DANGER DANGER_SOFT INFO PURPLE
    const char *c[19];
};
// Classic. The Experimental interface has palettes of its own under the same ids (studiopalettes.h).
const Palette PALETTES[] = {
    {"graphite", "Graphite", {"#151c26", "#1f2834", "#252f3c", "#2c3644", "#333e4e", "#10161e", "#485567", "#2e3948",
        "#dfe2e6", "#b6bcc1", "#a7aeb9", "#9fbfd4", "#688da6", "#90c491", "#e3c072", "#eb9793", "#8c4a48", "#84b4d8", "#bba3e0"}},
    {"gruvbox", "Gruvbox", {"#1c1d1f", "#27292b", "#2e2f31", "#343538", "#3c3d40", "#14161a", "#515356", "#36383c",
        "#e0ddce", "#c3c1b8", "#b1b4b9", "#e3ad80", "#a27048", "#b1c156", "#f2be4b", "#f7a19b", "#8c3431", "#a0bec0", "#d7acc3"}},
    {"tokyo-night", "Tokyo Night", {"#141a2b", "#1e263a", "#252e42", "#2b354b", "#333e55", "#0f1521", "#47556e", "#2d384e",
        "#cbd5ee", "#b3bed7", "#a6afc3", "#91b4f0", "#597bb8", "#9bcb7d", "#dfb474", "#f494a4", "#8a4453", "#82c9f6", "#bda3ef"}},
    {"horizon", "Horizon", {"#1b1a29", "#262535", "#2d2b3b", "#353142", "#3d394a", "#141520", "#525062", "#373446",
        "#e9e7ea", "#c3cbd3", "#a3abbf", "#d997b0", "#9a6a7e", "#46cf9e", "#f2ba95", "#f38a9b", "#893040", "#44bbda", "#e28ec4"}},
    {"oxocarbon", "Oxocarbon", {"#121d24", "#1b2932", "#213039", "#273640", "#2e3e48", "#0e161d", "#435560", "#293943",
        "#e3e9f0", "#c7cfd9", "#a4acb5", "#5cbf86", "#3f8862", "#2fbfb6", "#ebc13d", "#ef8aaf", "#893857", "#7faef6", "#bd9cf5"}},
    {"monokai-pro", "Monokai Pro", {"#1b1c24", "#262731", "#2d2d38", "#343440", "#3b3c48", "#14161d", "#505361", "#363643",
        "#e8edf1", "#b9bfc7", "#a6adb6", "#e4d287", "#968e60", "#a3d685", "#f3a374", "#f88aa3", "#944056", "#7fd3e5", "#b0a2eb"}},
    {"rose-pine", "Rosé Pine", {"#181929", "#232436", "#2a2b3d", "#303146", "#39394f", "#121420", "#4d4f67", "#323449",
        "#dbdfee", "#b0b5ca", "#a3aabb", "#d6bec4", "#8c7f86", "#99cccc", "#efc17f", "#eb8aa2", "#8c4559", "#77b0cb", "#c2a9e3"}},
    {"kanagawa-dragon", "Kanagawa Dragon", {"#181b1f", "#22262a", "#292c2f", "#2f3235", "#363a3d", "#121519", "#4a4f54", "#313539",
        "#ced4d7", "#adb3b6", "#a0aab0", "#b3a59d", "#7d7570", "#8bb292", "#cbb68d", "#d69594", "#7d4848", "#8dabbe", "#b0a1b9"}},
    {"everforest", "Everforest", {"#142125", "#1e2e31", "#253537", "#2b3c3e", "#334346", "#0f191d", "#48595c", "#2d3e41",
        "#d5d3ca", "#b8c3c7", "#b0bac0", "#aec8a7", "#788d78", "#9bcbab", "#dcbf88", "#edaeb0", "#894c50", "#99c7cc", "#d7b4cf"}},
    {"synthwave", "Synthwave '84", {"#1b1830", "#28233e", "#2f2a46", "#36314f", "#3e3859", "#141324", "#545071", "#383352",
        "#eaeef3", "#c3c7d8", "#a4aec8", "#e492db", "#9e679d", "#7be5b5", "#f5d66c", "#f79198", "#8c333b", "#4fe8ef", "#c0a5d6"}},
    // Originals: slate with a red accent, and a cold blue-green night.
    {"crimson", "Crimson", {"#1c1721", "#28222d", "#302733", "#372d3a", "#403342", "#14131b", "#554a5a", "#392f3e",
        "#e2e6eb", "#b5bcc5", "#9fa6b2", "#d68d98", "#a06770", "#84c897", "#ebc06a", "#f8856f", "#8c483d", "#80adda", "#b6a2db"}},
    {"glacier", "Glacier", {"#121e29", "#1b2a38", "#203140", "#263848", "#2d4051", "#0e1720", "#415869", "#283b4b",
        "#dce6ed", "#afc0cc", "#a3b2be", "#70cecb", "#478b8b", "#8fd09f", "#e5c676", "#ef9b9d", "#89484b", "#80b9e5", "#b9a9e3"}},
    // Muted surfaces retain a hint of each accent hue.
    {"ember", "Ember", {"#251713", "#32201a", "#3a261e", "#432d23", "#4d3429", "#1a100d", "#714c39", "#463026",
        "#e2e2e5", "#b8babf", "#a6a9b0", "#ff956a", "#bf6b43", "#99c688", "#ebba6a", "#ef898b", "#8a3b3e", "#84b5cf", "#c4a0d7"}},
    {"mocha", "Mocha", {"#211b16", "#2d251e", "#352c24", "#3e342b", "#44392f", "#18130f", "#685746", "#41372e",
        "#e2e3e5", "#b8bbbf", "#a4a8ae", "#d6b793", "#a58665", "#a1c18b", "#e5c16e", "#e48f86", "#874844", "#8fb4ca", "#c1a0ca"}},
    {"bordeaux", "Bordeaux", {"#25111b", "#361927", "#40202d", "#492634", "#512a3a", "#1b0b13", "#79425a", "#4b2739",
        "#e2e0e7", "#b8b8c1", "#a4a5af", "#f381b0", "#b95281", "#93c894", "#e8c074", "#f87a70", "#8c403e", "#86b2d8", "#c2a0de"}},
    {"plum", "Plum", {"#19182b", "#26233b", "#2d2942", "#342f4a", "#3c3553", "#131321", "#514c6b", "#36314d",
        "#e2e0eb", "#b8b8c6", "#a6a7b6", "#c79ae5", "#8a6ca5", "#90cea4", "#e7c376", "#ee8896", "#8a4553", "#89b6df", "#e3a0cd"}},
    {"moss", "Moss", {"#151f1e", "#1f2c29", "#26322f", "#2c3a35", "#34413d", "#101819", "#495855", "#2e3c39",
        "#dde6e5", "#b3bfc0", "#a6b2b5", "#9dc986", "#68885d", "#79cfa6", "#e1c46d", "#ec9c99", "#894947", "#87bacf", "#c1a8da"}},
    {"jade", "Jade", {"#111f23", "#182d30", "#1d3436", "#223b3e", "#284346", "#0d181c", "#3c5a5e", "#243e41",
        "#dce6e9", "#b3c1c6", "#a6b3ba", "#5acdb1", "#398e7f", "#a0d088", "#e5c573", "#ef9c9e", "#89484b", "#7fbed8", "#c2aae1"}},
    {"olive", "Olive", {"#1c2010", "#272c18", "#30351f", "#383d26", "#40462d", "#14170b", "#606740", "#393f28",
        "#e2e6e5", "#b8bfbf", "#a9b1b4", "#d8e477", "#939f43", "#9bcc8a", "#ebaf6a", "#ec9b97", "#894947", "#8fb7cb", "#c2a7d4"}},
    {"sakura", "Sakura", {"#1c1925", "#292433", "#302a3a", "#383042", "#40384b", "#14141d", "#554e63", "#393345",
        "#e2e0e8", "#b8b8c3", "#a9aab6", "#dcaec8", "#937489", "#98ce9f", "#eac581", "#f08e90", "#8c474a", "#8db9df", "#c3a8ea"}},
    {"phosphor", "Phosphor", {"#111e1f", "#182b2a", "#1d322f", "#223935", "#28413d", "#0d1719", "#3c5855", "#243c39",
        "#dce6e7", "#b1bfc1", "#a3b0b5", "#62e3a1", "#3c926c", "#abe488", "#e5d76a", "#f89089", "#903e3b", "#6cd0d4", "#b8a4ea"}},
    // Community colourways. Existing IDs stay unchanged for saved gui.ini preferences.
    // Catppuccin: four flavour variants, including the light Latte palette.
    {"catppuccin-mocha", "Catppuccin Mocha", {"#171a2b", "#222638", "#282c3f", "#2f3347", "#373b50", "#111521", "#4b5169", "#31354b",
        "#d2dbee", "#b6c0d5", "#aab3c5", "#bfafef", "#8778bc", "#a0dba4", "#f1d8a7", "#f19eb1", "#924c62", "#8fb9f2", "#b6baf4"}},
    {"catppuccin-macchiato", "Catppuccin Macchiato", {"#191b29", "#24273a", "#2b2e42", "#32364b", "#393d53", "#131521", "#51576d", "#34384e",
        "#d0d9ee", "#b6c0d7", "#aeb8c9", "#f5a97f", "#b47758", "#a0d49c", "#e9ce9c", "#efa9b2", "#924c58", "#9fbff0", "#cbb1f0"}},
    {"catppuccin-frappe", "Catppuccin Frappé", {"#22232e", "#2c2e3b", "#333545", "#393c4d", "#404355", "#191a24", "#626880", "#393c4f",
        "#ced8ee", "#bbc6da", "#b5bece", "#81c8be", "#52998e", "#aad39f", "#e3c793", "#efb8ba", "#944d51", "#b0c9ef", "#c5c2ed"}},
    {"catppuccin-latte", "Catppuccin Latte · Light", {"#e6e9f5", "#dce0ee", "#d4d7e8", "#cbcfe2", "#c2c7dc", "#f1f3f8", "#a6adc5", "#c9cee2",
        "#333b50", "#3c4557", "#485160", "#54369c", "#5f38ac", "#205826", "#6b4509", "#961731", "#982e40", "#1a4a98", "#6c358a"}},
    {"nord", "Nord", {"#17212f", "#212e3f", "#283546", "#2e3c4e", "#364457", "#111924", "#4a5a6e", "#303e51",
        "#e1e7ee", "#c4ceda", "#acbac9", "#9ac7d8", "#6090a1", "#aac7a3", "#e7c88e", "#e3b1b5", "#7f454d", "#a7c1da", "#ccb7d1"}},
    {"dracula", "Dracula", {"#1d1c26", "#282a36", "#302f40", "#373648", "#3f3d51", "#15141e", "#5d5876", "#39374d",
        "#e6ebed", "#c5cbd4", "#abb3c4", "#ff92cb", "#bf639a", "#62eb89", "#ebea8e", "#f89c9e", "#963b3e", "#8cdcf4", "#ec9bd4"}},
    {"one-dark", "One Dark", {"#161f2a", "#212c39", "#273240", "#2d3948", "#344151", "#111820", "#475667", "#2f3c4b",
        "#c9d1dc", "#b7c0cd", "#aab4c2", "#86beec", "#5087b7", "#96c488", "#e3c082", "#eaa3a8", "#8c454d", "#7bc1d2", "#d1a7e4"}},
    {"solarized-dark", "Solarized Dark", {"#002129", "#002b36", "#06343e", "#0e3b46", "#17434c", "#001920", "#40616a", "#113e47",
        "#e2e3df", "#b6c1c8", "#aebac3", "#d5b54e", "#a28b35", "#b1c785", "#d9bf7d", "#efacad", "#8c3236", "#8dc7cd", "#bcbae1"}},
    {"solarized-light", "Solarized Light", {"#ecece3", "#e4e3d8", "#dcdbd1", "#d4d3ca", "#ccccc2", "#f3f4f3", "#afb2ac", "#d2d3ca",
        "#2e414c", "#3a4b56", "#45545e", "#1b537d", "#215681", "#3e5513", "#674a09", "#93282a", "#8d3033", "#17585c", "#4e4b7e"}},
    {"gruvbox-light", "Gruvbox Light", {"#ecead9", "#e4e0ce", "#dbd7c7", "#d3cec0", "#cac6b8", "#f3f4f0", "#acaba3", "#d1cec0",
        "#31363d", "#3e434a", "#484c52", "#5e3b20", "#734b24", "#384c13", "#604009", "#812828", "#882f2e", "#0f4e60", "#66375d"}},
    {"rose-pine-dawn", "Rosé Pine Dawn · Light", {"#eceaed", "#e4e0e4", "#ddd8de", "#d6d0d9", "#cec9d2", "#f3f4f6", "#b2b0be", "#d4d0d9",
        "#383d58", "#42475e", "#4d5365", "#674559", "#784b61", "#215958", "#6b4b16", "#8d324a", "#873048", "#245870", "#5c4d6d"}},
    {"kanagawa-wave", "Kanagawa Wave", {"#16161d", "#1f1f28", "#272731", "#30303c", "#393946", "#101016", "#54546d", "#353541",
        "#d9dbd2", "#bdbfb1", "#a6afbb", "#c8c093", "#948c61", "#96be7e", "#e3c288", "#ea97a0", "#8b444e", "#84b6d0", "#b6a8d1"}},
    {"ayu-mirage", "Ayu Mirage", {"#141e28", "#1e2b37", "#24323e", "#2a3946", "#30414e", "#0f1820", "#445765", "#2b3c49",
        "#d1d6d8", "#b8c0c9", "#a9b2bf", "#e4c987", "#9a8855", "#afdd8b", "#f5cf86", "#f09d96", "#94524e", "#6bc9e4", "#cdbaf5"}},
    {"github-dark", "GitHub Dark", {"#121a25", "#1b2736", "#212e3c", "#273443", "#2e3b4c", "#0e151d", "#435263", "#293647",
        "#dee6ed", "#b2bdc9", "#9faab7", "#6caef5", "#497cb2", "#56bc6a", "#d5a442", "#f48582", "#9c373d", "#7fbff6", "#bc96f5"}},
    {"nightfox", "Nightfox", {"#121c20", "#19272c", "#213034", "#29393c", "#314246", "#0d1519", "#466265", "#29393e",
        "#d2d7dc", "#bcc3cb", "#abb5c0", "#abe76e", "#74a840", "#97c2ae", "#dcc07d", "#e5a6b2", "#8a3b4e", "#70c8d3", "#c2afe3"}},
    // Original pastel colourways: twelve light and eight dark, with non-blue surface hues.
    // Pastel surfaces are soft; active accents are deliberately deeper for readable text.
    {"pastel-mint-cream", "Mint Cream · Pastel Light", {"#e5f4ed", "#d7e9df", "#c8ded2", "#b7d2c2", "#a5c5b3", "#f6fcf8", "#abc9b8", "#c6dcd0",
        "#24483d", "#375349", "#3c5248", "#1b5745", "#195b49", "#26563b", "#644812", "#82333a", "#87333b", "#235362", "#604171"}},
    {"pastel-peach-sorbet", "Peach Sorbet · Pastel Light", {"#faefe4", "#f2e2d4", "#e8d3c2", "#dcc1ad", "#cba993", "#fff9f1", "#d2b39d", "#ead4c3",
        "#51392f", "#563e34", "#533f36", "#6c3224", "#853b2a", "#274a34", "#593e10", "#742b35", "#86303c", "#234855", "#57385f"}},
    {"pastel-lilac-mist", "Lilac Mist · Pastel Light", {"#f0ebf9", "#e6def4", "#d9cfec", "#cbbde3", "#bcaad6", "#fbf8ff", "#c6b7de", "#e0d5f0",
        "#3e3357", "#4d3e64", "#4b4058", "#523875", "#573983", "#234c3e", "#5d3f13", "#752c39", "#872f41", "#24495d", "#57376e"}},
    {"pastel-sage-linen", "Sage Linen · Pastel Light", {"#eaf0e5", "#dfe8d8", "#d1dfc9", "#c2d3b6", "#afc3a2", "#f8fbf3", "#b8c9aa", "#d3ddc9",
        "#334d36", "#3d513f", "#425042", "#34542f", "#355d35", "#215643", "#634813", "#7f3535", "#873639", "#285262", "#5c426f"}},
    {"pastel-buttercream", "Buttercream · Pastel Light", {"#faf3d9", "#f3e9cb", "#eadbb8", "#dfcda5", "#d2bd8f", "#fffbee", "#d8c392", "#ecddba",
        "#51462a", "#5c4c2f", "#5a4c30", "#654913", "#755317", "#2b563e", "#6b4713", "#863332", "#8c3435", "#295365", "#5f436f"}},
    {"pastel-rosewater", "Rosewater · Pastel Light", {"#f8eaf0", "#f1dce5", "#e8ccd9", "#dbb8c9", "#cda5ba", "#fff8fb", "#d5afc1", "#e9cfdc",
        "#523545", "#583b48", "#543d48", "#702c49", "#842d54", "#234b36", "#593f12", "#742a39", "#842e42", "#25475a", "#5a3760"}},
    {"pastel-pistachio-milk", "Pistachio Milk · Pastel Light", {"#edf4dd", "#e3edce", "#d5e2bb", "#c4d3a6", "#b2c18f", "#f9fcf1", "#bdcba3", "#dce5c4",
        "#3e4c2a", "#434f2f", "#474e35", "#415119", "#4c641f", "#225440", "#634610", "#7c3532", "#863532", "#26515f", "#5d406d"}},
    {"pastel-coral-sand", "Coral Sand · Pastel Light", {"#faebe3", "#f3ded4", "#eccdc0", "#dfbaa9", "#d3a793", "#fff8f4", "#d9b19e", "#ebcfc2",
        "#51372f", "#563e36", "#524039", "#70302d", "#8d3434", "#254b38", "#5b3e10", "#78292f", "#842a35", "#234857", "#59385f"}},
    {"pastel-sea-glass", "Sea Glass · Pastel Light", {"#e3f3ef", "#d4e9e5", "#c4ddd8", "#b1d1ca", "#9dc3bb", "#f5fbfa", "#a5c9c1", "#c1dcd5",
        "#264b49", "#345050", "#3a4f4e", "#185450", "#175d59", "#25543e", "#674413", "#813137", "#87333b", "#1b5164", "#5a426a"}},
    {"pastel-orchid-milk", "Orchid Milk · Pastel Light", {"#f7ebf6", "#f0dcf0", "#e6cce6", "#dcbada", "#cea6cb", "#fff8fd", "#d4b1d2", "#ebd0e9",
        "#503550", "#583c59", "#553e55", "#643364", "#773c76", "#234d3b", "#5b4111", "#772c38", "#873242", "#244a5b", "#5b3769"}},
    {"pastel-sky-cotton", "Sky Cotton · Pastel Light", {"#e8f2fa", "#dbe9f5", "#ccdfef", "#bad0e5", "#a8bfd7", "#f7fbff", "#b0c8db", "#c9dced",
        "#30465a", "#3b4e63", "#3f4e5c", "#264f70", "#295981", "#27553b", "#664612", "#833039", "#87313e", "#205266", "#604070"}},
    {"pastel-sandstone", "Sandstone · Pastel Light", {"#f3efe5", "#eae3d5", "#ddd2bf", "#d0c1aa", "#c2ae93", "#fdfaf3", "#cabba3", "#e5dbca",
        "#4b4235", "#4c4237", "#4c4336", "#554025", "#70502b", "#264c36", "#5a3f0f", "#752c2f", "#87333b", "#224958", "#543a62"}},
    {"pastel-dusty-orchid", "Dusty Orchid · Pastel Dark", {"#1e1925", "#28202e", "#332939", "#403246", "#514059", "#16121b", "#50405a", "#382e40",
        "#ede2f0", "#cdbad4", "#beaec4", "#caa6e1", "#896d9d", "#9accae", "#dfc48e", "#ea9fab", "#925560", "#93c4cd", "#bfa9e7"}},
    {"pastel-eucalyptus-night", "Eucalyptus Night · Pastel Dark", {"#17221e", "#1e2c25", "#27382f", "#304639", "#3d5747", "#111a16", "#3d5746", "#2b3b32",
        "#e0ece4", "#b6cdbd", "#b8c7bd", "#a1d8b3", "#689a79", "#a5dbaa", "#e5c98b", "#eeb6b3", "#925a57", "#9bccd3", "#d3bcdc"}},
    {"pastel-cinnamon-cocoa", "Cinnamon Cocoa · Pastel Dark", {"#211a17", "#2b211b", "#362920", "#45342a", "#574236", "#191310", "#574235", "#3c2e25",
        "#f0e7df", "#d4c2b4", "#c2b1a2", "#e5b18e", "#a37960", "#a7d3ad", "#e5c98c", "#e7a2a1", "#945c58", "#96c6d0", "#cbb1dd"}},
    {"pastel-dusty-coral", "Dusty Coral · Pastel Dark", {"#261b1c", "#302224", "#3b2a2c", "#4b3436", "#5d4043", "#1b1314", "#5b4144", "#402e31",
        "#f2e3e3", "#d7bfbf", "#c6b1b3", "#efa5a1", "#a87575", "#a5d3b3", "#e3c68b", "#efa2a4", "#95565b", "#98c5cf", "#cbaada"}},
    {"pastel-marigold-ink", "Marigold Ink · Pastel Dark", {"#222018", "#2d281d", "#383223", "#473d2a", "#594c34", "#1a1710", "#584c37", "#403627",
        "#f0ead9", "#d7caaf", "#c7bea8", "#e2c689", "#a08752", "#a6d0aa", "#eacb8c", "#eab0ad", "#965c59", "#97c7cd", "#ceb5df"}},
    {"pastel-mulberry-velvet", "Mulberry Velvet · Pastel Dark", {"#241923", "#30202e", "#3b2938", "#4b3447", "#5d4157", "#1b121a", "#5a4055", "#412d3e",
        "#f0e4ee", "#d9c0d5", "#c6b3c3", "#e4accf", "#a57294", "#a5d4b0", "#e7c78f", "#eba7ae", "#92555e", "#97c9d0", "#c4b0e3"}},
    {"pastel-olive-smoke", "Olive Smoke · Pastel Dark", {"#1f2319", "#282d20", "#333929", "#414834", "#515b42", "#171a12", "#4c563e", "#37402e",
        "#e9eddf", "#c9d1bb", "#c9cfc0", "#c7d68f", "#8d9d60", "#a8d8b7", "#e6cd8a", "#f1c2c0", "#965954", "#acd4da", "#d7c7e7"}},
    {"pastel-opal-lagoon", "Opal Lagoon · Pastel Dark", {"#172225", "#1e2c2f", "#27383b", "#30474a", "#3b585c", "#10191b", "#3d5457", "#2a3c3f",
        "#e0eced", "#b7cfd0", "#bacacb", "#9dd8cc", "#619d92", "#a6d5ad", "#e8ca8b", "#ecbabc", "#945960", "#a0cde2", "#d1c0e4"}},
    // Cool surfaces for low light and daylight.
    {"fjord", "Fjord", {"#102421", "#192e2b", "#203633", "#283d3a", "#304542", "#0c1a18", "#45655d", "#2a403b",
        "#d3e2e9", "#b4c9d4", "#a3bacc", "#f3bda0", "#ad8167", "#98c6ab", "#e2c397", "#e7a6ab", "#895563", "#99c3e4", "#bcb3dc"}},
    {"iris-dusk", "Iris Dusk", {"#21182e", "#2d203e", "#36284a", "#3e3054", "#47395e", "#181122", "#695383", "#413257",
        "#dedcea", "#c4bfd7", "#b2aec9", "#d7a4ff", "#a570cb", "#98cbbd", "#e1bf98", "#e9a7b9", "#88536c", "#a4c4e5", "#d6acda"}},
    {"rainforest-mist", "Rainforest Mist", {"#172422", "#1f2e2c", "#253634", "#2c3d3b", "#334542", "#111c1b", "#49635d", "#30423f",
        "#d7e4de", "#b8cdc5", "#a7bdb7", "#a5cdb8", "#759e87", "#99d2c8", "#e1c698", "#eba9a0", "#87575b", "#9cc5da", "#c5b4db"}},
    {"blue-hour", "Blue Hour", {"#10132b", "#191d3b", "#202548", "#282d53", "#313660", "#0c0f22", "#495689", "#292f56",
        "#d0dbeb", "#b2bfd5", "#9eafca", "#a4a6ff", "#767bd0", "#94c5b7", "#d9b98f", "#e59fa8", "#824d62", "#94c5e5", "#c5ade0"}},
    {"sea-fog", "Sea Fog · Light", {"#dce8e9", "#d4e1e3", "#cddbdd", "#c6d5d8", "#bfced2", "#e8f0f1", "#9aafb5", "#c4d3d7",
        "#243b44", "#324b55", "#40565d", "#235562", "#386773", "#255541", "#694719", "#883442", "#8e4954", "#285574", "#574b77"}},
    {"lavender-snow", "Lavender Snow · Light", {"#e6e5ef", "#deddea", "#d7d6e5", "#d0cfdf", "#c9c9db", "#efedf5", "#aaa8be", "#d0cfdf",
        "#30314b", "#40415b", "#4b4d62", "#554780", "#655b89", "#275344", "#69451c", "#88304b", "#904358", "#2a5171", "#654278"}},
    // Centurion's own: gilded bronze, carbon with an ice accent, and a cool porcelain light theme.
    {"praetorian", "Praetorian", {"#14120f", "#1d1a16", "#25211c", "#2d2822", "#37312a", "#0d0b09", "#5a4f3f", "#332d25",
        "#ebe6dc", "#c9c1b3", "#b0a798", "#e0b968", "#9c7f45", "#9fca92", "#f0b86c", "#f2938a", "#8c4640", "#8fbbd6", "#c6acdc"}},
    {"carbon", "Carbon", {"#121315", "#1a1b1e", "#212327", "#292b30", "#32353a", "#0c0d0e", "#4a4e56", "#2a2d32",
        "#e6e8eb", "#bfc3c9", "#a3a8b0", "#6cc7f2", "#3f8bb0", "#8fce98", "#e8c272", "#f2938f", "#8c4644", "#92b4f5", "#c0a8ea"}},
    {"porcelain", "Porcelain · Light", {"#eff1f4", "#e7eaee", "#dfe3e8", "#d6dbe2", "#cdd3db", "#fafbfc", "#a9b1bd", "#d0d6de",
        "#1f2733", "#374151", "#465060", "#1d4f91", "#2c65ad", "#1d5a35", "#674405", "#932120", "#a03a38", "#174f72", "#5a3589"}},
    {"oled-black", "OLED Black", {"#000000", "#101010", "#181818", "#222222", "#303030", "#000000", "#414141", "#282828",
        "#dedede", "#bcbcbc", "#a0a0a0", "#9bc8b4", "#5b8873", "#a4ce9a", "#e5c78b", "#e8a19e", "#8a4846", "#99c7da", "#c5acd9"}},
};
#include "studiopalettes.h"
static_assert(std::size(STUDIO_PALETTES) == std::size(PALETTES));
QString g_current = QStringLiteral("graphite");
const auto PLASMA_ID = QStringLiteral("plasma");
QStringList g_activeColors;
bool g_sheetCurrent = false;
// Stable addresses for every semantic token, including repeated custom colors.
// Token contents may change only on the GUI thread.
std::array<std::array<char, 8>, 19> activeStorage{};
std::array<char, 8> ryzenStorage{};
quint64 g_revision = 0;
qint64 g_lastLiveRefreshNanos = 0;
quint64 g_tokenRevision = 0;  // counts setTokens(): the derived surfaces are worked out once per palette
bool g_refreshing = false;
bool g_restart = false;
bool g_experimental = true;
bool g_navColor = false;
QString g_accent;  // "#rrggbb" laid over the palette's own accent; empty: none
bool g_compact = false;
Typography g_typography;
QString g_numericFamily;
std::function<bool()> g_restartGuard;
QSettings settings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}

bool plasmaSession() {
    const auto desktops = qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(QLatin1Char(':'));
    return desktops.contains(QStringLiteral("KDE"), Qt::CaseInsensitive)
        || desktops.contains(QStringLiteral("Plasma"), Qt::CaseInsensitive)
        || qEnvironmentVariable("KDE_FULL_SESSION") == QLatin1String("true");
}

QStringList plasmaPalette(QStringList *sources = nullptr);

std::span<const Palette> palettes() {
    if (g_experimental && richGraphics()) return STUDIO_PALETTES;
    return PALETTES;
}
} // namespace

QList<QPair<QString, QString>> themes() {
    QList<QPair<QString, QString>> out;
    if (plasmaSession())
        out.append({PLASMA_ID, QCoreApplication::translate("theme", "Follow KDE Plasma")});
    for (const Palette &p : palettes()) out.append({QString::fromLatin1(p.id), QString::fromUtf8(p.name)});
    if (validCustomPalette(settings().value(QStringLiteral("customTheme/colors")).toStringList()))
        out.append({QStringLiteral("custom"), QCoreApplication::translate("theme", "Custom palette")});
    return out;
}
QStringList paletteTokenNames() {
    return {"BG0", "BG1", "BG2", "BG3", "BG4", "WELL", "BORDER", "BORDER_SOFT", "FG", "FG_DIM", "MUTED", "ACCENT", "ACCENT_SOFT", "OK", "WARN", "DANGER", "DANGER_SOFT", "INFO", "PURPLE"};
}
static QStringList lookupPalette(const QString &id) {
    if (id == PLASMA_ID) return plasmaSession() ? plasmaPalette() : QStringList{};
    if (id == QLatin1String("custom")) {
        const auto colors = settings().value(QStringLiteral("customTheme/colors")).toStringList();
        return validCustomPalette(colors) ? colors : QStringList{};
    }
    for (const Palette &p : palettes()) if (id == QLatin1String(p.id)) {
        QStringList result;
        for (const char *c : p.c) result << QString::fromLatin1(c);
        return result;
    }
    return {};
}
QStringList paletteColors(const QString &id) {
    const auto colors = lookupPalette(id);
    return colors.isEmpty() ? lookupPalette(QStringLiteral("graphite")) : colors;
}

bool validPaletteColor(const QString &color) {
    static const QRegularExpression rgb(QStringLiteral("^#[0-9a-fA-F]{6}$"));
    return color.size() == 7 && rgb.match(color).hasMatch();
}

bool validCustomPalette(const QStringList &colors) {
    if (colors.size() != 19) return false;
    for (const QString &color : colors)
        if (!validPaletteColor(color)) return false;
    return true;
}
std::optional<QStringList> repairPaletteContrast(const QStringList &colors) {
    if (!validCustomPalette(colors)) return std::nullopt;
    palettecontrast::Palette input{};
    for (int i=0; i<19; ++i) {
        const QColor c(colors.at(i));
        input[i] = {static_cast<unsigned char>(c.red()), static_cast<unsigned char>(c.green()), static_cast<unsigned char>(c.blue())};
    }
    const auto repaired = palettecontrast::repair(input);
    if (!repaired) return std::nullopt;
    QStringList result = colors;
    for (int i : palettecontrast::foregrounds) {
        if (input[i] == (*repaired)[i]) continue;
        const auto &c = (*repaired)[i];
        result[i] = QColor(c[0],c[1],c[2]).name();
    }
    // Use the same public audit as the editor, including selection and indicators.
    for (const auto &check : contrastChecks(result))
        if (!check.exempt && check.ratio < check.target) return std::nullopt;
    return result;
}
bool saveCustomPalette(const QStringList &colors) {
    if (!validCustomPalette(colors)) return false;
    auto s = settings();
    s.setValue(QStringLiteral("customTheme/colors"), colors);
    s.sync(); return s.status() == QSettings::NoError;
}
QString currentTheme() { return g_current; }

QIcon themePreviewIcon(const QString &id) {
    const QStringList colors = paletteColors(id);
    // Three actual colours from the preset: surface, foreground, and accent.
    // Drawn at 2x so the chooser stays sharp on high-DPI / OLED displays.
    QPixmap preview(76, 36);
    preview.setDevicePixelRatio(2.0);
    preview.fill(Qt::transparent);
    QPainter painter(&preview);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QColor(colors[6]));
    painter.setBrush(QColor(colors[1]));
    painter.drawRoundedRect(QRectF(0.5, 0.5, 37, 17), 4, 4);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(colors[0]));
    painter.drawRoundedRect(QRectF(3, 3, 9, 12), 2, 2);
    painter.setBrush(QColor(colors[8]));
    painter.drawRoundedRect(QRectF(14, 3, 9, 12), 2, 2);
    painter.setBrush(QColor(colors[11]));
    painter.drawRoundedRect(QRectF(25, 3, 9, 12), 2, 2);
    return QIcon(preview);
}

bool experimentalEnabled() { return g_experimental; }

// What this build draws unless CENTURION_GRAPHICS says otherwise.
static constexpr bool RICH_BY_DEFAULT = false;

bool richGraphics() {
    static const bool rich = [] {
        const QByteArray wanted = qgetenv("CENTURION_GRAPHICS").trimmed().toLower();
        return wanted == "plain" ? false : wanted == "rich" ? true : RICH_BY_DEFAULT;
    }();
    return rich;
}

static QColor between(const QColor &a, const QColor &b) {
    return QColor((a.red() + b.red()) / 2, (a.green() + b.green()) / 2, (a.blue() + b.blue()) / 2, (a.alpha() + b.alpha()) / 2);
}

QBrush shade(const QGradient &g) {
    const QGradientStops stops = g.stops();
    if (richGraphics() || stops.isEmpty()) return QBrush(g);
    return QBrush(between(stops.first().second, stops.last().second));
}

QString flat(QString sheet) {
    if (richGraphics()) return sheet;
    // alternate-background-color keeps its gradient: it carries a panel's face to PanelFaces, which fills it flat.
    static const QRegularExpression gradient(QStringLiteral(
        R"((alternate-background-color:\s*)?qlineargradient\((?:[^()]|\([^()]*\))*\))"));
    static const QRegularExpression stop(QStringLiteral(R"(stop:\s*[\d.]+\s+(rgba?\([^)]*\)|#[0-9a-fA-F]+|\w+))"));
    const auto colour = [](const QString &text) {
        if (!text.startsWith(QLatin1String("rgb"))) return QColor(text);
        const QStringList part = text.section(QLatin1Char('('), 1).section(QLatin1Char(')'), 0, 0).split(QLatin1Char(','));
        if (part.size() < 3) return QColor();
        const double a = part.size() > 3 ? part[3].trimmed().toDouble() : 1;
        QColor c(part[0].trimmed().toInt(), part[1].trimmed().toInt(), part[2].trimmed().toInt());
        c.setAlpha(a > 1 ? int(a) : int(a * 255 + 0.5));
        return c;
    };
    for (qsizetype from = 0;;) {
        const auto m = gradient.match(sheet, from);
        if (!m.hasMatch()) return sheet;
        from = m.capturedEnd();
        if (!m.captured(1).isEmpty()) continue;
        QList<QColor> colours;
        for (auto it = stop.globalMatch(m.captured()); it.hasNext();) colours.append(colour(it.next().captured(1)));
        if (colours.isEmpty()) continue;
        // Three stops and more hold one tone and fade at the end: the held one. Two: between them.
        const QColor c = colours.size() > 2 ? colours[1] : between(colours.first(), colours.last());
        const QString one = QStringLiteral("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
        sheet.replace(m.capturedStart(), m.capturedLength(), one);
        from = m.capturedStart() + one.size();
    }
}

// This release has one layout. A saved ui/mode=classic and CENTURION_UI=classic are left alone and not obeyed.
static bool g_classicOffered = false;
void offerClassicLayout() { g_classicOffered = true; }

static bool readExperimentalChoice() {
    if (!g_classicOffered) return true;
    const QByteArray overrideMode = qgetenv("CENTURION_UI").trimmed().toLower();
    if (overrideMode == "classic") return false;
    if (overrideMode == "experimental") return true;
    return settings().value(QStringLiteral("ui/mode"), QStringLiteral("experimental")).toString()
           != QLatin1String("classic");
}

bool saveUiMode(bool experimental) {
    QSettings s = settings();
    s.setValue(QStringLiteral("ui/mode"), experimental ? QStringLiteral("experimental") : QStringLiteral("classic"));
    s.sync();
    return s.status() == QSettings::NoError;
}


bool compactDensity() { return g_compact; }
bool saveCompactDensity(bool compact) {
    auto s = settings(); s.setValue(QStringLiteral("ui/compact_density"), compact);
    s.sync(); return s.status() == QSettings::NoError;
}
bool colorNavIcons() { return g_navColor; }
bool saveColorNavIcons(bool on) {
    auto s = settings(); s.setValue(QStringLiteral("ui/nav_icon_colors"), on);
    s.sync(); if (s.status() != QSettings::NoError) return false;
    g_navColor = on;
    ++g_revision;
    Q_EMIT events().themeChanged(g_revision);
    return true;
}

static bool validFontName(const QString &s) {
    return s.size() <= 160 && !s.contains(QLatin1Char('"')) && !s.contains(QLatin1Char('\\')) &&
           !s.contains(QLatin1Char(';')) && !s.contains(QLatin1Char('{')) && !s.contains(QLatin1Char('}')) &&
           std::none_of(s.cbegin(), s.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}
Typography typographyPreference() {
    const auto v = settings().value(QStringLiteral("ui/typography/v1")).toStringList();
    if (v.size() != 3 || !validFontName(v[0]) || !validFontName(v[1])) return {};
    bool ok = false; const int points = v[2].toInt(&ok);
    return ok && points >= 8 && points <= 14 ? Typography{v[0], v[1], points} : Typography{};
}
bool saveTypography(const Typography &v) {
    if (!validFontName(v.family) || !validFontName(v.numericFamily) || v.points < 8 || v.points > 14) return false;
    auto s = settings(); s.setValue(QStringLiteral("ui/typography/v1"), QStringList{v.family,v.numericFamily,QString::number(v.points)});
    s.sync(); return s.status() == QSettings::NoError;
}

QString accentPreference() { return g_accent; }

static QString mix(const QColor &x, const QColor &y, double t);
/// `colors` with the preferred accent in place of its own. The accent is darkened or lightened until it is
/// readable on this palette's surfaces; one that cannot be leaves the palette as it is.
static QStringList withAccent(const QStringList &colors) {
    if (g_accent.isEmpty()) return colors;
    QStringList out = colors;
    out[11] = g_accent;
    out[12] = mix(QColor(g_accent), QColor(colors.at(2)), 0.35);
    const auto readable = repairPaletteContrast(out);
    if (!readable) return colors;
    out[11] = readable->at(11);
    out[12] = readable->at(12);
    return out;
}

static bool knownPalette(const QString &id) { return !lookupPalette(id).isEmpty(); }

/// Ryzen red with 4:1 on the palette's panels: deeper on a light palette, lighter on a dark one that needs it.
static QString ryzenRed() {
    QColor c(0xff, 0x2e, 0x14);
    const QColor panel(QString::fromLatin1(BG2));
    const QColor towards(contrastRatio(panel, Qt::white) < contrastRatio(panel, Qt::black) ? Qt::black : Qt::white);
    for (int i = 0; i < 20 && contrastRatio(c, panel) < 4.0; ++i) c = QColor(mix(c, towards, 0.03));
    return c.name();
}

static bool setTokens(const QString &id, const QStringList &colors) {
    // Validate the entire palette before modifying any stable token storage.
    if (!validCustomPalette(colors)) return false;
    const char **tok[] = {&BG0, &BG1, &BG2, &BG3, &BG4, &WELL, &BORDER, &BORDER_SOFT, &FG, &FG_DIM, &MUTED,
                          &ACCENT, &ACCENT_SOFT, &OK, &WARN, &DANGER, &DANGER_SOFT, &INFO, &PURPLE};
    const QStringList shown = withAccent(colors);
    for (int i = 0; i < 19; ++i) {
        // Every code unit is known ASCII and the string has exactly seven units.
        // Avoid the fixed-width memcpy from a QByteArray empty-storage pointer under LTO.
        const QString &value = shown.at(i);
        for (int j = 0; j < 7; ++j) activeStorage[i][j] = value.at(j).toLatin1();
        activeStorage[i][7] = '\0';
        *tok[i] = activeStorage[i].data();
    }
    const QString ryzen = ryzenRed();
    for (int j = 0; j < 7; ++j) ryzenStorage[j] = ryzen.at(j).toLatin1();
    RYZEN = ryzenStorage.data();
    ++g_tokenRevision;
    g_current = id;
    g_activeColors = colors;  // without the accent: compared with the palette's source
    g_sheetCurrent = false;
    return true;
}

void load() {
    g_typography = typographyPreference();
    g_compact = settings().value(QStringLiteral("ui/compact_density"), false).toBool();
    g_experimental = readExperimentalChoice();
    g_navColor = settings().value(QStringLiteral("ui/nav_icon_colors"), g_experimental).toBool();
    const QString accent = settings().value(QStringLiteral("ui/accent")).toString();
    g_accent = validPaletteColor(accent) ? accent : QString();
    const QString want = settings().value(QStringLiteral("theme")).toString();
    const auto colors = lookupPalette(want);
    if (!setTokens(want, colors))
        setTokens(QStringLiteral("graphite"), lookupPalette(QStringLiteral("graphite")));
}

ThemeEvents &events() { static ThemeEvents bus; return bus; }
quint64 revision() { return g_revision; }
qint64 lastLiveRefreshNanos() { return g_lastLiveRefreshNanos; }
void bindPresentation(QObject *owner, std::function<void()> refresh) {
    if (!owner || !refresh) return;
    // Connect before the initial refresh, with receiver lifetime and no retained widget list.
    QObject::connect(&events(), &ThemeEvents::themeChanged, owner,
                     [refresh](quint64) { refresh(); });
    refresh();
}

bool saveTheme(const QString &id) {
    if (!knownPalette(id)) return false;
    QSettings s = settings();
    s.setValue(QStringLiteral("theme"), id);
    s.sync();
    return s.status() == QSettings::NoError;
}

void setRestartGuard(std::function<bool()> guard) { g_restartGuard = std::move(guard); }
void requestRestart() {
    if (g_restart || (g_restartGuard && !g_restartGuard())) return;
    g_restart = true;
    QCoreApplication::quit();
}
bool restartRequested() { return g_restart; }

static double luminance(const QColor &c) {
    auto ch = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * ch(c.redF()) + 0.7152 * ch(c.greenF()) + 0.0722 * ch(c.blueF());
}

double contrastRatio(const QColor &a, const QColor &b) {
    if (!a.isValid() || !b.isValid() || a.alpha() != 255 || b.alpha() != 255) return 0;
    const double x = luminance(a), y = luminance(b);
    return (qMax(x, y) + .05) / (qMin(x, y) + .05);
}
QColor contrastingTextColor(const QColor &background) {
    const QColor dark(Qt::black), light(Qt::white);
    return contrastRatio(dark, background) >= contrastRatio(light, background) ? dark : light;
}
QList<ContrastCheck> contrastChecks(const QStringList &colors) {
    if (!validCustomPalette(colors)) return {};
    QList<ContrastCheck> checks;
    const auto names = paletteTokenNames();
    auto add = [&](const QString &role, int fg, int bg, double target, bool exempt = false) {
        checks << ContrastCheck{role, names.at(fg), names.at(bg), contrastRatio(QColor(colors.at(fg)), QColor(colors.at(bg))), target, exempt};
    };
    for (int bg = 0; bg <= 5; ++bg) {
        add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Text")), 8, bg, 4.5);
        add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Secondary text")), 9, bg, 4.5);
        add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Muted text")), 10, bg, 4.5);
        for (int fg : {11, 13, 14, 15, 17, 18}) add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Status text")), fg, bg, 4.5);
        add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Focus / indicator")), 11, bg, 3.0);
    }
    add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Input placeholder")), 10, 5, 4.5);
    add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Disabled text (exempt)")), 10, 1, 4.5, true);
    checks << ContrastCheck{QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Selection text")), QStringLiteral("ON_ACCENT"), QStringLiteral("ACCENT"), contrastRatio(contrastingTextColor(QColor(colors.at(11))), QColor(colors.at(11))), 4.5, false};
    for (int fg : {11, 12, 13, 14, 15, 17, 18}) add(QString::fromLatin1(QT_TRANSLATE_NOOP("theme", "Chart mark")), fg, 2, 3.0);
    return checks;
}

/// A fixed (not palette) profile colour, darkened in 10 % steps on a light palette until its dot reads
/// at 3:1 against the profile button (BG2), the minimum for a non-text mark. Dark palettes keep it as is.
static QString legible(const char *hex) {
    QColor c(QString::fromLatin1(hex));
    const double bg = luminance(QColor(QString::fromLatin1(BG2)));
    for (int i = 0; i < 20 && bg > luminance(c) && (bg + 0.05) / (luminance(c) + 0.05) < 3.0; ++i)
        c = QColor::fromRgbF(float(c.redF() * 0.9), float(c.greenF() * 0.9), float(c.blueF() * 0.9));
    return c.name();
}

QString profileAccent(const QString &p) {
    // Do not retain QString copies of theme tokens across palette revisions.
    if (p == QLatin1String("low-power") || p == QLatin1String("quiet")) return QString::fromLatin1(INFO);
    if (p == QLatin1String("cool")) return legible("#7cc6bd");
    if (p == QLatin1String("balanced")) return QString::fromLatin1(FG);
    if (p == QLatin1String("balanced-performance")) return QString::fromLatin1(WARN);
    if (p == QLatin1String("performance")) return QString::fromLatin1(DANGER);
    if (p == QLatin1String("max-power")) return legible("#e070b0");
    if (p == QLatin1String("custom")) return QString::fromLatin1(PURPLE);
    return QString::fromLatin1(MUTED);
}

QString rgba(const char *hex, double alpha) {
    const QColor c(QString::fromLatin1(hex));
    return QStringLiteral("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(alpha, 0, 'f', 2);
}

QString banner(const char *color, const QString &selector) {
    const QString body = QStringLiteral("background: %1; border: 1px solid %2; border-radius: %3px; color: %4;")
                             .arg(rgba(color, 0.08), rgba(color, 0.34)).arg(experimentalEnabled() ? 10 : RADIUS - 1).arg(FG);
    return selector.isEmpty() ? body : selector + QStringLiteral(" { ") + body + QStringLiteral(" }");
}

// Contrast-aware labels are necessary for light themes and high-chroma accent colours.
static QColor textOnAccent() {
    return contrastingTextColor(QColor(QString::fromLatin1(ACCENT)));
}

static bool lightTheme() {
    return QColor(QString::fromLatin1(BG0)).lightnessF() > 0.62;
}

// ── depth (Experimental) ──
namespace {
QString g_displayFamily, g_brandFamily;
QColor token(const char *hex) { return QColor(QString::fromLatin1(hex)); }
double linear(double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); }
// Colours as plain channels: the search below runs a few hundred times per palette.
struct Rgb {
    double r, g, b;
    explicit Rgb(const QColor &c) : r(c.redF()), g(c.greenF()), b(c.blueF()) {}
    Rgb(double r_, double g_, double b_) : r(r_), g(g_), b(b_) {}
    Rgb under(const Rgb &top, double a) const { return {r + (top.r - r) * a, g + (top.g - g) * a, b + (top.b - b) * a}; }
    double luminance() const { return .2126 * linear(r) + .7152 * linear(g) + .0722 * linear(b); }
};
/// Light on the backdrop and the panels may take at most a fifth of the contrast each text colour has on the
/// palette's own window colour, and never leaves it below 4.5:1. With the 4.5 alone every dark palette was lit up
/// to that limit, and all of them looked equally washed out.
constexpr double CONTRAST_KEPT = 0.80;
bool readableOn(const Rgb &surface) {
    static quint64 seen = ~0ull;
    static QList<std::pair<double, double>> text;  // luminance, least contrast
    if (seen != g_tokenRevision) {
        seen = g_tokenRevision;
        text.clear();
        const double window = Rgb(token(BG0)).luminance();
        for (const char *t : {FG, FG_DIM, MUTED, ACCENT, OK, WARN, DANGER, INFO, PURPLE}) {
            const double y = Rgb(token(t)).luminance();
            text.append({y, std::max(4.5, CONTRAST_KEPT * (qMax(y, window) + .05) / (qMin(y, window) + .05))});
        }
    }
    const double y = surface.luminance();
    return std::all_of(text.cbegin(), text.cend(), [y](const auto &t) { return (qMax(t.first, y) + .05) / (qMin(t.first, y) + .05) >= t.second; });
}
}
QString displayFamily() { return g_displayFamily; }
QString brandFamily() { return g_brandFamily; }
QColor backdropTop() { return QColor(lightTheme() ? mix(token(BG0), token(WELL), 0.35) : mix(token(BG0), token(WELL), 0.35)); }
QColor backdropBottom() { return QColor(mix(token(BG0), token(lightTheme() ? BG2 : WELL), lightTheme() ? 0.35 : 0.95)); }
int ground() { return (backdropTop().green() + backdropBottom().green()) / 2; }
Glass glass() {
    static quint64 seen = ~0ull;
    static Glass now;
    if (seen == g_tokenRevision) return now;
    seen = g_tokenRevision;
    const bool light = lightTheme();
    // The light has the cast of the palette's own panel colour, brought up to full brightness. The nearly neutral text
    // colour in its place pulled coloured surfaces towards a greenish grey.
    const QColor panel = token(BG3);
    const float up = 0.92f / std::max({panel.redF(), panel.greenF(), panel.blueF(), 0.01f});
    now.light = light ? QColor(Qt::white)
                      : QColor(mix(QColor::fromRgbF(panel.redF() * up, panel.greenF() * up, panel.blueF() * up), token(FG), 0.25));
    now.top = light ? 0.74 : 0.115;
    now.bottom = light ? 0.46 : 0.045;
    now.key = 0.20;
    if (light) return now;
    const Rgb base(backdropTop()), sheen(now.light);
    while (now.top > 0.02 && !readableOn(base.under(sheen, now.top))) now.top -= 0.005;
    now.bottom = std::min(now.bottom, now.top);
    // Keys carry the page's text colour only.
    const double fg = Rgb(token(FG)).luminance();
    while (now.key > 0.06 && (fg + .05) / (base.under(sheen, now.top).under(sheen, now.key * 1.35).luminance() + .05) < 6.0) now.key -= 0.01;
    return now;
}
double readableTint(const QColor &hue, double wanted) {
    static quint64 seen = ~0ull;
    static QHash<QPair<QRgb, int>, double> known;
    if (seen != g_tokenRevision) { seen = g_tokenRevision; known.clear(); }
    const QPair<QRgb, int> key(hue.rgb(), qRound(wanted * 1000));
    if (const auto it = known.constFind(key); it != known.cend()) return *it;
    const Glass g = glass();
    const Rgb top(backdropTop()), bottom(backdropBottom()), sheen(g.light), colour(hue);
    double a = wanted;
    for (; a > 0; a -= 0.01) {
        const Rgb lit = top.under(colour, a), low = bottom.under(colour, a);
        if (readableOn(lit) && readableOn(low) && readableOn(lit.under(sheen, g.top * 0.6)) && readableOn(low.under(sheen, g.top * 0.6))) break;
    }
    return *known.insert(key, std::max(0.0, a));
}
QColor pigment(const QColor &hue) {
    if (lightTheme()) return hue;
    float h, s, l;
    hue.getHslF(&h, &s, &l);
    // As bright as the text allows under the glass, and more saturated the darker it has to be: a panel then shows
    // its colour by hue and not by brightness, which the text on it would pay for.
    const Glass g = glass();
    const Rgb sheen(g.light);
    QColor deep;
    for (float light = std::min(l, 0.42f); light > 0.04f; light -= 0.005f) {
        deep = QColor::fromHslF(std::max(0.f, h), std::min(0.54f, s), light);
        if (readableOn(Rgb(deep).under(sheen, g.top * 0.6))) break;
    }
    return deep;
}
QColor pageLight() {
    const QColor accent = token(ACCENT), surface = token(BG4);
    const auto within = [](const QColor &c, int from, int to) { return c.hslHue() >= from && c.hslHue() <= to; };
    const bool clash = !lightTheme() && within(accent, 40, 110) && (surface.hslSaturation() < 12 || !within(surface, 20, 170));
    return clash ? surface : accent;
}
const char *heading() { return FG; }

static QPalette palette() {
    QPalette p;
    auto c = [](const char *s) { return QColor(QString::fromLatin1(s)); };
    p.setColor(QPalette::Window, c(BG0));        p.setColor(QPalette::WindowText, c(FG));
    p.setColor(QPalette::Base, c(WELL));         p.setColor(QPalette::AlternateBase, c(BG1));
    p.setColor(QPalette::ToolTipBase, c(BG3));   p.setColor(QPalette::ToolTipText, c(FG));
    p.setColor(QPalette::Text, c(FG));           p.setColor(QPalette::Button, c(BG3));
    p.setColor(QPalette::ButtonText, c(FG));     p.setColor(QPalette::BrightText, c(DANGER));
    p.setColor(QPalette::Link, c(INFO));         p.setColor(QPalette::Highlight, c(ACCENT));
    p.setColor(QPalette::HighlightedText, textOnAccent()); p.setColor(QPalette::PlaceholderText, c(MUTED));
    p.setColor(QPalette::Mid, c(BORDER));        p.setColor(QPalette::Light, c(BG4));
    p.setColor(QPalette::Dark, c(BG0));          p.setColor(QPalette::Shadow, c(WELL));
    for (auto r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, r, c(MUTED));
    p.setColor(QPalette::Disabled, QPalette::Base, c(BG1));
    p.setColor(QPalette::Disabled, QPalette::Button, c(BG1));
    return p;
}

/// `a` moved towards `b` by `t` (0..1), as #rrggbb: derived surfaces that stay
/// inside each palette's own hue instead of a fixed grey.
static QString mix(const QColor &x, const QColor &y, double t) {
    auto ch = [t](int p, int q) { return int(p + (q - p) * t + 0.5); };
    return QColor(ch(x.red(), y.red()), ch(x.green(), y.green()), ch(x.blue(), y.blue())).name();
}
static QString mix(const char *a, const char *b, double t) {
    return mix(QColor(QString::fromLatin1(a)), QColor(QString::fromLatin1(b)), t);
}

namespace {
QColor kdeColor(const QVariant &value) {
    const auto rgb = value.toStringList();
    if (rgb.size() != 3 && rgb.size() != 4) return {};
    std::array<int, 4> channels{0, 0, 0, 255};
    for (qsizetype i = 0; i < rgb.size(); ++i) {
        bool ok = false;
        const int channel = rgb[i].toInt(&ok);
        if (!ok || channel < 0 || channel > 255) return {};
        channels[i] = channel;
    }
    // KDE uses transparent AccentColor to request the scheme's own accent.
    return channels[3] == 255 ? QColor(channels[0], channels[1], channels[2]) : QColor{};
}

QStringList plasmaPalette(QStringList *sources) {
    const auto configDirs = QStandardPaths::standardLocations(QStandardPaths::GenericConfigLocation);
    QStringList paths;
    for (const auto &dir : configDirs) paths << QDir(dir).filePath(QStringLiteral("kdeglobals"));
    if (!configDirs.isEmpty())
        paths.insert(1, QDir(configDirs.first()).filePath(QStringLiteral("kdedefaults/kdeglobals")));
    QVariantMap values;
    auto read = [&values](const QString &path) {
        if (!QFileInfo(path).isFile()) return;
        QSettings config(path, QSettings::IniFormat);
        for (const auto &key : config.allKeys())
            if (!values.contains(key)) values.insert(key, config.value(key));
    };
    for (const auto &path : paths) read(path);

    // QSettings exposes a file's [General] entries as top-level keys.
    auto locate = [](const QString &pattern, const QString &name) {
        if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")
            || name.contains(QLatin1Char('/'))) return QString{};
        return QStandardPaths::locate(QStandardPaths::GenericDataLocation, pattern.arg(name));
    };
    const auto schemeName = values.value(QStringLiteral("ColorScheme")).toString();
    const auto schemePattern = QStringLiteral("color-schemes/%1.colors");
    QString scheme = locate(schemePattern, schemeName);
    if (scheme.isEmpty()) {
        const auto package = values.value(QStringLiteral("KDE/LookAndFeelPackage")).toString();
        scheme = locate(QStringLiteral("plasma/look-and-feel/%1/contents/colors"), package);
    }
    if (scheme.isEmpty()) scheme = locate(schemePattern, QStringLiteral("BreezeLight"));
    if (scheme.isEmpty()) scheme = locate(schemePattern, QStringLiteral("Breeze"));
    if (!scheme.isEmpty()) { paths << scheme; read(scheme); }
    if (sources) *sources = paths;

    auto color = [&values](const char *key, const QColor &fallback = {}) {
        const QColor found = kdeColor(values.value(QString::fromLatin1(key)));
        return (found.isValid() ? found : fallback);
    };
    const QColor window = color("Colors:Window/BackgroundNormal", color("Colors:View/BackgroundNormal"));
    if (!window.isValid()) return lookupPalette(QStringLiteral("graphite"));

    const QColor text = color("Colors:Window/ForegroundNormal",
                              color("Colors:View/ForegroundNormal", contrastingTextColor(window)));
    const QColor lightOrDarkText = contrastingTextColor(window);
    const auto defaults = lookupPalette(lightOrDarkText == QColor(Qt::black)
                                           ? QStringLiteral("catppuccin-latte") : QStringLiteral("graphite"));
    const QColor accent = color("AccentColor", color("Colors:Selection/BackgroundNormal", QColor(defaults[11])));
    const QColor button = color("Colors:Button/BackgroundNormal", window);
    const QColor view = color("Colors:View/BackgroundNormal", window);
    QStringList colors{
        window.name(), mix(window, button, 0.5), button.name(),
        mix(button, text, 0.06), mix(button, text, 0.12), view.name(),
        mix(window, text, 0.22), mix(window, text, 0.12), text.name(),
        mix(text, window, 0.18), color("Colors:Window/ForegroundInactive", text).name(),
        accent.name(), accent.name(),
        color("Colors:View/ForegroundPositive", QColor(defaults[13])).name(),
        color("Colors:View/ForegroundNeutral", QColor(defaults[14])).name(),
        color("Colors:View/ForegroundNegative", QColor(defaults[15])).name(),
        defaults[16],
        color("Colors:View/ForegroundLink", QColor(defaults[17])).name(),
        color("Colors:View/ForegroundVisited", QColor(defaults[18])).name()
    };
    // A scheme can pair light and dark surfaces with different text colors.
    // Centurion shares its text tokens across surfaces, so keep them compatible.
    for (qsizetype i = 1; i <= 5; ++i)
        if (contrastRatio(lightOrDarkText, QColor(colors[i])) < 4.5) colors[i] = colors[0];
    return repairPaletteContrast(colors).value_or(defaults);
}
} // namespace

int brandInset() {
    // Same font the style sheet gives QLabel#appWordmark (family from the desktop).
    QFont f = QApplication::font();
    f.setPointSize(g_typography.points + 2);
    f.setWeight(QFont::Bold);
    return BRAND_X + BRAND_ICON + BRAND_GAP + QFontMetrics(f).horizontalAdvance(QStringLiteral("Centurion"))
           + (experimentalEnabled() ? 118 : 22);
}

// Selectors (objectName / dynamic properties) are the contract with the tabs:
// btnAccent, btnDanger, btnMini, terminal, miniSlider, box_<colour>,
// role=muted/title/value, tone=muted/dim/warn/danger, mainTabs. Only the look behind them changes here.
//
// Grammar: the window is an instrument panel. A darker bezel carries the brand
// and a recessed selector rail whose current key is lit; cards are machined
// plates (hairline edge, lighter top edge); controls sit one step above the
// card, text you type into sits in a well below it. Radii follow the hierarchy:
// panel 14, rail key / control 9, tick 4.
/// A rule with a face (see stylesheet()) also passes on its corner radius, as the red of the selection colour.
static QString withFaceCorners(QString sheet) {
    static const QRegularExpression rule(QStringLiteral("\\{[^{}]*alternate-background-color: qlinear[^{}]*\\}")),
        corner(QStringLiteral("border-radius:\\s*(\\d+)px"));
    QList<std::pair<qsizetype, QString>> marks;
    for (auto it = rule.globalMatch(sheet); it.hasNext();) {
        const auto m = it.next();
        if (const auto radius = corner.match(m.captured()); radius.hasMatch())
            marks.append({m.capturedEnd() - 1, QStringLiteral(" selection-background-color: rgb(%1, 0, 0); ").arg(radius.captured(1))});
    }
    for (auto mark = marks.crbegin(); mark != marks.crend(); ++mark) sheet.insert(mark->first, mark->second);
    return sheet;
}

static QString stylesheet() {
    const bool studio = experimentalEnabled();
    QString s = QStringLiteral(R"QSS(
QWidget { background: @BG0; color: @FG; font-size: @FONTpt; }
/* Plain layout containers (exact class QWidget, not subclasses) take their
   parent's surface instead of punching a window-coloured hole into a card. */
.QWidget { background: transparent; }
QToolTip { background: @BG2; color: @FG; border: 1px solid @BORDER; border-left: 3px solid @ACCENT; border-radius: 7px; padding: 6px 10px; }

/* ── header bezel: brand mark, then the page selector rail ── */
QTabWidget#mainTabs { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @BEZEL_TOP, stop:1 @BEZEL_BOT); }
QTabWidget#mainTabs::pane { border: none; border-top: 1px solid @BORDER;
  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @BG0, stop:0.55 @BG0, stop:1 @PAGE_BOT); top: 0; }
QTabWidget#mainTabs::tab-bar { left: @BRANDWpx; }
/* The rail: a recessed track (dark, shadowed top edge, lit bottom edge). */
QTabWidget#mainTabs > QTabBar { background: @RAIL; border: 1px solid @BORDER_SOFT; border-top-color: @RAIL_SHADE;
  border-bottom-color: @EDGE; border-radius: 13px; margin: 8px 0; }
/* One weight for every state keeps the main rail width stable when the page changes. */
QTabWidget#mainTabs > QTabBar::tab { background: @BG2; color: @FG; border: 1px solid @BORDER;
  border-bottom: 3px solid @BORDER; border-radius: 9px; padding: 5px 15px; margin: 11px 1px 11px 0; font-weight: 600; }
QTabWidget#mainTabs > QTabBar::tab:first { margin-left: 3px; }
QTabWidget#mainTabs > QTabBar::tab:last { margin-right: 3px; }
QTabWidget#mainTabs > QTabBar::tab:hover:!selected { background: @HILITE; border-color: @ACCENT_LINE; }
/* The current page: a raised key with a lit amber edge. */
QTabWidget#mainTabs > QTabBar::tab:selected { color: @ACCENT_HI;
  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @KEY_TOP, stop:1 @BG3);
  border-color: @ACCENT_LINE; border-top-color: @EDGE; border-bottom-color: @ACCENT; }
QTabWidget#mainTabs > QTabBar::tab:disabled { color: @MUTED; background: @BG1; border-color: @BORDER_SOFT; }
QTabWidget#mainTabs > QTabBar::scroller { width: 48px; }
QTabWidget#mainTabs > QTabBar QToolButton { background: @BG2; border: 1px solid @BORDER; border-radius: 7px; margin: 10px 2px; }
QTabWidget#mainTabs > QTabBar QToolButton:hover { background: @BG3; border-color: @ACCENT_LINE; }
QWidget#appMark { background: transparent; }
QLabel#appWordmark { background: transparent; color: @FG; font-size: @BRANDPTpt; font-weight: 700; }

/* ── Sub-tabs and standalone tab bars ── */
QTabWidget::pane { border: none; border-top: 1px solid @BORDER_SOFT; background: transparent; top: -1px; }
QTabBar { qproperty-drawBase: 0; background: transparent; }
QTabBar::tab { background: @BG2; color: @FG; padding: 5px 11px; margin: 2px 2px @GAP_XSpx 0;
  border: 1px solid @BORDER; border-bottom: 3px solid @BORDER; border-radius: 9px; font-weight: 600; }
QTabBar::tab:hover:!selected { background: @HILITE; border-color: @ACCENT_LINE; }
QTabBar::tab:selected { color: @FG; background: @ACCENT_TINT; border-color: @ACCENT_LINE; border-bottom-color: @ACCENT; }
QTabBar::tab:disabled { color: @MUTED; background: @BG1; border-color: @BORDER_SOFT; }
QTabBar::scroller { width: 24px; }
QTabBar QToolButton { background: @BG2; border: 1px solid @BORDER; border-radius: 5px; margin: 2px 0; }
QTabBar QToolButton:hover { background: @HILITE; border-color: @ACCENT_LINE; }

/* ── sections: a machined plate, its title set inside, top left ── */
QGroupBox { background: @PANEL_FACE;
  border: 1px solid @BORDER; border-top-color: @LIT_EDGE; border-bottom-color: @PANEL_SHADOW;
  border-radius: @RADpx; margin-top: 0; padding: 27px 6px 5px 6px; font-weight: 600; color: @FG; }
QGroupBox::title { subcontrol-origin: border; subcontrol-position: top left; left: 12px; top: 8px;
  padding: 0 0 0 8px; color: @ACCENT; background: transparent; font-size: @FONTpt; font-weight: 700;
  border-left: 3px solid @ACCENT; }
QGroupBox#box_blue::title { color: @INFO; border-left-color: @INFO; } QGroupBox#box_purple::title { color: @PURPLE; border-left-color: @PURPLE; }
QGroupBox#box_yellow::title { color: @WARN; border-left-color: @WARN; } QGroupBox#box_green::title { color: @OK; border-left-color: @OK; }
QGroupBox#box_grey::title { color: @FG_DIM; border-left-color: @MUTED; }
QGroupBox#box_red::title { color: @DANGER; border-left-color: @DANGER; }
/* A section inside a section is not another card: a divider and a heading. */
QGroupBox QGroupBox { background: transparent; border: none; border-top: 1px solid @BORDER_SOFT;
  border-radius: 0; padding: 24px 0 0 0; }
QGroupBox QGroupBox::title { left: 2px; top: 7px; color: @ACCENT_SOFT; border-left: none; padding: 0; font-size: 8pt; }

QLabel { background: transparent; }
QLabel[role="muted"] { color: @MUTED; font-size: 8pt; }
QLabel[role="title"] { color: @FG; font-size: 15pt; font-weight: 700; }
QLabel[role="value"] { color: @FG; font-weight: 600; }
QFrame#telemetryReading { background: @WELL_FACE; border: 1px solid @BORDER_SOFT;
  border-top-color: @RAIL_SHADE; border-bottom-color: @BORDER; border-radius: 6px; }
QLabel[role="telemetryValue"] { color: @FG; font-size: 11pt; font-weight: 700; }
/* Integer point sizes follow the typography preference. Keep titles quieter than readings. */
QWidget#liveTiles QLabel[role="muted"] { color: @FG_DIM; font-size: 8pt; font-weight: 500; }
QWidget#liveTiles QLabel[role="telemetryValue"] { font-size: 10pt; font-weight: 600; }
/* Text tones (setProperty("tone", …)) instead of per-widget color stylesheets: follow theme switches. */
*[tone="muted"] { color: @MUTED; }
*[tone="dim"] { color: @FG_DIM; }
*[tone="warn"] { color: @WARN; }
*[tone="danger"] { color: @DANGER; }
QFrame[frameShape="4"], QFrame[frameShape="5"] { color: @BORDER_SOFT; }

/* ── buttons: raised one step above the card (lit top edge); amber = primary ── */
QPushButton { background: @BUTTON_FACE; color: @FG;
  border: 1px solid @BORDER; border-top-color: @LIT_EDGE; border-bottom-color: @PANEL_SHADOW; border-radius: 9px;
  padding: 3px 10px; font-weight: 500; min-height: 16px; }
QPushButton:hover { background: @BUTTON_HOVER; border-color: @EDGE; border-top-color: @LIT_EDGE; }
QPushButton:pressed { background: @WELL_FACE; border-color: @BORDER; border-top-color: @PANEL_SHADOW; }
QPushButton:focus { border-color: @ACCENT_SOFT; border-bottom-color: @ACCENT; }
QPushButton:checked:enabled { background: @ACCENT_TINT; color: @ACCENT_HI; border-color: @ACCENT_SOFT; }
QPushButton#btnAccent { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @ACCENT_HI, stop:1 @ACCENT); border-color: @ACCENT_SOFT;
  border-top-color: @ACCENT_TOP; border-bottom-color: @ACCENT_DEEP; color: @ON_ACCENT; font-weight: 700; }
QPushButton#btnAccent:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @ACCENT_TOP, stop:1 @ACCENT_HI); border-color: @ACCENT_HI; }
QPushButton#btnAccent:pressed { background: @ACCENT_SOFT; border-color: @ACCENT_SOFT; }
QPushButton#btnAccent:focus { border-color: @FG; }
QPushButton#btnDanger { background: @DANGER_WASH; border-color: @DANGER_SOFT; color: @DANGER; }
QPushButton#btnDanger:hover { background: @DANGER_TINT; border-color: @DANGER; }
QPushButton#btnDanger:pressed { background: @DANGER_SOFT; color: @FG; }
QPushButton:disabled, QPushButton#btnAccent:disabled, QPushButton#btnDanger:disabled {
  background: @BUTTON_DISABLED; color: @MUTED; border-color: @BORDER_SOFT;
  border-top-color: @BORDER; border-bottom-color: @PANEL_SHADOW; }
QPushButton#btnMini { padding: 0 7px; min-height: 14px; font-size: 8pt; border-radius: 6px; }
QToolButton { background: transparent; border: 1px solid transparent; border-radius: 9px; padding: 2px; }
QToolButton:hover { background: @BG3; border-color: @BORDER; }
QToolButton#infoMark { color: @ACCENT; border: 1px solid @ACCENT_LINE; border-radius: 7px; padding: 0;
    min-width: 12px; max-width: 12px; min-height: 12px; max-height: 12px; font-size: 7pt; font-weight: 700; }
QToolButton#lockButton { background: @BUTTON_FACE; border-color: @BORDER;
  border-top-color: @LIT_EDGE; border-bottom-color: @PANEL_SHADOW; padding: 0 22px 0 8px; }
QToolButton#lockButton:hover, QToolButton#lockButton:focus { border-color: @ACCENT; }
QToolButton#lockButton::menu-button { width: 17px; border-left: 1px solid @BORDER; }
QToolButton#lockButton[collapsed="true"] { padding-left: 2px; padding-right: 12px; }
QToolButton#lockButton[collapsed="true"]::menu-button { width: 11px; border-left: none; }

/* ── inputs: recessed wells (shadowed top edge); the frame lights up only on focus ── */
QLineEdit, QSpinBox, QDoubleSpinBox, Int64SpinBox, QComboBox { background: @WELL_FACE; color: @FG; border: 1px solid @BORDER_SOFT;
  border-top-color: @RAIL_SHADE; border-bottom-color: @BORDER;
  border-radius: 9px; padding: 3px 7px; min-height: 16px; selection-background-color: @ACCENT_SOFT; selection-color: @FG; }
QLineEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover, Int64SpinBox:hover, QComboBox:hover { border-color: @BORDER; border-bottom-color: @EDGE; }
QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, Int64SpinBox:focus, QComboBox:focus, QComboBox:on { border-color: @ACCENT_SOFT; border-bottom-color: @ACCENT; }
QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, Int64SpinBox:disabled, QComboBox:disabled {
  background: @BUTTON_DISABLED; color: @MUTED; border-color: @BORDER_SOFT; }
QLineEdit:read-only { background: @BG1; }
QPlainTextEdit, QTextEdit { background: @WELL; color: @FG; border: 1px solid @BORDER_SOFT; border-top-color: @RAIL_SHADE; border-radius: 10px;
  padding: 6px 8px; selection-background-color: @ACCENT_SOFT; }
QComboBox { padding-right: 22px; }
QComboBox::drop-down { subcontrol-origin: padding; subcontrol-position: center right; border: none; width: 20px; }
QComboBox::down-arrow { image: url(:/theme/chev-down.png); width: 10px; height: 10px; }
QComboBox::down-arrow:disabled { image: url(:/theme/chev-down-off.png); }
QComboBox QAbstractItemView { background: @BG2; color: @FG; border: 1px solid @BORDER; border-radius: 10px; padding: 5px;
  selection-background-color: @ACCENT_TINT; selection-color: @FG; outline: none; }
QComboBox QAbstractItemView::item { min-height: 24px; padding: 0 8px; border-radius: 6px; }
QComboBox QAbstractItemView::item:disabled { color: @MUTED; }
QSpinBox, QDoubleSpinBox, Int64SpinBox { padding-right: 18px; }
QSpinBox::up-button, QDoubleSpinBox::up-button, Int64SpinBox::up-button { subcontrol-origin: border; subcontrol-position: top right;
  width: 17px; border: none; border-top-right-radius: 7px; background: transparent; }
QSpinBox::down-button, QDoubleSpinBox::down-button, Int64SpinBox::down-button { subcontrol-origin: border; subcontrol-position: bottom right;
  width: 17px; border: none; border-bottom-right-radius: 7px; background: transparent; }
QSpinBox::up-button:hover, QSpinBox::down-button:hover,
QDoubleSpinBox::up-button:hover, Int64SpinBox::up-button:hover, QDoubleSpinBox::down-button:hover, Int64SpinBox::down-button:hover { background: @BG3; }
QSpinBox::up-arrow, QDoubleSpinBox::up-arrow, Int64SpinBox::up-arrow { image: url(:/theme/chev-up.png); width: 8px; height: 8px; }
QSpinBox::down-arrow, QDoubleSpinBox::down-arrow, Int64SpinBox::down-arrow { image: url(:/theme/chev-down.png); width: 8px; height: 8px; }
QSpinBox::up-arrow:disabled, QSpinBox::up-arrow:off,
QDoubleSpinBox::up-arrow:disabled, Int64SpinBox::up-arrow:disabled, QDoubleSpinBox::up-arrow:off, Int64SpinBox::up-arrow:off { image: url(:/theme/chev-up-off.png); }
QSpinBox::down-arrow:disabled, QSpinBox::down-arrow:off,
QDoubleSpinBox::down-arrow:disabled, Int64SpinBox::down-arrow:disabled, QDoubleSpinBox::down-arrow:off, Int64SpinBox::down-arrow:off { image: url(:/theme/chev-down-off.png); }
QPlainTextEdit#terminal { background: @WELL; color: @FG_DIM; border: 1px solid @BORDER_SOFT; border-top-color: @RAIL_SHADE; border-radius: 10px; font-family: monospace; }

/* ── lists and tables ── */
QListView, QTreeView, QTableView { background: @WELL; color: @FG; border: 1px solid @BORDER_SOFT; border-top-color: @RAIL_SHADE; border-radius: 10px;
  padding: 4px; outline: none; alternate-background-color: @ROW_ALT; gridline-color: @BORDER_SOFT; }
QListView::item { padding: 3px 7px; border-radius: 6px; }
QListView::item:hover:!selected { background: @BG2; }
QListView::item:selected { background: @ACCENT_TINT; color: @FG; border-left: 2px solid @ACCENT; }
QTreeView::item, QTableView::item { padding: 2px 3px; }
QTreeView::item:hover:!selected, QTableView::item:hover:!selected { background: @HILITE; }
QTreeView::item:selected, QTableView::item:selected { background: @ACCENT_TINT; color: @FG; }
QHeaderView { background: transparent; border: none; }
QHeaderView::section { background: @BG1; color: @FG_DIM; border: none; border-bottom: 1px solid @BORDER;
  border-right: 1px solid @BORDER_SOFT; padding: 5px 8px; font-size: 8pt; font-weight: 700; }
QHeaderView::section:first { border-top-left-radius: 7px; }
QHeaderView::section:last { border-right: none; border-top-right-radius: 7px; }
QHeaderView::section:only-one { border-top-left-radius: 7px; border-top-right-radius: 7px; }
QHeaderView::section:hover { color: @FG; background: @BG2; }
QTableCornerButton::section { background: @BG1; border: none; }

/* ── toggles ── */
QCheckBox, QRadioButton { background: transparent; spacing: 8px; }
QCheckBox::indicator, QRadioButton::indicator { width: 15px; height: 15px; border: 1px solid @BORDER; border-top-color: @RAIL_SHADE; background: @WELL; }
QCheckBox::indicator { border-radius: 4px; } QRadioButton::indicator { border-radius: 8px; }
QCheckBox::indicator:hover, QRadioButton::indicator:hover { border-color: @ACCENT; background: @ACCENT_TINT; }
QCheckBox::indicator:checked { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @ACCENT_HI, stop:1 @ACCENT); border-color: @ACCENT_SOFT; border-top-color: @ACCENT_TOP; image: url(:/theme/check.png); }
QCheckBox::indicator:indeterminate { background: @ACCENT_SOFT; border-color: @ACCENT_SOFT; }
QAbstractItemView::indicator { width: 14px; height: 14px; margin-right: 4px; border: 1px solid @MUTED; border-radius: 4px; background: @WELL; }
QAbstractItemView::indicator:checked { background: @ACCENT; border-color: @ACCENT_SOFT; image: url(:/theme/check.png); }
QAbstractItemView::indicator:disabled { border-color: @BORDER_SOFT; }
QRadioButton::indicator:checked { border-color: @ACCENT;
  background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 @ACCENT_HI, stop:0.40 @ACCENT, stop:0.50 @WELL, stop:1 @WELL); }
QCheckBox::indicator:disabled, QRadioButton::indicator:disabled { background: transparent; border-color: @BORDER_SOFT; }
QCheckBox::indicator:checked:disabled { background: @BG4; border-color: @BG4; }
QRadioButton::indicator:checked:disabled { border-color: @BG4;
  background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 @BG4, stop:0.42 @BG4, stop:0.52 @BG1, stop:1 @BG1); }
QCheckBox:disabled, QRadioButton:disabled { color: @MUTED; }

/* ── sliders: a recessed rail, amber fill, a knob with a halo ── */
QSlider { background: transparent; }
QSlider::groove:horizontal { height: 5px; background: @WELL; border: 1px solid @BORDER_SOFT; border-top-color: @RAIL_SHADE; border-radius: 3px; margin: 0; }
QSlider::sub-page:horizontal { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 @ACCENT_SOFT, stop:1 @ACCENT_HI); border-radius: 3px; }
QSlider::handle:horizontal { background: @ACCENT_HI; border: 3px solid @ACCENT_HALO; width: 8px; height: 8px; margin: -6px 0; border-radius: 7px; }
QSlider::handle:horizontal:hover { background: @FG; border-color: @ACCENT_LINE; }
QSlider::handle:horizontal:disabled { background: @MUTED; border-color: transparent; }
QSlider::sub-page:horizontal:disabled { background: @BG4; }
QSlider#miniSlider::groove:horizontal { height: 3px; border-radius: 2px; }
QSlider#miniSlider::sub-page:horizontal { border-radius: 1px; }
QSlider#miniSlider::handle:horizontal { width: 4px; height: 4px; margin: -5px 0; border-radius: 5px; }

/* ── scrolling ── */
QScrollArea { border: none; background: transparent; }
QScrollArea > QWidget > QWidget { background: transparent; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 3px 1px; }
QScrollBar::handle:vertical { background: @BG4; border-radius: 4px; min-height: 32px; margin: 0 1px; }
QScrollBar::handle:vertical:hover, QScrollBar::handle:horizontal:hover { background: @ACCENT_SOFT; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 1px 3px; }
QScrollBar::handle:horizontal { background: @BG4; border-radius: 4px; min-width: 32px; margin: 1px 0; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

QProgressBar { background: @WELL; border: 1px solid @BORDER_SOFT; border-top-color: @RAIL_SHADE; border-radius: 6px; text-align: center; color: @FG; font-size: 8pt; font-weight: 600; min-height: 14px; }
QProgressBar::chunk { border-radius: 5px; background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 @ACCENT_SOFT, stop:1 @ACCENT_HI); }
QStatusBar { background: @BEZEL_BOT; color: @MUTED; font-size: 8pt; border-top: 1px solid @BORDER; } QStatusBar::item { border: none; }
QDialog, QMessageBox { background: @BG0; }

/* ── menus (tray) ── */
QMenu { background: @BG2; color: @FG; border: 1px solid @BORDER; border-top-color: @EDGE; border-radius: 10px; padding: 6px; }
QMenu::item { padding: 6px 26px 6px 12px; border-radius: 6px; background: transparent; }
QMenu::item:selected { background: @ACCENT_TINT; color: @ACCENT_HI; }
QMenu::right-arrow { image: url(:/theme/chev-down.png); width: 8px; height: 8px; }
QMenu::item:disabled { color: @MUTED; }
QMenu::separator { height: 1px; background: @BORDER_SOFT; margin: 5px 8px; }
QMenu::indicator { width: 12px; height: 12px; left: 6px; }
QMenu::indicator:checked { image: url(:/theme/check.png); background: @ACCENT; border-radius: 3px; }
QMenuBar { background: @BG0; } QMenuBar::item:selected { background: @BG3; }
)QSS");
    if (studio) {
        // Plain containers let the window's backdrop through; only windows have a surface of their own.
        s.replace(QStringLiteral("QWidget { background: @BG0;"), QStringLiteral("QWidget { background: transparent;"));
        s += QStringLiteral(R"QSS(
/* Experimental: three depths. The window paints a lit backdrop (shell.cpp); panels are glass standing on it;
   fields, tables and readings are wells cut into the glass. The accent marks the current page, the one
   primary action, switches that are on, and focus. Everything is centred or mirrored where it can be. */
QMainWindow, QDialog, QMessageBox { background: @BG0; }
QScrollArea { border: 0; }
/* A card that is a scroll area's own content keeps its face (the shared rule above clears plain hosts). */
QScrollArea > QWidget > QGroupBox { background: @GLASS; }
QSplitter::handle { background: transparent; }
QSplitter::handle:horizontal { width: 6px; }
QSplitter::handle:vertical { height: 6px; }
QSplitter::handle:hover { background: @ACCENT_LINE; border-radius: 2px; }
QToolButton#expDisclosure { background: transparent; color: @FG_DIM; text-align: left;
    border: 0; border-top: 1px solid @GLASS_LINE; border-radius: 0;
    font-weight: 700; font-size: 8pt; padding: 6px 4px; }
QToolButton#expDisclosure:hover { color: @FG; background: @HILITE; }

/* Top bar: brand at the left, the pages in the exact centre, state and tools at the right. */
QWidget#expShell { background: transparent; }
QFrame#expTopbar { background: @TOPBAR; border: 0; border-radius: 0px; border-bottom: 1px solid @GLASS_LINE; }
QLabel#expBrandLabel { color: @FG; font-size: 13pt; letter-spacing: 1.6px; background: transparent;@BRANDFONT }
QLabel#expBrandVersion { color: @FG_DIM; font-size: 8pt; background: transparent; }
QFrame#expNav { background: @PIT; border: 1px solid @PIT_EDGE; border-bottom-color: @GLASS_LINE; border-radius: 24px; }
QPushButton#expNavButton { color: @FG_DIM; background: transparent; border: 1px solid transparent;
    border-radius: 21px; font-weight: 500; padding: 0 10px; min-height: 40px; }
QPushButton#expNavButton:hover { background: @HILITE; color: @FG; }
QPushButton#expNavButton:pressed { background: @HILITE2; }
QPushButton#expNavButton:checked { color: @FG; background: transparent; font-weight: 600; }
/* The mark of the current page: it stands under the keys and moves to the one that is chosen. */
QFrame#expNavPill { background: @NAV_ON; border: 1px solid @ACCENT_RIM; border-top-color: @NAV_LIT; border-radius: 21px; }
QPushButton#expNavButton:disabled { color: @MUTED; }
QPushButton#expNavButton[bare="true"] { padding: 0; min-width: 40px; }
QPushButton#expNavButton[solo="true"] { padding: 0 10px; min-width: 20px; text-align: left; }
QPushButton#expRound, QToolButton#lockButton { background: transparent; border: 1px solid @RIM; border-radius: 18px;
    padding: 0; min-width: 34px; max-width: 34px; min-height: 34px; max-height: 34px; }
QPushButton#expRound:hover, QToolButton#lockButton:hover { background: @HILITE2; border-color: @EDGE; }
QPushButton#expRound:pressed, QToolButton#lockButton:pressed { background: @PIT; }
QToolButton#lockButton[unlocked="true"] { background: @ACCENT_TINT; border-color: @ACCENT_LINE; }
QToolButton#lockButton::menu-button { width: 0; border: 0; }
/* State chips: outlines, never mistaken for the page keys. */
QPushButton#expChip { background: transparent; color: @FG_DIM; border: 1px solid @RIM; border-radius: 16px;
    padding: 0 12px; min-height: 30px; font-weight: 500; }
QPushButton#expChip:hover { color: @FG; background: @HILITE2; border-color: @EDGE; }
QPushButton#expChip:pressed { background: @PIT; }
QPushButton#expChip[bare="true"] { padding: 0; min-width: 30px; max-width: 30px; }
QPushButton#expNavButton:focus, QPushButton#expRound:focus,
QToolButton#lockButton:focus, QPushButton#expChip:focus { border-color: @ACCENT; }
/* Command palette (Ctrl+K). */
QLineEdit#pinField { min-height: 68px; max-height: 68px; padding: 0; border: 0; background: transparent; }
/* A table that stands inside a card, under the chart it belongs to. */
QTableView#flatTable { background: transparent; border: 0; border-radius: 0; padding: 0; }
QTableView#flatTable::item { padding: 0; }
QTreeView#flatTree { background: transparent; border: 0; border-radius: 0; }
QDialog#expPalette { background: @BG1; border: 1px solid @BORDER; }
QLineEdit#experimentalQuickSearch { background: transparent; border: 0; border-radius: 0;
    padding: @GAP_Spx 0; font-size: 10pt; }
QLineEdit#experimentalQuickSearch:focus { background: transparent; border: 0; }
QListWidget#experimentalQuickResults { background: transparent; border: 0; border-top: 1px solid @BORDER_SOFT;
    border-radius: 0; padding: 6px; }
QListWidget#experimentalQuickResults::item { padding: 5px 10px; border: 0; border-radius: 6px; color: @FG_DIM; }
QListWidget#experimentalQuickResults::item:hover:!selected { background: @HILITE; }
QListWidget#experimentalQuickResults::item:selected { background: @ACCENT_TINT; color: @FG; }
QLabel#expPaletteHint { color: @MUTED; background: @BG0; border-top: 1px solid @BORDER_SOFT;
    padding: 6px @GAP_Lpx; font-size: 8pt; }
QTabWidget#expPageStack, QTabWidget#expPageStack::pane { border: 0; background: transparent; }
QTabWidget#expPageStack > QTabBar { max-height: 0px; }

/* Tabs: a centred pill of segments; the current one is a raised light segment. Buttons never look like this. */
QTabWidget::pane { border: 0; background: transparent; top: 0; }
QTabWidget::tab-bar { alignment: center; }
QTabBar { background: @PIT; border: 1px solid @PIT_EDGE; border-bottom-color: @GLASS_LINE; border-radius: @PILL_Rpx;
    font-weight: 600; } /* one weight for every state: a tab that turns bold is wider than the bar was sized for */
QTabBar::tab { background: transparent; color: @FG_DIM; border: 1px solid transparent; border-radius: @SEG_Rpx;
    padding: 0 16px; min-height: @SEG_Hpx; margin: 3px 1px; }
QTabBar[dense="true"]::tab { padding: 0 12px; }
QTabBar::tab:first { margin-left: 4px; }
QTabBar::tab:last { margin-right: 4px; }
QTabBar::tab:only-one { margin: 3px 4px; }
QTabBar::tab:hover:!selected { background: @HILITE; color: @FG; border-color: transparent; }
QTabBar::tab:selected { background: @SEG_ON; border-color: @SEG_RIM; border-top-color: @GLASS_LIT; color: @FG; }
QTabBar::tab:disabled { background: transparent; border-color: transparent; color: @MUTED; }
QTabBar::scroller { width: 44px; }
QTabBar QToolButton { background: @KEY; border: 1px solid @RIM; border-radius: 9px; margin: 5px 1px; }

/* Panels: glass. The title stands in the middle; a nested section is a rule and a small heading. */
QGroupBox { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP;
    border-radius: @PANEL_Rpx; margin-top: 0; padding: @HEAD_PADpx @GAP_Mpx @GAP_Mpx @GAP_Mpx; color: @FG; font-weight: 600; }
QGroupBox[title=""], QGroupBox[bare="true"] { padding-top: @GAP_Mpx; }
QGroupBox::title { subcontrol-origin: border; subcontrol-position: top center;
    top: @TITLE_TOPpx; left: 0; color: transparent; border: 0; padding: 0; background: transparent; }
/* A card's title is painted by CardTitle: style sheets cannot give it a font of its own. */
QGroupBox[checkable="true"]::title { color: @FG; }
QGroupBox#box_red::title, QGroupBox#box_yellow::title, QGroupBox#box_green::title, QGroupBox#box_blue::title,
QGroupBox#box_purple::title, QGroupBox#box_grey::title { color: transparent; border: 0; }
QGroupBox QGroupBox { background: @NO_FACE; border: 0; border-top: 1px solid @GLASS_LINE;
    border-radius: 0; padding: @SUB_HEADpx 0 0 0; }
QGroupBox QGroupBox::title { subcontrol-position: top left; left: 0; top: 6px; color: @FG; padding: 0; }
QGroupBox QGroupBox[titleGlyph="true"]::title { padding-left: 24px; }
QGroupBox[tint="cpu"], QFrame[tint="cpu"] { background: @TINT_CPU; }
QGroupBox[tint="gpu"], QFrame[tint="gpu"] { background: @TINT_GPU; }
QGroupBox[tint="accent"], QFrame[tint="accent"] { background: @TINT_ACCENT; }
QGroupBox[tint="purple"], QFrame[tint="purple"] { background: @TINT_PURPLE; }
QGroupBox[tint="warn"], QFrame[tint="warn"] { background: @TINT_WARN; }
QFrame#well { background: @PIT; border: 1px solid @PIT_EDGE; border-bottom-color: @GLASS_LINE; border-radius: 14px; }
/* The bar under a page: danger left, the one primary action in the middle, the rest right (shell.h: ActionBar). */
QFrame#actionBar { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT;
    border-bottom-color: @GLASS_DROP; border-radius: 28px; }
QFrame#actionBar QPushButton#btnAccent { min-height: 34px; padding: 1px 30px; border-radius: 19px; font-size: 11pt;@DISPLAYFONT }

QLabel[role="title"] { color: @FG; font-size: 13pt; font-weight: 600;@DISPLAYFONT }
QFrame#telemetryReading { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT;
    border-bottom-color: @GLASS_DROP; border-radius: 18px; }
QLabel[role="telemetryValue"] { font-size: 14pt; font-weight: 600;@DISPLAYFONT }
QWidget#liveTiles QLabel[role="muted"] { color: @FG_DIM; }
QWidget#liveTiles QLabel[role="telemetryValue"] { font-size: 12pt; font-weight: 600; }
QLabel[role="telemetryValue"][grown="true"] { font-size: 17pt; }
QLabel[role="muted"] { color: @MUTED; font-size: 8pt; }
QLabel[role="tileValue"] { color: @FG; font-size: 16pt; font-weight: 600;@DISPLAYFONT }
QWidget#liveTiles QLabel[role="tileValue"] { font-size: 16pt; }
QFrame#healthCard, QFrame#healthEmblem, QFrame#healthRail { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP; border-radius: @PANEL_Rpx; }
QFrame#healthCatalogSection, QFrame#healthCatalogTool, QFrame#healthFeaturedTool, QFrame#diagCard { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP; border-radius: 14px; }
QFrame#healthCatalogTool:hover, QFrame#healthCatalogTool:focus, QFrame#healthFeaturedTool:hover, QFrame#healthFeaturedTool:focus { border-color: @EDGE; }
QFrame#healthCatalogSection QLabel, QFrame#diagCard QLabel { background: transparent; border: 0; }
QToolButton#allTools { background: @KEY; color: @FG; border: 1px solid @RIM; border-top-color: @KEY_LIT; border-radius: 10px; padding: 5px 12px 5px 8px; }
QToolButton#allTools:hover { background: @KEY_HOT; border-color: @EDGE; }
QFrame#healthCard[tint="cpu"] { background: @TINT_CPU; }
QFrame#healthCard[tint="gpu"], QFrame#healthEmblem[tint="gpu"] { background: @TINT_GPU; }
QFrame#healthCard[tint="purple"] { background: @TINT_PURPLE; }
QFrame#healthCard[tint="accent"] { background: @TINT_ACCENT; }
QFrame#healthCard[tint="warn"], QFrame#healthEmblem[tint="warn"] { background: @TINT_WARN; }
QFrame#healthCard[tint="danger"], QFrame#healthEmblem[tint="danger"] { background: @TINT_DANGER; }
QFrame#healthCard[alert="watch"] { border: 1px solid @WARN; }
QFrame#healthCard[alert="problem"] { border: 1px solid @DANGER; }
QFrame#tunePanel { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP; border-radius: @PANEL_Rpx; }
QFrame#tuneBand { background: @TINT_BAND; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP; border-radius: @PANEL_Rpx; }
QFrame#tuneBand[tint="danger"] { background: @TINT_BAND_BAD; }
QPushButton#conflictKey[alert="true"] { color: @WARN; border-color: @WARN; }
QPushButton#groupKey { background: transparent; border: 1px solid transparent; border-radius: 13px; padding: 0; min-height: 42px; }
QPushButton#groupKey:hover { background: @HILITE; }
QPushButton#groupKey:checked { background: @NAV_ON; border-color: @EDGE; }
QPushButton#groupKey:focus { border-color: @ACCENT; }
QFrame#tuneRow { background: transparent; border: 0; border-bottom: 1px solid @HILITE; }
QFrame#tuneRow[on="true"] { background: @ACCENT_TINT2; border: 0; border-radius: 11px; }
QFrame#tunePopup { background: @BG1; border: 1px solid @EDGE; border-radius: @PANEL_Rpx; }
QFrame#sideRule { background: @HILITE2; border: 0; margin: 8px 10px; }
QPushButton#knobUndo { padding: 0; min-height: 0; }
QFrame#actionBar[trial="true"] { border-color: @WARN; }
QComboBox[staged="true"], Int64SpinBox[staged="true"] { border-color: @ACCENT; }
QScrollBar[idle="true"]::handle:vertical { background: transparent; }
QPushButton#scanCell { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP; border-radius: 16px; min-height: 42px; padding: 0; }
QPushButton#scanCell:hover { background: @HILITE2; alternate-background-color: transparent; }
QPushButton#scanCell:focus { border-color: @ACCENT; }
QPushButton#scanCell:checked { background: @TINT_PURPLE; border-color: @PURPLE; }
QFrame#healthFact { border: 0; border-top: 1px solid @HILITE; background: transparent; }
QLabel#healthPill { border-radius: 8px; padding: 2px 11px; font-size: 8pt; font-weight: 600; color: @FG_DIM; background: @HILITE2; }
QLabel#healthPill[state="fine"] { color: @OK; background: @PILL_OK; }
QLabel#healthPill[state="watch"] { color: @WARN; background: @PILL_WARN; }
QLabel#healthPill[state="problem"] { color: @DANGER; background: @PILL_DANGER; }
QPushButton#btnAccent[pill="true"] { min-height: 34px; padding: 1px 30px; border-radius: 19px; font-size: 11pt;@DISPLAYFONT }
QLabel[role="dialValue"] { color: @FG; font-size: 30pt; font-weight: 600;@DISPLAYFONT }
QLabel[role="wingValue"] { color: @FG; font-size: 16pt; font-weight: 600;@DISPLAYFONT }
QLabel[role="wingValue"][domain="cpu"] { color: @INFO; }
QLabel[role="wingValue"][domain="gpu"] { color: @OK; }
QLabel[role="wingValue"][brand="ryzen"] { color: @RYZEN; }
QLabel[role="hero"] { color: @FG; font-size: 17pt; font-weight: 600;@DISPLAYFONT }
QLabel[role="rowValue"] { color: @FG; font-weight: 700; }
QLabel[role="sensorName"] { color: @FG_DIM; font-size: 9pt; }
QLabel[role="sensorValue"] { color: @FG; font-size: 10pt; font-weight: 600; }
QLabel[role="sensorDetail"] { color: @FG_DIM; font-size: 8pt; }
QLabel[role="sensorDetail"][grown="true"] { font-size: 9pt; }
QLabel[role="cardTitle"] { color: @FG; font-size: 11pt; font-weight: 600;@DISPLAYFONT }
QLabel[role="factValue"] { color: @FG; font-size: 8pt; font-weight: 600; }
QLabel[role="groupTitle"] { color: @FG; font-weight: 600; }
QLabel[role="heading"] { color: @FG; font-weight: 700; }
QGroupBox#homeTiles { background: @NO_FACE; border: 0; padding: 0; }
QGroupBox QFrame#trialBar, QFrame#actionBar QFrame#trialBar { background: @NO_FACE; border: 0; }
QFrame#ccdCard { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP;
    border-radius: @PANEL_Rpx; }
QFrame#ccdCard[tint="cpu"] { background: @TINT_CPU; }
QFrame#ccdCard[tint="purple"] { background: @TINT_PURPLE; }
QLineEdit#dialField { background: transparent; border: 0; padding: 0; color: @FG; font-size: 19pt; font-weight: 600;@DISPLAYFONT }
QLineEdit#dialField:focus, QLineEdit#dialField:disabled { background: transparent; border: 0; }
QLineEdit#stepField { padding: 1px 20px; font-size: 10pt; font-weight: 600; min-height: 22px;@DISPLAYFONT }
QLineEdit#stepField[grown="true"] { font-size: 12pt; }
/* Two or three choices in one rail, the same look as the tabs. */
QFrame#segmentRail { background: @PIT; border: 1px solid @PIT_EDGE; border-bottom-color: @GLASS_LINE; border-radius: 17px; }
QRadioButton#segment { color: @FG_DIM; border: 1px solid transparent; border-radius: 13px; padding: 0 14px; spacing: 0;
    min-height: 24px; max-height: 24px; }
QRadioButton#segment::indicator { width: 0; height: 0; border: 0; background: transparent; }
QRadioButton#segment:hover { color: @FG; background: @HILITE; }
QRadioButton#segment:checked { background: @SEG_ON; color: @FG; border-color: @SEG_RIM; border-top-color: @GLASS_LIT; font-weight: 600; }
QRadioButton#segment:focus { border-color: @ACCENT; }
QRadioButton#segment:disabled { color: @MUTED; }
QProgressBar#meterBar { background: @PIT; border: 0; border-radius: 3px; min-height: 6px; max-height: 6px; }
QProgressBar#meterBar::chunk { background: @ACCENT; border-radius: 3px; }

/* Controls: one height on every row (buttons, line edits, combos, spin boxes). */
QPushButton { background: @KEY; color: @FG; border: 1px solid @RIM; border-top-color: @KEY_LIT; border-bottom-color: @GLASS_DROP;
    border-radius: 10px; padding: 3px 12px; min-height: @CTRL_MINpx; font-weight: 500; }
QPushButton:hover { background: @KEY_HOT; border-color: @EDGE; border-top-color: @KEY_LIT; }
QPushButton:pressed { background: @PIT; border-color: @PIT_EDGE; }
QPushButton:focus { border-color: @ACCENT; }
QPushButton:disabled { background: transparent; border-color: @RIM; color: @MUTED; }
QPushButton:checked:enabled { background: @SEG_ON; border-color: @ACCENT_SOFT; color: @FG; }
QPushButton::menu-indicator { image: url(:/theme/chev-down.png); subcontrol-origin: content;
    subcontrol-position: center right; width: 14px; height: 8px; image-position: right; }
QPushButton#btnAccent { background: @ACCENT_FACE; color: @ON_ACCENT; font-weight: 600; border: 1px solid @ACCENT;
    border-top-color: @ACCENT_TOP; border-bottom-color: @ACCENT_DEEP; }
QPushButton#btnAccent:hover { background: @ACCENT_HI; border-color: @ACCENT_HI; }
QPushButton#btnAccent:pressed { background: @ACCENT; border-color: @ACCENT_DEEP; }
QPushButton#btnAccent:focus { border-color: @FG; }
/* Destructive: an outline in the danger colour, filled only while pointed at. */
QPushButton#btnDanger { color: @DANGER; border-color: @DANGER_SOFT; background: @DANGER_WASH; }
QPushButton#btnDanger:hover { background: @DANGER_TINT; border-color: @DANGER; }
QPushButton#btnDanger:pressed { background: @DANGER_TINT; }
QPushButton#btnAccent:disabled, QPushButton#btnDanger:disabled {
    background: transparent; color: @MUTED; border-color: @RIM; }
QPushButton#btnMini { font-size: 8pt; padding: 1px 8px; min-height: 18px; border-radius: 8px; }
QToolButton:hover { background: @HILITE; border-color: @RIM; }
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, Int64SpinBox {
    background: @PIT; border: 1px solid @RIM; border-top-color: @PIT_EDGE; border-radius: 10px;
    padding: 3px 10px; min-height: @CTRL_MINpx; }
QComboBox { padding-right: 22px; }
QSpinBox, QDoubleSpinBox, Int64SpinBox { padding-right: 18px; }
QLineEdit:hover, QComboBox:hover, QSpinBox:hover, QDoubleSpinBox:hover, Int64SpinBox:hover {
    border-color: @EDGE; }
QLineEdit:focus, QComboBox:focus, QComboBox:on, QSpinBox:focus, QDoubleSpinBox:focus, Int64SpinBox:focus {
    border-color: @ACCENT; background: @FOCUS_WELL; }
QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, Int64SpinBox:disabled {
    background: transparent; border-color: @RIM; }
QLineEdit:read-only { background: transparent; }
/* A check box is a switch. The knob is a picture, the track takes the palette. */
QCheckBox { spacing: 9px; }
QCheckBox::indicator { width: 32px; height: 18px; border: 1px solid @RIM; border-top-color: @PIT_EDGE; border-radius: 10px;
    background: @TRACK_IDLE; image: url(:/theme/knob-off.png); }
QCheckBox::indicator:hover { border-color: @ACCENT; background: @TRACK_IDLE; }
QCheckBox::indicator:checked { background: @TRACK_ON; border-color: @ACCENT_SOFT; border-top-color: @ACCENT_SOFT; image: url(:/theme/knob-on.png); }
QCheckBox::indicator:indeterminate { background: @ACCENT_TINT; border-color: @ACCENT_SOFT; image: url(:/theme/knob-mid.png); }
QCheckBox::indicator:disabled { background: @HILITE; border-color: @RIM; image: url(:/theme/knob-off-dim.png); }
QCheckBox::indicator:checked:disabled { background: @TRACK_OFF; border-color: @RIM; image: url(:/theme/knob-on-dim.png); }
/* Boxes inside lists, tables and trees: without this an empty one is black on black. */
QAbstractItemView::indicator { width: 14px; height: 14px; margin-right: 4px; border: 1px solid @MUTED; border-radius: 4px; background: @WELL; }
QAbstractItemView::indicator:checked { background: @ACCENT; border-color: @ACCENT_SOFT; image: url(:/theme/check.png); }
QAbstractItemView::indicator:disabled { border-color: @RIM; }
QRadioButton::indicator { border: 1px solid @BORDER; }
QRadioButton::indicator:hover { border-color: @ACCENT; background: @WELL; }
QRadioButton::indicator:checked { border-color: @ACCENT;
    background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 @ACCENT, stop:0.45 @ACCENT, stop:0.5 @WELL, stop:1 @WELL); }
QRadioButton::indicator:disabled { border-color: @RIM; }
/* Sliders: a cut rail, a lit fill, a white knob ringed in the accent.
   Groove height + two margins = the knob's outer size, so the knob is a circle. */
QSlider::groove:horizontal { background: @PIT; border: 0; height: 8px; border-radius: 4px; }
QSlider::sub-page:horizontal { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 @ACCENT_LINE, stop:1 @ACCENT); border-radius: 4px; }
QSlider::handle:horizontal { background: @KNOB; border: 3px solid @ACCENT; width: 10px; height: 10px;
    margin: -4px 0; border-radius: 8px; }
QSlider::handle:horizontal:hover { background: @ACCENT_HI; border-color: @ACCENT_HI; }
QSlider::handle:horizontal:disabled { background: @BG2; border-color: @MUTED; }
QSlider::sub-page:horizontal:disabled { background: @BORDER; }
QSlider#miniSlider::groove:horizontal { height: 4px; border-radius: 2px; }
QSlider#miniSlider::sub-page:horizontal { border-radius: 2px; }
QSlider#miniSlider::handle:horizontal { border-width: 2px; width: 6px; height: 6px; margin: -3px 0; border-radius: 5px; }
/* Firmware: one row per limit. The processor side wears the accent, the graphics side purple; the number is
   the brightest thing in its row. */
QPushButton#expRound[arrow="true"] { font-size: 16pt; padding: 0 0 3px 0; }
QLineEdit#pillSearch { border-radius: 15px; min-height: 30px; padding: 0 14px; }
QLabel#emptyPage { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-radius: 20px; padding: 40px; font-size: 11pt; }
QLabel#countBadge { background: @ACCENT; color: @ON_ACCENT; font-weight: 700; min-width: 22px; min-height: 22px; border-radius: 11px; }

QFrame#limitRow { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT; border-bottom-color: @GLASS_DROP; border-radius: 18px; }
QFrame#limitRow[dirty="true"] { border-color: @ACCENT_SOFT; background: @ACCENT_TINT2; alternate-background-color: transparent; }
QFrame#limitRow[info="true"] { background: @NO_FACE; border: 1px dashed @RIM; }
QLabel[role="limitName"], QLabel[role="limitHead"] { font-weight: 600; font-size: 9pt; }
QLabel[role="limitHead"] { font-size: 11pt;@DISPLAYFONT }
QLabel[role="limitDelta"] { font-size: 8pt; }
QLabel[domain="cpu"] { color: @CPU_TEXT; }
QLabel[domain="gpu"] { color: @GPU_TEXT; }
QLabel[domain="cpu"]:disabled, QLabel[domain="gpu"]:disabled { color: @MUTED; }
QLabel#limitTag { color: @GPU_TEXT; border: 1px solid @GPU_LINE; border-radius: 4px; padding: 0 4px; font-size: 7pt; font-weight: 600; }
QLabel#limitTag:disabled { color: @MUTED; border-color: @BORDER; }
QSpinBox#limitValue { font-size: 11pt; font-weight: 600;@DISPLAYFONT }
QPushButton#limitKey { padding: 3px 0; }
QFrame#limitRow QPushButton#limitApply { color: @FG_DIM; }
QFrame#limitRow QPushButton#limitApply:hover { color: @FG; }
QFrame#limitRow QPushButton#limitApply:disabled { color: @MUTED; }
QFrame#limitRow[dirty="true"] QPushButton#limitApply:enabled { background: @ACCENT_TINT; color: @FG; font-weight: 600; border-color: @ACCENT; }
QFrame#limitRow[dirty="true"] QPushButton#limitApply:enabled:hover { background: @ACCENT_LINE; }
QSlider#limitRail::sub-page:horizontal { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 @CPU_DEEP, stop:1 @ACCENT); }
QSlider#limitRail[domain="gpu"]::sub-page:horizontal { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 @GPU_DEEP, stop:1 @PURPLE); }
QSlider#limitRail[domain="gpu"]::handle:horizontal { border-color: @PURPLE; }
QSlider#limitRail::sub-page:horizontal:disabled, QSlider#limitRail[domain="gpu"]::sub-page:horizontal:disabled { background: @BORDER; }
QSlider#limitRail[domain="gpu"]::handle:horizontal:disabled { border-color: @MUTED; }
QProgressBar { background: @PIT; border: 1px solid @RIM; border-radius: 8px; }
QProgressBar::chunk { background: @ACCENT_FACE; border-radius: 7px; }
QPlainTextEdit, QTextEdit, QListView, QTreeView, QTableView {
    background: @PIT; border: 1px solid @PIT_EDGE; border-bottom-color: @GLASS_LINE; border-radius: 14px;
    alternate-background-color: @HILITE; gridline-color: @GLASS_LINE; }
QPlainTextEdit#terminal { background: @PIT; border: 1px solid @PIT_EDGE; border-radius: 14px; }
QComboBox QAbstractItemView { background: @BG2; border-radius: 10px; }
QFrame#expInlineDivider { background: @GLASS_LINE; border: 0; max-height: 1px; }
QFrame[frameShape="4"], QFrame[frameShape="5"] { color: @GLASS_LINE; }

QHeaderView::section { background: @HILITE; border: 0; border-bottom: 1px solid @GLASS_LINE;
    color: @FG_DIM; font-weight: 600; font-size: 8pt; padding: 5px @GAP_Spx; }
QHeaderView::section:hover { background: @HILITE2; }
QTableCornerButton::section { background: transparent; }
QListView::item:hover:!selected { background: @HILITE; }
QTreeView::item:hover:!selected, QTableView::item:hover:!selected { background: @HILITE; }
QTreeView::item:selected { border-radius: 4px; }
QListView::item:selected { border-left: 0; border-radius: 6px; }

/* Home: dials, tiles and the device cards. */
QGroupBox#homePlain { background: @NO_FACE; border: 0; padding: 0; }
QPushButton#segmentKey { background: transparent; color: @FG_DIM; border: 1px solid transparent; border-radius: 13px; padding: 0 14px; min-height: 26px; font-weight: 500; }
QPushButton#segmentKey:hover { color: @FG; background: @HILITE; }
QPushButton#segmentKey:pressed { background: @SEG_ON; color: @FG; }
QPushButton#segmentKey:checked { background: @SEG_ON; color: @FG; border-color: @SEG_RIM; border-top-color: @GLASS_LIT; font-weight: 600; }
QPushButton#segmentKey:focus { border-color: @ACCENT; }
QPushButton#segmentKey:disabled { color: @MUTED; }
QStackedWidget#tuneSlots QPushButton#segmentKey { padding: 0 9px; }
QPushButton#segmentKey:checked:disabled { background: transparent; border-color: @RIM; }
QToolButton#paintSwatch { background: @PIT; border: 1px solid @RIM; border-radius: 15px; padding: 0; }
QToolButton#paintSwatch:hover, QToolButton#paintSwatch:focus { border-color: @ACCENT; }
QToolButton#effectTile, QPushButton[tile="true"] { background: @WELL_FACE; color: @FG_DIM; border: 1px solid @BORDER_SOFT; border-radius: 13px; padding: 4px 6px; font-weight: 500; }
QToolButton#effectTile:hover, QPushButton[tile="true"]:hover { color: @FG; border-color: @RIM; }
QToolButton#effectTile:checked, QPushButton[tile="true"]:checked { background: @SEG_ON; color: @FG; border: 1px solid @ACCENT; font-weight: 600; }
QToolButton#effectTile:focus, QPushButton[tile="true"]:focus { border-color: @ACCENT; }
QToolButton#effectTile:disabled, QPushButton[tile="true"]:disabled { color: @MUTED; }
QToolButton#liveLetters, QToolButton#liveWasd, QToolButton#rrBackground, QToolButton[key="true"] { background: @KEY; color: @FG; border: 1px solid @RIM; border-top-color: @KEY_LIT; border-radius: 10px; padding: 5px 11px; }
QToolButton#rrBackground { padding: 3px 20px 3px 6px; }
QToolButton[key="true"]:hover, QToolButton#liveLetters:hover, QToolButton#liveWasd:hover, QToolButton#rrBackground:hover { border-color: @ACCENT; }
QToolButton[key="true"]:disabled, QToolButton#liveLetters:disabled, QToolButton#liveWasd:disabled, QToolButton#rrBackground:disabled { color: @MUTED; background: transparent; }
QToolButton#rrBackground::menu-button { background: transparent; border: 0; width: 17px; }
QListWidget#effectList { background: transparent; border: 0; outline: 0; padding: 0; }
QListWidget#effectList::item { background: @WELL_FACE; border: 1px solid @BORDER_SOFT; border-radius: 14px; padding: 8px 10px; margin: 0 0 7px 0; color: @FG_DIM; }
QListWidget#effectList::item:hover { border-color: @RIM; color: @FG; }
QListWidget#effectList::item:selected { background: @SEG_ON; border-color: @SEG_RIM; border-top-color: @GLASS_LIT; color: @FG; }
QCheckBox#segment { background: @PIT; color: @FG_DIM; border: 1px solid @PIT_EDGE; border-radius: 12px; padding: 0 10px; spacing: 0;
    min-height: 22px; max-height: 22px; }
QCheckBox#segment::indicator { width: 0; height: 0; border: 0; image: none; background: transparent; }
QCheckBox#segment:hover { color: @FG; border-color: @RIM; }
QCheckBox#segment:checked { background: @SEG_ON; color: @FG; border-color: @SEG_RIM; border-top-color: @GLASS_LIT; font-weight: 600; }
QCheckBox#segment:disabled { color: @MUTED; }
QCheckBox#segment:focus { border-color: @ACCENT; }
QLineEdit#fanTarget, QPushButton#fanSet { min-height: 20px; max-height: 20px; padding: 0 6px; }
QFrame[homeCard="true"] { background: @GLASS; border: 1px solid @RIM; border-top-color: @GLASS_LIT;
    border-bottom-color: @GLASS_DROP; border-radius: @PANEL_Rpx; }
QFrame[homeCard="true"][tint="cpu"] { background: @TINT_CPU; }
QFrame[homeCard="true"][tint="gpu"] { background: @TINT_GPU; }
QFrame[homeCard="true"][tint="accent"] { background: @TINT_ACCENT; }

/* Page lists inside a tab (Health): the current page wears the same light as a top bar key. */
QTreeWidget#healthNav { background: transparent; border: 0; padding: 0; }
QLineEdit[pill="true"] { border-radius: 14px; padding: 4px 11px; }
QLineEdit#optimizeSettingSearch { border-radius: 16px; margin: 0; padding: 4px 14px; }
QPushButton#tuneSlot { border-radius: 17px; padding: 0 14px; min-height: 0; }
QTreeWidget#healthNav::item { border-radius: 10px; margin: 1px 0; }
QTreeWidget#healthNav::item:hover:!selected { background: @HILITE; color: @FG; }
QTreeWidget#healthNav::item:selected { color: @FG; background: @NAV_ON; }

/* Menus and the tooltip: one surface and a hairline. */
QMenu { background: @BG1; border: 1px solid @BORDER; border-radius: 12px; padding: @GAP_XSpx; }
QMenu::item { padding: 5px 24px 5px 10px; margin: 0 3px; border-radius: 6px; }
QMenu::item:selected { background: @ACCENT_TINT; color: @FG; }
QMenu::right-arrow { image: url(:/theme/chev-right.png); width: 10px; height: 10px; }
/* Quick Settings and the menu of the tray icon: a card of its own over other windows, so its ground is not see-through. */
QFrame#trayCard { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @BG2, stop:1 @BG0); border: 1px solid @RIM;
    border-top-color: @GLASS_LIT; border-radius: @PANEL_Rpx; }
QFrame#trayRule { background: @BORDER_SOFT; border: 0; }
QToolTip { background: @BG2; color: @FG; border: 1px solid @BORDER; border-radius: 9px; padding: 5px @GAP_Spx; }
/* Scrollbars: slim, out of the way until hovered. */
QScrollBar:vertical { width: 9px; margin: @GAP_XSpx 2px @GAP_XSpx 0; }
QScrollBar:horizontal { height: 9px; margin: 0 @GAP_XSpx 2px @GAP_XSpx; }
QScrollBar::handle:vertical, QScrollBar::handle:horizontal { background: @BORDER; border-radius: 3px; margin: 0; }
QScrollBar::handle:vertical:hover, QScrollBar::handle:horizontal:hover { background: @EDGE; }
QStatusBar { background: @BG0; border-top: 1px solid @BORDER_SOFT; }
)QSS");
    }
    const QColor accent(QString::fromLatin1(ACCENT));
    // Dark foreground on pale accent, white foreground on deep accent.
    const QString onAccent = textOnAccent().name();
    const bool isLight = lightTheme();
    const QColor well(QString::fromLatin1(WELL));
    const QColor foreground(QString::fromLatin1(FG));
    const QColor panel(studio ? (isLight ? mix(BG0, WELL, 0.55) : mix(BG1, BG2, 0.30))
                              : QString::fromLatin1(BG1));
    const QColor button(mix(BG2, BG3, isLight ? 0.12 : 0.48));
    const auto gradient = [](const QString &top, const QString &bottom) {
        return QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 %1, stop:1 %2)").arg(top, bottom);
    };
    const QColor highlight = isLight ? well : foreground;
    // Longest names first so @BG doesn't eat @BG0 etc.
    // Experimental card head: the title 6 px below the edge, content one GAP_S below the title.
    // Measured from the scaled section font, so a larger typography preference keeps the gap.
    const auto lineHeight = [](int pt, bool bold) {
        QFont f = QApplication::font();
        f.setPointSizeF(qMax(6.0, pt * double(g_typography.points) / FONT_PT));
        f.setBold(bold);
        return QFontMetrics(f).height();
    };
    const int titleTop = GAP_M;
    const Glass g = glass();
    const auto wash = [](const QColor &c, double a) { return rgba(c.name().toLatin1().constData(), a); };
    const auto lit = [&](double top, double bottom) { return gradient(wash(g.light, top), wash(g.light, bottom)); };
    // A panel's face is not painted by Qt, which rounds the gradient into visible steps: the rule names it as the
    // alternate background, a colour no panel uses otherwise, and PanelFaces lays it down under the widget.
    const auto face = [&](const QString &top, const QString &bottom) {
        return QStringLiteral("transparent; alternate-background-color: ") + gradient(top, bottom);
    };
    const auto glassFace = [&](double top, double bottom) { return face(wash(g.light, top), wash(g.light, bottom)); };
    // A panel in the hue of what it shows, fading into plain glass. Green, amber and cyan stay with the marks and values:
    // as the colour of a whole panel they gave every palette the same greenish or yellowish cast.
    const auto tint = [&](const QColor &hue, double part = 1) {
        const QColor ink = pigment(hue);
        const double a = part * readableTint(ink, isLight ? 0.24 : 0.58);
        const auto stack = [&](double under, double over) {  // glass over tint, as one colour
            const double all = 1 - (1 - under) * (1 - over);
            return wash(all > 0 ? QColor(mix(ink, g.light, over / all)) : g.light, all);
        };
        return face(stack(a, g.top * 0.6), stack(a * 0.30, g.bottom));
    };
    const int segment = CONTROL_H - 4;
    const QString display = displayFamily().isEmpty() ? QString() : QStringLiteral(" font-family: \"%1\";").arg(displayFamily());
    const QString brand = brandFamily().isEmpty() ? QStringLiteral(" font-weight: 700;") : QStringLiteral(" font-family: \"%1\";").arg(brandFamily());
    const std::pair<const char *, QString> toks[] = {
        {"@DISPLAYFONT", display}, {"@BRANDFONT", brand},
        {"@HEAD_PAD", QString::number(titleTop + lineHeight(SECTION_PT + 1, true) + GAP_S)},
        {"@SUB_HEAD", QString::number(6 + lineHeight(BODY_PT, true) + GAP_S)},
        {"@TITLE_TOP", QString::number(titleTop)},
        // Glass, wells and keys: light laid over whatever is behind, as strong as the palette's text allows.
        {"@GLASS_LIT", wash(g.light, isLight ? 1.0 : 0.30)}, {"@GLASS_LINE", isLight ? rgba(BORDER, 0.55) : wash(g.light, 0.13)},
        {"@GLASS_DROP", isLight ? rgba(BORDER, 0.95) : QStringLiteral("rgba(0, 0, 0, 0.38)")}, {"@GLASS", glassFace(g.top, g.bottom)}, {"@NO_FACE", QStringLiteral("transparent; alternate-background-color: transparent")},
        {"@TINT_BAND_BAD", tint(token(DANGER), 0.55)}, {"@TINT_BAND", tint(pageLight(), 0.55)}, {"@TINT_CPU", tint(pageLight())}, {"@TINT_GPU", tint(pageLight())}, {"@TINT_ACCENT", tint(pageLight())}, {"@TINT_PURPLE", tint(token(PURPLE))}, {"@TINT_WARN", tint(pageLight())}, {"@TINT_DANGER", tint(token(DANGER))},
        {"@PILL_OK", rgba(OK, 0.16)}, {"@PILL_WARN", rgba(WARN, 0.16)}, {"@PILL_DANGER", rgba(DANGER, 0.16)},
        {"@TOPBAR", glassFace(g.top * 0.55, g.bottom * 0.35)},
        {"@PIT_EDGE", isLight ? rgba(BORDER, 0.9) : QStringLiteral("rgba(0, 0, 0, 0.42)")},
        {"@PIT", isLight ? rgba(WELL, 0.72) : QStringLiteral("rgba(0, 0, 0, 0.32)")},
        {"@RIM", isLight ? rgba(BORDER, 0.75) : wash(g.light, 0.15)},
        {"@KEY_TOP", mix(BG3, BG4, 0.45)}, {"@KEY_LIT", wash(g.light, isLight ? 1.0 : 0.34)}, {"@KEY_HOT", lit(isLight ? 1.0 : g.key * 1.35, isLight ? 0.85 : g.key * 0.75)},
        {"@KEY", lit(isLight ? 0.95 : g.key, isLight ? 0.55 : g.key * 0.45)},
        {"@SEG_ON", isLight ? gradient(QStringLiteral("#ffffff"), rgba(BG0, 0.9)) : lit(g.key * 1.3, g.key * 0.6)},
        {"@SEG_RIM", isLight ? rgba(BORDER, 0.9) : wash(g.light, 0.20)}, {"@SEG_H", QString::number(segment)},
        {"@SEG_R", QString::number(segment / 2)}, {"@PILL_R", QString::number((segment + 8) / 2)}, {"@PANEL_R", QStringLiteral("20")},
        {"@NAV_ON", gradient(rgba(ACCENT, readableTint(accent, 0.44)), rgba(ACCENT, readableTint(accent, 0.18)))},
        {"@NAV_LIT", isLight ? rgba(ACCENT, 0.8) : wash(g.light, 0.42)}, {"@ACCENT_RIM", rgba(ACCENT, 0.55)},
        {"@ACCENT_FACE", gradient(accent.lighter(isLight ? 108 : 118).name(), QString::fromLatin1(ACCENT))},
        {"@TRACK_ON", gradient(QString::fromLatin1(ACCENT), accent.lighter(116).name())}, {"@TRACK_OFF", rgba(ACCENT, 0.38)}, {"@TRACK_IDLE", isLight ? rgba(MUTED, 0.50) : QStringLiteral("rgba(0, 0, 0, 0.32)")},
        {"@KNOB", isLight ? QStringLiteral("#ffffff") : QString::fromLatin1(FG)},
        // Surface gradients and edges follow the active palette in both interface modes.
        // Experimental cards on a dark palette carry a breath of the accent on their upper edge.
        {"@PANEL_FACE", gradient(studio && !isLight ? mix(QColor(mix(panel, highlight, 0.05)), accent, 0.07)
                                                    : mix(panel, highlight, isLight ? 0.34 : 0.035),
                                 mix(panel, QColor(QString::fromLatin1(isLight ? BG2 : WELL)), 0.23))},
        {"@PANEL_SHADOW", isLight ? mix(BORDER, FG, 0.21) : mix(BORDER, WELL, 0.54)},
        {"@LIT_EDGE", isLight ? mix(BORDER, WELL, 0.52) : mix(BORDER, FG, 0.08)},
        {"@BUTTON_FACE", gradient(mix(button, highlight, isLight ? 0.44 : 0.06), button.name())},
        {"@BUTTON_HOVER", gradient(mix(button, highlight, isLight ? 0.68 : 0.10),
                                   mix(button, highlight, isLight ? 0.30 : 0.052))},
        {"@BUTTON_DISABLED", gradient(mix(panel, highlight, isLight ? 0.25 : 0.046),
                                      mix(panel, QColor(QString::fromLatin1(BG2)), 0.36))},
        {"@WELL_FACE", gradient(isLight ? mix(WELL, BORDER, 0.20) : mix(WELL, "#000000", 0.14),
                                isLight ? well.name() : mix(WELL, BG1, 0.28))},
        // Firmware rows: names tinted with their panel's colour, and the dim start of a rail's fill.
        {"@CPU_TEXT", mix(FG_DIM, ACCENT, 0.45)}, {"@GPU_TEXT", mix(FG_DIM, PURPLE, 0.55)}, {"@GPU_LINE", rgba(PURPLE, 0.45)},
        {"@CPU_DEEP", mix(BG3, ACCENT, 0.50)}, {"@GPU_DEEP", mix(BG3, PURPLE, 0.50)},
        {"@CTRL_MIN", QString::number(CONTROL_H - 8)}, 
        {"@GAP_XS", QString::number(GAP_XS)}, {"@GAP_S", QString::number(GAP_S)}, {"@GAP_M", QString::number(GAP_M)},
        {"@GAP_L", QString::number(GAP_L)}, 
        {"@BORDER_SOFT", BORDER_SOFT}, {"@ACCENT_SOFT", ACCENT_SOFT}, {"@DANGER_SOFT", DANGER_SOFT},
        {"@DANGER_TINT", rgba(DANGER, 0.14)}, {"@DANGER_WASH", rgba(DANGER, 0.05)}, {"@ACCENT_TINT2", rgba(ACCENT, 0.10)},
        {"@ACCENT_LINE", rgba(ACCENT, 0.32)}, {"@FOCUS_WELL", mix(WELL, ACCENT, 0.05)}, {"@ACCENT_TINT", rgba(ACCENT, 0.16)}, {"@ACCENT_DEEP", accent.darker(135).name()},
        {"@HILITE2", isLight ? QStringLiteral("rgba(0, 0, 0, 0.08)") : QStringLiteral("rgba(255, 255, 255, 0.09)")},
        {"@HILITE", isLight ? QStringLiteral("rgba(0, 0, 0, 0.04)") : QStringLiteral("rgba(255, 255, 255, 0.05)" )}, {"@ACCENT_HALO", rgba(ACCENT, 0.28)},
        {"@ACCENT_TOP", accent.lighter(125).name()}, {"@ACCENT_HI", isLight ? accent.darker(115).name() : accent.lighter(112).name()}, {"@ON_ACCENT", onAccent},
        // Derived surfaces (each palette's own hue): bezel and page floor below the window colour,
        // the rail and well shadows below that; edges are the border lifted towards the text colour.
        {"@BEZEL_TOP", mix(BG1, BG0, 0.35)}, {"@BEZEL_BOT", mix(BG0, WELL, 0.55)}, {"@PAGE_BOT", mix(BG0, WELL, 0.65)},
        {"@RAIL_SHADE", isLight ? mix(WELL, BORDER, 0.6) : mix(WELL, "#000000", 0.35)}, {"@RAIL", mix(WELL, BG0, 0.25)},
        {"@ROW_ALT", mix(WELL, BG1, 0.6)},
        {"@EDGE", mix(BORDER, FG, 0.13)},
        {"@BRANDW", QString::number(brandInset())}, {"@BRANDPT", QString::number(FONT_PT + 2)},
        {"@FG_DIM", FG_DIM}, {"@BORDER", BORDER}, {"@ACCENT", ACCENT}, {"@DANGER", DANGER},
        {"@MUTED", MUTED}, {"@PURPLE", PURPLE}, {"@RYZEN", RYZEN}, {"@INFO", INFO}, {"@WARN", WARN}, {"@WELL", WELL}, {"@OK", OK},
        {"@BG0", BG0}, {"@BG1", BG1}, {"@BG2", BG2}, {"@BG3", BG3}, {"@BG4", BG4}, {"@FG", FG},
        {"@FONT", QString::number(FONT_PT)}, {"@RAD", QString::number(RADIUS)}};
    for (const auto &[k, v] : toks) s.replace(QString::fromLatin1(k), v);
    if (studio) s = withFaceCorners(s);
    // The marks are pictures drawn for dark palettes. Light surfaces take the darker chevrons (and the light ones
    // for "off"); a deep accent takes the light check mark.
    if (isLight) {
        for (const auto &way : {QStringLiteral("chev-down"), QStringLiteral("chev-up"), QStringLiteral("chev-right")})
            s.replace(way + QStringLiteral("-off.png)"), way + QStringLiteral("-OFF.png)"));
        for (const auto &way : {QStringLiteral("chev-down"), QStringLiteral("chev-up"), QStringLiteral("chev-right")})
            s.replace(way + QStringLiteral(".png)"), way + QStringLiteral("-off.png)"));
        s.replace(QStringLiteral("-OFF.png)"), QStringLiteral(".png)"));
    }
    if (textOnAccent() == QColor(Qt::white)) s.replace(QStringLiteral("check.png)"), QStringLiteral("check-light.png)"));
    if (g_compact) s += QStringLiteral(R"QSS(
QPushButton { padding: 2px 6px; }
QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox { padding-top: 1px; padding-bottom: 1px; }
QTabBar::tab { padding-top: 3px; padding-bottom: 3px; }
QTreeView::item, QTableView::item { padding: 1px 3px; }
QHeaderView::section { padding: 3px 5px; }
)QSS");
    if (g_typography.points != FONT_PT) {
        // Scale every point-size token in the shared QSS, preserving relative hierarchy.
        const QRegularExpression re(QStringLiteral(R"(font-size:\s*(\d+)pt)"));
        auto it = re.globalMatch(s); QList<QPair<qsizetype, QPair<qsizetype, QString>>> changes;
        while (it.hasNext()) { const auto m = it.next(); changes.append({m.capturedStart(1), {m.capturedLength(1), QString::number(qMax(6, qRound(m.captured(1).toInt() * double(g_typography.points) / FONT_PT)))}}); }
        for (auto i = changes.crbegin(); i != changes.crend(); ++i) s.replace(i->first, i->second.first, i->second.second);
    }
    if (!g_numericFamily.isEmpty()) s += QStringLiteral("\nQAbstractSpinBox { font-family: \"%1\"; }\n").arg(g_numericFamily);
    return flat(s);
}

namespace {
/// The title of a card in the display face, with its picture, in the middle of the head. Nested sections keep the
/// style sheet's own title at the left.
class CardTitle final : public QWidget {
public:
    explicit CardTitle(QGroupBox *card) : QWidget(card) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setObjectName(QStringLiteral("cardTitle"));
        card->installEventFilter(this);
        place();
        show();
    }
protected:
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::StyleChange) place();
        return false;
    }
    void paintEvent(QPaintEvent *) override {
        const auto *card = static_cast<QGroupBox *>(parentWidget());
        if (card->title().isEmpty() || card->isCheckable() || glyphs::nested(card)) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QFont f = titleFont();
        QString words = QString(card->title()).replace(QLatin1String("&&"), QLatin1String("\x01")).remove(QLatin1Char('&')).replace(QLatin1Char('\x01'), QLatin1Char('&'));
        const QString glyph = card->property("glyph").toString();
        constexpr int SIZE = 17, GAP = 8;
        const int before = glyph.isEmpty() ? 0 : SIZE + GAP;
        words = QFontMetrics(f).elidedText(words, Qt::ElideRight, width() - before - 2 * GAP_M);
        const int all = before + QFontMetrics(f).horizontalAdvance(words), x = (width() - all) / 2;
        if (before) glyphs::paint(p, QRectF(x, (height() - SIZE) / 2.0, SIZE, SIZE), glyph, card->isEnabled());
        const QString kind = card->objectName();
        p.setFont(f);
        p.setPen(QColor(QString::fromLatin1(!card->isEnabled() ? MUTED : kind == QLatin1String("box_red") ? DANGER
                                            : kind == QLatin1String("box_yellow") ? WARN : FG)));
        p.drawText(QRect(x + before, 0, width() - x - before, height()), Qt::AlignLeft | Qt::AlignVCenter, words);
    }
private:
    static QFont titleFont() {
        QFont f = QApplication::font();
        if (!displayFamily().isEmpty()) f.setFamily(displayFamily());
        f.setPointSizeF((SECTION_PT + 1) * double(g_typography.points) / FONT_PT);
        f.setWeight(QFont::DemiBold);
        return f;
    }
    void place() { setGeometry(0, GAP_M, parentWidget()->width(), QFontMetrics(titleFont()).height()); }
};

/// Paints the faces of the panels (see stylesheet()) before the panel paints itself.
class PanelFaces final : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *obj, QEvent *e) override {
        if (e->type() != QEvent::Paint || !obj->isWidgetType()) return false;
        auto *w = static_cast<QWidget *>(obj);
        const QBrush &face = w->palette().brush(QPalette::Active, QPalette::AlternateBase);
        if (face.style() != Qt::LinearGradientPattern) return false;
        const QGradientStops stops = face.gradient()->stops();
        const QColor corner = w->palette().color(QPalette::Active, QPalette::Highlight);
        const double round = corner.green() || corner.blue() ? 0 : std::min({corner.red(), w->width() / 2, w->height() / 2});
        QPainterPath shape;
        shape.addRoundedRect(QRectF(w->rect()), round, round);
        QPainter p(w);
        p.setClipRegion(static_cast<QPaintEvent *>(e)->region());
        p.setRenderHint(QPainter::Antialiasing, round > 0);
        dither::fill(p, shape, 0, w->height(), stops.first().second, stops.last().second, ground());
        return false;
    }
};

/// Fusion with one fix: a layout nested in a grid whose horizontal and vertical
/// spacing differ has no spacing of its own to inherit, and Fusion's fallback
/// is 0 — button pairs such as "Copy… / Delete" or "Fan curve… / Max all fans"
/// were drawn touching. Everything else is Fusion's.
class Style : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;
    int pixelMetric(PixelMetric m, const QStyleOption *o = nullptr, const QWidget *w = nullptr) const override {
        // A dialog stands on the lit backdrop, without a frame of its own: its parts keep the distance cards keep.
        if (g_experimental && !g_compact && qobject_cast<const QDialog *>(w)) {
            if (m == PM_LayoutHorizontalSpacing || m == PM_LayoutVerticalSpacing) return GAP_S;
            if (m == PM_LayoutLeftMargin || m == PM_LayoutTopMargin || m == PM_LayoutRightMargin || m == PM_LayoutBottomMargin) return GAP_L;
        }
        if (m == PM_LayoutHorizontalSpacing || m == PM_LayoutVerticalSpacing) return g_compact ? 2 : 4;
        // Experimental cards: the style sheet's padding is the whole inset. Without this the
        // default child margin (9 px) was added on top of it, inside every card.
        if (g_experimental && w && (m == PM_LayoutLeftMargin || m == PM_LayoutTopMargin ||
                                    m == PM_LayoutRightMargin || m == PM_LayoutBottomMargin) && w->inherits("QGroupBox"))
            return 0;
        return QProxyStyle::pixelMetric(m, o, w);
    }
    void polish(QWidget *w) override {
        QProxyStyle::polish(w);
        if (!g_experimental) return;
        if (auto *card = qobject_cast<QGroupBox *>(w); card && !card->findChild<QWidget *>(QStringLiteral("cardTitle"), Qt::FindDirectChildrenOnly))
            new CardTitle(card);
        dressDialog(w);
        // The corners outside a menu's rounded edge show what is behind it, not a square of its ground.
        if (qobject_cast<QMenu *>(w)) w->setAttribute(Qt::WA_TranslucentBackground);
    }
    /// Every dialog closes and explains itself on its middle axis, as the pages do.
    static void dressDialog(QWidget *w) {
        if (auto *box = qobject_cast<QDialogButtonBox *>(w)) {
            if (box->orientation() == Qt::Horizontal) box->setCenterButtons(true);
            return;
        }
        auto *hint = qobject_cast<QLabel *>(w);
        if (!hint || !hint->wordWrap() || !qobject_cast<QDialog *>(hint->parentWidget())) return;
        auto *column = qobject_cast<QVBoxLayout *>(hint->parentWidget()->layout());
        // A sentence, not a listing.
        if (column && column->indexOf(hint) >= 0 && !hint->text().contains(QLatin1Char('\n')) && !hint->text().contains(QLatin1String("<li")))
            hint->setAlignment(Qt::AlignCenter);
    }
    using QProxyStyle::polish;
    /// Message boxes carry the lit tiles of the pages instead of the desktop's old pictures.
    QIcon standardIcon(StandardPixmap which, const QStyleOption *o = nullptr, const QWidget *w = nullptr) const override {
        const auto tile = [](const char *glyph, const char *ink) {
            QIcon icon;
            for (const int side : {32, 48, 64, 96, 128}) {
                QPixmap picture(side, side);
                picture.fill(Qt::transparent);
                QPainter p(&picture);
                dials::tile(p, picture.rect(), QString::fromLatin1(glyph), QColor(QString::fromLatin1(ink)));
                p.end();
                icon.addPixmap(picture);
            }
            return icon;
        };
        if (g_experimental) switch (which) {
        case SP_MessageBoxInformation: return tile("note", INFO);
        case SP_MessageBoxQuestion: return tile("question", ACCENT);
        case SP_MessageBoxWarning: return tile("notice", WARN);
        case SP_MessageBoxCritical: return tile("missing", DANGER);
        default: break;
        }
        return QProxyStyle::standardIcon(which, o, w);
    }
    // Used per widget pair when the layout has no spacing at all (the nested case).
    int layoutSpacing(QSizePolicy::ControlType, QSizePolicy::ControlType, Qt::Orientation,
                      const QStyleOption * = nullptr, const QWidget * = nullptr) const override {
        return g_compact ? 2 : 4;
    }
};
} // namespace

static void watchPlasma(QApplication &app);

void applyBase(QApplication &app) {
    // Fusion honours all of the QSS; native styles each ignore a different subset.
    app.setStyle(new Style(QStyleFactory::create(QStringLiteral("Fusion"))));
    const auto installed = QFontDatabase::families();
    QFont font = app.font();
    if (!g_typography.family.isEmpty() && installed.contains(g_typography.family)) font.setFamily(g_typography.family);
    if (!g_typography.family.isEmpty() || g_typography.points != FONT_PT) { font.setPointSize(g_typography.points); app.setFont(font); }
    g_numericFamily.clear();
    if (!g_typography.numericFamily.isEmpty()) {
        const QString chosen = installed.contains(g_typography.numericFamily) && QFontDatabase::isFixedPitch(g_typography.numericFamily)
                ? g_typography.numericFamily : QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
        if (validFontName(chosen)) g_numericFamily = chosen;
    }
    // The display faces ship with the program (data/fonts). A family chosen in the preferences is used everywhere.
    if (g_experimental && richGraphics() && g_displayFamily.isEmpty()) {
        const auto family = [](const char *file) {
            const int id = QFile::exists(QString::fromLatin1(file)) ? QFontDatabase::addApplicationFont(QString::fromLatin1(file)) : -1;
            return id < 0 ? QString() : QFontDatabase::applicationFontFamilies(id).value(0);
        };
        g_displayFamily = family(":/fonts/CenturionDisplay.ttf");
        g_brandFamily = family(":/fonts/CenturionBrand.ttf");
    }
    if (!g_typography.family.isEmpty()) g_displayFamily.clear();
    app.setPalette(palette());
    static QPointer<PanelFaces> faces;
    if (g_experimental && !faces) app.installEventFilter(faces = new PanelFaces(&app));
    watchPlasma(app);  // in the tray the sheet can come much later
}

// Refresh presentation only; do not reconstruct pages or invoke hardware probes.
static bool applyPaletteSnapshot(QApplication &app, const QString &id, const QStringList &colors) {
    if (QThread::currentThread() != app.thread() || g_refreshing) return false;
    // Compare the actual values too: a custom edit or a Plasma update keeps its ID.
    if (g_sheetCurrent && id == g_current && colors == g_activeColors) {
        g_lastLiveRefreshNanos = 0;
        return true;
    }
    if (!setTokens(id, colors)) return false;
    const QScopedValueRollback<bool> refreshing(g_refreshing, true);
    QElapsedTimer timer;
    timer.start();
    app.setPalette(palette());
    const auto paletteMs = timer.elapsed();
    applySheet(app);
    const auto sheetMs = timer.elapsed();
    ++g_revision;
    Q_EMIT events().themeChanged(g_revision);
    // Qt already schedules repaints on style changes. Custom painters without
    // their own binding only need a repaint of the visible window tree.
    for (QWidget *window : QApplication::topLevelWidgets())
        if (window->isVisible()) window->update();
    g_lastLiveRefreshNanos = timer.nsecsElapsed();
    if (qEnvironmentVariableIsSet("CENTURION_THEME_TIMING"))
        qInfo("Theme refresh (ms): palette=%lld sheet=%lld bindings=%lld",
              paletteMs, sheetMs - paletteMs, timer.elapsed() - sheetMs);
    return true;
}

namespace {
class PlasmaWatcher final : public QObject {
public:
    explicit PlasmaWatcher(QApplication &app) : QObject(&app) {
        refresh_.setSingleShot(true);
        refresh_.setInterval(150);
        auto schedule = [this] { refresh_.start(); };
        connect(&watcher_, &QFileSystemWatcher::fileChanged, this, schedule);
        connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, schedule);
        connect(&refresh_, &QTimer::timeout, this, [this, &app] {
            QStringList sources;
            const auto colors = plasmaPalette(&sources);
            watch(sources);
            if (colors != g_activeColors && !applyPaletteSnapshot(app, PLASMA_ID, colors))
                refresh_.start();
        });
        refresh_.start();
    }

private:
    void watch(const QStringList &sources) {
        QSet<QString> wanted;
        for (const auto &path : sources) {
            const QFileInfo file(path);
            if (file.isFile()) wanted.insert(path);
            // Atomic replacement removes the file watch. Its directory also
            // reports creation of a missing file or kdedefaults directory.
            QDir dir = file.dir();
            while (!dir.exists() && !dir.isRoot()) dir = QFileInfo(dir.absolutePath()).dir();
            if (dir.exists()) wanted.insert(dir.absolutePath());
        }
        const auto paths = watcher_.files() + watcher_.directories();
        const QSet<QString> existing(paths.cbegin(), paths.cend());
        const auto removed = (existing - wanted).values();
        const auto added = (wanted - existing).values();
        if (!removed.isEmpty()) watcher_.removePaths(removed);
        if (!added.isEmpty() && watcher_.addPaths(added).size() < added.size())
            refresh_.start(); // Recheck once after subscribing to new paths.
    }

    QFileSystemWatcher watcher_;
    QTimer refresh_;
};
}

/// Follows Plasma's colours while its palette is the chosen one.
static void watchPlasma(QApplication &app) {
    static QPointer<PlasmaWatcher> watcher;
    if (g_current == PLASMA_ID) {
        if (!watcher) watcher = new PlasmaWatcher(app);
    } else {
        delete watcher.data();
    }
}

static QList<QPointer<QWidget>> g_sheetWindows;  // carry the sheet themselves until the application does

void applySheetTo(QWidget *window) {
    g_sheetWindows << window;
    window->setStyleSheet(stylesheet());
}

void applySheet(QApplication &app) {
    for (const auto &window : std::exchange(g_sheetWindows, {})) if (window) window->setStyleSheet(QString());
    const QString sheet = stylesheet();
    if (app.styleSheet() != sheet) {
        // A new application sheet also re-applies the sheet of every polished widget below a widget with
        // a sheet of its own, and each of those re-styles its whole subtree: a subtree is styled once per
        // level. Take the own sheets off such parents while the application sheet changes and put them
        // back after, so each subtree is styled a fixed number of times. The result is the same.
        QList<std::pair<QPointer<QWidget>, QString>> own;
        for (QWidget *w : QApplication::allWidgets())
            if (w->testAttribute(Qt::WA_WState_Polished) && !w->styleSheet().isEmpty() && w->findChild<QWidget *>())
                own.append({w, w->styleSheet()});
        for (const auto &[w, css] : own) w->setStyleSheet(QString());
        // Replacing a non-empty application QSS in place recursively repolishes
        // descendants for each cached ancestor on Qt 6. Drop the old wrapper
        // first so Qt walks the widget set a bounded number of times. Keep the
        // calls synchronous: never paint or dispatch input between them.
        if (!app.styleSheet().isEmpty()) app.setStyleSheet(QString());
        app.setStyleSheet(sheet);
        for (const auto &[w, css] : own)
            if (w) w->setStyleSheet(css);
    }
    g_sheetCurrent = true;
    watchPlasma(app);
}

bool applyLivePalette(QApplication &app, const QString &id) {
    if (QThread::currentThread() != app.thread() || g_refreshing) return false;
    return applyPaletteSnapshot(app, id, lookupPalette(id));
}

static bool persistAndApply(QApplication &app, const QString &id, const QStringList &colors, bool replaceCustom) {
    if (QThread::currentThread() != app.thread() || g_refreshing || !validCustomPalette(colors)) return false;
    // Commit both custom colors and selection in the same atomic INI sync. Do not
    // change the live palette if the preference cannot be persisted.
    auto s = settings();
    s.setAtomicSyncRequired(true);
    QElapsedTimer timer;
    timer.start();
    if (replaceCustom && s.value(QStringLiteral("customTheme/colors")).toStringList() != colors)
        s.setValue(QStringLiteral("customTheme/colors"), colors);
    if (s.value(QStringLiteral("theme")).toString() != id)
        s.setValue(QStringLiteral("theme"), id);
    s.sync();
    if (qEnvironmentVariableIsSet("CENTURION_THEME_TIMING"))
        qInfo("Theme settings (ms): %lld", timer.elapsed());
    if (s.status() != QSettings::NoError) return false;
    return applyPaletteSnapshot(app, id, colors);
}

bool applyLivePreference(QApplication &app, const QString &id) {
    if (QThread::currentThread() != app.thread() || g_refreshing) return false;
    return persistAndApply(app, id, lookupPalette(id), false);
}

bool applyLiveCustomPreference(QApplication &app, const QStringList &colors) {
    return persistAndApply(app, QStringLiteral("custom"), colors, true);
}

bool applyLiveAccent(QApplication &app, const QString &color) {
    if (QThread::currentThread() != app.thread() || g_refreshing || (!color.isEmpty() && !validPaletteColor(color))) return false;
    if (color == g_accent) return true;
    auto s = settings();
    if (color.isEmpty()) s.remove(QStringLiteral("ui/accent"));
    else s.setValue(QStringLiteral("ui/accent"), color);
    s.sync();
    if (s.status() != QSettings::NoError) return false;
    g_accent = color;
    g_sheetCurrent = false;  // same palette, other tokens
    return applyPaletteSnapshot(app, g_current, QStringList(g_activeColors));
}

namespace {
class LiveSheetBinding final : public QObject {
public:
    explicit LiveSheetBinding(QWidget *widget) : QObject(widget) {
        QObject::connect(&events(), &ThemeEvents::themeChanged, this,
                         [this, widget](quint64) { refresh(widget); });
    }
    void refresh(QWidget *widget) const {
        if (render) setSheet(widget, flat(render()));
    }
    std::function<QString()> render;
};
}
QString panelSheet(const QString &selector) {
    const Glass g = glass();
    const bool light = lightTheme();
    const auto wash = [&](double a) { return rgba(g.light.name().toLatin1().constData(), a); };
    return QStringLiteral("%1 { background: transparent; alternate-background-color: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 %2, stop:1 %3);"
                          " selection-background-color: rgb(16, 0, 0); border: 1px solid %4; border-top-color: %5; border-radius: 16px; }")
        .arg(selector, wash(g.top), wash(g.bottom), light ? rgba(BORDER, 0.75) : wash(0.15), wash(light ? 1.0 : 0.30));
}

void setLiveSheet(QWidget *widget, std::function<QString()> render) {
    if (!widget || !render) return;
    LiveSheetBinding *binding = nullptr;
    for (QObject *child : widget->children()) {
        if ((binding = dynamic_cast<LiveSheetBinding *>(child))) break;
    }
    if (!binding) binding = new LiveSheetBinding(widget);
    binding->render = std::move(render);
    binding->refresh(widget);
}

void refreshLiveSheet(QWidget *widget) {
    for (QObject *child : widget->children()) if (auto *binding = dynamic_cast<LiveSheetBinding *>(child)) binding->refresh(widget);
}

void apply(QApplication &app) {
    applyBase(app);
    applySheet(app);
}

} // namespace theme
