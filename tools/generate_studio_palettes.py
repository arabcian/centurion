#!/usr/bin/env python3
"""Writes gui/src/studiopalettes.h: the palettes of the Experimental interface.

Each theme is described by the hue of its surfaces, how much colour they carry, and its accent. Everything else is
worked out in OKLCH, so that all themes have the same depth and the same readability:
  python3 tools/generate_studio_palettes.py            write the header
  python3 tools/generate_studio_palettes.py --check    fail when the header is not what this file describes
The plain drawing keeps the palettes in theme.cpp; the ids are shared, so a saved choice works in both drawings.
"""
import math
import sys
from pathlib import Path

HEADER = Path(__file__).resolve().parents[1] / 'gui/src/studiopalettes.h'

# id, name, surface hue (degrees), surface colour (chroma), accent, light
THEMES = [
    ('graphite', 'Graphite', 255, .020, '#8aaeff', False),
    # Made for the rich drawing. The ids are those of the pastel palettes that the plain one still has.
    ('pastel-sea-glass', 'Cyan Grid', 225, .030, '#00e5ff', False),
    ('pastel-sky-cotton', 'Ion Blue', 262, .045, '#3d9bff', False),
    ('pastel-lilac-mist', 'Ultraviolet', 292, .055, '#a77bff', False),
    ('pastel-orchid-milk', 'Hologram', 275, .050, '#ff6bf5', False),
    ('pastel-rosewater', 'Hot Magenta', 340, .035, '#ff3da5', False),
    ('pastel-coral-sand', 'Red Shift', 20, .026, '#ff4d4d', False),
    ('pastel-dusty-coral', 'Infrared', 350, .045, '#ff6a5e', False),
    ('pastel-peach-sorbet', 'Solar Flare', 325, .030, '#ffa114', False),
    ('pastel-cinnamon-cocoa', 'Copper Core', 250, .012, '#ff9f66', False),
    ('pastel-marigold-ink', 'Night City', 280, .040, '#ffe600', False),
    ('pastel-buttercream', 'Gold Circuit', 267, .056, '#ffc83d', False),
    ('pastel-pistachio-milk', 'Acid Lime', 125, .022, '#c2ff1f', False),
    ('pastel-sage-linen', 'Matrix', 145, .022, '#3dff5a', False),
    ('pastel-mint-cream', 'Neon Mint', 175, .028, '#1fffb4', False),
    ('pastel-eucalyptus-night', 'Aurora', 215, .045, '#5affc8', False),
    ('pastel-dusty-orchid', 'Nebula', 310, .050, '#4de1ff', False),
    ('pastel-mulberry-velvet', 'Arcade', 300, .065, '#ff5c8a', False),
    ('pastel-sandstone', 'Titanium', 250, .006, '#dbe7f3', False),
    ('pastel-opal-lagoon', 'Polar Lab · Light', 230, .004, '#00727a', True),
    ('pastel-olive-smoke', 'White Reactor · Light', 60, .006, '#b53a00', True),
    # Centurion's own.
    ('praetorian', 'Praetorian', 78, .010, '#ffc04d', False),
    ('carbon', 'Carbon', 264, .004, '#4dc4ff', False),
    ('oled-black', 'OLED Black', 180, .000, '#66ffcc', False),
    ('porcelain', 'Porcelain · Light', 258, .006, '#0b4fc4', True),
    ('crimson', 'Crimson', 320, .022, '#ff5470', False),
    ('glacier', 'Glacier', 242, .044, '#a3ecff', False),
    ('ember', 'Ember', 28, .034, '#ff6a2b', False),
    ('mocha', 'Mocha', 62, .018, '#f0b071', False),
    ('bordeaux', 'Bordeaux', 355, .046, '#ff6fae', False),
    ('plum', 'Plum', 296, .042, '#d58bff', False),
    ('moss', 'Moss', 160, .018, '#8fe85c', False),
    ('jade', 'Jade', 200, .028, '#2ce8bd', False),
    ('olive', 'Olive', 118, .030, '#e2f04d', False),
    ('sakura', 'Sakura', 305, .028, '#ff9ccb', False),
    ('phosphor', 'Phosphor', 150, .008, '#4dff9d', False),
    ('fjord', 'Fjord', 188, .032, '#ffae7a', False),
    ('iris-dusk', 'Iris Dusk', 302, .058, '#e07aff', False),
    ('rainforest-mist', 'Rainforest Mist', 178, .030, '#bdf28a', False),
    ('blue-hour', 'Blue Hour', 275, .062, '#8f94ff', False),
    ('sea-fog', 'Sea Fog · Light', 212, .022, '#2b5c8c', True),
    ('lavender-snow', 'Lavender Snow · Light', 302, .024, '#8a2aa8', True),
    # Community palettes: their own surface hue and accent, deeper and clearer.
    ('gruvbox', 'Gruvbox', 70, .008, '#fe9a3c', False),
    ('tokyo-night', 'Tokyo Night', 272, .040, '#7aa8ff', False),
    ('horizon', 'Horizon', 290, .030, '#ff7a9c', False),
    ('oxocarbon', 'Oxocarbon', 260, .004, '#42d97a', False),
    ('monokai-pro', 'Monokai Pro', 300, .010, '#ffd84d', False),
    ('rose-pine', 'Rosé Pine', 285, .036, '#f5b8b4', False),
    ('kanagawa-dragon', 'Kanagawa Dragon', 50, .006, '#f07f6e', False),
    ('everforest', 'Everforest', 200, .018, '#a9e070', False),
    ('synthwave', "Synthwave '84", 292, .066, '#ff66d9', False),
    ('catppuccin-mocha', 'Catppuccin Mocha', 280, .034, '#c79bff', False),
    ('catppuccin-macchiato', 'Catppuccin Macchiato', 276, .038, '#ffa673', False),
    ('catppuccin-frappe', 'Catppuccin Frappé', 272, .030, '#6fe3d2', False),
    ('nord', 'Nord', 255, .030, '#7fd6ee', False),
    ('dracula', 'Dracula', 283, .034, '#ff79c6', False),
    ('one-dark', 'One Dark', 268, .022, '#5cc0f0', False),
    ('solarized-dark', 'Solarized Dark', 219, .044, '#f0b429', False),
    ('kanagawa-wave', 'Kanagawa Wave', 285, .020, '#e6d27a', False),
    ('ayu-mirage', 'Ayu Mirage', 245, .022, '#ffb454', False),
    ('github-dark', 'GitHub Dark', 250, .010, '#3f8cff', False),
    ('nightfox', 'Nightfox', 240, .026, '#8fe04d', False),
    ('catppuccin-latte', 'Catppuccin Latte · Light', 272, .012, '#6a2bd9', True),
    ('solarized-light', 'Solarized Light', 95, .022, '#1064ad', True),
    ('gruvbox-light', 'Gruvbox Light', 92, .026, '#8f3d00', True),
    ('rose-pine-dawn', 'Rosé Pine Dawn · Light', 45, .010, '#a02f57', True),
]


def to_rgb(l, c, h):
    a, b = c * math.cos(math.radians(h)), c * math.sin(math.radians(h))
    l_, m_, s_ = l + .3963377774 * a + .2158037573 * b, l - .1055613458 * a - .0638541728 * b, l - .0894841775 * a - 1.291485548 * b
    l3, m3, s3 = l_ ** 3, m_ ** 3, s_ ** 3
    return (4.0767416621 * l3 - 3.3077115913 * m3 + .2309699292 * s3, -1.2684380046 * l3 + 2.6097574011 * m3 - .3413193965 * s3,
            -.0041960863 * l3 - .7034186147 * m3 + 1.707614701 * s3)


def color(l, c, h):
    """The colour, with less chroma where sRGB has no such colour."""
    while c > 0 and not all(-1e-4 <= v <= 1.0001 for v in to_rgb(l, c, h)):
        c -= .002
    out = '#'
    for v in to_rgb(l, max(0, c), h):
        v = min(1, max(0, v))
        out += f'{round(255 * (12.92 * v if v <= .0031308 else 1.055 * v ** (1 / 2.4) - .055)):02x}'
    return out


def linear(hexed):
    return [v / 12.92 if v <= .04045 else ((v + .055) / 1.055) ** 2.4 for v in (int(hexed[i:i + 2], 16) / 255 for i in (1, 3, 5))]


def oklch(hexed):
    r, g, b = linear(hexed)
    l = (.4122214708 * r + .5363325363 * g + .0514459929 * b) ** (1 / 3)
    m = (.2119034982 * r + .6806995451 * g + .1073969566 * b) ** (1 / 3)
    s = (.0883024619 * r + .2817188376 * g + .6299787005 * b) ** (1 / 3)
    a, bb = 1.9779984951 * l - 2.428592205 * m + .4505937099 * s, .0259040371 * l + .7827717662 * m - .808675766 * s
    return .2104542553 * l + .793617785 * m - .0040720468 * s, math.hypot(a, bb), math.degrees(math.atan2(bb, a)) % 360


def contrast(one, two):
    a, b = (sum(w * v for w, v in zip((.2126, .7152, .0722), linear(c))) for c in (one, two))
    return (max(a, b) + .05) / (min(a, b) + .05)


def readable(l, c, h, surfaces, least, step):
    """Lighter (or darker) until it has the contrast on every surface."""
    while True:
        out = color(l, c, h)
        if all(contrast(out, s) >= least for s in surfaces):
            return out
        l += step
        assert 0 < l < 1, (l, c, h)


def palette(ident, hue, chroma, accent, light):
    if light:
        ladder, well, border, soft = (.955, .925, .895, .865, .835), .992, .72, .85
        text, dim, muted, step = .20, .32, .41, -.005
        marks = {'OK': (.45, .13, 150), 'WARN': (.46, .11, 75), 'DANGER': (.46, .19, 25), 'INFO': (.45, .12, 240), 'PURPLE': (.45, .18, 305)}
    else:
        ladder, well, border, soft = (.165, .205, .238, .272, .310), .125, .42, .28
        if ident == 'oled-black':
            ladder, well = (0, .165, .205, .245, .295), 0
        text, dim, muted, step = .965, .85, .755, .005
        marks = {'OK': (.83, .20, 150), 'WARN': (.85, .17, 85), 'DANGER': (.71, .20, 22), 'INFO': (.79, .14, 235), 'PURPLE': (.75, .17, 303)}
    surfaces = [color(l, chroma * (1 if light else min(1, .55 + l * 1.9)), hue) for l in ladder] + [color(well, chroma * (.4 if light else .7), hue)]
    ink = min(chroma, .03) * (1 if light else .45)
    al, ac, ah = oklch(accent)
    shown = readable(al, ac, ah, surfaces, 4.5, step)
    out = surfaces + [color(border, chroma * 1.5, hue), color(soft, chroma * 1.1, hue)]
    out += [readable(text, ink, hue, surfaces, 9.0, step), readable(dim, ink * 1.3, hue, surfaces, 6.0, step), readable(muted, ink * 1.6, hue, surfaces, 4.5, step)]
    out += [shown, readable(.50 if light else .60, ac * .85, ah, [surfaces[2]], 3.2, step)]
    m = {k: readable(*v, surfaces, 4.5, step) for k, v in marks.items()}
    out += [m['OK'], m['WARN'], m['DANGER'], color(.48 if light else .45, .13, 22), m['INFO'], m['PURPLE']]
    return out


def header():
    rows = []
    for ident, name, hue, chroma, accent, light in THEMES:
        c = [f'"{v}"' for v in palette(ident, hue, chroma, accent, light)]
        rows.append(f'    {{"{ident}", "{name}", {{{", ".join(c[:8])},\n        {", ".join(c[8:])}}}}},')
    return ('#pragma once\n// Written by tools/generate_studio_palettes.py: change the themes there. Included by theme.cpp only.\n'
            '// The palettes of the Experimental interface; the order of the colours is that of PALETTES in theme.cpp.\n'
            'const Palette STUDIO_PALETTES[] = {\n' + '\n'.join(rows) + '\n};\n')


if __name__ == '__main__':
    if '--check' in sys.argv:
        sys.exit(0 if HEADER.read_text() == header() else 'gui/src/studiopalettes.h is out of date')
    HEADER.write_text(header())
