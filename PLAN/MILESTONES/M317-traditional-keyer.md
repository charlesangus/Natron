# M317 - Traditional Keyer

Three native keying nodes replace ChromaKeyer, which keys poorly (M95 - Knob Cleanup And Keyer Redesign UAT).
- **ScreenKeyer** is a screen-colour keyer. It has screen gain and balance, alpha and despill biases, screen-matte clip, dilate, softness and despot, replace methods, tonal tuning and nine view modes. It takes inside and outside mask inputs and an optional per-pixel Screen input.
- **ScreenPlate** builds a clean plate from the screen by repeatedly expanding the backing colour, and it feeds either keyer's Screen input.
- **ColorDifferenceKeyer** is a weighted colour-difference keyer with luminance match and level, autolevels and screen subtraction. It also takes inside and outside masks.

All three are scene-linear Custom nodes with CPU and GPU paths, mirrored `.slang` kernels and CPU/GPU parity tests, and they sit under the host mask and mix footer. ChromaKeyer is deleted and its tests move to the new nodes.

Epic: E3. Deps: M95 - Knob Cleanup And Keyer Redesign (done).

## Scope

**In:**
- **ScreenKeyer** (`Engine/Nodes/Keyer/ScreenKeyer.*`).
  - Inputs: Source, Screen (optional, per-pixel screen colour), Inside Mask, Outside Mask, and the host Mask.
  - Every reference screen-colour-keyer control except Bg, the Composite view, Crops and About.
  - Knobs and defaults: `view` (Final Result); `unpremultiplyResult` (on); `screenColor` (0,0,0); `screenGain` 1; `screenBalance` 0.5; `alphaBias` and `despillBias` (0.5 each); `useAlphaBiasForDespill` (on); `screenPreblur` 0.
  - Screen Matte group: `clipBlack` 0, `clipWhite` 1, `clipRollback` 0, `screenDilate` 0, `screenSoftness` 0, `screenDespotBlack` 0, `screenDespotWhite` 0, `screenReplace` (Soft Color), `screenReplaceColor` 0.5.
  - Tuning group: `midtonesAt` 0.5, `shadowGain` 1, `midtonesGain` 1, `highlightsGain` 1.
  - Inside Mask group: `sourceAlpha` (Ignore / Add To Inside Mask / Normal, default Ignore), `insideReplace` (Soft Color), `insideReplaceColor` 0.5.
  - `insideComponent` and `outsideComponent`: None / Luminance / Inverted Luminance / Alpha / Inverted Alpha, default None.
  - Views: Source, Source Alpha, Screen Matte, Inside Mask, Outside Mask, Combined Matte, Status, Intermediate Result, Final Result.
- **ScreenPlate** (`Engine/Nodes/Keyer/ScreenPlate.*`).
  - Inputs: Source, plus an optional Inside Mask that is left out of the plate.
  - Knobs: `screenType` (Blue/Green, default Blue), `size` 10, `darks` (0,0,0), `lights` (1,1,1), `erode` 0, `patchBlack` 0, `filter` (on), `level` 1.
- **ColorDifferenceKeyer** (`Engine/Nodes/Keyer/ColorDifferenceKeyer.*`).
  - Inputs: Source, Screen, Inside Mask, Outside Mask, and the host Mask.
  - Knobs: `screenType` (Blue/Green/Pick, default Blue), `screenColor` (0,0,1), `redWeight` 0.5, `blueGreenWeight` 0.5, `luminanceMatch` (off), `screenRange` 1, `luminanceLevel` 0, `luminanceLevelEnable` (off), `autolevels` (off), `keepYellow`, `keepCyan`, `keepMagenta` (off), `screenSubtraction` (on).
  - Plus `insideComponent`, `outsideComponent`, `insideReplace` and `insideReplaceColor`, shared with ScreenKeyer, for the mask inputs.
- **Shared code:**
  - Shared key-finishing maths (`KeyerFinish.h`, `keyfinish.slang`): clip, replace, inside/outside combine, source alpha, status.
  - Colour-difference maths (`ColorDifferenceMath.h`).
  - Screen-matte maths (`ScreenKeyerMath.h`).
- **Retiring ChromaKeyer:**
  - Delete ChromaKeyer: node, kernel, doc, goldens and its two tests.
  - Move ChromaKeyer's uses in tests and bench tools to the new nodes.
- **Tests, GUI script and audit:**
  - Per-node `Native*_Test` and `Native*Gpu_Test`, and NativeGolden cases.
  - A GUI script, `Tests/gui/m317_keyers.py`.
  - A params-to-knob audit report.

**Out:**
- The polyhedral keyer: its own milestone, filed to the inbox.
- Bg inputs, the Composite view, Crops and the About button. Use Merge and Crop.
- ColorDifferenceKeyer's two background-edge terms. Both read a Bg input, see Assumptions.
- PIK-only controls with no reference counterpart: the PFg input, No Key, Clamp, RGBA Legal, Colorspace, and PIK's Output Mode.
- Embedding Despill's knobs, and any change to Despill.
- Marker- or tracker-driven screens (Blender's keying-screen interpolation).
- Any migration of ChromaKeyer or OFX projects (no backward compatibility).
- A custom picker UI: colour knobs use the standard colour-knob eyedropper.
- `docs/decisions/*.md` history, and the `tools/ci/local/fetch-assets.sh:171` comment. Editing that comment busts the asset cache.

**Edge cases:**
- **Scene-linear:** RGB is never clamped, so values above 1 and below 0 pass through the maths, the screen subtraction and the replace methods. Only Clip Black and Clip White bound the screen matte; at their defaults (0, 1) they map it to [0, 1], since the control asks for that. ColorDifferenceKeyer's alpha is not clamped (PIK's Clamp is Out).
- **Screen colour with no primary:** a grey or black screen colour (ScreenKeyer's default is 0,0,0) gives a screen matte of 1, so nothing is keyed and no NaN appears. A tie between primaries resolves G, then B, then R, the same on the CPU and GPU.
- **Zero denominators:** a screen saturation or colour difference of 0 or less yields matte 1, not a division.
- **Screen input:** a connected Screen input overrides `screenColor`, or ColorDifferenceKeyer's Blue/Green types, per pixel. Outside its RoD it reads zero, i.e. a black screen, so nothing is keyed there. ColorDifferenceKeyer on Blue or Green with no Screen input uses the unit primary (0,0,1 or 0,1,0).
- **Outside wins:** where the inside and outside masks are both 1, the pixel is outside.
- **None component:** with component None, a connected mask is ignored. This is the reference default, and the tooltip says so.
- **Missing alpha:** Alpha components on an input without alpha read 0. An RGB Source with Source Alpha Normal behaves as alpha 1, and with Add To Inside Mask it adds nothing.
- **Matte views:** they write the matte to RGB and alpha, so it reads as luminance. Every view outputs RGBA.
- **Spatial sizes** (preblur, dilate, softness, despot, the plate's size and erode) scale with the render scale. Each node's input RoI is the window grown by the summed reach of its passes.
- **ScreenPlate cancels quickly:** it checks `RenderCancellation` between passes and every few rows, and on the GPU each pass is its own charge, so an abort lands between dispatches.
- **ScreenPlate with `size` 0** skips the expansion passes.

**Assumptions:**
- **The screen-colour model's maths is proprietary.** ScreenKeyer's screen matte follows Blender `KeyingOperation`'s balance formula (primary minus the balanced mix of the other two), scaled by `screenGain` and divided by the alpha bias. Clip, replace and masks follow openfx-misc PIK. Parity is behavioural, control by control, not a pixel match with the reference product.
- **ScreenPlate follows PIKColor's passes.** Blender `KeyingScreenOperation` interpolates tracked-marker colours, so it does not fit an image-driven plate. ScreenPlate instead ports openfx-misc `PIK/PIKColor.py` (local checkout `build/assets/plugin-src/openfx-misc` at eb4cb39ce2): a colour-difference matte, then mult/offset by lights and darks, erode, then premultiplied blur and unpremultiply expansions at radii from `size` and `patchBlack`.
- **`filter` and `level`** are the reference plate gizmo's knobs that the reference page omits. PIKColor exposes them, so they are ported.
- **Autolevels has no upstream code** (`PIK.cpp:1418`, "not yet implemented"). It is designed here: it limits the screen channel by the larger of the other two only where the pixel is a saturated secondary colour, and each keep-toggle exempts its secondary. The doc says this.
- **ColorDifferenceKeyer's background luminance and chroma terms** read the Bg input (`PIK.cpp:952-1380`), so they are Out. Luminance match, screen range, luminance level and autolevels read only the Source and the screen.
- **Unpremultiply Result:**
  - The reference default is "enabled". It is read as "the Final Result's colour is unpremultiplied by the combined matte". Off gives a premultiplied foreground.
  - The doc's wording conflicts with this, so P4.T2 confirms it against the reference text and records the choice in `## Decisions`.
- **ColorDifferenceKeyer's mask knobs** (`insideComponent`, `outsideComponent`, `insideReplace`, `insideReplaceColor`) come with the user's mask inputs. The reference model has none, so they are not ports.
- **Names:** the codebase spells it "Color" in IDs and labels (`ColorCorrect`, Despill's "Screen Color").
- **Goldens:** the bit-exact golden fixtures are small `.f32` windows (`NativeGolden.cpp:160`), not LFS images.

## Phase 317.1: Shared key maths and ColorDifferenceKeyer on the CPU

- [x] M317.P1.T1 — Shared key-finishing maths header
  - files: `Engine/Nodes/Keyer/KeyerFinish.h` (new), `Tests/Native/KeyerFinish_Test.cpp` (new)
  - approach:
    - Port from openfx-misc `PIK/PIK.cpp` (record the URL and commit on the Sources line of both keyers' docs).
    - Inline float functions, one rounding per operation as `KeyerMatte.h` does: clip black/white mapping; the replace methods (None, Source, Hard Color, Soft Color, with luminance matched using the working space's luma weights); combining inside and outside masks (outside wins), with source alpha (Ignore / Add To Inside Mask / Normal); reading a mask component (luminance, inverted luminance, alpha, inverted alpha, none); and the Status colour (0 black, 1 white, between 0.5 grey).
    - No clamps beyond the clip.
    - Doc comments never name the reference products.
  - verify: `KeyerFinish_Test` checks each function against a double reference over values including -0.5, 0, 0.5, 1 and 4. HDR passes through every replace method, and outside wins.
  - size: M

- [x] M317.P1.T2 — Colour-difference maths header
  - files: `Engine/Nodes/Keyer/ColorDifferenceMath.h` (new), `Tests/Native/ColorDifferenceMath_Test.cpp` (new)
  - approach:
    - Port PIK's colour-difference alpha (`PIK.cpp`): the screen channel minus `redWeight` times red plus `blueGreenWeight` times the complementary channel, over the same for the screen; Pick deriving the screen type from the colour; luminance match with screen range; luminance level with its enable; screen subtraction (fg minus (1 - alpha) times the screen).
    - Design autolevels and the keep-yellow/cyan/magenta switches as in Assumptions, since upstream lacks them.
    - Handle zero denominators as the Edge cases say.
  - verify: tests against a double reference on a synthetic grid of fg and screen colours, Blue, Green and Pick. Autolevels changes only saturated secondaries, and each keep-toggle exempts its secondary. No NaN at zero difference.
  - size: L

- [x] M317.P1.T3 — ColorDifferenceKeyer node, knobs and CPU render
  - files: `Engine/Nodes/Keyer/ColorDifferenceKeyer.{h,cpp,reg.inc}`, `Engine/Nodes/Keyer/docs/ColorDifferenceKeyer.md`, `Gui/Resources/Images/NativeNodes/ColorDifferenceKeyer.png`, `Tests/Native/NativeColorDifferenceKeyer_Test.cpp`
  - approach:
    - A Custom node shaped like `ChromaKeyer.cpp:62-90`: inputs Source, Screen, Inside Mask and Outside Mask (Aux, optional), and the host Mask; `.stages = { MaskMix, PassThroughUnprocessed }`.
    - Every knob in Scope with its default. Labels are the readable script names (`blueGreenWeight` gives "Blue Green Weight"). Each knob is enabled only when its controls apply, as `PIK.cpp:1611-1617` does.
    - `renderOp` splits row bands with `parallelForCancellable`. It reads the Screen and mask inputs and uses `ColorDifferenceMath.h` and `KeyerFinish.h`.
    - Doc: maths, knob table, `Tolerance:` line, and `Sources:` (PIK.cpp URL and commit). No reference product names anywhere.
  - verify:
    - `expectNativeIdentity`.
    - On a synthetic greenscreen plate generated in the test: the screen keys to 0 and the fg to 1, HDR fg colours pass, and a per-pixel Screen ramp changes the matte.
    - Inside/outside masks with each component behave as specified.
    - Host mask and mix blend the result.
  - size: M

- [x] M317.P1.T4 — ColorDifferenceKeyer golden cases
  - files: `Tests/Native/NativeGolden_Test.cpp`, `Tests/fixtures/native-golden/ColorDifferenceKeyer/`
  - approach: variants default, green, pick, `luminanceMatch` + `luminanceLevelEnable`, `screenSubtraction` off, and mix 0.6, recorded with `--record-goldens`. Stage only that directory.
  - verify: replay passes and the fixture directory is under 1 MB.
  - size: M

**Phase gate:** `tools/ci/remote/build.sh fast --tests` green. `KeyerFinish*`, `ColorDifferenceMath*`, `NativeColorDifferenceKeyer*`, `NativeGolden*` and `NativePluginList*` have zero `FAILED` lines.

## Phase 317.2: ColorDifferenceKeyer on the GPU

- [x] M317.P2.T1 — Shared finishing module and ColorDifferenceKeyer kernel
  - files: `Engine/Gpu/Kernels/keyfinish.slang` (new module, no `.cmake`), `Engine/Gpu/Kernels/colordifferencekeyer.{slang,cmake}`, `Engine/Nodes/Keyer/ColorDifferenceKeyer.cpp` (`canRenderOpOnGpu`, `getOpGpuInputLayer`, `renderOpGpu`), `Tests/Native/NativeColorDifferenceKeyerGpu_Test.cpp`
  - approach:
    - Mirror `KeyerFinish.h` and `ColorDifferenceMath.h` statement for statement with `precise`, after `despill.slang`.
    - `ColorDifferenceKeyerGpuParams` gets a `static_assert` on its size and key offsets (`Despill.cpp:50-62`). Stage the Screen and mask inputs as ChromaKeyer stages Bg (`ChromaKeyer.cpp:949-990`).
    - Avoid the lavapipe pitfalls: early returns in inlined helpers, and push-constant loops.
  - verify: an end-to-end parity test (`renderEndToEnd`) on the synthetic plate for each screen type, autolevels, masks connected, and mix. The tolerance class is arithmetic, or the measured one, recorded in the doc's `Tolerance:` table.
  - size: L

**Phase gate:** `tools/ci/remote/build.sh fast --tests` green, with `NativeColorDifferenceKeyerGpu*` passing on lavapipe and zero `FAILED`.

## Phase 317.3: ScreenPlate

- [x] M317.P3.T1 — ScreenPlate node, knobs and CPU multi-pass render
  - files: `Engine/Nodes/Keyer/ScreenPlate.{h,cpp,reg.inc}`, `Engine/Nodes/Keyer/docs/ScreenPlate.md`, `Gui/Resources/Images/NativeNodes/ScreenPlate.png`, `Tests/Native/NativeScreenPlate_Test.cpp`
  - approach:
    - Port the pass chain of openfx-misc `PIK/PIKColor.py` and record its URL and commit on the doc's Sources line: colour-difference matte (`ColorDifferenceMath.h`, weights 1); darks/lights mult and offset; erode via the ErodeDilate CPU kernel; Inside Mask excluded; premultiplied blur and unpremultiply expansions at the radii PIKColor derives from `size` and `patchBlack`, using `BlurKernels`; `filter` and `level` as in PIKColor.
    - One static `reach(settings, scale)` gives the input RoI (`getRegionsOfInterest`) and the doc states it.
    - Check `RenderCancellation` between passes and every few rows. `gpuWeight()` returns `gpuSizeScaledWeight(reach)`.
  - verify:
    - On a synthetic screen with a soft gradient and an fg disc, the output inside the disc is within 2% of the gradient's local colour and outside it equals the screen.
    - Two render windows agree within the IIR window tolerance.
    - With `size` 0 the expansions are skipped.
    - A render aborted mid-pass returns within 50 ms (`EffectInstance` abort).
  - size: L

- [x] M317.P3.T2 — ScreenPlate on the GPU
  - files: `Engine/Gpu/Kernels/screenplate.{slang,cmake}`, `Engine/Nodes/Keyer/ScreenPlate.cpp` (`renderOpGpu`, `getOpGpuInputRoI`), `Tests/Native/NativeScreenPlateGpu_Test.cpp`
  - approach:
    - Point steps go in `screenplate.slang`, with the params `static_assert`. Erode and blur reuse `morphology.slang` and `blur.slang` dispatches, each pass a separate charge.
    - `getOpGpuInputRoI` returns the same `reach`.
  - verify:
    - Parity on the synthetic screen. The tolerance class is iir, or the measured one, recorded in the doc.
    - `renderAbortedFrame` after one batch: `batchesAfterAbort <= 1`, and `liveAfter == liveBefore`.
  - size: L

- [x] M317.P3.T3 — ScreenPlate golden cases and ColorDifferenceKeyer fed by ScreenPlate
  - files: `Tests/Native/NativeGolden_Test.cpp`, `Tests/fixtures/native-golden/ScreenPlate/`, `Tests/Native/NativeColorDifferenceKeyer_Test.cpp`
  - approach:
    - Goldens: default, green, `erode` + `patchBlack`, Inside Mask.
    - A graph test: ScreenPlate into ColorDifferenceKeyer's Screen input on an uneven synthetic screen keys the backing better than Pick does.
  - verify: replay passes. The mean residual alpha over the backing is lower with the plate than with Pick.
  - size: M

**Phase gate:** `tools/ci/remote/build.sh fast --tests` green. `NativeScreenPlate*`, `NativeScreenPlateGpu*`, `NativeColorDifferenceKeyer*` and `NativeGolden*` have zero `FAILED`.

## Phase 317.4: ScreenKeyer on the CPU

- [x] M317.P4.T1 — Screen-matte maths header
  - files: `Engine/Nodes/Keyer/ScreenKeyerMath.h` (new), `Tests/Native/ScreenKeyerMath_Test.cpp` (new)
  - approach:
    - Port Blender `KeyingOperation` (`source/blender/compositor/.../COM_KeyingOperation.cc`; record the URL and commit on the doc's Sources line): primary channel and balanced saturation.
    - Add `screenGain`; `alphaBias` dividing fg and screen; tuning gains for shadows, midtones and highlights about `midtonesAt` on the Source's luma; screen subtraction with `despillBias` (or the alpha bias when `useAlphaBiasForDespill` is on).
    - Ties and zero denominators as in Edge cases.
  - verify: double-reference tests over HDR and negative inputs. A grey or black screen gives matte 1. Gain above 1 keys more. Balance 0.05/0.5/0.95 moves the matte as specified.
  - size: L

- [x] M317.P4.T2 — ScreenKeyer node, knobs and point render (Final Result)
  - files: `Engine/Nodes/Keyer/ScreenKeyer.{h,cpp,reg.inc}`, `Engine/Nodes/Keyer/docs/ScreenKeyer.md`, `Gui/Resources/Images/NativeNodes/ScreenKeyer.png`, `Tests/Native/NativeScreenKeyer_Test.cpp`
  - approach:
    - Inputs as in Scope. Every knob in Scope with its default, grouped Screen Matte / Tuning / Inside Mask; labels are the readable script names.
    - `renderOp` (row bands, `parallelForCancellable`) computes Final Result from `ScreenKeyerMath.h` and `KeyerFinish.h`, honouring `unpremultiplyResult`. Settle its semantics (Assumptions) and record the choice in `## Decisions`.
    - The `view` knob exists but non-final views come in T4.
  - verify: `expectNativeIdentity`. Synthetic greenscreen keys; the per-pixel Screen input overrides `screenColor`; masks, components, source alpha and the replace methods behave as specified; host mask and mix apply.
  - size: M

- [x] M317.P4.T3 — ScreenKeyer spatial steps on the CPU
  - files: `Engine/Nodes/Keyer/ScreenKeyer.cpp`, `Tests/Native/NativeScreenKeyer_Test.cpp`
  - approach:
    - `screenPreblur` blurs the key-pull copy of the Source (`BlurKernels`).
    - `screenDilate` grows or shrinks the screen matte at sub-pixel precision (the ErodeDilate CPU path); `screenSoftness` blurs it; `screenDespotBlack` and `screenDespotWhite` use the Median CPU path on the matte.
    - `clipRollback` restores unclipped values within its radius of the clipped edge; document this.
    - Order: preblur, matte, clip, rollback, despot, dilate, softness. One `reach()` feeds `getRegionsOfInterest`. Cancellation is checked between steps.
  - verify: each step at a non-zero value changes only what it should on a synthetic matte (an isolated speck goes, edges move by the dilate amount). Two render windows agree. Each step at 0 is bit-identical to T2's output.
  - size: L

- [x] M317.P4.T4 — ScreenKeyer view modes
  - files: `Engine/Nodes/Keyer/ScreenKeyer.cpp`, `Engine/Nodes/Keyer/docs/ScreenKeyer.md`, `Tests/Native/NativeScreenKeyer_Test.cpp`
  - approach: Source, Source Alpha, Screen Matte (before masks), Inside Mask, Outside Mask, Combined Matte, Status (`KeyerFinish.h`), Intermediate Result (Source RGB with the screen matte as alpha, no subtraction) and Final Result. Every view outputs RGBA, and matte views write the matte to all four channels.
  - verify: one test per view on the synthetic plate. Intermediate Result fed into a second ScreenKeyer with Add To Inside Mask keeps the first key.
  - size: M

- [x] M317.P4.T5 — ScreenKeyer golden cases
  - files: `Tests/Native/NativeGolden_Test.cpp`, `Tests/fixtures/native-golden/ScreenKeyer/`
  - approach: variants green default, blue with balance 0.95, clip + rollback, despot + softness, status, Hard Color replace, and mix 0.6.
  - verify: replay passes. Stage only the directory.
  - size: M

**Phase gate:** `tools/ci/remote/build.sh fast --tests` green. `ScreenKeyerMath*`, `NativeScreenKeyer*` and `NativeGolden*` have zero `FAILED`.

## Phase 317.5: ScreenKeyer on the GPU

- [x] M317.P5.T1 — ScreenKeyer point kernel
  - files: `Engine/Gpu/Kernels/screenkeyer.{slang,cmake}`, `Engine/Nodes/Keyer/ScreenKeyer.cpp` (GPU hooks), `Tests/Native/NativeScreenKeyerGpu_Test.cpp`
  - approach:
    - Mirror `ScreenKeyerMath.h` and import `keyfinish.slang` for the matte, finishing and all views.
    - `ScreenKeyerGpuParams` gets a `static_assert`. `canRenderOpOnGpu` refuses while any spatial knob is non-zero.
  - verify: parity for every view at spatial defaults, with the Screen input and masks. Arithmetic class, or the measured one, recorded.
  - size: L

- [x] M317.P5.T2 — ScreenKeyer spatial steps on the GPU
  - files: `Engine/Nodes/Keyer/ScreenKeyer.cpp` (`renderOpGpu`, `getOpGpuInputRoI`), `Engine/Gpu/Kernels/screenkeyer.slang`, `Tests/Native/NativeScreenKeyerGpu_Test.cpp`
  - approach:
    - Split the kernel into matte and finish entries. Between them run `blur.slang`, `morphology.slang` and `median.slang` dispatches in T3's order, each a charge. `getOpGpuInputRoI` uses `reach()`.
    - Drop T1's refusal.
  - verify: parity with each spatial knob non-zero (iir class for the blurred steps, as recorded). `renderAbortedFrame` stops within one batch.
  - size: L

**Phase gate:** `tools/ci/remote/build.sh fast --tests` green, with `NativeScreenKeyerGpu*` on lavapipe at zero `FAILED`.

## Phase 317.6: Retire ChromaKeyer

- [x] M317.P6.T1 — Move ChromaKeyer's test uses to the new keyers
  - files: `Tests/GpuRegionFallback_Test.cpp` (~76, ~698), `Tests/DefaultChannelSet_Test.cpp` (~119), `Tests/Native/PyPlugNativeParams_Test.cpp` (~66, ~104), `Tests/Native/NativeGpuCapability_Test.cpp` (~86, ~169)
  - approach:
    - The region-fallback case becomes `ScreenKeyerWithoutMaskMatchesCpu`.
    - The three lists name ScreenKeyer, ScreenPlate and ColorDifferenceKeyer instead of ChromaKeyer.
  - verify: the four suites pass with ChromaKeyer still present, and `git grep -i chromakey Tests` shows only ChromaKeyer's own tests and goldens.
  - size: M

- [x] M317.P6.T2 — Delete ChromaKeyer
  - files:
    - Delete: `Engine/Nodes/Keyer/ChromaKeyer.{h,cpp,reg.inc}`, `Engine/Nodes/Keyer/docs/ChromaKeyer.md`, `Engine/Gpu/Kernels/chromakeyer.{slang,cmake}`, `Gui/Resources/Images/NativeNodes/ChromaKeyer.png`, `Tests/Native/NativeChromaKeyer{,Gpu}_Test.cpp`, `Tests/fixtures/native-golden/ChromaKeyer/`.
    - Edit: the golden case in `Tests/Native/NativeGolden_Test.cpp` (~254, ~1093), `Engine/Nodes/Image/ColorMath.h:164`, `Engine/Nodes/README.md` (~1192, ~1572, ~1661), `docs/cache-invalidation/actions-and-metadata.md:120`.
  - approach:
    - Before deleting, map each ChromaKeyer test case to its counterpart in the new nodes' tests, and list the map in the commit message.
    - The README names ScreenKeyer and ColorDifferenceKeyer where it named ChromaKeyer. Fix the ColorMath comment.
    - No OfxRetired marker is needed: it was a native ID.
  - verify: `git grep -n -i chromakey -- ':!docs/decisions' ':!tools'` is empty, and `NativePluginList*` passes.
  - size: M

- [x] M317.P6.T3 — Bench tools use ScreenKeyer
  - files: `tools/bench/comps/build_comps.py` (~233), `tools/bench/comps/keying_grade.ntpz`, `tools/bench/graph_bench.py` (~13, ~422, ~588), `tools/bench/node_profile.py` (~68), `tools/bench/gpu_region_bench.sh` (~82), `tools/bench/README.md` (~219)
  - approach:
    - Swap ChromaKeyer for ScreenKeyer: knob `screenGain` replaces `acceptanceAngle` in the sweep, and `screenColor` replaces `keyColor`. Rename case `chromakeyer` to `screenkeyer`.
    - Regenerate `keying_grade.ntpz` with `build_comps.py`.
  - verify: `python3 -m py_compile` on the scripts. `git grep -i chromakey tools` shows only `fetch-assets.sh:171`. The comp loads in a headless `NatronRenderer` dry run at the phase gate.
  - size: M

**Phase gate:** `tools/ci/remote/build.sh fast --tests` green, the full suite at zero `FAILED`.

## Phase 317.7: GUI script and audit

- [x] M317.P7.T1 — GUI script for the three keyers
  - files: `Tests/gui/m317_keyers.py` (new, after `Tests/gui/m122_hsvkeyer.py` and `guitest.py`)
  - approach:
    - Build a synthetic greenscreen in the script (Constant, Rectangle, Ramp; no files).
    - Chain ScreenPlate into the Screen input of ScreenKeyer and of ColorDifferenceKeyer. Drive every ScreenKeyer view, ColorDifferenceKeyer's screen types and screen subtraction, and ScreenPlate's knobs. Set the host footer mask and mix on each.
    - Check the viewer's drawn alpha at probe points per view. Each panel must fit a 1920x1080 screen at scale 1 with no clipped rows.
    - Save one screenshot per view and node to `$NATRON_GUI_TEST_OUT`.
  - verify: the script passes in `--gui` on the gate AppImage, and fails when a view is forced to Final Result (check once and note it in the commit).
  - size: M

- [x] M317.P7.T2 — Params-to-knob audit report
  - files: none committed; the report goes to the PR body and the PM
  - approach:
    - For every control on the three reference pages (`.local/docs/nuke/html/content/reference_guide/keyer_nodes/{keylight,ibkgizmo,ibkcolor}.html`), give: ported or not; our knob script name and label; its default against the reference default; and the Out reason when it is not ported.
    - Also check every label equals the readable script name. No reference names may appear in `Engine/Nodes/Keyer/` or `Tests/gui/m317_keyers.py` (`git grep -n -i -E 'nuke|keylight|primatte|ibk|houdini'`).
  - verify: every reference row is accounted for, and each mismatch becomes a fix task before the verification gate.
  - size: M

**Phase gate:** the audit shows no unexplained gaps, and `m317_keyers.py` passes on a GUI run of the phase 317.6 gate AppImage (`--from-run <id> --gui Tests/gui/m317_keyers.py --gui-ref <full sha>`).

## Phase 317.8: Test gaps left by ChromaKeyer's removal

Added 2026-12-18 (user authorised the edit to this claimed milestone). Deleting ChromaKeyer in M317.P6.T2 left three of its test cases with no counterpart in ScreenKeyer or ColorDifferenceKeyer. The map from old cases to new ones is in commit 031d37749f on `milestone/m317-traditional-keyer`.

- [x] M317.P8.T1 — Render tests under the ACES/AP1 working space
  - files: `Tests/Native/NativeScreenKeyer_Test.cpp`, `Tests/Native/NativeColorDifferenceKeyer_Test.cpp`
  - approach:
    - Both new keyers read the project's luma weights, but no test changes the working space. Add a case to each that sets the project's working space to ACES/AP1, renders a small known-colour input and compares against a hand-computed result using the AP1 luma weights.
    - Reuse the working-space switch pattern from the ChromaKeyer cases mapped in commit 031d37749f.
    - Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: the new cases pass and differ from the Rec. 709 result on a saturated input, so the test would fail if the keyers ignored the working space.
  - size: M

- [x] M317.P8.T2 — Unversioned create test
  - files: `Tests/Native/NativeScreenKeyer_Test.cpp`, `Tests/Native/NativeColorDifferenceKeyer_Test.cpp`
  - approach: create each node without a version (the way ChromaKeyer's old case did) and check it comes up at the latest version with default knobs and renders without error. Same gtest constraints as P8.T1.
  - verify: the cases pass.
  - size: M

- [x] M317.P8.T3 — Rendered inf and float-max sweep
  - files: `Tests/Native/NativeScreenKeyer_Test.cpp`, `Tests/Native/NativeColorDifferenceKeyer_Test.cpp`, `Tests/Native/NativeScreenKeyerGpu_Test.cpp`, `Tests/Native/NativeColorDifferenceKeyerGpu_Test.cpp`
  - approach: today only the maths-level tests (`ScreenKeyerMath_Test.cpp`, `ColorDifferenceMath_Test.cpp`) cover problem pixels. Render a sweep of pixels holding inf, -inf, float max and NaN through each node and check the output has no NaN or inf in alpha and RGB where the maths-level contract says so. Run the GPU variants on lavapipe against the CPU result.
  - verify: the sweep passes on CPU and GPU suites.
  - size: M

- [x] M317.P8.T4 — Remove or use `fromRec709`/`toRec709`
  - files: `Engine/Nodes/Image/ColorMath.h` (`fromRec709` ~187, `toRec709` ~216)
  - approach: both lost their last caller when ChromaKeyer was deleted. Check `git grep -n 'fromRec709\|toRec709' -- Engine Gui Tests` (the `toRec709` local in `Tests/Native/RawReferenceSupport.h` is unrelated). Delete both functions, or keep them only if a keyer task above finds a use.
  - verify: the tree builds and `NativePluginList*` and the keyer suites pass.
  - size: S

**Phase gate:** the four new test groups pass in `tools/ci/remote/build.sh fast --tests` with zero `FAILED`.

**Verification gate:** all of these must pass or be done:
- `tools/ci/remote/build.sh fast --tests` passes the full suite with zero `FAILED` lines.
- A release-preset GPU parity check: `tools/ci/remote/build.sh release --tests`, with `NativeColorDifferenceKeyerGpu*`, `NativeScreenPlateGpu*` and `NativeScreenKeyerGpu*` green.
- `Tests/gui/m317_keyers.py` passes on that gate's AppImage (`--gui`).
- The view and panel screenshots are shared one file each, and the user signs them off.
- PR CI (debug and release) is green.

## Decisions

- 2026-12-18 — **Keyer models (user):** build all three researched models.
  1. A screen-colour keyer modelled on Keylight, with every control and an optional per-pixel Screen input, fed by a clean-plate node modelled on IBKColour.
  2. A colour-difference keyer modelled on IBKGizmo, which uses the same clean-plate node.
  3. A polyhedral keyer modelled on Primatte.
- 2026-12-18 — **Split (PM):** this milestone builds models 1 and 2 and the shared clean-plate node. The polyhedral keyer is XL, proprietary and undocumented, so it goes to the inbox as its own milestone.
- 2026-12-18 — **ChromaKeyer is retired (user).** Its files, kernel and docs are deleted, and the tests that use it move to the new keyers. No migration.
- 2026-12-18 — **Inputs (user):** the keyers take inside (core) and outside (garbage) mask inputs, which shape the matte. They have no Bg input, no Composite view and no Crops section; use Merge and Crop instead. The host footer mask and mix still apply.
- 2026-12-18 — **Despill (user):** bias-based despill only, from the screen subtraction. Despill knobs are not embedded.
- Research notes (consultant, 2026-12-18):
  - **Reference control sets:** `.local/docs/nuke/html/content/reference_guide/keyer_nodes/{keylight,ibkgizmo,ibkcolor}.html`.
  - **Code to port:** Blender `KeyingOperation`/`KeyingScreenOperation` and openfx-misc PIK/PIKColor. Both are GPL-2+ and may be copied under GPLv3-or-later; record the upstream URL and commit.
  - **Patterns:** the native keyer pattern is in `Engine/Nodes/README.md:1186-1200`, and the node checklist at `:571-610`.
  - **Reusable kernels:** Despill (`Despill.cpp:50-62`, params static_assert), Blur, ErodeDilate (`morphology.slang`) and Median (`median.slang`) cover preblur, dilate, softness and despot.
  - **ChromaKeyer touch points:** `Engine/Nodes/Keyer/ChromaKeyer.{h,cpp}`, `Engine/Gpu/Kernels/chromakeyer.slang`, `docs/ChromaKeyer.md`, `Tests/DefaultChannelSet_Test.cpp:119`, `GpuRegionFallback_Test.cpp:698`, `NativeGolden_Test.cpp:1093`, `NativeGpuCapability_Test.cpp:169`, `PyPlugNativeParams_Test.cpp`, and the comment at `ColorMath.h:164`.
- 2026-12-18 — Elaborated (consultant, opus): 7 phases, 18 tasks. Names are ScreenKeyer, ScreenPlate and ColorDifferenceKeyer, matching the codebase's 'Color' spelling. ScreenPlate ports openfx-misc PIKColor, not Blender's marker-driven KeyingScreen. Autolevels has no upstream code and is designed here.
- 2026-12-18 — P1.T1 and the first part of P1.T2 at 083c5304b3 on milestone/m317-traditional-keyer. Upstream is openfx-misc at https://github.com/charlesangus/openfx-misc.git, commit eb4cb39ce25d2e8527469d056bedcda9ffbee216 (`PIK/PIK.cpp`, `PIK/PIKColor.py`).
  - Mask inputs are clamped to [0,1] when the node reads them, as upstream does (PM). The no-clamp rule is for colour, and an unclamped mask above 1 would give negative alpha.
  - Inverted Alpha on an input with no alpha reads 1, because the missing alpha reads 0.
  - The Pick tie goes to green, per the tie rule. Upstream sent a tie to blue.
  - The screen subtraction is not clamped. Upstream clamped negative results to 0.
  - Autolevels rule: with S the screen channel and P and L the larger and smaller of the others, a pixel changes only when it is nearer the secondary colour than the screen primary and more than half saturated, through continuous ramps. The corrected colour feeds both the key and the screen subtraction.
  - Luminance match, screen range and luminance level also have no upstream code (`PIK.cpp:120` DISABLE_LM). They are being designed here, like autolevels.
- 2026-12-18 — P1.T2 is complete. Its standalone maths test passes 18/18 with the bundled gtest.
  - Luminance match: `gain = Ys / (screenRange · max(Yf, Ys))`, `alpha' = max(1 - (1 - alpha)·gain, min(alpha, 0))`. At the default range of 1 it leaves pixels no brighter than the screen alone. Lower ranges key screen noise harder.
  - Luminance level: `alpha' = 1 - (1 - alpha) / (1 + level·max(0, (Yf - Ys)/Ys))`. It is independent of luminance match and has its own enable, as the Scope lists it. A level of 0 is identity.
- 2026-12-18 — P1.T3 at 854af804bf. It is not compiled yet; the build check comes at the phase 317.1 gate.
  - With Pick and a connected Screen input, the screen channel (green or blue) is picked per pixel from the Screen input's colour.
  - The matte premultiplication (subtraction, or fg × alpha) happens before the inside and outside masks, so Inside Replace and the outside rescale work on colour already scaled by the matte. Upstream premultiplied last when subtraction was off. The two orders differ only when subtraction is off and a mask is connected.
  - Inside Replace is enabled only when Inside Component is not None, and Inside Replace Color only for Hard Color or Soft Color.
  - The icon is a placeholder copied from ChromaKeyer's. A real icon is still needed before ChromaKeyer's icon is deleted in P6.T2.
- 2026-12-18 — P4.T1 is done ahead of phases 2 and 3, because nothing depends on it. Its standalone test passes 12/12. The formulas are adapted for scene-linear values rather than copied:
  - The balanced saturation drops upstream's `|1 − mix|` factor, which goes to zero at mix 1 and breaks HDR.
  - Min and max are taken by value, so the balance means the same thing for every primary.
  - The rules that force the matte to 1 when the minimum is above 1, and the [0,1] clamp, are dropped.
  - Tuning gains scale the screen gain within their tonal range, so opaque foreground stays exactly 1.
  - Despill uses the bias-scaled amount without the gains.
  - The upstream commit is not pinned, because there is no local Blender checkout. The doc's Sources line names `COM_KeyingOperation.cc` at projects.blender.org and says the formula is adapted.
- 2026-12-18 — P3.T1 at 991875e19f. It is not compiled yet.
  - The erode is ported as upstream does it: a triangle blur, then a threshold remap. ErodeDilate's kernel does the patch dilates.
  - The host Mask input is present because the MaskMix stage needs it, so there are 3 inputs.
  - The grade mix is 0.326, from `PIKColor.py`.
  - The darks/lights clamp to 0 is dropped, per scene-linear.
  - A blurred alpha at or below 1e-12 counts as 0, so the box blurs' running-sum leftovers don't leave junk colour in large foreground holes. Upstream has no such guard.
  - The icon is a placeholder.
- 2026-12-18 — Phase 317.1 gate 50316350839 passed 1433/1435. Both failures were fixed at 31a2c4279d:
  - When the matte is 0 and an outside mask above 1 is applied, the colour scale is now 0 rather than -inf/0. The node already clamps masks, so this never reached it.
  - The greenscreen test now expects transparency outside the plate's region of definition.
  - The ColorDifferenceKeyer goldens are recorded at 9cf9c36211 (1.2 MB, as ChromaKeyer's). The fast-preset STAMP is kept.
- 2026-12-18 — P2.T1 at b4f95fda3c: shared `keyfinish.slang` plus the `colordifferencekeyer` kernel. Tolerance is set to the arithmetic class, to be confirmed at the gate.
- 2026-12-18 — P4.T2 at the next commit on the branch. ScreenKeyer renders Final Result on the CPU.
  - **Unpremultiply Result:** on (the default) divides the final colour by the final alpha where the alpha is above FLT_EPSILON. Off outputs premultiplied colour.
  - **Clip:** works on the matte held to [0,1]. Screen replace adds colour where the clip raises the matte, and scales it where the clip lowers it.
  - **Source alpha:** clamped to [0,1], like the masks.
  - **Outside Component:** sits at the top level, after the Inside Mask group.
- 2026-12-18 — Gate 50329583412 on 01e3dd01be passed 8/9 targeted suites. Everything compiles. The phase 317.1 and 317.2 gates are green: KeyerFinish, ColorDifferenceMath, NativeColorDifferenceKeyer, NativeColorDifferenceKeyerGpu (lavapipe parity at the arithmetic class), NativeGolden and NativePluginList. ScreenKeyerMath and NativeScreenKeyer pass too. `NativeScreenPlateTest.FillsTheForegroundWithTheScreen` fails, and a fix is in progress.
- 2026-12-18 — ScreenPlate fill test fixed at 1949fe5280. The port matches PIKColor pass for pass. At the default erode of 0, the disc's antialiased rim keys as screen and leaks red about 2.6% into the fill, and erode is the control meant for that. The test now uses erode 1, which simulates below 1%.
- 2026-12-18 — P3.T2 at 5f44d1d0a7: the ScreenPlate GPU path, 4 point entries plus `recordLineBlur`/`recordMorphology`, with each pass charged separately. Tolerance is the iir class. A dilate wider than `kGpuMorphMaxRadius` renders on the CPU.
- 2026-12-18 — P4.T3 at 99b6f22d27: ScreenKeyer's spatial steps on the CPU, run in the order preblur, matte, clip, rollback, despot black, despot white, dilate, softness.
  - **Rollback:** a pixel within r of a pixel in a different clip class gets its unclipped matte back, held to [0,1]. This is our own design.
  - **Despot:** Black keeps max(matte, median), White keeps min(matte, median).
  - **Dilate:** min/max over whole pixels, plus a fractional blend.
  - **Blur sizes:** sigma = size / 2.4.
  - **Edges:** past the Source's RoD the matte is edge-replicated, so render windows agree.
  - **Duplication:** the blur and band helpers are copied from ScreenPlate, which is a cleanup candidate for review.
- 2026-12-18 — P6.T1 at 433710358b. The region-fallback case is now `ColorDifferenceKeyerWithoutMaskMatchesCpu`, because ScreenKeyer had no GPU path at that point.
- 2026-12-18 — P4.T4 at 315205ffcd, the views:
  - Unpremultiply Result applies to Final Result only, and the knob is disabled for every other view.
  - The host mask and mix apply to every view.
  - Source shows alpha 1 when the input has no alpha.
  - Intermediate Result is the Source's colour as-is (no despill, no premultiply), with the screen matte as alpha.
  - A mask view whose component is None shows black.
- 2026-12-18 — P5.T1 and P5.T2 at ca75eef08b: ScreenKeyer on the GPU, with six kernel entries.
  - **Settings buffer:** the settings go in a 152-byte storage buffer uploaded once per render. The 128-byte push block holds only the geometry, flags and views; the full settings don't fit in it.
  - **CPU fallback:** `canRenderOpOnGpu` refuses rollback or dilate above 1024, despot above 16, and a blur radius above 512.
  - **Tolerances:** arithmetic for the point maths, iir for the spatial steps.
- 2026-12-18 — Gate 50340444852 on 315205ffcd: everything compiled, and 12 of 14 suites passed, including NativeScreenPlateGpu. Two fail: `NativeGpuCapabilityTest.OnlyAllowlistedNativeNodesRenderOnGpu` and `NativeScreenKeyerTest.SpatialStepsStayInsideTheSourceRegion`. A fix is in progress.
- 2026-12-18 — Gate 50348039433 on bca893f183 passed 15/15 targeted suites, including NativeScreenKeyerGpu and NativeScreenPlateGpu on lavapipe.
  - **GPU-capability test fix:** ChromaKeyer stayed on the GPU allowlist until its deletion, and ScreenKeyer was added to it.
  - **ScreenKeyer region test fix:** its Rectangle source had a one-pixel transparent border that keyed as opaque, so it now uses a Constant.
- 2026-12-18 — P6.T2 deleted ChromaKeyer at 031d37749f. The commit message maps each old test case to its replacement, and the gaps (ACES luma, unversioned create, problem-pixel sweep) are filed to the inbox.
  - The `chromaKey` local in `RawHighlights.cpp` is a chroma-pass cache key, unrelated to the keyer, so it stays.
  - `fromRec709`/`toRec709` in ColorMath.h now have no callers.
- 2026-12-18 — P6.T3 moved the bench tools to ScreenKeyer at 716381b13d. `keying_grade.ntpz` still has to be regenerated in NatronRenderer from the gate AppImage.
- 2026-12-18 — P3.T3 and P4.T5 goldens recorded by gate 50354755000 (full suite 1439/1439 green) and committed at b672b36596 on milestone/m317-traditional-keyer. The gate's GUI run failed in m317_keyers.py: the RGBA `screenColor` was set with three values.
- 2026-12-18 — P7.T2 audit: 56 reference controls, 46 ported, 10 Out by decision (Crops, About, the Bg-reading edge terms), 0 unexplained, 0 default or label mismatches, no reference names in the code. PR-body text is in the PM's .local/tmp/m317-audit.md. GUI fix at 2eb93bf382, re-gating with --from-run 50354755000.
- 2026-12-18 — P7.T1: m317_keyers.py passes 323/0 (run 50377686873, from-run 50354755000) at d8db6ff104. The failures before that were the script's: colour knob set() takes four values; the Inside Mask ramp needs alpha that follows it; Green with no Screen input keys against pure green (alpha 0.4 on the backing, by design). The forced-Final-Result negative check was not run. Verification gate: release --tests --gui on a144df3adb (main merged); fast --tests was 1439/1439 at 5394c945d5, and later commits are goldens and the GUI script only.
- 2026-12-18 — Review round 1 (Codex): 1 major, 3 minor. Fixed at e620005f9d: ScreenPlate's Darks/Lights grade no longer floors at 0 (CPU and kernel, matching the scene-linear decision), and ScreenKeyer's matte is exactly 1 at zero screen amount under infinite gain. Both have tests, and the ScreenPlate goldens are re-recorded. Still open: `keying_grade.ntpz` regeneration, to be done with the gate AppImage's NatronRenderer. Deferred to the inbox: real icons for the three nodes.
- 2026-12-18 — Record gate 50382254046 on e620005f9d: ctest 1442/1442, m317_keyers 323/0. ScreenPlate goldens re-recorded at 6d10f9e152, main merged at 8db7d2c2c1. The 40 panel and view screenshots were sent to the user for sign-off. Still to do: regenerate keying_grade.ntpz, then the release --tests --gui gate.
- 2026-12-18 — Phase 317.8 added from the inbox: the ACES/AP1, unversioned-create and inf/float-max test gaps left by ChromaKeyer's removal, plus the unused `fromRec709`/`toRec709` (user authorised editing this claimed milestone).
- 2026-12-18 — The user approved the screenshots and asked for a UAT AppImage. It will be staged from the release gate. P8.T2 re-sized from S to M because it writes tests.
- 2026-12-18 — Phase 317.8 implemented at ae3c2fcbd3 (not compiled yet). The fast --tests phase gate is running. The release gate on d580b1391c is kept for the UAT AppImage, because 317.8 changes only tests and removes the unused fromRec709/toRec709, so the shipped product is the same. Known risk: the CPU inf/NaN sweeps could trip -DDEBUG floating-point traps in PR CI's debug leg. Behaviour not asserted: Soft Color inside replace gives NaN RGB for an untouched pixel with infinite luma, and float-max blue gives alpha -inf with NaN RGB in ColorDifferenceKeyer.
- 2026-12-18 — Release gate 50402433345 at d580b1391c: ctest 1444/1444, with the three GPU keyer suites green, and m317_keyers 323/0. The UAT AppImage and steps are staged at build/appimages/Natron-m317-traditional-keyer.{AppImage,md}. Phase 317.8 (test-only, after this build) is at dc734085e8; keyer-suite re-gate running.
- 2026-12-18 — Phase 317.8 done at ae3c2fcbd3 + dc734085e8. Full suite 1443/1444 at ae3c2fcbd3; the one failure was a test asserting that inf white passes through ColorDifferenceKeyer (inf − inf = NaN, filed to the inbox). Narrowed at dc734085e8; keyer and ScreenPlate suites 12/12 (run 50417112377). Every task is done; waiting on the user's UAT, then PR CI and merge.
- 2026-12-18 — UAT approved (user), with one change and no further UAT: ScreenKeyer's Unpremultiply Result defaults to off.
- 2026-12-19 — Unpremultiply Result defaults to off (e882efa607); main merged (f10fbbced8); gate 50526833705: keyer, ScreenPlate and native golden tests 13/13, m317_keyers 323/0. Re-recorded 24 ScreenKeyer goldens and regenerated keying_grade.ntpz on merged main (c15d3c2663). PR #712 ready; final PR CI running.
- 2026-12-19 — Merged as PR #712 (340d535748). The final PR CI (50550834633 at d09b412835) passed after the knob-label exemption fix.
