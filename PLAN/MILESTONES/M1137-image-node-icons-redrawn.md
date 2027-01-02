# M1137 - Image Node Icons Redrawn

Member of F69 - Vector Icons: branches off and merges into `feature/f69-vector-icons` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E10 - UI Polish.

Redraws the 2D node icons that exist only as PNG in the style M1136 - Icon Accent Style settles, about 105 of them, and deletes the PNGs.

## Scope
**In:**
- Every PNG in `Gui/Resources/Images/NativeNodes/` without an SVG that belongs to an image node, and the PNG icons of the DropShadow, LightWrap, PIKColor and ZRemap PyPlugs.

**Out:**
- USD, geometry, VDB and built-in nodes, and nodes with no icon: M1138 - USD And Built-In Icons Redrawn.

**Edge cases:**
- An I-node (IBlur, IDefocus, IDistort, ITransform, ICornerPin, IErodeDilate) is its base icon plus the shared ramp strip.
- Icons that sit off-centre on purpose stay in the centring check's skip list.

**Assumptions:**
- The icon list was taken on 2026-12-27 from `feature/f35-pyro`. Re-list at claim: nodes added since then join the matching task.

## Phase 1137.1: Redraw
Every task follows `tools/icons/STYLE.md`: add `<Name>.svg`, point the node's `.icon` (or `getIconPath()`) at it, delete `<Name>.png`, and credit any adapted Lucide glyph in `SOURCES.txt`.

- [x] M1137.P1.T1 — Colour nodes
  - files: `Gui/Resources/Images/NativeNodes/` and `Engine/Nodes/` for Add, Clamp, ColorBalanceRGB, ColorCorrect, ColorEqualizer, ColorLookup, ColorMatrix, ColorWarp, Colorspace, ContrastTexture, Gamma, HSVTool, Invert, Multiply, Posterize, Threshold, ToneEqualizer, Unpremult
  - approach: accents carry the meaning here: hue tools use the hue accents, curves the red/green/blue ones, plain maths nodes none.
  - verify: `node_icons_present.py` and `NodeIconCentring` pass for these nodes, and a contact sheet shows each readable at 20 px.
  - size: L
- [x] M1137.P1.T2 — Filter nodes
  - files: the same two places for Bilateral, Bloom, Defocus, DenoiseProfiled, DirBlur, EdgeDetect, EdgePush, ErodeDilate, Glow, GodRays, IDefocus, IErodeDilate, Median, NeuralUpscale, Retouch, Sharpen, VectorBlur, ZDefocus
  - approach: one shared drop for blurs and one shared aperture hexagon for defocus, so families read together.
  - verify: as T1.
  - size: L
- [x] M1137.P1.T3 — Transform and distortion nodes
  - files: the same two places for AdjustBBox, AutoStraighten, CornerPin, Crop, ICornerPin, IDistort, ITransform, LensCorrect, LensDistortion, Mirror, Position, Reformat, STMap, SplineWarp, StillsCrop, VectorGenerator
  - approach: handles are drawn as the small squares the Geo icons use.
  - verify: as T1.
  - size: L
- [x] M1137.P1.T4 — Keyer, merge and channel nodes
  - files: the same two places for ColorDifferenceKeyer, Despill, Difference, Dissolve, HSVKeyer, ScreenPlate, Switch; `Gui/Resources/PyPlugs/{DropShadow,LightWrap,PIKColor,ZRemap}.{py,png}`
  - approach: keyers share one dropper and differ by accent and mark. `PIKColor.svg` exists; restyle it.
  - verify: as T1, and each PyPlug shows its icon.
  - size: L
- [x] M1137.P1.T5 — Time and generator nodes
  - files: the same two places for CheckerBoard, Constant, FrameBlend, FrameHold, FrameRange, NoTimeBlur, Noise, Radial, Ramp, Rectangle, Retime, SlitScan, TimeOffset, TimeWarp
  - approach: time nodes share one dial. Ramp and Noise may use a gradient or pattern fill built from `currentColor` with opacity; check Qt's SVG renderer draws it.
  - verify: as T1.
  - size: L
- [x] M1137.P1.T6 — Raw nodes
  - files: the same two places for RawCACorrect, RawColorCalibration, RawDenoise, RawHighlights, RawHotPixels, RawInputColor, RawNeuralDenoise, RawPrepare, RawTemperature, RawToImage
  - approach: a shared 2 x 2 or 3 x 3 Bayer tile from M1136 - Icon Accent Style's RawDemosaic sample, plus one mark each. The present PNGs are hard to tell apart at 20 px; the mark must fix that.
  - verify: as T1, and each is told apart from the others at 20 px on the contact sheet.
  - size: L
- [ ] M1137.P1.T7 — No image node PNG remains
  - files: `Tests/gui/node_icons_present.py`
  - approach: fail when a native image node's icon path is not SVG, with an allow-list for the USD and built-in ones that M1138 - USD And Built-In Icons Redrawn empties. Print an old-beside-new contact sheet for the UAT.
  - verify: the script passes, and fails when one node is pointed back at a PNG.
  - size: M

**Verification gate:** full ctest green; `node_icons_present.py` passes; an independent look at the full contact sheet at 20 px finds no icon unreadable or mistakable for another.

## Decisions
- 2027-01-02 — T1-T6 in 25cd21b451 (milestone/m1137-image-node-icons-redrawn): 84 icons redrawn, PNGs removed; no extra nodes found at the claim re-list. Followed STYLE.md over this file where they differ: no gradient for Ramp/Noise (stepped bands, dots), at most two accents (ColorLookup red and blue curves only). Raw nodes use a frameless 2x2 Bayer tile in the corner plus one mark. The six CurveNet*.svg that came in with main's merge (32d26d6881; main's icon sources, moved into NativeNodes by the F69 directory rename) fail the centring check; T7 recentres them.
