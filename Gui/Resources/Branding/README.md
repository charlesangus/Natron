# Nucleon branding art

Final art for the Nucleon logo, app icons, project-file icons, splashes and About logo. Nothing here is referenced by the application yet; the files are the inputs for wiring the new branding in and retiring the old Natron images. This file is `Gui/Resources/Branding/README.md`.

The approved mark is `snoldelev-b19-kiss-apex` (three interlocked horns, grey with an orange accent), copied unchanged to `nucleon-mark.svg`.

## Masters (SVG)

| File | What it is |
| --- | --- |
| `nucleon-mark.svg` | The mark alone, 512 unit square, transparent ground, dark-ground grey. |
| `nucleon-mark-small.svg` | The mark simplified for 16-32 px use: no tails and wider gaps. |
| `nucleon-lockup.svg` | The mark with the lowercase "nucleon" wordmark beside it, transparent ground. |
| `nucleon-icon.svg` | App icon: the mark on a `#1e1e1e` tile. |
| `nucleon-icon-small.svg` | Small-size variant of the app icon tile (16-32 px). |
| `nucleon-project.svg` | Project-file icon: the mark on a `#1e1e1e` page. |
| `nucleon-project-small.svg` | Small-size variant of the project-file icon (16-32 px). |

## Splashes

| File | What it is |
| --- | --- |
| `splash.svg` | Startup splash source, 768x464. |
| `splash.png` | Startup splash, 768x464 (1x). |
| `splash@2x.png` | Startup splash, 1536x928 (2x). |
| `splash-loading.svg` | Project-loading splash source, 768x300. |
| `splash-loading.png` | Loading splash, 768x300 (1x). |
| `splash-loading@2x.png` | Loading splash, 1536x600 (2x). |

Both splashes sit on a vertical gradient from `#242424` to `#1a1a1a` with the lockup centred. Each has two bands kept clear and dark for text the application draws over the art (1x canvas, pixels; text baseline about y+h-6):

| Band | x | y | w | h |
| --- | --- | --- | --- | --- |
| Startup status line | 120 | 304 | 576 | 24 |
| Startup version line | 120 | 412 | 576 | 24 |
| Loading "Loading <project name>" line | 184 | 184 | 560 | 24 |
| Loading status line | 184 | 236 | 560 | 24 |

`Gui/SplashScreen.cpp` currently draws its text elsewhere: on the startup splash the status at (120, 100) and the version at (20, height - 15); on the loading splash the status at (250, height - 51) and the "Loading" line at (300, height / 2). The code must move its text to the bands above when the art is wired in. The loading line prints the full project path, which can overrun the band's right edge for very long paths.

## About logo

| File | What it is |
| --- | --- |
| `about-128.png` | The bare mark on a transparent ground, 128 px. |
| `about-256.png` | The same at 256 px. |

## `icons/`

PNGs at 16, 24, 32, 48, 64, 128, 256 and 512 px. 16-32 px render from the `-small` SVGs, 48 px and up from the full ones.

| Set | Files | Rendered from |
| --- | --- | --- |
| App icon | `nucleon-16.png`, `nucleon-24.png`, `nucleon-32.png`, `nucleon-48.png`, `nucleon-64.png`, `nucleon-128.png`, `nucleon-256.png`, `nucleon-512.png` | `nucleon-icon.svg`, `nucleon-icon-small.svg` |
| Project-file icon | `nucleon-project-16.png`, `nucleon-project-24.png`, `nucleon-project-32.png`, `nucleon-project-48.png`, `nucleon-project-64.png`, `nucleon-project-128.png`, `nucleon-project-256.png`, `nucleon-project-512.png` | `nucleon-project.svg`, `nucleon-project-small.svg` |

## `concepts/`

The round 19 concept marks and lockups, kept as design history. Nothing ships from here. Each mark has `-lockup` (wordmark beside) and `-lockup-stacked` (wordmark below) companions where listed.

| Family | Files |
| --- | --- |
| Horns in a circle | `snoldelev-b19-circle.svg`, `snoldelev-b19-circle-bar.svg`, `snoldelev-b19-circle-dot.svg`, `snoldelev-b19-circle-dot-lockup.svg`, `snoldelev-b19-circle-dot-lockup-stacked.svg`, `snoldelev-b19-circle-lockup.svg`, `snoldelev-b19-circle-lockup-stacked.svg`, `snoldelev-b19-circle-orbit.svg`, `snoldelev-b19-circle-ring.svg` |
| Horns, kissing (approved: `kiss-apex`) | `snoldelev-b19-kiss.svg`, `snoldelev-b19-kiss-apex.svg`, `snoldelev-b19-kiss-apex-lockup.svg`, `snoldelev-b19-kiss-apex-lockup-stacked.svg`, `snoldelev-b19-kiss-apex-open.svg`, `snoldelev-b19-kiss-apex-slim.svg`, `snoldelev-b19-kiss-apex-small.svg`, `snoldelev-b19-kiss-bell.svg`, `snoldelev-b19-kiss-bell-deep.svg`, `snoldelev-b19-kiss-bell-lockup.svg`, `snoldelev-b19-kiss-bell-lockup-stacked.svg`, `snoldelev-b19-kiss-flush.svg`, `snoldelev-b19-kiss-flush-open.svg`, `snoldelev-b19-kiss-flush-slim.svg`, `snoldelev-b19-kiss-point.svg`, `snoldelev-b19-kiss-slim.svg`, `snoldelev-b19-kiss-swell.svg`, `snoldelev-b19-kiss-swell-soft.svg` |
| Horns in a triangle | `snoldelev-b19-tri.svg`, `snoldelev-b19-tri-dot.svg`, `snoldelev-b19-tri-ground.svg`, `snoldelev-b19-tri-lockup.svg`, `snoldelev-b19-tri-lockup-stacked.svg`, `snoldelev-b19-tri-orbit.svg`, `snoldelev-b19-tri-plumb.svg`, `snoldelev-b19-tri-rims.svg`, `snoldelev-b19-tri-slant.svg`, `snoldelev-b19-tri-tips.svg` |
| Horns, corners | `snoldelev-b19-tri-corners.svg`, `snoldelev-b19-tri-corners-slim.svg`, `snoldelev-b19-tri-corners-slim-tails.svg`, `snoldelev-b19-tri-corners-tails.svg`, `snoldelev-b19-tri-corners-tails-lockup.svg`, `snoldelev-b19-tri-corners-tails-lockup-stacked.svg` |
| Valknut | `valknut-b19-plain.svg`, `valknut-b19-plain-lockup.svg`, `valknut-b19-plain-lockup-stacked.svg`, `valknut-b19-bar-left.svg`, `valknut-b19-bar-right.svg`, `valknut-b19-bar-right-lockup.svg`, `valknut-b19-bar-right-lockup-stacked.svg` |

## Current Natron assets these replace

All in `Gui/Resources/Images/`, registered in `Gui/GuiResources.qrc` unless noted.

| Current file | Used for | Replaced by |
| --- | --- | --- |
| `splashscreen.png` (767x465) and its source `splashscreen.svg` (not in the qrc) | Startup splash | `splash.svg`, `splash.png`, `splash@2x.png` |
| `loadProjectSplashscreen.png` (768x301) | Loading splash | `splash-loading.svg`, `splash-loading.png`, `splash-loading@2x.png` |
| `natronIcon256_linux.png` | App and window icon (`NATRON_APPLICATION_ICON_PATH` in `Global/Macros.h`; `Gui/AboutWindow.cpp` also shows it at 128 px; named by `Gui/Resources/Applications/fr.natron.Natron.desktop`) | `icons/nucleon-*.png` for the icon, `about-128.png` / `about-256.png` for the About logo |
| `natronProjectIcon_linux.png` | Project-file MIME icon | `icons/nucleon-project-*.png` |
| `natronIcon.svg` (master), `natronIcon.pdf`, `natronIcon.icns` (unused), `natronIcon-README.txt` | Old icon masters | The SVG masters above |

## Palette

| Role | Value |
| --- | --- |
| Grey (mark and wordmark) | `#999999` |
| Orange (accent) | `#f28a00` |
| Ground (icon tile, project page) | `#1e1e1e` |
| Splash ground | vertical gradient `#242424` to `#1a1a1a` |

The masters carry only the dark-ground grey. A bare lockup on a light ground uses `#5a5a5a` for the grey; that is the light theme of the brand boards in `tools/branding/logo/brand.py`, not a shipped file. The app and project icons sit on a `#1e1e1e` tile or page, so they need no light variant. The wordmark always takes the logo's grey, never white or black.

## Regenerating

PNGs (from the repository root; needs CairoSVG, `pip install --user --break-system-packages cairosvg`, and Pillow):

```sh
python3 tools/branding/render.py --set
```

It renders every committed PNG here from its SVG. Output is deterministic (no timestamps or metadata), so a rerun leaves `git status` clean.

SVGs (from `tools/branding/logo/`; needs shapely, cairosvg and Pillow):

```sh
python3 gen.py
python3 brand.py
```

`gen.py` writes every mark in `concepts/`. `brand.py` writes the `-lockup` and `-lockup-stacked` SVGs in `concepts/`, and for the selected mark the masters (`nucleon-mark.svg`, `nucleon-mark-small.svg`, `nucleon-lockup.svg`, `nucleon-icon.svg`, `nucleon-icon-small.svg`, `nucleon-project.svg`, `nucleon-project-small.svg`) and the splash SVGs (`splash.svg`, `splash-loading.svg`). The two scripts reproduce these files byte for byte with the same CairoSVG and cairo build: `brand.py` places the mark by the bounds of a 2048 px raster of it, so a different rasteriser can shift the transforms in the masters and splashes by a few hundredths. Review boards and icon sheets go to `build/branding/logo/` (untracked); they are written after the tracked SVGs and label their panels with DejaVu Sans if it is installed, falling back to Pillow's built-in bitmap font otherwise.

Other scripts in `tools/branding/logo/`:

| Script | Purpose |
| --- | --- |
| `word.py` | Draws the "nucleon" wordmark glyphs as lines and circular arcs. |
| `clean.py` | Builds exact flat-SVG geometry from lines and circles and refits it to short paths of `L` and `A` commands. |
| `sheet.py` | Writes dark review sheets of a mark at several sizes to `build/branding/logo/sheets/`. |
| `overlay.py` | Writes construction views (a horn mark with its implied triangle) to `build/branding/logo/overlays/`; it regenerates the mark there and leaves `concepts/` untouched. Valknut marks have no triangle and are rejected. |
| `refs/` | Reference screenshots (`valknut-bar-left.png`, `valknut-bar-right.png`) of two hand-edited valknut marks that the round 19 valknut concepts were redrawn from. |

## Provenance and licence

The art is original work, licensed GPL-3.0-or-later with the rest of the project. The wordmark was drawn from scratch by `word.py` as lines and circular arcs, in the manner of Herbert Bayer's 1925 Universal alphabet. No font file was used, so there is no font licence to record, and no font is needed at runtime because all lettering is outlined paths.
