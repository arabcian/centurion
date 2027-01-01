# Centurion colour themes

The Home screen **Theme** selector controls the look of the entire Qt application, in both drawings, **Rich** and **Plain** (*Preferences → Drawing*; Rich is the default, and a change takes effect at the next start). Pick a theme to apply it in place. The selector, gallery and valid custom palette save use the same live preference path; changing the drawing, density, typography or language is still a separate restart preference. Legacy diagnostic rich text and cached brushes/icons may still need presentation migration. The selection is saved in `~/.config/centurion/gui.ini` under the `theme` key.

In a KDE Plasma session, choose **Follow KDE Plasma** to use the desktop’s active color scheme and accent in Centurion. Centurion reads KDE’s settings, adapts the colors for its controls and charts, and updates them in place after a desktop theme change. If the KDE color settings are unavailable, Centurion uses Graphite until it can read them again. Choosing a built-in or custom Centurion palette turns off following.

Both drawings have the same 66 theme IDs, each with its own colours:

- **Rich** has deep surfaces, near-white text and luminous accents (`gui/src/studiopalettes.h`). The 20 IDs that begin with
  `pastel-` are futuristic themes there, listed in the next section.
- **Plain** has the earlier palettes, the pastel ones included. The descriptions after the next section are about these.

## Futuristic themes (Rich)

| Theme | Surface | Accent | Same ID in Plain |
| --- | --- | --- | --- |
| Cyan Grid | Dark cyan | Electric cyan | Sea Glass |
| Ion Blue | Deep blue | Bright blue | Sky Cotton |
| Ultraviolet | Violet | Ultraviolet | Lilac Mist |
| Hologram | Indigo | Neon pink-violet | Orchid Milk |
| Hot Magenta | Dark magenta | Magenta | Rosewater |
| Red Shift | Dark red | Red | Coral Sand |
| Infrared | Deep crimson | Hot coral | Dusty Coral |
| Solar Flare | Dark wine | Amber | Peach Sorbet |
| Copper Core | Cool black | Copper | Cinnamon Cocoa |
| Night City | Violet black | Neon yellow | Marigold Ink |
| Gold Circuit | Royal navy | Gold | Buttercream |
| Acid Lime | Dark lime | Acid lime | Pistachio Milk |
| Matrix | Dark green | Terminal green | Sage Linen |
| Neon Mint | Dark mint | Neon mint | Mint Cream |
| Aurora | Deep petrol | Aurora green | Eucalyptus Night |
| Nebula | Plum | Electric blue | Dusty Orchid |
| Arcade | Purple | Neon rose | Mulberry Velvet |
| Titanium | Neutral black | Platinum | Sandstone |
| Polar Lab · Light | Cool white | Petrol | Opal Lagoon |
| White Reactor · Light | Warm white | Reactor orange | Olive Smoke |

To add or change one, edit the table in `tools/generate_studio_palettes.py` (surface hue, chroma, accent) and run the script. It works out
all 19 colours and keeps text and accents readable on every surface.

## Palettes of the plain drawing

Plain keeps all 36 previous themes (the original 21 plus 15 community presets) and their saved IDs. The 36 palettes use muted backgrounds and softer highlights. Graphite pairs slate with mist blue. Both drawings share rounded cards, raised buttons and recessed inputs. The 20 pastel palettes and OLED Black keep their original colours.

Six additional cool palettes are available in the gallery.

| Theme | Surface | Accent |
| --- | --- | --- |
| Fjord | Deep sea green | Apricot |
| Iris Dusk | Aubergine | Orchid |
| Rainforest Mist | Deep spruce | Sage |
| Blue Hour | Indigo | Periwinkle |
| Sea Fog | Light blue-grey | Deep teal |
| Lavender Snow | Light lavender | Iris |

Three signature palettes were drawn for Centurion itself.

| Theme | Surface | Accent |
| --- | --- | --- |
| Praetorian | Warm black with bronze edges | Gold |
| Carbon | Neutral carbon grey | Ice blue |
| Porcelain | Light, cool white | Deep cobalt |

## Accent colour

*Preferences* has a row of accent swatches: the theme's own accent, eight presets and a free
choice. A chosen accent stays when you switch themes, including *Follow KDE Plasma* and a custom palette. Centurion
darkens or lightens it on each theme until it reaches 4.5:1 on every surface, so the same gold looks deeper on a light
theme. It is saved as `ui/accent` in `gui.ini` and does not change the palette itself, its export or the contrast audit.

Ember pairs burnt orange with terracotta, Mocha uses caramel on coffee brown, Bordeaux uses raspberry on wine, and Olive uses citron on olive green.

The 15 community presets are listed below.

| New theme | Appearance |
| --- | --- |
| Catppuccin Mocha | Dark, mauve on charcoal-blue |
| Catppuccin Macchiato | Dark, peach on muted navy |
| Catppuccin Frappé | Dark, mint on slate |
| Catppuccin Latte | Light, violet on cool white |
| Nord | Dark, icy cyan and polar navy |
| Dracula | Dark, pink on violet charcoal |
| One Dark | Dark, blue on desaturated charcoal |
| Solarized Dark | Dark, ochre on petrol |
| Solarized Light | Light, deep-blue on warm cream |
| Gruvbox Light | Light, warm orange on parchment |
| Rosé Pine Dawn | Light, pink on muted cream |
| Kanagawa Wave | Dark, sand on ink |
| Ayu Mirage | Dark, gold on deep slate |
| GitHub Dark | Dark, blue on near-black |
| Nightfox | Dark, lime on deep blue-green |


## 20 additional pastel colourways

The newest set deliberately favours **non-blue hues** and uses pastel-tinted *surfaces*,
not just a differently coloured accent. They are the Plain colours of these 20 IDs.

| New theme | Style / dominant hue |
| --- | --- |
| Mint Cream | Light · pale mint and deep jade |
| Peach Sorbet | Light · peach / warm apricot |
| Lilac Mist | Light · lilac / muted violet |
| Sage Linen | Light · sage green |
| Buttercream | Light · buttery yellow / honey |
| Rosewater | Light · dusty pink / rose |
| Pistachio Milk | Light · pistachio / olive |
| Coral Sand | Light · warm coral / sandstone |
| Sea Glass | Light · seafoam / jade teal |
| Orchid Milk | Light · pale orchid / mauve |
| Sky Cotton | Light · powder blue (one cool blue option) |
| Sandstone | Light · beige / warm neutral |
| Dusty Orchid | Dark · smoky violet and pastel orchid |
| Eucalyptus Night | Dark · forest green and eucalyptus |
| Cinnamon Cocoa | Dark · cocoa brown and cinnamon |
| Dusty Coral | Dark · dusty brick / pale coral |
| Marigold Ink | Dark · olive-black and soft marigold |
| Mulberry Velvet | Dark · dark berry and pastel mauve |
| Olive Smoke | Dark · olive-charcoal / soft lime |
| Opal Lagoon | Dark · green-tinted graphite / seafoam |

Pastel backgrounds are intentionally soft, while the main accent is a little darker in
light themes for contrast. Every new pastel palette passes static checks for text,
secondary/muted labels, accent readability on the darkest/lightest control surface,
surface ordering, correct light/dark classification, and hue diversity.

**Total: 66 themes** (36 refreshed + 6 cool + 3 signature + 12 light pastels + 8 dark pastels + OLED Black). OLED Black uses a true black background and subdued, contrasting text; it is an appearance option, not a burn-in prevention feature.

The theme selector displays an inline three-colour swatch (background, text and accent) for each preset. The gallery shows each one as a small Centurion window; double-click applies it. A colour change does not change system power profiles, tuning data, or hardware settings.

**For developers:** the Plain palettes are defined in `gui/src/theme.cpp`, those of Rich in the generated `gui/src/studiopalettes.h`; each preset contains exactly 19 tokens used by the Qt application stylesheet. Light themes use contrast-aware active-selection text and hover surfaces. Run `python gui/tests/theme_palettes_static_test.py` to validate the palette table without building Qt. This is a *static* test, not a GUI rendering or compilation check.

### Profiling a slow theme change

Start a fresh instance with `CENTURION_THEME_TIMING=1 centurion` and switch themes.
The terminal reports milliseconds spent saving preferences, installing the Qt
palette, replacing the application style sheet and refreshing presentation bindings.
These timings cover synchronous work. They exclude the next frame and compositor.
Selecting the same ID and colours twice skips the refresh, so only the settings
line appears. Changes to a custom or KDE palette still refresh even if its ID stays
the same.
