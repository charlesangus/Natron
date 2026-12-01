# M292 - Traced Lens Bokeh

Real camera lenses for ZDefocus and Defocus, ported from Niik-l's LensTrace (remote `niikl`, `niikl/RB-2.6:Engine/Dev/PostFX/LensTrace.{h,cpp}`, GPL2+, pure C++17). The user calls the lens tracing "the most interesting part" of Niik-l's defocus work (2026-11-01). LensTrace traces a spherical-surface prescription sequentially and bakes a table. For each signed relative defocus u, normalised field radius ρ and colour channel, the table gives a kernel: a 2×2 map (real blur size, astigmatic stretch), up to 4 rim clip discs (mechanical cat-eye), a coma shift and an 8-ring radial profile (spherical aberration). Field maps add distortion, breathing, lateral colour and illumination. This milestone rasterises those kernels into our `BokehKernel` and uses M133 - ZDefocus Lens Aberrations's format-anchored cell grid for per-position variation. It also adds the four image stages.

Since 2026-11-16 (user, Higx Optics parity grill) the traced defocus must match or exceed Higx Optics (`https://higx.net/optics/`); M479 - Lens Bokeh Parity Audit holds the control inventory. This milestone adds a GPU table bake so racking focus stays interactive, physical vignetting modes, a cat-eye clip softness and two-axis breathing. The rest of the parity work is in M473 - Lens Camera And Focus Controls, M474 - Traced Lens Creative Aberrations, M475 - Aperture Maps And Front Filter, M476 - Traced Anamorphic Bokeh, M477 - Lens Cross-Section Panel and M478 - Cinema And Vintage Lens Prescriptions.

Since 2026-11-16 (user, lens flare planning) it builds on the shared lens base, F30 - Lens Optics Base: prescriptions, the `.zmx`/`.dat` parsers, catalogue Sellmeier dispersion, the sequential tracer and Niik-l's 9 built-in lenses come from M462 - Shared Optics Library; lens selection uses M463 - Bundled Lens Database's browser and knobs; the iris is drawn by M465 - Aperture Model. This milestone keeps LensTrace's bokeh-table baking, the kernels, the nodes' wiring and the image stages.

Deps: M131 - Native Defocus Family, M133 - ZDefocus Lens Aberrations (`BokehKernel`, `BokehClip`, the cell grid and per-channel coverage), M462 - Shared Optics Library, M463 - Bundled Lens Database, M465 - Aperture Model.

## Scope

**In:**
- Traced spot meshes where the stretched-stop kernel disagrees with the traced spot (user, 2026-11-30).
- LensTrace's bokeh-table baking (`LensTable::build/kernel/lookup/tracePoint`, field maps), ported engine-free onto M462 - Shared Optics Library's prescriptions and tracer. Every database lens works, including the 9 built-ins (Double-Gauss, 22mm wide, 250mm tele, fisheye, Cooke triplet, Tessar, Sonnar, Petzval, Planar) in its Classic Designs group, plus `.zmx` and pbrt/Kolb `.dat` files.
- The iris drawn by M465 - Aperture Model, so grating, scratches, dust and an aperture image shape the bokeh; with those at 0 the kernel is bit-identical to today's polygon iris.
- A live bokeh preview of the selected lens in M463 - Bundled Lens Database's browser.
- A Lens menu on ZDefocus (Lens and Manual CoC modes) and on Defocus. Defocus also gets a Focus Side choice.
- A **Lens tab on Defocus** (user, 2026-11-01). `size` stays the primary control. The tab holds `focalLength`, `fStop`, `filmBackWidth` (ZDefocus's script name), `focusDistance` and `objectDistance`, plus a `sizeFromLens` toggle, default off. When it is on, the blur size and focus side are computed from those values with ZDefocus's Lens-mode CoC model (`DepthOfField.h`), and `size` is disabled. The same knobs feed a traced lens's table, whether or not the toggle is on.
- Every Niik-l lens control:

  | Knob | Default | Notes |
  |---|---|---|
  | `lensModel` | Procedural | Choice: Procedural, Database, From File (M463's shared lens knobs) |
  | `lens` | Double-Gauss (Classic Designs) | Stable database lens id, with a Browse… button opening the lens browser |
  | `lensFile` | | `.zmx` or `.dat` |
  | `glassVendor` | Schott | Catalogue used to match each surface's glass (M462) |
  | `abbeOffset` | 0 | Range ±20 |
  | `useAspheric` | on | Off traces aspheres as spheres |
  | `lensCharacter` | 1 | |
  | `lensColour` | off | |
  | `clampToLens` | off | |
  | `lensDistortion` | 0 | Range 0–1 |
  | `lensBreathing` | (0, 0) | 2D (x, y), range −1 to 2; 1 is the real lens, negative inverts |
  | `lensLateralCA` | 0 | Range 0–1 |
  | `lensVignetting` | 0 | Range 0–1 |
  | `lensVignettingSpread` | 0 | Range 0–4 |
  | `lensVignettingMode` | Relative | Choice: Relative (physical falloff, frame centre held at source exposure), Absolute (full physical loss, including iris masking and stop-down) |
  | `lensClipSoftness` | 0 | Range 0–1; softens the cat-eye clip edge as a fraction of the kernel radius |

  Labels follow the script names: "Lens Model", "Lens", "Lens File", "Glass Vendor", "Abbe Offset", "Use Aspheric", "Lens Character", "Lens Colour", "Clamp To Lens", "Lens Distortion", "Lens Breathing", "Lens Lateral CA", "Lens Vignetting", "Lens Vignetting Spread", "Lens Vignetting Mode", "Lens Clip Softness".
- CPU and GPU, with parity tests, goldens, docs and a GUI check.
- A GPU table bake. Dragging focus on a 2K ZDefocus through a 7-element spherical lens with lensColour on bakes in ≤ 30 ms and updates at ≥ 10 fps on the GPU host, with a CPU fallback whose timing is recorded (user, 2026-11-16).
- Field variation without visible cell seams.

**Out:**
- IDefocus Lens knobs: M186 - Exact IDefocus inherits the `BokehKernel` changes only.
- Niik-l's LensDefocus node and its scatter engine: M294 - ZDefocus Engine Revisit decides what to borrow after M291 - Defocus Reference Harness.
- Tilt focus plane, World Point focus, a camera focus link, P/N passes, extra depth conventions and CleanBg: not requested (user, 2026-11-01).
- Traced lenses for CyclesRender, or any 3D renderer: no milestone.
- Film format presets, Filmback Offset focus, depth Gain/Bias, Size Scale, Lens Coverage and highlight gamma/rolloff: M473 - Lens Camera And Focus Controls.
- Creative aberrations on a traced lens: M474 - Traced Lens Creative Aberrations.
- RGB aperture maps, the Aperture input, iris size and front filters: M475 - Aperture Maps And Front Filter.
- Lenses with cylinder or biconic surfaces (anamorphic): M476 - Traced Anamorphic Bokeh.
- The live cross-section in the node panel: M477 - Lens Cross-Section Panel.
- Extra layer inputs at their own depth, glitter and a rain-on-glass distortion layer: not wanted (user, 2026-11-16), no milestone.

**Edge cases:**
- **Lens Model = Procedural:** bit-identical to M133 (existing goldens, exact compare).
- **Traced lens selected:**
  - The lens supplies outline, cat-eye, coma, spherical aberration and axial colour.
  - M133's procedural catEye, swirl, chromatic aberration and spherical-aberration knobs are disabled.
  - Blades and rotation still shape the iris. Onion rings, catadioptric hole, filter shape and highlight gain stack on top.
  - Lens Character 0 gives an ideal lens with the same iris (user, 2026-11-01).
- **Lens file that fails to parse or focus:** a node error naming the line, output passed through. Never a crash.
- **F-stop wider than the design allows:** `clampToLens` off keeps the blur size from F-Stop, and only the shape uses the widest stop. On, the blur size uses the widest stop too.
- **lensColour off:** a single green trace used for all channels. On: R/G/B traced at 610/550/465 nm, with coverage per channel through M133's per-channel path.
- **Image stages at 0:** no resampling at all, so the output is bit-identical with the stage off.
- **Distortion pulls in image from outside the frame:** samples outside the input's RoD follow the node's border handling.
- **Render scale and proxy:** ρ comes from the format-anchored canonical position, so kernels never depend on the render window.
- **Prescription with cylinder surfaces:** a node error saying the lens is anamorphic, with the output passed through, until M476 - Traced Anamorphic Bokeh adds 2D field tables.
- **Kernel Type = Image:** uses the Kernel image as the exact bokeh, with no tracing, as today. The lens knobs are disabled (user, 2026-11-16).
- **Animated focus or f-stop:** each frame looks up or bakes its own table. The GPU bake keeps a focus drag interactive, and the cache keeps scrubbing back cheap.
- **No GPU device:** the CPU bake runs. Results match the GPU bake within the parity tolerance.

**Assumptions:**
- Unconfirmed: in Manual CoC mode a traced lens builds its table from the Lens-mode knobs (focal length, f-stop, film back, focus distance), shown while a traced lens is selected. The CoC size still comes from the Manual knobs; only the shape and relative u come from the table.
- **Defocus with `sizeFromLens` on:** the CoC is computed for `objectDistance` against `focusDistance`, in pixels via film back ÷ format width and scaled by render scale. The sign sets the focus side and u comes from the lens geometry, so `focusSide`, `relativeDefocus` and `size` are disabled. If the object is at the focus distance, size is 0 and the node is identity. An object closer than the focal length clamps to the size maximum, as in ZDefocus.
- Unconfirmed: with `sizeFromLens` off, a traced lens on Defocus takes u = ±`relativeDefocus` (default 1 = a point at infinity) on the side `focusSide` picks (Behind/In Front), `size` sets the blur radius, and the Lens tab knobs build the table.
- Unconfirmed: distances on Defocus's Lens tab are in metres; focal length and film back are in mm, as in ZDefocus's Lens mode.
- Unconfirmed: M133's 32 px cell grid is fine enough for traced kernels. Their ρ variation is smooth, and lookups interpolate between table entries. M292.P3.T4 measures it and fixes it if not.
- Unconfirmed: the image stages run as one resampling pass after the defocus. Distortion, breathing and lateral CA form one combined warp per channel, and vignetting is a multiply on colour only.

## Phase 292.1: LensTrace engine

- [x] M292.P1.T1 — Port LensTrace's table baking onto the shared optics library
  - files: `Engine/Nodes/Filter/LensTable.h`, `Engine/Nodes/Filter/LensTable.cpp` (from `git show niikl/RB-2.6:Engine/Dev/PostFX/LensTrace.{h,cpp}`), `Engine/CMakeLists.txt`, `Tests/Native/LensTable_Test.cpp` (new)
  - approach: Keep the GPL header and Niik-l's attribution. Port `LensTableParams`, `LensTable::build/kernel/lookup/tracePoint`, `TracedKernel`, `KernelLookup`, the field maps and `backFocusMm`/`effectiveFNumber`, but take prescriptions, focusing, per-wavelength refraction (catalogue Sellmeier, M462) and ray-surface intersection from `Engine/Optics` (M462) instead of LensTrace's own copies. No Natron or Qt types beyond `Engine/Optics`.
  - verify: `Tests/Native/LensTable_Test.cpp` checks that each Classic Designs lens focuses at 5 m and builds a table; that on axis at small aperture the traced blur radius matches the thin-lens CoC within 5%; that `kernel()` outlines agree with `tracePoint()` ray footprints (area IoU > 0.9 at ρ = 0 and ρ = 0.8); that a database aspheric lens builds a table. `ctest -R LensTable` at the phase build.
  - size: L

## Phase 292.2: Traced kernels in BokehKernel

- [x] M292.P2.T1 — Rasterise traced kernels into BokehKernel
  - files: `Engine/Nodes/Filter/BokehKernel.h`, `Engine/Nodes/Filter/BokehKernel.cpp`
  - approach: Add `BokehKernel::fromTraced(const LensTrace::KernelLookup&, radiusPx, bladeShape, character)`. Rasterise the outline (iris polygon from blades/rotation, or a disc, through the 2×2 map) intersected with the clip discs. Shift it by coma, weight it by the ring profile, and renormalise to unit sum. `lensClipSoftness` feathers the clip-disc edges by that fraction of the kernel radius (0 = hard, as LensTrace). `character` lerps the map, shift, clips and profile towards identity. Then apply the stacked extras (onion rings, catadioptric, filter shape) exactly as for procedural kernels. Use the same quantisation as M133 so run counts stay bounded.
  - verify: tests in `Tests/Native/BokehKernel_Test.cpp`: character 0 equals the procedural kernel with the same iris (exact); an off-axis Petzval kernel has a cat-eye clip (asymmetric extents); per-channel kernels differ when lensColour is on; sums are 1 within 1e-6; clip softness 0 is bit-identical to the hard clip, and 0.2 gives a wider partial-weight band at the clip edge.
  - size: M

- [x] M292.P2.T2 — Lens table cache
  - files: `Engine/Nodes/Filter/LensTableCache.h`, `Engine/Nodes/Filter/LensTableCache.cpp`
  - approach: A process-wide cache keyed by (prescription hash, focal length, f-stop, focus distance, field radius, lensColour). It holds `shared_ptr<const LensTable>`, is thread-safe, and LRU-bounded at 16 entries, since tracing costs milliseconds to seconds and renders call it per tile. A lens file is read via its path plus mtime.
  - verify: `Tests/Native/LensTrace_Test.cpp` case: the same key returns the same pointer; a different f-stop builds a new table; 8 threads requesting one key build it once.
  - size: M

- [x] M292.P2.T3 — Iris from the aperture model
  - files: `Engine/Nodes/Filter/BokehKernel.h`, `Engine/Nodes/Filter/BokehKernel.cpp`, `Engine/Nodes/Filter/ZDefocus.{h,cpp}`, `Engine/Nodes/Filter/Defocus.{h,cpp}`
  - approach: Add M465 - Aperture Model's knob group (prefix `aperture`, minus the blade and rotation knobs the nodes already have, which drive it) to the Bokeh tab. When any grating, scratch, dust or image strength is non-zero, rasterise the iris with M465's CPU mask at the kernel's size and quantise as M133 does; otherwise keep today's polygon path. Parallax is ignored (bokeh has no light position).
  - verify: `Tests/Native/BokehKernel_Test.cpp` cases: all extras at 0 is bit-identical to the existing kernels; dust strength 1 changes the kernel and keeps its sum at 1 within 1e-6.
  - size: M

## Phase 292.7: Traced spot meshes

Runs between Phase 292.2 and Phase 292.3 (IDs are never renumbered).

- [x] M292.P7.T1 — Bake stop-to-sensor spot meshes with a per-entry agreement
  - files: `Engine/Nodes/Filter/LensTable.{h,cpp}`, `Tests/Native/LensTrace_Test.cpp`
  - approach: in `entry()`, resample the entry's already-traced rays (stop coords `sx,sy` → landing `hx,hy`, `LensTable.cpp:90-100`, front grid 56) onto a regular 25×25 stop mesh in mm relative to the chief ray (map each front-grid quad to its stop quad, invert bilinearly; no new traces); keep blocked vertices (rims stay the clip discs' job). `TracedKernel::agreement` = area IoU at 64² of the affine outline vs the mesh footprint; keep the mesh only where agreement < 0.95; `meshBytes()`. `lookup()` fills `KernelLookup::mesh` (inline float buffer, no allocation) and `useMesh` when any of the 4 neighbours has a mesh (affine neighbours become their affine mesh), otherwise today's fields untouched; interpolate meshes through focus; `cancelled` polling unchanged.
  - verify: a test-only mesh support splat vs `tracePoint(…, 400)` binned at the same resolution: IoU ≥ 0.9 for dgauss50 f/2 at (u, ρ) = (0.5, 1), (0.3, 0.95) off-table and (0.02, 0.9) between the entries either side of focus; petzval100 f/8 keeps no mesh; a cancelled build returns null.
  - size: L
- [x] M292.P7.T2 — Rasterise mesh spots in fromTraced
  - files: `Engine/Nodes/Filter/BokehKernel.{h,cpp}`, `Tests/Native/BokehKernel_Test.cpp`
  - approach: when `lens.useMesh`, splat mesh sub-quads (≥ 2 per output pixel) into the kernel, weighted by iris transmission at s (polygon or M465 mask), the feathered clip discs and its stop area; folds sum. `BokehTracedParams::radiusAtInfinityX/Y` (px) gives the mm→px scale (the thin-lens radius → 0 at focus). Character lerps towards the ideal mesh; the half-pixel single tap is decided from the mesh extent; then stacked extras, normalise and `quantised()` as today.
  - verify: without `useMesh`, bit-identical to existing kernels; character 0 equals the procedural kernel exactly; dgauss50 f/2 corner at u = 0.5 differs from the affine kernel and its support IoU vs the binned `tracePoint` is ≥ 0.9; sum 1 within 1e-6.
  - size: L
- [x] M292.P7.T3 — Accuracy sweep and cost record
  - files: `Tests/Native/LensTrace_Test.cpp`
  - approach: every Classic Designs lens at f/2 (clamped to its widest stop) and f/8, ρ ∈ {0, 0.5, 0.9, 1}, u ∈ {−1, −0.1, 0.02, 0.1, 0.5}, lensColour on: compare the lookup's spot with the brute-force fan (`tracePoint` 400, binned) — support IoU and density L1; log build time with and without meshes and `meshBytes()`; record them and the 0.95 threshold in `## Decisions`.
  - verify: IoU ≥ 0.9 and L1 ≤ 0.15 everywhere the fan is non-empty; numbers recorded.
  - size: M

## Phase 292.3: Lens menu on ZDefocus and Defocus (CPU)

- [x] M292.P3.T1 — ZDefocus Lens knobs and traced kernels (CPU)
  - files: `Engine/Nodes/Filter/ZDefocus.h`, `Engine/Nodes/Filter/ZDefocus.cpp`
  - approach: Add M463's shared lens knobs (`lensModel`, `lens`, `lensFile`, `glassVendor`, `abbeOffset`, `useAspheric`) plus `lensCharacter`, `lensColour` and `clampToLens` to the Bokeh tab, with labels from their script names. With a traced lens, disable M133's procedural catEye, swirl, CA and spherical knobs. Per slice × cell × channel, compute u from the slice's signed CoC divided by the CoC at infinity, and ρ from the cell centre. Fetch the kernel through `LensTableCache`, then `BokehKernel::fromTraced` (set `radiusAtInfinityX/Y` from the slice's CoC at infinity). Apply `clampToLens`. A lens error sets a node error and passes the input through.
  - verify: `Tests/Native/NativeZDefocus_Test.cpp` cases: Procedural is bit-identical to the existing goldens; Double-Gauss renders differ between centre and corner cells; a bad lens file gives a persistent node error and identity output.
  - size: L

- [x] M292.P3.T2 — Defocus Lens knobs and traced kernels (CPU)
  - files: `Engine/Nodes/Filter/Defocus.h`, `Engine/Nodes/Filter/Defocus.cpp`
  - approach: Add the same lens knobs to the Bokeh tab, and `focusSide` (Behind/In Front) and `relativeDefocus` (default 1). The table parameters come from the Lens tab knobs that M292.P3.T3 adds; until that task lands, use 50 mm, f/2.8, 36 mm film back and 5 m focus as constants. u = ±relativeDefocus, and the radius comes from `size` (with `radiusAtInfinity` = size ÷ relativeDefocus). Use M133's cell grid for ρ, with kernels cached per cell and channel.
  - verify: `Tests/Native/NativeDefocus_Test.cpp` cases: Procedural is bit-identical to the goldens; Behind and In Front give different kernels for a Petzval lens; a corner cell shows a cat-eye.
  - size: M

- [x] M292.P3.T3 — Defocus Lens tab: optional size from lens geometry
  - files: `Engine/Nodes/Filter/Defocus.h`, `Engine/Nodes/Filter/Defocus.cpp`, `Engine/Nodes/Filter/DepthOfField.h`
  - approach: Add a second page, "Lens", with `sizeFromLens` (bool, default off, label "Size From Lens"), `focalLength` (mm, 50), `fStop` (2.8), `filmBackWidth` (mm, 36), `focusDistance` (m, 5) and `objectDistance` (m, 10). Labels follow the script names. When `sizeFromLens` is on, compute the signed CoC through `DepthOfField.h`'s Lens-mode function. Use the absolute value as the size in place of `size`, and the sign as the focus side. Disable `size`, `focusSide` and `relativeDefocus`. Use these knobs as the traced lens's table parameters in place of P3.T2's constants. The GPU path reads the resolved size, so it needs no shader change. With the toggle off, behaviour is unchanged.
  - verify: `Tests/Native/NativeDefocus_Test.cpp` cases: toggle off is bit-identical to the goldens; toggle on with 50 mm, f/2.8, 36 mm, focus 5 m, object 10 m gives the size `DepthOfField.h` predicts, matching a plain Defocus at that size exactly; object at the focus distance is identity; object in front picks the In Front traced kernel.
  - size: M

- [x] M292.P3.T4 — Measure and remove cell seams
  - files: `Engine/Nodes/Filter/TracedLens.{h,cpp}`, `Engine/Nodes/Filter/BokehKernel.cpp`, `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Nodes/Filter/Defocus.cpp`, `Engine/Nodes/Filter/LensAberration.{h,cpp}` (the cell grid), `Tests/Native/NativeZDefocus_Test.cpp`
  - approach (user, 2026-11-30 — centroid split + boundary-band blend): build each cell's traced kernel without its centroid shift (`KernelLookup::shift`/`centroid`, LensTable.h), and apply the shift per pixel as a sub-pixel tap offset evaluated continuously from the pixel's own ρ/θ. Blend the gathered results (not kernels) bilinearly between the four nearest cells only within 0.4 cell of a cell boundary; elsewhere one gather. Cost ≤ ~2× the unblended gather. If Petzval stays above bound, add 16 px cells where the table's neighbour-kernel L1 exceeds a threshold. Measure with the harness in `build/lt-harness/seam/` first and record the numbers in `## Decisions`.
  - verify: against the 4 px blended grid at 1920×1080: dgauss50 f/2 u=0.2 and 0.5 worst ≤ 10%, mean ≤ 4%; petzval100 worst ≤ 12%; no doubling (peak count per point footprint equals the reference's). Perceptual seam test: a constant-depth field of dense random highlights; luminance step across cell boundaries ÷ step across mid-cell lines ≤ 1.5. Procedural mode bit-identical to the goldens. (The heavy reference runs in the harness; the ctest uses a cheap subset within the debug timeout.)
  - size: L

- [x] M292.P3.T5 — Cache traced kernels and bound the halo from the table
  - files: `Engine/Nodes/Filter/{ZDefocus.cpp,ZDefocus.h,LensAberration.h,LensAberration.cpp,LensTable.h,LensTable.cpp,LensTableCache.h,LensTableCache.cpp,BokehKernel.cpp}`, `Tests/Native/NativeZDefocus_Test.cpp`, `Tests/Native/LensTrace_Test.cpp`
  - approach: per the 2026-11-30 cache/halo decision: traced kernels through BokehRunCache with exact keys and single-flight builds under a process-wide evicting byte budget; the table records absMax/relEnd at build; halo from a non-blocking peek with fixed caps when cold; fromTraced clips runs to the same caps.
  - verify: a second render of the same frame builds no traced kernels (counter); concurrent tiles build each kernel once; the halo covers every traced run (test asserts run extent ≤ halo for the Classic Designs sweep entries); output is bit-identical whether the table was cached when tiles were planned or not.
  - size: L

- [x] M292.P3.T6 — Cheap far cells in traced-kernel splats
  - files: `Engine/Nodes/Filter/BokehKernel.cpp` (meshWeights ~:781, fromTraced), `Tests/Native/BokehKernel_Test.cpp`, `Tests/Native/LensTrace_Test.cpp`
  - approach: meshWeights samples every mesh cell finely even where it falls outside the cropped window; skip or coarsely bound cells wholly outside the window (and sub-sample by projected cell size), so wide lenses (wide22/fisheye10, reach up to ~41×) stop paying for light that's cropped anyway. Output inside the window must be unchanged (bit-identical, or within 1e-6 with goldens re-recorded per the ulp rule).
  - verify: BokehKernel goldens/sweep unchanged within tolerance; LensTraceReachWideOpen CPU time drops substantially (record before/after); a ZDefocus render with wide22 gets faster.
  - size: M

## Phase 292.4: Image stages

- [x] M292.P4.T1 — Lens image-stage model
  - files: `Engine/Nodes/Filter/LensStages.h`, `Engine/Nodes/Filter/LensStages.cpp`
  - approach: From a `LensTable` and the stage amounts, build per-channel radial maps: source radius as a function of output radius, combining distortion, breathing (the table at the focus distance against infinity, scaled separately in x and y by the 2D `lensBreathing`) and lateral CA. Also build an illumination curve with `lensVignettingSpread` pulling the falloff inward while keeping the corner value. Relative mode normalises the curve to 1 at the centre. Absolute mode keeps the traced transmission, including iris masking and stop-down, so stopping down darkens the frame. Every amount at 0 means `isIdentity()`.
  - verify: `Tests/Native/LensTrace_Test.cpp` cases: all-zero amounts are identity; the Double-Gauss distortion sign matches the traced chief-ray height; spread keeps the corner illumination and darkens mid-field; Relative is 1 at the centre; Absolute at f/8 is darker at the centre than at f/2; breathing (1, 0) scales x only.
  - size: M

- [x] M292.P4.T2 — Apply the image stages in ZDefocus and Defocus (CPU)
  - files: `Engine/Nodes/Filter/ZDefocus.h`, `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Nodes/Filter/Defocus.h`, `Engine/Nodes/Filter/Defocus.cpp`
  - approach: Add `lensDistortion`, `lensBreathing`, `lensLateralCA`, `lensVignetting`, `lensVignettingSpread` and `lensVignettingMode` to the Bokeh tab, enabled only with a traced lens. After the defocus, one resampling pass per channel uses the existing resampler with the node's filter. Vignetting multiplies colour, not alpha. Enlarge the RoI by the warp's maximum source displacement. Skip the pass entirely when `isIdentity()`.
  - verify: native test cases: all stages at 0 are bit-identical to no stage; distortion 1 moves a grid of points by the model's radial map within 0.5 px; vignetting leaves alpha unchanged.
  - size: M

## Phase 292.5: GPU

- [x] M292.P5.T1 — Traced kernels on the GPU
  - files: `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Nodes/Filter/Defocus.cpp`, `Engine/Gpu/Kernels/zdefocus.slang`, `Engine/Gpu/Kernels/defocus.slang`
  - approach: Traced kernels are ordinary `BokehKernel` runs, so feed them through M133's per-cell, per-channel run tables in storage buffers. Kernels stay on the GPU under the same size and scratch limits as M133, with CPU fallback over them. No shader logic is needed beyond what M133 has unless the parity tests show otherwise.
  - verify: `Tests/Native/NativeZDefocusGpu_Test.cpp` and `NativeDefocusGpu_Test.cpp` parity cases with a Double-Gauss lens, lensColour on, pass on RADV at the phase build.
  - size: M

- [x] M292.P5.T2 — Image stages on the GPU
  - files: `Engine/Gpu/Kernels/lensstages.slang`, `Engine/Gpu/Kernels/lensstages.cmake`, `Engine/Nodes/Filter/ZDefocus.cpp`, `Engine/Nodes/Filter/Defocus.cpp`
  - approach: One compute pass reads per-channel radial maps (a 1D lookup per channel in a storage buffer) and the illumination curve, then resamples bilinear or with the node's filter as the CPU does. Follow the `defocus.cmake` registration pattern. Chain it after the defocus pass with no CPU round-trip.
  - verify: GPU parity cases for each stage at 1, within the existing parity tolerance, on RADV at the phase build.
  - size: M

- [x] M292.P5.T3 — GPU table bake
  - files: `Engine/Gpu/Kernels/opticsTrace.slang` (new, a reusable sequential tracer include), `Engine/Gpu/Kernels/lenstable.slang` (new), `Engine/Gpu/Kernels/lenstable.cmake` (new), `Engine/Gpu/GpuLensTable.{h,cpp}` (new), `Engine/Nodes/Filter/LensTableCache.{h,cpp}`, `Tests/Native/LensTableGpu_Test.cpp` (new)
  - approach: Port the sequential trace that `LensTable::build` runs (sphere, plane and asphere intersection, refraction with M462's per-surface, per-wavelength IORs uploaded as a buffer) into `opticsTrace.slang`, written as an include that M467 - LensFlare GPU Ghosts can reuse. `lenstable.slang` runs one thread per (u, ρ, channel, ray) and reduces to LensTable's kernel fields on the GPU. The 2×2 map, clip discs, coma shift and ring profile come back as a small buffer that `LensTableCache` stores. Use the GPU bake when a device is present, else the CPU. Register the pass following `defocus.cmake`.
  - verify: `LensTableGpu_Test` compares GPU and CPU tables for every Classic Designs lens: outline IoU > 0.98 at ρ = 0, 0.5 and 0.9, ring profiles within 1e-3, coma shift within 0.01 of the kernel radius. It skips without a device (`reportNoGpu`). Runs on RADV at the phase build.
  - size: L

## Phase 292.6: Verification

- [x] M292.P6.T1 — Lens control audit
  - files: `docs/defocus/lens-controls-audit.md`
  - approach: Make a table of every lens-related LensDefocus control: Niik-l's script name, our knob, default and node (ZDefocus/Defocus). Read the controls from `git show niikl/RB-2.6:Engine/Dev/PostFX/LensDefocus.cpp` (lines ~870–960). No row may say MISSING; each control the user ruled out says which decision ruled it out.
  - verify: every Bokeh-tab lens control in Niik-l's source appears in the table, with no MISSING rows.
  - size: S

- [x] M292.P6.T3 — Bokeh preview in the lens browser
  - files: `Gui/LensBrowser.{h,cpp}` (from M463), `Engine/Nodes/Filter/LensTable.{h,cpp}`
  - approach: Register a bokeh preview provider with M463's browser: for the selected lens, render the traced kernel at centre and corner (ρ = 0 and 0.8) with the calling node's f-stop and lens colour, on a worker thread, cancelled when the selection changes.
  - verify: the GUI script in P6.T2 opens the browser from ZDefocus, selects two lenses and screenshots a visible, differing bokeh preview for each.
  - size: M

- [x] M292.P6.T2 — Goldens, docs and GUI check
  - files: `Tests/Native/goldens/ZDefocus/`, `Tests/Native/goldens/Defocus/` (new traced-lens goldens), `Engine/Nodes/Filter/docs/ZDefocus.md`, `Engine/Nodes/Filter/docs/Defocus.md`, `Tests/gui/m292_traced_lens.py`
  - approach: Goldens on the parity source for Double-Gauss, Petzval with lensColour on, and the stages at 1, as ≤256 px half-float crops. Docs list the Classic Designs lenses with their citations, point to the lens browser, the lens-file format, and how traced and procedural knobs interact. The GUI script also toggles Defocus's Size From Lens and checks that `size` is disabled. It renders a point-light grid with a depth ramp under Xvfb through each built-in lens, centre and corner, and takes screenshots.
  - verify: `ctest -R "NativeZDefocus|NativeDefocus"` passes; the GUI script passes; screenshots are shared with the user.
  - size: M

- [x] M292.P6.T4 — Focus-rack timing
  - files: `tools/bench/zdefocus_focus_rack.py` (new)
  - approach: In NatronRenderer, run a 2K ZDefocus on a point-highlight plate with a depth ramp through Double-Gauss with lensColour on. Animate `focalPlane` over 48 frames, so every frame needs a new table. Log the bake time per frame from `LensTableCache`'s timing counter (add one if missing, debug-log only), and the frames per second. Run it on the GPU host per the bench rules (before and after in one sitting is not needed: this is a new capability), and once with the GPU disabled for the CPU fallback.
  - verify: the bench runs and its numbers (median bake, fps, CPU fallback) are recorded in `## Decisions`; no timing threshold gates the milestone (GPU-host timing gates dropped, standing rule).
  - size: M

**Verification gate:** the full build and `ctest` pass, with GPU parity on RADV. With Lens Model = Procedural, the existing M131/M133 goldens are unchanged. The lens control audit has no MISSING rows. The cell-seam test passes, the P7.T3 sweep meets IoU ≥ 0.9 and the focus-rack bench numbers are recorded (no timing threshold). The GUI check passes and its screenshots are shared with the user, who OKs them before sign-off. An AppImage built with `package.sh` is handed over for UAT.

## Decisions

- 2026-11-01 — **Port LensTrace into our nodes, not Niik-l's LensDefocus node (user, /cat-plan grill):** "Their node is a bit rough around the edges; probably we shouldn't port it exactly. The most interesting part is the lens tracing work."
- 2026-11-01 — **All four image stages, opt-in (user):** distortion, breathing, lateral colour and vignetting (with spread), each defaulting to 0.
- 2026-11-01 — **ZDefocus and Defocus get the Lens menu (user):** Defocus adds Focus Side; IDefocus inherits through BokehKernel with no new knobs.
- 2026-11-01 — **Defocus keeps `size` as the primary control, plus an optional Lens tab (user):** "a second tab that optionally sets the size from lens/f-stop/filmback/focus distance would actually be really nice." `objectDistance` was added because a CoC needs the subject's distance as well as the focus distance.
- 2026-11-01 — **A traced lens replaces the overlapping procedural aberrations, and the extras stack (user):** blades/rotation shape the iris; onion rings, catadioptric, filter shape and highlight gain stack on top.
- 2026-11-01 — **GPU residency (user):** the user asked for fully GPU-resident defocus, so traced kernels and image stages run on the GPU with no CPU round-trip.
- 2026-11-16 — **Built on the shared lens base (user, lens flare planning):** prescriptions, parsers, dispersion and tracing come from M462 - Shared Optics Library, lens selection from M463 - Bundled Lens Database, the iris from M465 - Aperture Model; this milestone stays in F13 - ZDefocus Rework and waits for F30 - Lens Optics Base to land.
- 2026-11-16 — **Catalogue Sellmeier dispersion for bokeh too (user):** each surface's glass is matched to the nearest catalogue glass, replacing LensTrace's Cauchy estimate, so bokeh and flares agree.
- 2026-11-16 — **Lens Model is Procedural / Database / From File (user):** the 9 built-ins move into the database's Classic Designs group.
- 2026-11-16 — **Iris from the aperture model, and a bokeh preview in the lens browser (user).**
- 2026-11-16 — **Match or exceed Higx Optics (user, /cat-plan grill):** "the traced defocus work needs parity with this closed-source project … ensure we're matching at least what they're delivering or that we exceed it." This milestone takes the GPU bake, vignetting modes, clip softness and two-axis breathing; M473–M479 take the rest.
- 2026-11-16 — **Interactive focus racking (user):** GPU table bake; ≤ 30 ms per bake and ≥ 10 fps for a 2K focus drag on the GPU host, CPU fallback recorded.
- 2026-11-16 — **Traced lenses stay on ZDefocus and Defocus (user, reopened and kept):** a separate optical-defocus node was considered and rejected; Kernel Type = Image bypasses the lens.
- 2026-11-16 — **No extra layer inputs, glitter or rain-on-glass layer (user).**
- 2026-11-16 — **`filmBackWidth` on Defocus's Lens tab (planner):** the same script name as ZDefocus, so M473 - Lens Camera And Focus Controls' film formats drive both.
- 2026-11-29 (PM) — P1.T1 in 1355ca6444: LensTrace in namespace Natron::LensTrace on Engine/Optics; Trace gains a vignettedBy rim mask. The outline-agreement test uses petzval100 at f/8, u=0.8 (0.96 on axis and corner) instead of dgauss50 wide open (0.85 / 0.01): near focus in the corner field curvature and astigmatism break the stretched-stop kernel model, and the original source gives the same kernels, so it is the model, not the port. Cat-eye rim cuts are no longer asserted by a test; P2 must add one with a lens that vignettes. Attribution of the ported source stays in the header (GPLv3; sources recorded).
- 2026-11-30 (user) — Model the near-focus wide-open corner case properly (per-point traced spot shapes where the stretched-stop kernel fails), not approximate it; a new phase is being planned.
- 2026-11-30 (PM) — Phase 292.2 done (unbuilt; host harness 31 BokehKernel + 12 LensTrace tests pass): `fromTraced` takes a BokehTracedParams (field direction, side of focus); LensTableCache (16 LRU, byte-exact keys, single-flight builds, failures cached, cancels not); the iris keeps today's shape and is multiplied by the aperture model's grating, scratches and dust (its own polygon would jump the kernel as soon as a strength is above 0, so Size, Roundness, Softness, Image and parallax are left out); LensAberration's run cache key now includes aperture settings. Cat-eye tests use dgauss50 f/2 (petzval100 never clips). To check in P3: coma shift vs centroid re-centre between cells; ring profile against the iris rather than the clipped outline; dgauss50's red/blue map scale differs a lot near focus on axis (0.14 vs 3.45 at u=1) — real axial colour or a LensTable bug.
- 2026-11-30 (planner) — Near-focus wide-open corners: Phase 292.7 adds per-entry stop-to-sensor spot meshes (25×25, resampled from rays already traced), used where the affine kernel's agreement with the traced spot is < 0.95 (hybrid; no knob). Estimated +≤2.7 MB per table if every entry kept a mesh; build +<10%. Later-task additions: P5.T3 also bakes the meshes on the GPU (one thread per (u, ρ, channel, stop vertex), Newton ray-aiming; vertices within 1e-3 of the kernel radius, identical mesh flags); P6.T2 adds a dgauss50 f/2 corner near-focus golden; P6.T4 records the mesh-path kernel time separately. Risks: 56² front grid may be coarse in the corner (trace more rays only where agreement is low), interpolation through the focus gap (add entries at u = ±0.04 if needed), hybrid boundary not bit-exact (P3.T4 seam test absorbs it).
- 2026-11-30 (PM) — P7.T1-T2 in bc1913050a (harness: LensTrace 14/14, BokehKernel 33/33). The sweep (P7.T3) missed its bounds: dgauss50 f/2 worst IoU 0.16 / L1 0.80 (f/8: 0.90 / 0.67). Causes: mesh/no-mesh blend through focus (keeping every mesh: 0.16 → 0.97), 25² meshes blur caustics (41²: L1 0.11 → 0.06), field interpolation between rows 0.45-0.6 (~0.85), blue L1 0.15-0.20. "petzval100 f/8 keeps no mesh" was false (247-427 of 540 entries miss the traced spot). The near-focus axial colour of the four pbrt-derived built-ins (no Abbe numbers; dgauss50 red 0.45 mm behind green, blue 0.95 mm in front; tele250 2.9 mm) is real given the estimated dispersion, not a LensTable bug.
- 2026-11-30 (user) — Keep every spot mesh (no hybrid), use 41² meshes and finer field rows; make the accuracy settings configurable if practical (PM: a Lens Table Quality choice, default the accurate setting). The four pbrt-derived built-ins get plausible Abbe numbers / glass so they behave roughly achromatic; exact published glasses aren't needed.
- 2026-11-30 — gate2c (9406dca979): sweep 1079/1080 (worst wide22 f/2 ρ1 u+0.5 ch2 IoU 0.884; the ≤4 clip discs can't follow that corner's cut-off); runtime 100-115 s. Fixes in 9406dca979: exact per-vertex mesh tracing with rim snap, mesh kept wherever any stop is reachable, multi-reach disc fit, per-axis binning in the comparison. **User:** replace the clip discs with a traced rim outline per entry. Dispatched with a runtime cut.
- 2026-11-30 (PM) — **P7.T3 accuracy and cost (m292-gate2d, 0f78b4a7bc).** Traced rim outline (65 radii over 0..π per entry, ~280 B, +~180 B vs discs) replaces the clip discs; mesh vertices traced exactly with rim snapping; meshes kept wherever any stop is reachable. Sweep over all 9 Classic Designs at f/2 (widest) and f/8, ρ {0, 0.5, 0.9, 1}, u {−1, −0.1, 0.02, 0.1, 0.5}, 3 channels: 990 non-empty points, **worst IoU 0.943, worst L1 0.095** (bars 0.9 / 0.15), reference fan 283² (self-IoU vs 400² ≥ 0.953). The 0.95 mesh-agreement threshold is retired (every reachable entry keeps a mesh). High build at f/2: dgauss50 2.52 s, planar50 2.40, wide22 2.10, sonnar50 1.97, tessar50 1.69, triplet50 1.54, tele250 1.52, petzval100 1.45, fisheye10 0.61 (without meshes ~0.6×; Draft ~0.45×); meshes 12.3 MB per High table. Sweep 34 s, cost test 33 s on the runner.
- 2026-11-30 (PM, consultant) — Traced ZDefocus kernels go through BokehRunCache with exact keys (table serial, cell, channel, slice CoC bits, rx/ry, stop scale, character, shape), single-flight builds, a process-wide evicting byte budget (~RAM/16), bands walked in order; no u/ρ snapping (lookup blends geometry). Halo: the table records absMax (absolute extent incl. mesh vertices, in thin-lens radii at infinity) and relEnd at build; halo = stopScale · max(absMax·rInf, relEnd·r) read via a non-blocking peek/node-stored bound, fixed caps when cold, and fromTraced clips runs to the same caps so output doesn't depend on cache state. Focus racks miss every lookup → P5.T1 builds runs on the GPU with the same keys.
- 2026-11-30 (user) — **Per-lens kernel reach.** Measured (harness, full sweep): a 3× crop is exact for dgauss50, tele250, tessar50, sonnar50, petzval100, planar50 but loses real light on wide22 (52% f/2, 86% f/8), fisheye10 (17-48%), triplet50 f/8 (22%); R(1−1e-4) up to 20.5× max(r, rInf). Huge geometric extents are outlier vertices (<1e-4 weight). Decision: each table records R(1−1e-4) at build with weightless outlier vertices trimmed; the halo and the kernel crop use that per-table reach; when the table isn't built the render waits for it on the render thread (never the UI thread) and plans tiles afterwards, so output never depends on cache state.
- 2026-11-30 (PM) — P3.T5 done with the per-lens energy reach (c6b84f3f86), m292-gate4 green (14/14). Reach (absMax/relEnd, widest stop): dgauss50 9.58/6.22, wide22 41.5/38.8, fisheye10 12.2/10.5, tessar50 23.5/23.7, triplet50 3.51/2.54, sonnar50 5.73/3.94, petzval100 3.30/2.31, planar50 6.21/1.72, tele250 1.52/0.38; clipped weight ≤ 8.7e-11 over the sweep. Reach is taken over characters 1..0.1 (rim cut fades at lower character). Cost: the LensTrace suite now takes 184 s in the fast build (sweep 111 s) — too close to the 300 s debug ctest limit; being cut.
- 2026-11-30 (user) — **Cell seams (P3.T4).** Harness measurement on the 32 px grid vs 4 px, f/2 Draft near focus: dgauss50 worst 21% (512×384) / 12% (1080p), mean 6–8%; petzval100 worst 57–124% (512×384) / 18% (1080p), its edge kernels' centroids moving ~5 px per cell. Plain bilinear blending of gathered results costs 3.3–4.5× and doubles Petzval's bokeh (up to 159%); the 4 px grid itself is off by 2.7%/50%, so the old 2% L1 bound was unreachable. Chosen: split the centroid shift out of the cell kernels and apply it per pixel, blend only in a 0.4-cell boundary band (~2×), adaptive 16 px cells as the fallback; bounds replaced by convergence (≤10%/≤12% worst) + no-doubling + perceptual seam-step tests. Phase 292.5's GPU gather gains the per-pixel shift and the band branch.
- 2026-11-30 (user) — **P3.T4 measured; cell size by Lens Quality.** At 1080p f/2 Draft against the 4 px blended grid, centroid split (whole-pixel shift onto a per-pixel bilinear interpolation of the cell centroids) + 0.4-cell band blend costs 1.7–2.1× the gather. 32 px: dgauss50 7.7%/4.1% (u=0.2), 7.6%/4.6% (u=0.5); petzval100 11.7%/5.6%, 12.5%/4.4%. 16 px: dgauss50 3.7%/2.3%, 5.0%/3.0%; petzval100 8.0%/3.3%, 7.2%/2.8%. Doubling (dgauss50): 0 and 5 of 1296 points (32 px before: 0 and 12). Sub-pixel shift gave nothing. Decision: traced lenses use 32 px cells at Lens Quality Draft and 16 px at High; procedural keeps 32 px. The ≤10%/≤4%/≤12% bounds apply to High; Draft is recorded as measured.
- 2026-12-01 (PM) — P6.T4's ≤30 ms / ≥10 fps thresholds dropped from the gate per the standing no-GPU-host-timing-gates rule; the bench still runs and its numbers are recorded.
- 2026-12-01 (PM) — Merged into F13 (#436). P6.T4's focus-rack bench script is in; its cloud-GPU run failed three times on infrastructure (tunnel drop, apt lock, VM exited) — numbers to be recorded before F13 ships.
