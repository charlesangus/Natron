# M1087 - Raw Grade

A grade node for raw images before demosaic: it works on the Bayer or X-Trans mosaic itself. Monochrome mode grades every photosite the same; Colour mode grades the red, green and blue photosites separately, as if they were the channels of an image. Asked for by the user in F45 - Stills Library's round-5 UAT (2026-12-25).

## Scope

**In:**
- A `RawGrade` node in the Raw menu, raw in and raw out at the prepared stage.
- Mode (Monochrome, Colour), Lift, Gain, Offset and Gamma: one value each in Monochrome, a red, green and blue value each in Colour.
- Bayer, X-Trans and linear (already demosaiced) raw data, on the CPU and the GPU, with bit-level parity inside a recorded tolerance.

**Out:**
- Adding the node to Develop RAW. It is a stand-alone stage a user inserts.
- Clamping, masks and a mix control. Later raw stages rely on values above 1 surviving.
- White balance: RawTemperature does that and writes its own metadata.

**Edge cases:**
- The source is at the raw stage (black not subtracted): fail with `RawMetadata::requireStage()`'s error, as RawTemperature does. Lift and gamma mean nothing on sensor units.
- A monochrome sensor (one channel, no CFA) in Colour mode: there is no colour to pick, so it uses the Monochrome values and shows a warning.
- Linear raw data with three channels: Colour applies per channel.
- Both greens of a Bayer cell take the green value.
- Negative values (noise below black) go through gamma as Grade passes them: unchanged by the power, never NaN.
- Gamma at or below 0 is raised to 0.01, as in Grade.
- Default values are an identity: the node returns its source image.

**Assumptions:**
- The formula is Grade's with a black point of 0 and a white point of 1: `pow(v * (gain - lift) + lift + offset, 1 / gamma)`.
- `raw/processed_maximum` should follow the grade so that RawHighlights still finds the clip level. T1 confirms how RawHighlights reads it.

## Phase 1087.1: The node

- [ ] M1087.P1.T1 — Add RawGrade on the CPU
  - files: new `Engine/Nodes/Raw/RawGrade.{h,cpp}`, `RawGrade.reg.inc` and `docs/RawGrade.md`; `Engine/CMakeLists.txt`; new `Tests/Native/NativeRawGrade_Test.cpp`
  - approach: follow `RawTemperature.{h,cpp}`, the nearest node (a per-photosite multiply at the prepared stage, `ImageNode<RawTemperatureOp>`), including `pullsInputsAtScaleOne()`, the CFA lookup through `RawLayout` and the stage check. Single-value knobs show in Monochrome and RGB knobs in Colour; switching modes keeps both sets. In `deriveOutputMetadata()` map each channel of `raw/processed_maximum` through the grade, as RawTemperature scales it (~711-727); leave `raw/wb_applied` and the white balance keys alone. Labels match script names. The docs state the formula, the stage and the edge cases above.
  - verify: gtests on synthetic Bayer (all four patterns), X-Trans, linear and one-channel sources: Monochrome equals the formula at every photosite; Colour changes only the photosites of the edited colour, also after an odd crop; defaults are an identity; a raw-stage source fails with the stage message; `raw/processed_maximum` is graded. `KnobLabelsTest` and the hash sweep pass.
  - size: L

- [ ] M1087.P1.T2 — GPU kernel
  - files: `Engine/Gpu/Kernels/rawprepare.slang`, `Engine/Gpu/Kernels/rawprepare.cmake`, `Engine/Nodes/Raw/RawGpuParams.h`, `Engine/Nodes/Raw/RawGrade.cpp`, new `Tests/Native/NativeRawGradeGpu_Test.cpp`
  - approach: add a `GradeOp` and a `rawgrade_wrapped` entry beside `TemperatureOp` / `rawtemperature_wrapped`, reading the colour from `RawLayout.colourAt()`. Pack lift, gain, offset and gamma per CFA colour, so Monochrome is the same kernel with equal values. Follow the lavapipe rules: no early returns in inlined helpers and no loops bounded by push constants.
  - verify: CPU and GPU agree within the tolerance Grade records for gamma, on the Bayer, X-Trans and linear fixtures with an odd crop; the node stays resident in a prepare, temperature, grade, demosaic chain, as `NativeRawChainGpu_Test.cpp` checks the others.
  - size: L

- [ ] M1087.P1.T3 — Icon and GUI check
  - files: `tools/icons/src/RawGrade.svg`, `Gui/Resources/Images/NativeNodes/RawGrade.png` and the resource list, new `Tests/gui/raw_grade.py`
  - approach: draw the icon in the Raw family's look and render it with the family's tool. The script puts RawGrade between RawTemperature and RawDemosaic on a small committed raw fixture, checks that Gain in Monochrome brightens the demosaiced image evenly, that a red Gain in Colour raises red far more than blue, and that the knobs shown follow Mode.
  - verify: the script and `Tests/gui/node_icons_present.py` pass in the gate; one screenshot of the panel in each mode goes to the user.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests --appimage --gui "Tests/gui/raw_grade.py Tests/gui/node_icons_present.py"` green; PR CI green; the user accepts the node in a UAT AppImage.

## Decisions
- 2026-12-25 — (user) The node has a Monochrome and a Colour mode, sits before demosaic and lives in the Raw menu.
- 2026-12-26 — (/cat-plan) It needs the prepared stage and ships on its own; F45 - Stills Library has landed.
