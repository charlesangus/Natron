# M1136 - Icon Accent Style

Member of F69 - Vector Icons: branches off and merges into `feature/f69-vector-icons` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E10 - UI Polish.

Settles the look the redrawn icons share: the single-colour line style of the Geo and Pyro icons, with one or two accent colours where colour carries meaning (user, 2026-12-27). Delivers the written style, the accent colours in code, and a sample sheet the user approves before the rest are drawn.

## Scope
**In:**
- A short style guide, an accent palette, correct disabled and themed drawing of accents, and about 14 sample icons.

**Out:**
- The full redraw: M1137 - Image Node Icons Redrawn and M1138 - USD And Built-In Icons Redrawn.
- Adding accents to icons that are already line drawings, unless the user asks when approving the sheet.

**Edge cases:**
- A disabled icon dims its accents as well as its lines.
- Accents must read on every node category colour and on light and dark themes, not only on the default grey.

## Phase 1136.1: Style
- [x] M1136.P1.T1 — Accent colours in ThemedIcon
  - files: `Gui/ThemedIcon.{h,cpp}`, the ThemedIcon gtest under `Tests/`
  - approach: SVGs keep `currentColor` for lines and use a small fixed set of accent hex values, listed once in `ThemedIcon`. `recolor()` leaves accents alone when enabled and blends them towards the base colour when disabled, by the same 40% rule as `themeDisabledColor()`. The On state keeps the selection colour for lines only. An SVG using a colour outside the palette fails a gtest that walks every shipped node icon.
  - verify: gtests cover enabled, disabled and On, and the palette walk.
  - size: M
- [x] M1136.P1.T2 — Style guide
  - files: `tools/icons/STYLE.md` (new), `Engine/Nodes/README.md` (link to it)
  - approach: 24 x 24 viewBox, 2-unit round strokes, `currentColor`, content centred, at most two accents, accents only where colour is the meaning (keyers green, hue and saturation tools, channel tools red/green/blue, raw nodes a Bayer accent), shared glyphs for families (blur drop, time dial, I-node ramp strip, keyer dropper), and legibility at 20 px. Name no other application.
  - verify: each rule can be checked against the samples in T3.
  - size: M
- [x] M1136.P1.T3 — Sample sheet for approval
  - files: `Gui/Resources/Images/NativeNodes/{Blur,IBlur,Grade,Merge,Saturation,HueCorrect,ColorWheel,Keyer,ScreenKeyer,RawDemosaic,Transform,TimeBlur,NeuralDenoise,Premult}.svg` (new)
  - approach: draw the 14, keeping each design recognisable from its PNG. Render a sheet that shows old beside new at 20, 40 and 128 px, on the default node colour and on each category colour, enabled and disabled. Send it to the user and set the row's `Needs: response`; revise until approved.
  - verify: the user approves the sheet; record the approval and any changes under `## Decisions`, and fold them into `STYLE.md`.
  - size: L

- [x] M1136.P1.T4 — Flip icon lines to a light or dark colour by contrast
  - size: M
  - files: `Gui/ThemedIcon.{h,cpp}`, the node graph icon draw (`Gui/NodeGraphPixmapItem*`, `Gui/NodeGui.cpp`, `Gui/NodeGraphLowDetailLayer.cpp`), `Tests/ThemedIcon_Test.cpp`, `tools/icons/sample_sheet.py`, `tools/icons/STYLE.md`
  - approach: Like node label text, pick the line colour per draw from the colour the icon sits on: a light and a dark variant of each icon, choosing whichever contrasts better with the background (the node colour, or the icon frame), including for disabled icons. Accents are unchanged. The cache keys by variant.
  - verify: gtests cover the choice on light, mid and dark backgrounds, enabled and disabled; the re-rendered sheet shows readable lines on every category colour.
- [x] M1136.P1.T5 — TimeBlur ticks follow the circle
  - size: S
  - files: `Gui/Resources/Images/NativeNodes/TimeBlur.svg`
  - approach: Draw the dial's ticks as short arcs or dashes running along the circle, as in the old icon, not radial ticks.
  - verify: the re-rendered sheet; `recentre_icons.py --check` passes.

**Verification gate:** the ThemedIcon gtests and `NodeIconCentring` pass; the user has approved the sample sheet.

## Decisions
- 2026-12-27 — line style with colour accents (user): chosen over tracing the coloured icons faithfully and over one plain line style.
- 2026-12-31 — P1.T1/P1.T2 in fe694bdbff: accents red #ff2a3d, green #14a02a, blue #2b86ff, exact lowercase hex; disabled dims accents 40% toward the theme base. P1.T3 sheet sent to the user (build/m1136-sheet/); awaiting approval.
- 2026-12-31 — Sample sheet (user): ColorWheel accents, ScreenKeyer design and the other accents approved. Lines that vanish on light node colours: flip to a light or dark line colour by contrast, as text does (P1.T4). TimeBlur: keep the ticks running around the circle, not radial (P1.T5). Sheet re-sent after both for a final look.
- 2026-12-31 — P1.T3 in a4f4bf15e4; P1.T4/P1.T5 in 831f6470d8 (line colour by the node label's WCAG rule, now shared by labels and icons; TimeBlur 8 tangential arcs). Remote fast ctest ThemedIcon|NodeIconCentring|NodeGui 5/5.
- 2027-01-01 — Revised sample sheet approved (user); gate passes with ThemedIcon + NodeIconCentring 5/5 on 831f6470d8.
