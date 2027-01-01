# M1018 - Camera Colour Library And Converters

A camera-colour library in `Engine/Nodes/Color/CameraColour.{h,cpp}`. It holds gamut chromaticities, with every matrix computed from them in double (RP 177 NPM plus CAT02 or Bradford adaptation), and the 20 log curves, transcribed in float. A Slang module mirrors it. Two native nodes use it, **ODT GamutConvert** and **ODT LogConvert**, with CPU and Slang GPU paths. The parity reference is a DCTL harness: the upstream `.dctl` files compile as C++ through a shim header. M1019 - Native OpenDRT Node, M1020 - Tesseract And Chromagnon Nodes, M1021 - Look Transform Tone Nodes and the later ODT milestones reuse it.

Source: jedypod/open-display-transform, GPL-3.0, author Jed Smith. Pinned at `d6e81ea69be2bea68ad93fc08bf4b711d1460395` (committed 2026-10-28; it was `main` on 2026-12-23 and on 2026-12-31). The utilities exist upstream only as `utilities/GamutConvert.dctl`, `GamutConvertFull.dctl` and `LogConvert.dctl`; there is no `.nk` for them. A port means every control. Every node name carries the prefix "ODT" (user, 2026-12-31).

Deps: M1017 - Viewer Process Node (done). See `DECISIONS/2026-12-23-open-display-transform-integration.md` and `DECISIONS/2026-12-31-opendrt-route-native-nodes.md`.

## Scope

**In:**
- **ODT GamutConvert** (ID `ODTGamutConvert`, `PLUGIN_GROUP_COLOR "/Transform"`, major 1, Source plus an optional Mask; the same pipeline as `Colorspace.h:76-80`). One node covers both DCTLs:
  - `inGamut` "In Gamut" and `outGamut` "Out Gamut", both defaulting to XYZ. The menu is the union of the two upstream menus, in this order: XYZ, XYZ D65, ACES 2065-1, ACEScg, P3D65, Rec.2020, Rec.709, Arri Wide Gamut 3, Arri Wide Gamut 4, Red Wide Gamut RGB, Sony SGamut3, Sony SGamut3Cine, Panasonic V-Gamut, Fujifilm F-GamutC, Blackmagic Wide Gamut, Filmlight E-Gamut, Filmlight E-Gamut2, DaVinci Wide Gamut.
  - Appended after those: chromaticities that `GamutConvertFull.dctl` defines but leaves out of its menu. These are Canon Cinema Gamut (`cgamut`), DJI D-Gamut (`dgamut`), GoPro Protune Native (`protune`), Adobe RGB, P3D60 and P3DCI.
  - `invert` "Invert", default off.
  - `chromaticAdaptation` "Chromatic Adaptation": CAT02 (the default, which is GamutConvertFull), Bradford (in upstream's `cat()` but not in its UI), or None (GamutConvert's precomputed no-CAT path).
- **ODT LogConvert** (ID `ODTLogConvert`, same grouping and inputs):
  - `curve` "Curve", default ACEScc. Entries: ACEScc, ACEScct, Arri LogC3, Arri LogC4, Blackmagic Film Gen5, Canon CLog2, Canon CLog3, DJI DLog, Fujifilm FLog, Fujifilm FLog2, GoPro ProTune, Leica LLog, Nikon NLog, Panasonic VLog, Red Log3G10, Sony SLog2, Sony SLog3, DaVinci Intermediate, Filmlight TLog, Kodak Cineon.
  - `invert` "Invert", default off. Off encodes linear to log; on decodes.
- The vendored pinned DCTLs with their licence and a source record.
- A DCTL shim that covers every builtin and macro used anywhere upstream at the pin, so the M1019+ DCTLs compile.
- A live reference runner, plus a shared synthetic sample set.
- CPU/GPU parity, a params→knob audit, docs with `Tolerance:` lines, and icons.

**Out:**
- The DRT input stages and their menus: M1019 - Native OpenDRT Node and M1020 - Tesseract And Chromagnon Nodes.
- Display EOTFs (PQ, HLG, sRGB, gamma): M1019 - Native OpenDRT Node.
- OCIO config export: M1024 - Picture Formation OCIO Config.
- Gamuts and curves absent from upstream (L-Gamut, N-Gamut, Canon Log 1 and others), curve/gamut pairing presets, and camera presets.
- Stored golden files. References are computed live, so the change adds nothing to LFS.

**Edge cases:**
- **In equals Out:** identity, including with Invert on, as upstream (`isIdentity` passes through).
- **XYZ ↔ XYZ D65:** upstream reads an uninitialised `chr` here (`GamutConvertFull.dctl:244-247`). The port returns identity, and the harness marks the pair unsupported.
- **XYZ D65 with None:** the same as XYZ. The tooltip says so.
- **Invert with None:** offered. GamutConvert's own `invert` is commented out (`GamutConvert.dctl:7`).
- **ACEScc:** upstream's typos are fixed to S-2014-003 (user, 2026-12-31). Encode at x ≤ 0 calls `_log2f(-16.0f)` and returns NaN (`LogConvert.dctl:20`); the port returns (−16+A)/B. Decode at or above (log2 65504 + A)/B returns x itself; the port returns 65504. Both domains are left out of parity and checked against the spec instead.
- **Arri LogC4 decode:** the cut compares against `t`, not 0 (`LogConvert.dctl:79`). The port keeps upstream and records it in the doc.
- **Other NaN-producing inputs:** Nikon NLog's cube root of x+d < 0, GoPro below −1/112, Cineon below −off/(1−off). These match upstream and the doc lists the domains. NaN and inf pass through the arithmetic, with no sanitising.
- **Colour state:** RGB only. Alpha, and 1- or 2-channel inputs, pass through (Colorspace precedent). The project working space is ignored, as upstream does.

**Assumptions:**
- F-Gamut C primaries are R 0.7347/0.2653, G 0.0263/0.9737, B 0.1173/−0.0224, D65. P2.T1 confirms them against `GamutConvert.dctl`'s precomputed matrix.
- Float libm (`powf`, `exp10f`, `log2f`) under `-ffp-contract=off` models Resolve's DCTL within the documented tolerance. Resolve itself cannot be run here.
- The `bdgamut` chromaticities in `GamutConvertFull.dctl:180` cannot be identified, so they stay library-only and out of the menu.

## Phase 1018.1: Upstream pin and DCTL reference harness

- [x] M1018.P1.T1 — Vendor the pinned upstream utilities
  - files: new `Tests/Dctl/upstream/open-display-transform/{LICENSE,SOURCE.md}` and `.../utilities/{GamutConvert,GamutConvertFull,LogConvert}.dctl`
  - approach:
    - Copy each file verbatim with `git show d6e81ea69be2bea68ad93fc08bf4b711d1460395:<path>`, from a clone outside the tree. No edits.
    - `SOURCE.md` records the repo URL, the full sha, the commit date, GPL-3.0, the author and the file list.
    - It also states the rule for later milestones: they add files from the same pin, and a repin replaces every file and re-runs every `Dctl*` suite.
  - verify: each file diffs empty against `git show <sha>:<path>`, and the sha in `SOURCE.md` is the 40-character one above.
  - size: M

- [x] M1018.P1.T2 — DCTL shim header and reference runner
  - files: new `Tests/Dctl/DctlShim.h`, `Tests/Dctl/DctlReference.{h,cpp}`, `Tests/Dctl/fixtures/ShimProbe.dctl`, `Tests/Dctl/DctlShim_Test.cpp`; `Tests/CMakeLists.txt` (glob `Dctl/*_Test.cpp` and `Dctl/*.cpp` like `Native/` at :253, add the include dir, and give these files `-ffp-contract=off`, no fast-math, `-Wno-extra-semi`)
  - approach:
    - **Types and macros.** `float2` and `float3` with float3-and-scalar operators and unary minus, `make_float2`/`make_float3`, `__DEVICE__` (inline), `__CONSTANT__`, and `__RESOLVE_VER_MAJOR__`/`__RESOLVE_VER_MINOR__`.
    - **Builtins.** Every builtin used upstream at the pin: `_powf _fmaxf _fminf _fabs _logf _expf _log2f _sqrtf _exp10f _log10f _fmod _sign _exp2f _sinf _cosf _smoothstepf _mixf _atan2f _radians _hypotf _clampf _degrees _smoothstepf3 _mixf3`. Each maps to float libm with Resolve DCTL semantics.
    - **Parameters.** `DEFINE_UI_PARAMS(name, label, kind, ...)` dispatches on kind. Sliders and checkboxes become mutable namespace globals at the default. A combo becomes `int name = FIRST(__VA_ARGS__)`. A brace list can't be split by the preprocessor, so each wrapper declares its own combo enumerators. `DEFINE_UI_TOOLTIP` expands to nothing.
    - **`DctlReference`.**
      - `DctlProgram`: name, setters by param name, and an evaluator over RGB.
      - `evaluate(program, samples)`.
      - `syntheticSamples()`: a log-spaced ramp from −0.1 to 65504 including 0 and negatives, primaries and secondaries at several exposures, and codes from 0 to 1 for decode. M1019+ reuse it.
      - `dctlComboEntries(path, param)`: reads a vendored file's combo list, to catch drift.
    - Old gtest: no `GTEST_SKIP`, `INSTANTIATE_TEST_CASE_P` only.
  - verify: `ctest -R DctlShim` passes. The probe DCTL exercises every macro kind and operator, and builtins match known values.
  - size: L

- [x] M1018.P1.T3 — Wrap the three utility DCTLs as reference programs
  - files: new `Tests/Dctl/Ref_GamutConvert.cpp`, `Ref_GamutConvertFull.cpp`, `Ref_LogConvert.cpp`, `OdtUtilitiesReference.h`, `OdtUtilitiesReference_Test.cpp`
  - approach:
    - One TU per DCTL, since each defines `transform`, `float3x3` and helpers. Each TU opens its own namespace, declares the combo enumerators in DCTL order, includes the shim and then the vendored file, and exports a `DctlProgram`.
    - The Full program reports the XYZ ↔ XYZ D65 pairs as unsupported.
  - verify: `ctest -R OdtUtilitiesReference` passes:
    - Declared enumerators equal `dctlComboEntries` for `ig`, `og` and `curve`.
    - Rec.709→XYZ of (1,0,0) equals the first column of the DCTL matrix.
    - LogC3 encode of 0.18 is 0.391007, and S-Log3 encode of 0.18 is 420/1023.
  - size: M

## Phase 1018.2: Camera colour library (CPU)

- [x] M1018.P2.T1 — Gamut chromaticities, NPM, CAT and conversion matrices
  - files: new `Engine/Nodes/Color/CameraColour.{h,cpp}`, `Tests/Native/CameraColourGamut_Test.cpp`
  - approach:
    - A `Gamut` enum with stable string ids and upstream labels.
    - In double: the chromaticity table (every `chr` in `GamutConvertFull.dctl:172-193`, plus F-Gamut C) and the upstream whites (ACES, D60, D65, DCI, E).
    - `npm`, `cat` (CAT02 and Bradford, von Kries), `rgbToRgb` and `rgbToXyzAdapted`.
    - `gamutConvertMatrix(in, out, Adaptation, invert)` follows Full's semantics. XYZ is not adapted, XYZ D65 is adapted to D65, and invert inverts the matrix. None follows GamutConvert (RGB → XYZ at the native white → RGB). XYZ ↔ XYZ D65 is identity, and a singular matrix gives identity, as upstream `inv` does.
    - No Qt or knob dependencies, so the M1024 bake can call it.
    - A header comment cites the upstream files, the pin and GPL-3.0.
  - verify: `ctest -R CameraColourGamut` passes:
    - Library NPMs match `GamutConvert.dctl`'s constants (copied into the test) within 1e-9. F-GamutC is included, which confirms its primaries.
    - Every pair round-trips.
    - Row sums equal the white's XYZ.
  - size: M

- [x] M1018.P2.T2 — Log curves
  - files: `Engine/Nodes/Color/CameraColour.{h,cpp}`, new `Tests/Native/CameraColourCurve_Test.cpp`
  - approach:
    - A `Curve` enum: 20 entries with stable ids, labels, and the source document from each DCTL comment.
    - `float encode(Curve, float)` and `float decode(Curve, float)` transcribe `LogConvert.dctl` formula by formula, with the same literals and operation order. That includes CLog2/CLog3/SLog2's /0.9 and SLog2's legal-range scaling.
    - Only the two ACEScc spec fixes differ (Edge cases).
  - verify: `ctest -R CameraColourCurve` passes:
    - Every curve round-trips over its finite domain.
    - Values are continuous at each cut.
    - Published 18% grey values from each cited document hold.
    - The ACEScc spec values hold.
  - size: M

- [x] M1018.P2.T3 — Library parity against the DCTL reference
  - files: new `Tests/Dctl/CameraColourParity_Test.cpp`
  - approach:
    - Parameterised (`INSTANTIATE_TEST_CASE_P`). Cases:
      - every Full (in, out, invert) under CAT02, except the unsupported pairs;
      - every GamutConvert (in, out) under None;
      - every curve in both directions over `syntheticSamples()`, leaving out only the ACEScc fix domains.
    - Matrices are applied in float.
    - Tolerances are set at the measured worst case, with ceilings of `ParityTolerance::make(1e-6, 1e-5)` for gamut and `transcendental()` for curves. Each is a named constant.
  - verify: `ctest -R CameraColourParity` passes.
  - size: M

## Phase 1018.3: GPU library module

- [x] M1018.P3.T1 — `cameracolour.slang` module and its sample entry
  - files: new `Engine/Gpu/Kernels/cameracolour.slang`, `cameracolour_test.slang`, `cameracolour.cmake` (`-fp-mode precise`, as `noisecore.cmake`), `Tests/Native/CameraColourGpu_Test.cpp` (pattern: `NoiseCoreGpu_Test.cpp`)
  - approach:
    - `encode`/`decode` by uint curve id, matching `CameraColour::Curve`, plus a 3x3 apply. Transcribed from P2.T2.
    - Where Slang has no `exp10`/`log10` with matching precision, use the closest form and record it in a comment.
  - verify: `ctest -R CameraColourGpu` passes on lavapipe: every curve in both directions against the CPU within `transcendental()`, and `reportNoGpu` when there is no device.
  - size: M

## Phase 1018.4: Nodes

- [x] M1018.P4.T1 — ODT GamutConvert node (CPU)
  - files: new `Engine/Nodes/Color/ODTGamutConvert.{h,cpp,reg.inc}`, `Tests/Native/NativeODTGamutConvert_Test.cpp`
  - approach:
    - Mirror `ColorspaceOp`. Knobs as in Scope, with choice ids equal to the library ids, not animated. `bake()` stores the float matrix from `gamutConvertMatrix`; `isIdentity` when in equals out. `gpu()` returns none for now.
    - Tooltips name each gamut's source.
  - verify: `ctest -R NativeODTGamutConvert` passes:
    - Names, labels and defaults are correct, and the defaults are identity.
    - A render equals the library matrix.
    - Mask/mix works, and alpha is untouched.
  - size: M

- [x] M1018.P4.T2 — ODT LogConvert node (CPU)
  - files: new `Engine/Nodes/Color/ODTLogConvert.{h,cpp,reg.inc}`, `Tests/Native/NativeODTLogConvert_Test.cpp`
  - approach: the same pattern, with `curve` and `invert`. The Invert tooltip says off encodes and on decodes.
  - verify: `ctest -R NativeODTLogConvert` passes: knobs and defaults are correct, a render equals the library per curve and direction, and alpha is untouched.
  - size: M

- [x] M1018.P4.T3 — GPU paths for both nodes
  - files: `ODTGamutConvert.cpp`, `ODTLogConvert.cpp`, new `Engine/Gpu/Kernels/odtconvertnodes.slang` and `.cmake` (imports `cameracolour`), new `Tests/Native/NativeODTConvertGpu_Test.cpp` (pattern: `NativeColorspaceGpu_Test.cpp`)
  - approach:
    - GamutConvert reuses `colormatrix_wrapped` (`colourutil.cmake:3`) if its parameter block can express a pure 3x3. Otherwise it gets its own entry.
    - LogConvert gets an `IPixelOp` entry.
  - verify: `ctest -R NativeODTConvertGpu` passes on lavapipe: GamutConvert within `arithmetic()`, LogConvert within `transcendental()`.
  - size: M

- [x] M1018.P4.T4 — Node-level DCTL parity for every menu entry
  - files: new `Tests/Dctl/NativeODTConvertParity_Test.cpp`
  - approach:
    - Render each node per menu entry on an image built from `syntheticSamples()`, then compare with the DCTL program set to the corresponding enumerator.
    - This proves that menu → library → DCTL mapping is right for every entry. The appended gamuts have no DCTL entry, so they are checked against the library only.
  - verify: `ctest -R NativeODTConvertParity` passes within P2.T3's constants.
  - size: M

- [x] M1018.P4.T5 — Params→knob audit, docs and icons
  - files: new `Engine/Nodes/Color/docs/ODTGamutConvert.md`, `ODTLogConvert.md`, `Gui/Resources/Images/NativeNodes/ODTGamutConvert.png`, `ODTLogConvert.png`
  - approach:
    - Audit table: every `DEFINE_UI_PARAMS` in the three DCTLs (`ig`, `og`, `invert` (commented out in GamutConvert), `curve`, `invert`) and every combo entry, mapped to a knob or option with its upstream default.
    - Docs:
      - `Tolerance:` lines for DCTL parity and GPU against CPU, citing the test names;
      - the port source with pin and licence;
      - the deviations from Edge cases;
      - the adaptation merge and the appended gamuts.
  - verify: the table has one row per `rg 'DEFINE_UI_PARAMS' Tests/Dctl/upstream` line and per combo entry. The values in the docs equal the test constants.
  - size: M

- [x] M1018.P4.T6 — Xvfb GUI script for toolbar placement and knobs
  - files: new `Tests/gui/m1018_odt_convert.py`
  - approach: create both nodes from the Color/Transform toolbar menu by their prefixed labels, set Curve, Invert and the gamuts, and check one viewer pixel against the library value.
  - verify: `.local/tmp/tools/gui-local.sh <wt> Tests/gui/m1018_odt_convert.py` passes.
  - size: M

**Verification gate:** the full build and full ctest pass, including `DctlShim`, `OdtUtilitiesReference`, `CameraColour*`, `NativeODTGamutConvert`, `NativeODTLogConvert`, `NativeODTConvertParity`, and `CameraColourGpu`/`NativeODTConvertGpu` on lavapipe. `Tests/gui/m1018_odt_convert.py` passes under Xvfb. UAT is collected at F64's UAT.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
- 2026-12-31 — Route re-evaluated: native nodes, with an OCIO bake generated from them for the 3D viewport and other apps. This milestone starts now, before the other ODT stubs (user; `DECISIONS/2026-12-31-opendrt-route-native-nodes.md`).
- 2026-12-31 — Pinned upstream at d6e81ea69be2bea68ad93fc08bf4b711d1460395: unchanged since 2026-12-23, and the commit carries OpenDRT v1.1.0 (planner).
- 2026-12-31 — Node prefix "ODT" (ODT GamutConvert, ODT LogConvert); one gamut node with a Chromatic Adaptation knob plus the gamuts upstream defines but leaves out of its menu; the ACEScc typos fixed to S-2014-003 (user). References are computed live rather than stored: no LFS, and repins are re-checked automatically (planner).
- 2026-12-31 — Phase 1018.1 done (f65b6a42fc, milestone/m1018-camera-colour-library-and-converters): the shim sits at global scope in namespace dctl and each wrapper includes its DCTL inside its own namespace with `using namespace dctl`; helpers upstream defines itself are `template <int = 0>` fallbacks in the shim; Tests/Dctl/upstream is excluded from clang-format in the pre-commit hook and clang-format-check.sh. Checked with host g++ 12 only; the gate's build covers GCC 14.
- 2026-12-31 — Phase 1018.2 done (97a56ab9fc). None reproduces GamutConvert's precomputed path: ap0 and ap1 are CAT02-adapted to D65 there, so None adapts every non-D65 gamut to D65 with CAT02 (P3D60 and P3DCI included, which upstream can't confirm). Gamut parity is measured relative to max(1, largest input magnitude), because the Full DCTL builds its matrices in float: `kGamutTolerance = make(1e-6, 2e-6)`, worst 2.1e-6. Curves are bit-exact against the DCTL outside the ACEScc fix domains. Published 18% grey values are asserted only where the vendor document could be read (PM).
- 2026-12-31 — Engine sources are globbed; `Engine/CMakeLists.txt` only gives `CameraColour.cpp` `-ffp-contract=off`, like the DCTL reference. Checked with host g++ 12; the gate covers GCC 14.
- 2026-12-31 — Phases 1018.3 and 1018.4 done (0eb452ab99): GamutConvert's GPU path reuses `colormatrix_wrapped` as a pure 3x3; LogConvert has its own kernel. Node parity drives the node's bake and row functions on the synthetic samples, since no test source takes arbitrary pixels. Parity constants live in Tests/Dctl/CameraColourParity.h. The library's `apply` helper was renamed `matVec` (it lost to `std::apply` through ADL).
- 2026-12-31 — Review round 1 (Claude opus, PR #921): 6 findings, all fixed in a423444b1c (the undefined `apply` declaration that would have broken the link, None and XYZ docs and tooltips). Gate 1 was cancelled before it built.
- 2027-01-01 — Gate 3 fixes (1e44094b28), tests only: the host-added (Un)premult-by and Mask knobs get the standard label exemptions; both nodes join the GPU-capable allowlist; the GUI script disconnects the menu's auto-wiring, picks the node's output, and uses the S-2014-004 AP0-to-AP1 row (-0.2149285693) (PM).
- 2027-01-01 — Merged into the F64 branch: PR #921 as 6770a30acf (PR CI 53175917466 green; clean merge over M1029).
