#!/usr/bin/env python3
"""Source-level Centurion palette regression checks (does not replace a Qt build)."""
import re
import colorsys
import itertools
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[2]
src = (root / 'gui/src/theme.cpp').read_text()
header = (root / 'gui/src/theme.h').read_text()
ui = (root / 'gui/src/hometab.cpp').read_text()

start = src.index('const Palette PALETTES[]')
end = src.index('QString g_current')
rows = re.findall(r'\{"([a-z0-9-]+)", "([^"]+)", \{([^{}]+)\}\}', src[start:end])
assert len(rows) == 66, f'Expected 66 themes, got {len(rows)}'
ids = [row[0] for row in rows]
assert len(ids) == len(set(ids)), 'Theme ids must be unique'
assert ids[0] == 'graphite', 'Default theme changed'
assert ids[:21] == [
    'graphite', 'gruvbox', 'tokyo-night', 'horizon', 'oxocarbon',
    'monokai-pro', 'rose-pine', 'kanagawa-dragon', 'everforest',
    'synthwave', 'crimson', 'glacier', 'ember', 'mocha', 'bordeaux',
    'plum', 'moss', 'jade', 'olive', 'sakura', 'phosphor',
], 'Existing theme ids/order changed'
required = {
    'catppuccin-mocha', 'catppuccin-macchiato', 'catppuccin-frappe',
    'catppuccin-latte', 'nord', 'dracula', 'one-dark', 'solarized-dark',
    'solarized-light', 'gruvbox-light', 'rose-pine-dawn',
    'kanagawa-wave', 'ayu-mirage', 'github-dark', 'nightfox',
}
assert set(ids[21:36]) == required, 'Existing 15 community themes changed'
pastel_ids = [
    'pastel-mint-cream', 'pastel-peach-sorbet', 'pastel-lilac-mist',
    'pastel-sage-linen', 'pastel-buttercream', 'pastel-rosewater',
    'pastel-pistachio-milk', 'pastel-coral-sand', 'pastel-sea-glass',
    'pastel-orchid-milk', 'pastel-sky-cotton', 'pastel-sandstone',
    'pastel-dusty-orchid', 'pastel-eucalyptus-night',
    'pastel-cinnamon-cocoa', 'pastel-dusty-coral', 'pastel-marigold-ink',
    'pastel-mulberry-velvet', 'pastel-olive-smoke', 'pastel-opal-lagoon',
]
assert ids[36:56] == pastel_ids, 'Pastel themes missing or in unexpected order'
assert sum('Pastel Light' in name for _, name, _ in rows[36:56]) == 12
assert sum('Pastel Dark' in name for _, name, _ in rows[36:56]) == 8


def luminance(color):
    values = [int(color[i:i + 2], 16) / 255.0 for i in (1, 3, 5)]
    r, g, b = (v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in values)
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def ratio(one, two):
    lo, hi = sorted((luminance(one), luminance(two)))
    return (hi + 0.05) / (lo + 0.05)


# Confirm the pastel accent choices span the colour wheel instead of adding
# another dozen nearly identical blues. 45-degree hue sectors are sufficient.
accent_sectors = set()

for ident, display_name, values in rows:
    colors = re.findall(r'"(#[0-9a-fA-F]{6})"', values)
    assert len(colors) == 19, (ident, len(colors))
    for idx, color in enumerate(colors):
        assert color.lower() == color, (ident, idx, color)
    if ident in ids[:36] + ids[56:-1]:
        # Check every surface, including the deepest control and the input well.
        for bg in colors[:6]:
            for index in (8, 9, 10, 11, 13, 14, 15, 17, 18):
                assert ratio(colors[index], bg) >= 4.5, (ident, index, bg)
        assert ratio(colors[12], colors[2]) >= 3.0, (ident, "chart mark")
        levels = [luminance(bg) for bg in colors[:5]]
        assert levels == sorted(levels, reverse=levels[0] > 0.5), ident
    if ident in pastel_ids:
        # Both the text and the accent must remain readable on the deepest
        # control surface, not only on a card background.
        assert ratio(colors[8], colors[4]) >= 4.5, (ident, 'text on control')
        assert ratio(colors[9], colors[1]) >= 4.5, (ident, 'secondary text')
        assert ratio(colors[10], colors[4]) >= 3.0, (ident, 'muted on control')
        assert ratio(colors[11], colors[4]) >= 3.0, (ident, 'accent on control')
        assert ratio(colors[8], colors[1]) >= 4.5, (ident, 'text on card')
        assert ratio(colors[10], colors[1]) >= 3.0, (ident, 'muted on card')
        # Qt QColor::lightnessF(): HSL lightness, not perceived luminance.
        bg_rgb = [int(colors[0][i:i+2], 16) / 255 for i in (1, 3, 5)]
        bg_lightness = (min(bg_rgb) + max(bg_rgb)) / 2
        if 'Pastel Light' in display_name:
            assert bg_lightness > 0.62, (ident, 'incorrect light theme detection')
            assert luminance(colors[5]) > luminance(colors[0]), (ident, 'well should be lighter')
            assert all(luminance(colors[i]) > luminance(colors[i+1]) for i in range(4)), (ident, 'surface ladder')
        else:
            assert bg_lightness < 0.62, (ident, 'incorrect dark theme detection')
            assert luminance(colors[5]) < luminance(colors[0]), (ident, 'well should be darker')
            assert all(luminance(colors[i]) < luminance(colors[i+1]) for i in range(4)), (ident, 'surface ladder')
        accent_rgb = [int(colors[11][i:i+2], 16) / 255 for i in (1, 3, 5)]
        hue, _, _ = colorsys.rgb_to_hsv(*accent_rgb)
        accent_sectors.add(int(hue * 8) % 8)

assert ids[56:62] == ['fjord', 'iris-dusk', 'rainforest-mist', 'blue-hour', 'sea-fog', 'lavender-snow']
assert ids[62:-1] == ['praetorian', 'carbon', 'porcelain']
assert ids[-1] == 'oled-black'
oled = re.findall(r'"(#[0-9a-fA-F]{6})"', rows[-1][2])
assert oled[0] == '#000000' and oled[5] == '#000000'
for bg in oled[:5] + [oled[5]]:
    for fg in oled[8:11]: assert ratio(fg,bg) >= 4.5, (fg,bg)
assert len(accent_sectors) >= 7, ('Pastel hue coverage too narrow', accent_sectors)


def legible(color, bg):
    """Mirror of theme.cpp legible(): darken a fixed colour in 10 % steps on a lighter background up to 3:1."""
    rgb = [int(color[i:i + 2], 16) / 255.0 for i in (1, 3, 5)]
    hexed = lambda v: '#' + ''.join(f'{round(x * 255):02x}' for x in v)
    for _ in range(20):
        if not (luminance(bg) > luminance(hexed(rgb)) and ratio(hexed(rgb), bg) < 3.0):
            break
        rgb = [x * 0.9 for x in rgb]
    return hexed(rgb)


# The two profile colours that are fixed hex values (not palette tokens) stay visible on every palette's
# profile button (BG2): darkened on the light ones, unchanged on the dark ones.
for fixed in ('#7cc6bd', '#e070b0'):
    assert f'legible("{fixed}")' in src, fixed
    for ident, _display_name, values in rows:
        colors = re.findall(r'"(#[0-9a-fA-F]{6})"', values)
        shown = legible(fixed, colors[2])
        if luminance(colors[2]) > luminance(fixed):
            assert ratio(shown, colors[2]) >= 3.0, (ident, fixed, shown)
        else:
            assert shown == fixed, (ident, fixed, shown)

# The Experimental interface has its own palettes under the same ids: a saved choice works in both interfaces.
generator = root / 'tools/generate_studio_palettes.py'
subprocess.run([sys.executable, str(generator), '--check'], check=True)
studio = re.findall(r'\{"([a-z0-9-]+)", "([^"]+)", \{([^{}]+)\}\}', (root / 'gui/src/studiopalettes.h').read_text())
assert len(studio) == len(rows) and studio[0][0] == 'graphite'
assert {row[0] for row in studio} == set(ids), 'Both interfaces must know the same theme ids'
assert len({row[1] for row in studio}) == len(studio), 'Theme names must be unique'
studio = {ident: (name, re.findall(r'"(#[0-9a-f]{6})"', values)) for ident, name, values in studio}
for ident, (name, colors) in studio.items():
    assert len(colors) == 19, (ident, len(colors))
    assert 'pastel' not in name.lower(), name
    light = luminance(colors[0]) > 0.5
    assert light == (name.endswith('Light')), (ident, 'the name must say that a theme is light')
    levels = [luminance(bg) for bg in colors[:5]]
    assert levels == sorted(levels, reverse=light) and len(set(levels)) == 5, (ident, 'surface ladder')
    assert ratio(colors[8], colors[0]) >= 12 and ratio(colors[8], colors[4]) >= 9, (ident, 'text')
    for bg in colors[:6]:
        for index in (8, 9, 10, 11, 13, 14, 15, 17, 18):
            assert ratio(colors[index], bg) >= 4.5, (ident, index, bg)
    assert ratio(colors[12], colors[2]) >= 3.0, (ident, 'chart mark')


def oklab(color):
    r, g, b = (v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
               for v in (int(color[i:i + 2], 16) / 255.0 for i in (1, 3, 5)))
    l = (.4122214708 * r + .5363325363 * g + .0514459929 * b) ** (1 / 3)
    m = (.2119034982 * r + .6806995451 * g + .1073969566 * b) ** (1 / 3)
    s = (.0883024619 * r + .2817188376 * g + .6299787005 * b) ** (1 / 3)
    return (.2104542553 * l + .793617785 * m - .0040720468 * s, 1.9779984951 * l - 2.428592205 * m + .4505937099 * s,
            .0259040371 * l + .7827717662 * m - .808675766 * s)


def distance(one, two):
    return sum((a - b) ** 2 for a, b in zip(oklab(one), oklab(two))) ** 0.5


# No two themes may look the same: accent and panel colour together have to differ.
for (one, (_, a)), (two, (_, b)) in itertools.combinations(studio.items(), 2):
    assert distance(a[11], b[11]) + 2 * distance(a[2], b[2]) >= 0.05, (one, two, 'too alike')

assert 'QIcon themePreviewIcon(const QString &id);' in header
assert 'theme::themePreviewIcon(id)' in ui
assert 'themeBox->setIconSize(' in ui
assert ui.count('theme::applyLivePreference(*qApp, id)') == 2
ui += (root / 'gui/src/appearancedialogs.cpp').read_text()
assert ui.count('theme::applyLivePreference(') == 2
assert 'theme::applyLiveCustomPreference(*qApp, readColors())' in ui
assert 'Restart Centurion now to apply' not in ui
assert 's.setAtomicSyncRequired(true)' in src
assert 'return guisettings::open();' in src
assert 'QSettings::UserScope' in (root / 'gui/src/guisettings.h').read_text()
assert 'if (!knownPalette(id)) return false;' in src
assert 'textOnAccent()' in src and 'static bool lightTheme()' in src
assert 'p.setColor(QPalette::HighlightedText, textOnAccent())' in src
assert '@HILITE' in src and 'isLight ?' in src
print(f'PASS {len(rows)} themes (36 refreshed + 6 cool + 3 signature + 20 pastel + OLED), 12 light / 8 dark; contrast, hue coverage, persistence, previews')
