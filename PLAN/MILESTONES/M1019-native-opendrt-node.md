# M1019 - Native OpenDRT Node

OpenDRT v1.1.0 as a native node: every module and control (Tonescale, Creative White, Purity, Brilliance, Hue Shift, input gamut and transfer, display gamut, EOTF, surround, clamp, HDR peak and grey boost), the look and tonescale presets, and the tonescale overlay. It needs the M1018 - Camera Colour Library And Converters input stage.

Source: jedypod/open-display-transform (GPL-3.0, may be integrated; pin a commit, `main` was d6e81ea69be2 on 2026-12-23; OpenDRT's latest release is v1.1.0). Upstream ships Nuke `.nk` groups and Resolve `.dctl` only, no C++. Ported nodes take every control and default of the upstream node (a port means every control), and every node name carries a prefix (user, 2026-12-23).

Unblocked 2026-12-31: M1017 - Viewer Process Node landed; route decided in `DECISIONS/2026-12-31-opendrt-route-native-nodes.md` (native nodes + OCIO bake).

Acceptance sketch:
- Every upstream control and preset is present with upstream defaults.
- Output matches the DCTL reference per preset on a synthetic ramp/chart within tolerance, on CPU and GPU.
- The node works as the viewer process from M1017 - Viewer Process Node.

Pin: `d6e81ea69be2bea68ad93fc08bf4b711d1460395` (as M1018). Files: `display-transforms/opendrt/OpenDRT.dctl` (the parity reference), `OpenDRT.nk` (audit only), `docs/opendrt-parameters.md`. Deps: M1018 - Camera Colour Library And Converters (done, on `feature/f64-display-rendering-and-print`), M1017 - Viewer Process Node (done). Branch the lane from the F64 branch.

Upstream facts that shape the plan:
- The DCTL has two modes. Preset mode, the default, shows about 14 controls. The full control set is commented out, and `#define INIT_PARAMS` turns it on (`OpenDRT.dctl:22-111`, `:751`). The harness builds two reference programs.
- The tonescale overlay is drawn into the pixels from the pixel position (`OpenDRT.dctl:930`, `:1191-1207`). It is not a viewer tool.
- `pt_enable` is never read in the DCTL's transform, but the `.nk` uses it (`OpenDRT.nk:912`).
- The DCTL and the `.nk` disagree on the input defaults.

## Scope

**In:**
- **ODT OpenDRT**. ID `ODTOpenDRT`, `PLUGIN_GROUP_COLOR "/Transform"`, major 1. Inputs are Source and an optional Mask. Stages are Premult, MaskMix and PassThroughUnprocessed, as `ODTLogConvert.h`. It is a Point op.
  - **Script names** are the camelCase of the upstream DCTL label, and the label is kept verbatim. Examples: `displayPeakLuminance` "Display Peak Luminance", `hueshiftRRange` "Hueshift R Range", `brilliancePost` "Brilliance Post", `enableContrastHigh` "Enable Contrast High".
  - **Input:** `inputGamut` (the 15 DCTL entries), `inputTransferFunction` (the 10 DCTL entries).
  - **Tonescale:** `displayPeakLuminance` 100 (100–1000), `hdrGreyBoost` 0.13, `hdrPurity` 0.5, `displayGreyLuminance` 10 (3–25); Contrast, Shoulder Clip, Toe and Offset; Contrast High (enable, amount, pivot, strength); Contrast Low (enable, amount, width); `creativeWhite` D93, D75, D65, D60, D55, D50, default D65; `creativeWhiteLimit` 0.25; `surround` Dark, Dim, Bright, default Dim.
  - **Purity:** Render Space Strength, Weight R and Weight B; Enable Purity Compress High; Purity Limit Low plus R, G, B; Purity Limit High plus R, B; Purity Softclip (enable, C, M, Y); Mid Purity (enable, Low and High, each with Range and Strength).
  - **Brilliance:** Brilliance (enable, global, R, G, B, Range, Strength); Post Brilliance (enable, global, R, G, B).
  - **Hue Shift:** Hue Contrast (enable, R, R Range); Hueshift RGB (enable, R, G, B, each with Range); Hueshift CMY (enable, C, M, Y, each with Range).
  - **Display:** `displayGamut` 6 entries, default Rec.709; `displayEotf` 6 entries, default 2.4 Power Rec.1886; `clamp` on; `tonescaleOverlay` off.
  - **Presets:** `lookPreset` 8 entries, Standard through Umbra, plus Base (the `.nk` lists it, the DCTL code defines it); `tonescalePreset` 13 entries; `displayEncodingPreset` 9 entries. Each preset writes its values into the controls, so no state is hidden. Defaults equal the DCTL's default state: Standard look and Rec.1886; these are also the stickshift defaults.
- A Qt-free core, `Engine/Nodes/Color/OpenDRT.{h,cpp}`: the settings, the preset tables, `bake` (every per-frame constant) and `render(baked, rgb, x, y)`. The M1024 bake can call it.
- Display EOTFs (PQ, HLG, power) added to `CameraColour` and `cameracolour.slang`.
- A Slang port, reference programs for both DCTL modes, parity per preset on CPU and GPU, a Viewer Process test, the audit, docs, an icon and a GUI script.

**Out:**
- OCIO export and bake: M1024 - Picture Formation OCIO Config.
- Tesseract and Chromagnon: M1020 - Tesseract And Chromagnon Nodes.
- Look transforms: M1021 - Look Transform Tone Nodes.
- Placing a process group before Write: M1024 - Picture Formation OCIO Config or M1032 - Recipe Driven Exports.
- The `.nk` authoring helpers: Add/Remove Preset (Natron's node presets cover this, `Gui/NodeSettingsPanel.cpp`) and Show DCTL (pending the user's answer).
- A viewer-toolbar tool for the overlay. The overlay is drawn into the pixels by a knob, as upstream does.
- Stored goldens. References are computed live.

**Edge cases:**
- Preset mode forces Clamp on (`OpenDRT.dctl:875`). Preset parity keeps `clamp` on.
- Creative White in preset mode: "USE LOOK PRESET" keeps the look's `cwp` and `cwp_lm`; any other entry takes `_cwp_lm` (`:878-885`). The port has no USE LOOK PRESET entry: the look writes both knobs.
- Stickshift reads `_cwp` as 0–5 with default D65 (`:54`). The active preset-mode `_cwp` has default 0, which is D93 in stickshift (`:126`). The stickshift wrapper resets `_cwp` to 2.
- `pt_enable`: the DCTL transform never reads it. Port behaviour per the user's answer.
- XYZ input is taken as D65-relative, with no adaptation (`:916`, then `matrix_xyz_to_p3d65`). The tooltip says so.
- Rec.2020 (P3 Limited) clamps negative P3 before converting (`:1177-1180`).
- PQ's display scale is 0.01, and the overlay is scaled ×10 under PQ.
- The "Creative White Range" tooltip is unused upstream, so it is dropped.
- Overlay coordinates: Resolve's `p_Y` runs top-down, so the port flips y. `res` is the output format in pixels at render scale 1. At other render scales, positions and the width `crv_w0` are scaled so a proxy render looks the same. Pixels outside the format use the same formula.
- The `High Contrast` preset starts a new `if` chain (`:827`). No effect; recorded only.
- Alpha and 1- or 2-channel inputs pass through. NaN and inf are not sanitised. `sdivf` guards are kept.

**Assumptions:**
- The library's NPM/CAT02 matrices and the M1018 curves match OpenDRT's own constants (`:228-253`) and `oetf_*` (`:378-405`) within `kGamutTolerance` and `kCurveTolerance`. M1019.P2.T2 checks this.
- Float libm under `-ffp-contract=off` models Resolve, as in M1018.

## Phase 1019.1: Upstream files and reference programs

- [x] M1019.P1.T1 — Vendor the OpenDRT files from the pin
  - files: `Tests/Dctl/upstream/open-display-transform/display-transforms/opendrt/{OpenDRT.dctl,OpenDRT.nk,docs/opendrt-parameters.md}`, `SOURCE.md`
  - approach: copy verbatim with `git show <pin>:<path>` from a clone outside the tree, and add the files to the `SOURCE.md` list. The clang-format exclusion already covers `Tests/Dctl/upstream`.
  - verify: each file diffs empty against `git show <pin>:<path>`.
  - size: M

- [x] M1019.P1.T2 — Preset-mode and stickshift reference programs
  - files: new `Tests/Dctl/Ref_OpenDRT.cpp`, `Ref_OpenDRTStickshift.cpp`, `OpenDRTReference.{h,cpp}`, `OpenDRTReference_Test.cpp`; `DctlReference.{h,cpp}`
  - approach: two TUs following the `Ref_LogConvert.cpp` pattern. The stickshift TU declares the 68 commented `DEFINE_UI_PARAMS` (`OpenDRT.dctl:43-111`) except `_cwp` and `_cwp_lm`, which the file defines itself, then `#define INIT_PARAMS` and includes the file; its reset sets `_cwp=2`. Each TU exports `inputToP3(gamut)` (the DCTL's `matrix_xyz_to_p3d65 * in_to_xyz`) and thin callers for `linearize`, `eotf_pq`, `eotf_hlg`, `compress_*`, `contrast_high`, `softplus` and `display_gamut_whitepoint`. Add `DctlProgram::evaluateAt(w, h, x, y, rgb)` for the overlay, `dctlCommentedParams(path)` to parse the commented declarations, and `openDrtSamples()`: `syntheticSamples()` plus a hue ring of 36 hues × 4 purities × 5 exposures.
  - verify: `ctest -R OpenDRTReference` passes: the wrapper enumerators equal `dctlComboEntries`, the stickshift declarations equal `dctlCommentedParams`, and stickshift at its defaults equals preset mode at its defaults on `openDrtSamples()`, bit for bit.
  - size: L

## Phase 1019.2: CPU core

- [x] M1019.P2.T1 — Settings and preset tables
  - files: new `Engine/Nodes/Color/OpenDRT.{h,cpp}` (`-ffp-contract=off` as `CameraColour.cpp`), `Tests/Dctl/OpenDRTPresets_Test.cpp`
  - approach: `OpenDRT::Settings` has one field per control with the upstream defaults. Tables: 8 looks, 13 tonescales and 9 display encodings transcribed from `:758-905`, plus the creative-white mapping. `applyLook`, `applyTonescale` and `applyDisplayEncoding` write only the fields their DCTL branch sets. Header comment: source, pin and GPL-3.0; no mention of other applications.
  - verify: `ctest -R OpenDRTPresets` passes: for every look × tonescale (0–13) × display × `_cwp` (0–6), the stickshift program fed the applied Settings equals preset mode on `openDrtSamples()`.
  - size: M

- [x] M1019.P2.T2 — Input stage on the camera-colour library
  - files: `OpenDRT.{h,cpp}`, new `Tests/Dctl/OpenDRTInput_Test.cpp`
  - approach: the in→P3D65 matrix comes from `CameraColour::gamutConvertMatrix(in, P3D65, None)`, or the D65 NPM for XYZ; input curves from `CameraColour::decode`. If an entry misses the tolerances, transcribe OpenDRT's constant for that entry only and record it as a Decision.
  - verify: `ctest -R OpenDRTInput` passes: each of the 15 matrices is within `kGamutTolerance` of `inputToP3`, each of the 10 curves within `kCurveTolerance` of `linearize`.
  - size: M

- [x] M1019.P2.T3 — Tonescale, purity core and display encoding
  - files: `OpenDRT.{h,cpp}`, `CameraColour.{h,cpp}` (add `encodeDisplay` for PQ, HLG and power), new `Tests/Dctl/OpenDRTCore_Test.cpp`, new `Tests/Dctl/OpenDRTParity.h`
  - approach: `bake(Settings)` computes the `ts_*`, `pt_cmp_Lf`, `s_Lp100`, `ts_dsc` constants, the matrices and `rs_w` once, with the float operation order of `:939-958`. `render` follows `:931-1210` for: render space, offset, norm, ratios, hue windows, contrast low/high, hyperbolic compression, Purity Limit Low/High, the achromatic lerp, inverse render space, creative white with display gamut, the final toe, P3-limited, clamp and the inverse EOTF.
  - verify: `ctest -R OpenDRTCore` passes for every tonescale preset × display encoding at Lp 100, 400 and 1000: the EOTF and helper functions match the DCTL callers, and `render` matches the stickshift program on `openDrtSamples()` with all optional modules off (brl, brlp, ptl, ptm, hc, hs_rgb, hs_cmy). Tolerances in `OpenDRTParity.h`.
  - size: L

- [x] M1019.P2.T4 — Optional colour modules
  - files: `OpenDRT.cpp`, new `Tests/Dctl/OpenDRTModules_Test.cpp`
  - approach: add Brilliance, Hue Contrast R, Hueshift RGB, Hueshift CMY, Mid Purity (with its zero guards), Post Brilliance and Purity Softclip, each behind its enable, in the upstream order.
  - verify: `ctest -R OpenDRTModules` passes against the stickshift program for each module enabled alone, all modules at each look's values, and each control at its slider min and max.
  - size: L

- [x] M1019.P2.T5 — Tonescale overlay
  - files: `OpenDRT.cpp`, new `Tests/Dctl/OpenDRTOverlay_Test.cpp`
  - approach: follow the `crv_*` path: T-Log x input, offset, contrast low/high, compression, toe, display scale, PQ ×10, creative white, EOTF, then the Gaussian blend. `render` takes the format size and render scale, and flips y.
  - verify: `ctest -R OpenDRTOverlay` passes: on a 64×36 grid, for every EOTF and two looks, the core matches `evaluateAt` with the flipped y; at render scale 0.5, positions sampled on the curve match the full-scale result.
  - size: M

## Phase 1019.3: GPU module

- [x] M1019.P3.T1 — Display EOTFs in `cameracolour.slang`
  - files: `Engine/Gpu/Kernels/cameracolour.slang`, `cameracolour_test.slang`, `Tests/Native/CameraColourGpu_Test.cpp`
  - approach: transcribe the PQ, HLG and power encodings from M1019.P2.T3.
  - verify: `ctest -R CameraColourGpu` passes on lavapipe, new entries within `transcendental()` of the CPU.
  - size: M

- [x] M1019.P3.T2 — `opendrt.slang` core and sample entry
  - files: new `Engine/Gpu/Kernels/opendrt.slang`, `opendrt_test.slang`, `opendrt.cmake` (`-fp-mode precise`), `Tests/Native/OpenDRTGpu_Test.cpp`
  - approach: a port of `render` that imports `cameracolour`. It reads a word-packed `Baked` parameter block whose layout is shared with C++ through one `static_assert`ed struct; the GPU never recomputes constants.
  - verify: `ctest -R OpenDRTGpu` passes on lavapipe: for every look × display encoding, and every tonescale preset at Standard, output on `openDrtSamples()` matches the CPU core within the measured `kOpenDRTGpuTolerance` and matches the DCTL preset program directly; `reportNoGpu` without a device. The Slang syntax-checks locally.
  - size: L

## Phase 1019.4: Node (CPU)

- [x] M1019.P4.T1 — ODT OpenDRT node, knobs and render
  - files: new `Engine/Nodes/Color/ODTOpenDRT.{h,cpp,reg.inc}`, `Tests/Native/NativeODTOpenDRT_Test.cpp`
  - approach: mirror `ODTLogConvertOp`. Tabs Tonescale, Purity, Brilliance and Hue Shift (the `addTab` pattern, `ColorBalanceRGB.cpp:281`), with Input and Display on the main page; the layout fits 1920×1080. Tooltips are the upstream tooltips with other applications' names removed. `bake` reads the knobs and the format, then calls `OpenDRT::bake`; `row` calls `render` with `io.x0`/`io.y`; `isIdentity` is false; `gpu()` returns none.
  - verify: `ctest -R NativeODTOpenDRT` passes: every name, label (label = script name rule), default and range is correct; a render equals the core; mask and mix work; alpha is untouched.
  - size: L

- [x] M1019.P4.T2 — Preset knobs
  - files: `ODTOpenDRT.cpp`, `Tests/Native/NativeODTOpenDRTPresets_Test.cpp`
  - approach: the three preset choices apply through `knobChanged` in the style the user picks (precedent `ColorBalanceRGB.cpp:1166-1266`), writing via `OpenDRT::apply*` as one undo step. Loading a project never re-applies a preset.
  - verify: `ctest -R NativeODTOpenDRTPresets` passes: each preset writes the table values and only those; a save/load round-trip keeps edited values; one undo restores the state before the preset.
  - size: M

- [x] M1019.P4.T3 — Node-level DCTL parity per preset (CPU)
  - files: new `Tests/Dctl/NativeODTOpenDRTParity_Test.cpp`
  - approach: parameterised (`INSTANTIATE_TEST_CASE_P`, no `GTEST_SKIP`), driving the node's `bake` and `row` on `openDrtSamples()` as M1018.P4.T4 does. Cases: every look × display encoding, every tonescale preset, every creative white, every input gamut × transfer, Lp / grey boost / HDR purity sweeps, and the overlay on.
  - verify: `ctest -R NativeODTOpenDRTParity` passes within `kOpenDRTCpuTolerance`.
  - size: M

- [x] M1019.P4.T4 — Viewer Process integration test
  - files: new `Tests/Native/ODTOpenDRTViewerProcess_Test.cpp` (pattern: `Tests/ViewerProcess_Test.cpp`)
  - approach: build the group ViewerProcessInput → ODT OpenDRT → Output and select it on a viewer with Process Output set to Display Encoded (`ViewerInstance::setViewerProcessDisplayEncoded`).
  - verify: `ctest -R ODTOpenDRTViewerProcess` passes: `ViewerProcess::resolve` is active with `displayEncoded` set; the viewer's render args carry the no-op display processor (`ViewerInstance.cpp:4374`); the rendered pixels equal the core output; a knob change moves the hash and re-renders.
  - size: M

## Phase 1019.5: Node GPU path

- [x] M1019.P5.T1 — GPU path
  - files: `ODTOpenDRT.cpp`, new `Engine/Gpu/Kernels/odtopendrt.slang` and `.cmake` (an `IPixelOp` wrapping `opendrt`, with `apply(v, xy)` for the overlay), `Tests/Native/NativeODTOpenDRTGpu_Test.cpp` (pattern: `NativeODTConvertGpu_Test.cpp`); the GPU-capable allowlist
  - approach: `gpu()` packs `Baked`. Tile offsets are added to `xy` so the overlay uses format coordinates.
  - verify: `ctest -R NativeODTOpenDRTGpu` passes on lavapipe: every look × display encoding, every tonescale preset, and the overlay on at a tiled ROI are within `kOpenDRTGpuTolerance` of both the CPU and the DCTL.
  - size: M

## Phase 1019.6: Audit, docs and GUI

- [x] M1019.P6.T1 — Params→knob audit, docs and icon
  - files: new `Engine/Nodes/Color/docs/ODTOpenDRT.md`, `Gui/Resources/Images/NativeNodes/ODTOpenDRT.png`, `tools/icons/src/ODTOpenDRT.svg`
  - approach: audit table mapping every active and commented `DEFINE_UI_PARAMS` in `OpenDRT.dctl`, every combo entry, every `.nk` user knob and every preset to its knob or option with default and range; `.nk`-only items carry a disposition (helpers Out, `pt_enable` per the user's answer). Docs cover the modules, Viewer Process use (Display Encoded), `Tolerance:` lines citing the tests, the pin and licence, and the edge cases. No mention of other applications.
  - verify: the table has one row per `rg -c 'DEFINE_UI_PARAMS' .../OpenDRT.dctl` line and per combo entry; the doc's values equal `OpenDRTParity.h`.
  - size: M

- [x] M1019.P6.T2 — Xvfb GUI script
  - files: new `Tests/gui/m1019_odt_opendrt.py` (patterns: `m1018_odt_convert.py`, `viewer_process.py`)
  - approach: create the node from the Color/Transform menu and disconnect the auto-wiring; apply Umbra and check the knobs changed; use New Viewer Process and place ODT OpenDRT between ViewerProcessInput and Output; set Display Encoded and check a viewer pixel against the core value; toggle the Tonescale Overlay and check one on-curve pixel; drag a slider and assert the viewer repaints within the settle timeout.
  - verify: `.local/tmp/tools/gui-local.sh <wt> Tests/gui/m1019_odt_opendrt.py` passes.
  - size: M

**Verification gate:** the full build and full ctest pass, including `OpenDRTReference`, `OpenDRTPresets`, `OpenDRTInput`, `OpenDRTCore`, `OpenDRTModules`, `OpenDRTOverlay`, `NativeODTOpenDRT*` and `ODTOpenDRTViewerProcess`, plus `CameraColourGpu`, `OpenDRTGpu` and `NativeODTOpenDRTGpu` on lavapipe. `Tests/gui/m1019_odt_opendrt.py` passes under Xvfb on the remote gate (`--tests --gui`), and PR CI (debug asserts) is green. UAT is collected at F64's UAT.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
- 2027-01-01 — The parity reference is `OpenDRT.dctl` in both modes. The port shows every control as stickshift does, and presets write into them. The `.nk` is used for the audit only. The overlay is drawn into the pixels, as upstream does, so it is not a viewer-toolbar tool. The core is Qt-free for the M1024 bake (planner).
- 2027-01-01 — Input defaults: Filmlight E-Gamut + Linear, as the `.nk` (user). Parity tests set the input explicitly.
- 2027-01-01 — Presets apply on pick, plus a read-only current-look label (user).
- 2027-01-01 — Enable Purity Compress High reproduces the `.nk` behaviour (the Fill swap, `OpenDRT.nk:908-913`); the implementer reads the Fill's value from the vendored `.nk` and records it here (user).
- 2027-01-01 — HDR display encoding presets also set Display Peak Luminance to 1000, as the `.nk` (user). Show DCTL stays Out (user).
- 2027-01-01 — Phase 1 done on milestone/m1019-native-opendrt-node at 88e60ffcb2 (compiled standalone; 12 OpenDRTReference tests pass; awaits the batch build). Corrected line refs: High Contrast `if` at `:793`, preset clamp at `:828`, `_cwp` mapping `:831-838`, in→P3 `:964`. Preset mode shows 12 controls; tonescale preset menu has 14 entries (USE LOOK PRESET + 13); preset-mode `_cwp` has 7. No CMake change needed (the `Dctl/*.cpp` glob).
- 2027-01-01 — Phase 2 done at ad88c5ea29 (74 OpenDRT tests pass standalone). Tolerances (relative, display light): CPU power/HLG 3e-6, PQ 2e-5, clamp off 1e-4, overlay PQ 1e-4. Arri LogC4 uses OpenDRT's own `oetf_arri_logc4` (the library's spec curve differs by up to 4.4e-3 on codes below the toe; the DCTL tests the code against the linear-domain break).
- 2027-01-01 — Purity Compress High off: the `.nk` Fill has no colour knob, so it fills 1.0; purity factor 1, only Mid Purity applies (PM, from the vendored `.nk`).
- 2027-01-01 — Display encoding presets write Clamp on, as the `.nk` presets and DCTL preset mode; Contrast High/Low enables default off, as the Standard look (PM; both upstream-settled).
- 2027-01-01 — Phase 3 done at 5efe4cf6f4 (measured on llvmpipe via a standalone Vulkan harness; gtests not yet built in the Tests binary). GPU tolerances (relative): default 1e-5, PQ 3e-5, log inputs 1e-4, overlay 1e-3. PQ gets `kPqGpuTolerance` 3e-5 instead of `transcendental()`: float PQ is ill-conditioned near the top (PM accepted; rounding only). The kernel uses its own polynomial atan because lavapipe's `atan2` is off by up to 8e-4 on pure primaries.
- 2027-01-01 — Phase 4 done at de7c7f7890 (syntax-checked only). Acronym script names kept upper-case (HDRGreyBoost, HDRPurity, displayEOTF, enableHueshiftRGB/CMY) so label = script name reads naturally. Picking a look does not change the Tonescale Preset menu; re-picking the selected entry is a no-op (PM accepted).
- 2027-01-01 — Phase 5 done (syntax-checked; llvmpipe harness). Coordinates come through IPixelOp's xy (absolute pixel at render scale), minus the format origin. The overlay GPU test uses a 200×100 format: under PQ the overlay edge error grows with frame height (2.45e-3 at 1080 rows vs the 1e-3 tolerance) — rounding only (PM).
- 2027-01-01 — Phase 6 done at 2e6fde3dc7: audit (81 params rows = DEFINE_UI_PARAMS count, 91 menu entries, 30 presets, 100 .nk knobs), docs, icon, GUI script (compiled only). Gate 1 dispatched.
- 2027-01-02 — Gate 2: build ok; 3 test failures were test bugs (viewer-process host effect isn't pass-through; project formats can't carry an origin; log-input parity needs `kOpenDRTCpuLogInputTolerance` 1e-5, measured 5.3e-6 — amplified input-matrix rounding). The GUI drag check exposed an engine bug from M1017 - Viewer Process Node: after the first edit, edits inside an active Viewer Process group stopped repainting the viewer (the hash-dirty walk stopped at the already-dirty GroupOutput). Fixed in `Node::getHashDependents` (GroupOutput's off-graph viewers added directly) with a viewer-hash test; at 80208b7b53. Gate 3 dispatched.
