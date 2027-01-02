# M760 - Utility Renderer Volumes

Natron Utility, the fork's own CPU and GPU renderer, draws meshes and points only: `UtilityRenderDelegate::GetSupportedRprimTypes()` (`Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp` ~895) drops every `UsdVolVolume`. This milestone adds volumes **for speed, not completeness**: Cycles and MoonRay already render volumes fully, and Utility's volumes are for quick comp work such as light shafts through haze and simple dust or smoke. Two sources render: a new **USDFogBox** node (a bounded, uniform haze, optionally broken up by cheap procedural noise) and `UsdVolVolume` prims with OpenVDB fields, read into NanoVDB on both the CPU path (`WavefrontCpu`, Embree) and the GPU path (`WavefrontGpu`, Slang). The integrator is a jittered fixed-step march with single scattering from the scene's non-dome lights, mesh shadow rays (which make the shafts), a cached per-light transmittance grid for self-shadowing, and an optional unshadowed dome ambient term. A shading control beyond density, colour and emission lands only if the volume bench shows it is free at its default and cheap when on. Origin: inbox new-milestone 2026-12-03T05:00, a user request during F22 - Native VDB UAT; refocused on performance by the user on 2026-12-30. Code references are to origin/main on 2026-12-30; re-check them at claim.

Phases run in file order, which is not their number order: 760.1, 760.6, 760.2, 760.3, 760.7, 760.4, 760.8, 760.5.

## Scope

**In:**
- A `volume` rprim in the Utility render delegate, with field bprims (`openvdbAsset` only), sync, edits, instancing, time-sampled file paths and `field:<name>` bindings as for meshes.
- A new USDFogBox Scene node: a box-bounded `UsdVolVolume` with no field bindings, an extent, uniform density, and optional noise (amplitude, frequency, octaves up to 4, offset), bound to a built-in volume material (USDVolumeMaterial's `natronVolume.glslfx` network) the user can override downstream.
- OpenVDB fields converted to NanoVDB grids (`libs/nanovdb`, `Engine/Geo/NanoVdbUpload.{h,cpp}`), one format on CPU and GPU, cached by file, grid, mtime and size, within the GPU memory budget.
- A jittered fixed-step march: step = voxel size (or the Fog Box's step size) x a **Volume Step Rate** render setting, jitter changing per progressive pass so passes converge; empty-space skipping through the NanoVDB tree (HDDA over active nodes); early termination once transmittance falls below a small threshold; the surface hit as the far limit.
- Uniform Fog Box haze: exact segment transmittance; noise is a separate branch that costs a uniform box nothing.
- Single scattering from distant, sphere, rect, disk and spot (ShapingAPI cone and focus) lights: every light per step, with a mesh shadow ray per light (the existing Embree/GPU occlusion paths, shadow links and `shadowEnable` honoured), and the volume's self-shadowing read from a cached per-light transmittance grid built once per light, volume or material edit and reused across passes and frames. The headlight lights volumes by the same rule as meshes, without shadow rays.
- Dome lights: an unshadowed ambient in-scatter term (the dome's average colour x the volume's albedo, dimmed by the self-shadow grid where it already exists), behind a Utility render setting **Volume Dome Ambient**, default on.
- Raster mode: an unlit march (density darkening and emission, no scattering) on the GPU raster path.
- Material: density, colour and emission (strength and colour) from the bound `natronVolume.glslfx` network, Storm's default volume material for an unbound VDB volume (`StormVolumeDefaultMaterial`).
- Anisotropy, absorption colour and the emission ramp/range, each admitted only by the rule in Decisions (free at default, at most 5% frame cost when on); a control that fails is left out and documented.
- All AOVs: beauty and alpha composited over surfaces; primId / instanceId / Cryptomatte from the march's first sample whose accumulated alpha passes 0.5; depth from that sample; a separate `volume` AOV holding the volumes' own light and alpha; deep output as volumetric segments, coalesced in the march to fit the deep Working Samples and compacted by the existing `DeepCompaction` pass (`UtilityDeepBuffer.cpp` ~510) with its existing settings.
- Warnings in the Utility scene warning list for what it cannot draw (reusing `volumeWarningText`, `DelegateSupport.cpp`), shown in node status, not toasts.
- A volume bench (`tools/bench/`, following `utility_raster_bench.{sh,py}` and `NATRON_UTILITY_PROFILE`) that records frame cost against the same shot without volumes; it informs decisions and UAT, never a ctest gate.
- Tests: CPU/GPU parity, goldens and a GUI check, small and committed, in `Tests/Scene/` and `Tests/gui/`.

**Out:**
- Fog Box in Cycles and MoonRay: M1194 - Fog Box In Cycles And MoonRay.
- Multiple scattering and cloud-style shading (powder effects, multi-lobe phase functions): Cycles and MoonRay cover it; none.
- Shadowed or sampled dome light in volumes, and volumes as light sources for other geometry: none.
- Volumes casting shadows on surfaces: none (a shadow ray from a surface ignores volumes).
- Unbiased tracking integrators (delta/ratio tracking): none.
- A fixed frame-time target: none; the bench reports and the user judges at UAT.
- Velocity-grid motion blur for volumes: M648 covers Cycles and MoonRay; none for Utility.
- Level-set rendering as a surface; vec3 or level-set grids as density: none (warned).
- A new authored volume output on USDVolumeMaterial (`outputs:natron:volume`): not needed, see Decisions.
- Storm drawing the haze in the viewer: unchanged; Storm draws nothing for a field-less volume.
- `UsdVolParticleField3DGaussianSplat` and general procedural volume prims: other prim types; none.
- An in-memory field path for native VDB or Pyro nodes: fields reach the delegate as files, as for Cycles and MoonRay (`GeoSceneIndex.cpp` ~268); none.

**Edge cases:**
- Volume with no density field but an emission field: pure emission.
- Density authored as `double` or `half`: converted to float NanoVDB. Vector or level-set density: warn and skip that field.
- Several instances or overlapping volumes: each instance marches its own transform; samples from overlapping volumes are taken in ray order.
- Mesh inside a volume: the march ends at the mesh hit, and the mesh is shaded with the transmittance to it.
- Camera inside a volume or Fog Box: the march starts at tMin.
- Fog Box with noise amplitude 0: takes the uniform fast path.
- Anisotropy at +/-1 (if admitted): clamped to +/-0.99.
- Render scale and region of interest: unchanged tiling.
- Cancel mid-march: the stop flag is polled per tile row on the CPU and per dispatch on the GPU, and the transmittance-grid build polls it too.
- A volume over the GPU memory budget: skipped with a node-status warning; the user's grid is never shrunk.
- Time-sampled field file paths: the frame's file is read; a frame without one draws nothing and warns.
- Raster mode without a GPU: falls back to Ray mode with the existing warning, and volumes are then lit.
- Deep output on with many steps: segments are coalesced in the march so a volume never overflows the pixel's Working Samples.
- Light, volume or material edit during a progressive render: the transmittance grid for that light/volume is rebuilt; the others are reused.

**Assumptions:**
- `UtilityRenderDelegate::GetMaterialRenderContexts()` can name `glslfx` so UsdImaging hands over USDVolumeMaterial's Storm network; P1.T1 verifies it.
- UsdImaging serves a `UsdVolVolume` with no field bindings to the delegate as a volume rprim with its extent; P6.T1 verifies it, and falls back to a schema-tagged volume prim if not.
- OpenVDB initialisation for field reading does not conflict with the Cycles delegate's in the test process (see the note at `Tests/Scene/VolumeRender_Test.cpp` ~62).
- The committed fixtures `Tests/fixtures/volume-sphere.0001.vdb`, `volume-sphere.0002.vdb` and `scene-volume.usda` (64 px) are reused; new fixtures are a few KB of `.usda`, no new VDBs over ~100 KB, no camera raws.
- Unconfirmed: the Fog Box shows its bounds in the viewer as a guide-purpose wire box it authors beside the volume prim.

## Decisions
- 2026-12-04 (user) — No interim warning: until this lands, a Scene Default (Natron Utility) render of a volume-only scene stays a silent black frame; USDRender gets no "volumes skipped" warning.

- 2026-12-04 — The Utility renderer reads USDVolumeMaterial's existing Storm network (`outputs:glslfx:volume`, `natronVolume.glslfx` parameter names) rather than a new authored output: the look the viewer's Storm preview shows is the look Utility should match, the knob-to-parameter mapping already exists and is documented (`Engine/Nodes/Scene/docs/USDVolumeMaterial.md`), and it adds no authored property to every scene. The planner should double-check this; the alternative is a fourth network (`outputs:natron:volume`) written by USDVolumeMaterial, which costs a node change and a documented mapping, and buys nothing the shared parameters do not already carry.
- 2026-12-04 — Storm's default volume material for an unbound volume means the material `StormVolumeDefaultMaterial` binds (0.8 grey colour, density 1, no emission, or emission strength 1 through the fire ramp when an emission field is chosen), not Storm's near-black fallback shader: the milestone request says "the same defaults as Storm's default volume material", and the fork's own default is what a user sees in the viewer.
- 2026-12-04 — Plan for size: L overall, five phases; the CPU path comes before the GPU path so that the GPU kernel is written against a working reference, and goldens are recorded from the CPU path.
- 2026-12-30 (user) — **Refocused on performance:** Utility volumes are for fast, simple comp effects (light shafts, simple dust and smoke); completeness is Cycles' and MoonRay's job. This supersedes the 2026-12-04 plan to honour every USDVolumeMaterial control.
- 2026-12-30 (user) — **Haze and VDB:** a uniform haze source is the common case for light shafts and the cheapest to render, and the codebase had none; VDB fields stay for dust and smoke.
- 2026-12-30 (user) — **USDFogBox node:** haze is scene data (a bounded volume prim) rather than a Utility render setting, so other renderers can follow (M1194 - Fog Box In Cycles And MoonRay) and it stays in the USD.
- 2026-12-30 (user) — **Uniform plus optional noise:** uniform is the fast path with exact transmittance; noise is off by default, at most 4 octaves, and must cost uniform boxes nothing.
- 2026-12-30 (user) — **Jittered fixed-step march:** predictable cost and smooth results; the slight bias is acceptable for a utility renderer. No tracking integrator.
- 2026-12-30 (user) — **Self-shadowing from a cached per-light transmittance grid**, not a nested march: fast at render with a small build cost, reused across passes and frames.
- 2026-12-30 (user) — **Dome lights give an unshadowed ambient term behind the Volume Dome Ambient setting (default on)**, so a dome-only rig doesn't leave haze black and users can turn it off for speed. No sampled dome light.
- 2026-12-30 (user) — **Admission rule for shading controls:** a control beyond density, colour and emission lands only if the volume bench shows 0% frame cost when left at its default (a fast path skips it) and at most 5% when on. A failing control is left out, and the docs say so. Measured before and after in one sitting on the GPU host and in the container for the CPU path; the numbers go in this section and are not a ctest gate (no GPU-host timing gates).
- 2026-12-30 (user) — **NanoVDB on CPU and GPU:** sparse, compact, one format for both paths, and the upload code already exists; per-sample lookups are a little slower than dense bricks, which the tree's empty-space skipping more than recovers on sparse smoke.
- 2026-12-30 (user) — **Raster mode runs an unlit march** (density darkening and emission, no scattering): a cheap preview; shafts need Ray mode.
- 2026-12-30 (user) — **Full AOV and deep support**, including a separate `volume` AOV for grading shafts in comp.
- 2026-12-30 — **Deep reuses the existing compaction** (user asked; code finding): `UtilityDeepBuffer` already runs `DeepCompaction::compactSamples` with a `maxSamples` budget that keeps contiguous volumetric segments as a depth profile, so volume steps are written as volumetric segments and no new deep setting is added. The march coalesces contiguous steps so a volume fits the Working Samples bins.
- 2026-12-30 (user) — **No fixed frame-time target:** the bench reports cost against the volume-free shot and the user judges at UAT.
- 2026-12-30 — **Settings names match Houdini's:** Volume Step Rate (default 0.25, as Karma), Volume Dome Ambient. Knob labels match script names (`volumeStepRate` → "Volume Step Rate").
- 2026-12-30 — **Phases re-planned for the refocus:** the 2026-12-04 five-phase plan is replaced; existing task IDs are kept where their subject survives and the new work gets new trailing IDs. The CPU path still comes first as the reference for the GPU kernel and the goldens.


- 2026-12-31 — **P1.T1: Scope assumption overturned.** Naming `glslfx` in `GetMaterialRenderContexts()` would switch every material that authors `outputs:glslfx:surface` (USDLayerTexturePaint's layered materials) to its glslfx surface in Utility, because Hydra picks a whole network per context (`hd/materialSchema.cpp:61-75`). The delegate keeps the default `{""}`, so surfaces are unchanged. Volumes read their network directly from the terminal scene index with `utilityVolumeNetwork`, glslfx first and then universal (Storm's order); UsdImaging builds every authored context's network (`usdImaging/dataSourceMaterial.cpp:684-700`). P2.T2 parses `UtilityMaterialDesc::volumeNetwork`, where the natronVolume node's identifier is the Sdr source-asset id, not a shader id. Code 9c56bd3d71.

- 2026-12-31 — P1.T2 (code 6fc725120b): the grid cache `UtilityVolumeGrid` lives on `UtilityScene`, like the texture pool. `NanoVdbGrid` storage is now 32-byte aligned and converts double and half grids to float; its other callers (`GeoSdfCollide`, `ParticleSolverEnd`) compile but should be watched at the gate. Nothing calls `prepare()` yet: P2.T1 hooks it into frame setup, off the Hydra sync thread, and P2.T2 passes a density/emission filter so velocity bindings aren't warned. The fixture's density is 4 inside the sphere, not 1. Test suites are `NatronUtilityVolumeScene` and `NatronUtilityVolumeTest`; gate on `NatronUtilityVolume`.

- 2026-12-31 — P6.T1 (code 63083f8413):
  - The fog values are constant primvars (`primvars:natron:fog:*`), not plain attributes, because Hydra passes only primvars to renderers (as with `natron:dicingRate`).
  - The material (`FogMaterial`) and guide box (`Bounds`) are children of the volume, so they follow its transform (the USDCube pattern).
  - The noise formula is density × max(0, 1 + amplitude × fBm) in box space; P2.T5 must match it, and it must read density from the primvars, not the material's `density` field reader.
  - Still open: the node icon (`Gui/Resources/Images/NativeNodes/USDFogBox.png`) is missing, and the guide box needs the user's OK at the first screenshot.

- 2026-12-31 — P2.T1 (code 80e5223170):
  - The vendored NanoVDB has no HDDA or Ray headers, so empty space is skipped with the tree's tile lookups, and step positions match a plain march for the GPU port.
  - `prepare()` runs once per snapshot version on the render thread. `volumeStepRate` (default 0.25) is a new Utility setting; the one-line `HydraRenderImpl.cpp` wiring sits beside M810 - MoonRay Startup Stall Bound's edits, to be rebased as needed.
  - Known gaps, for later tasks or the Feature review: volumes dim only colour and alpha, not the light-group, lobe, depth or ID AOVs (P4); there is no volume motion blur; every ray tests every volume placement's bounds (no BVH); shading is a fixed seam (density 1, albedo 0.8) until P2.T2.

- 2026-12-31 — P2.T2 (code 0d7ad5be7b):
  - Emission is light emitted per unit length, the way Storm integrates it, so it shows where density is 0.
  - An unbound flame volume uses `getFireRampColor(1.)` as a constant emission colour.
  - Storm's extra 0.25 × density × colour glow term is not ported.
  - A volume shader other than natronVolume's is treated as unbound.
  - The `prepare()` filter reads only the bindings the material uses.

- 2027-01-01 — Gate 1 (release, run 53089985971): 1918 of 1920 passed. Fixed in 5489a12656:
  - `AHeldGridIsNotReadAgain...` exposed a real race: two concurrent `prepare()` calls (the render thread and another caller) both read the same grid. The first caller now reads it and the others wait for its result.
  - `TheSphereGridIsMarched...` assumed a flat density, but the fixture fades over the outer fifth of the radius; the march matched trilinear sampling to 4e-6.
  - `AStopBeforeTheReadReadsNothing` now uses a private pool, so the background frame can't race it.

- 2027-01-01 — P2.T3 (code 840f9df354):
  - The transmittance lattice is flat, with a quarter of the density voxels per axis and at most 128 nodes; the cache is keyed by volume, placement and light path.
  - A grid is rebuilt only when an input it depends on changes (the density grid, placement, bounds, material density, or the light's direction or position); a colour or intensity edit does not rebuild.
  - A uniform box uses exact exp(−σ·d) shadowing. The noisy Fog Box needs noise-sampling in the builder (P2.T5).
  - Lights with shadows off get no self-shadowing, and volumes don't shadow each other.
  - The 128³ build cost is unmeasured; the P8 bench should report it.

- 2027-01-01 — P2.T4 (code 26f2d705ad):
  - The ambient adds albedo × the linked domes' mean radiance (weighted by solid angle) × the step's opacity, dimmed by the first self-shadow grid in light order.
  - Volume Dome Ambient (default on) restarts the progressive render without rebuilding the scene.
  - A UDIM or unloadable dome texture contributes its plain radiance.
  - P3.T1 must upload the per-light dome radiance list.

- 2027-01-01 — P2.T5 (code 1909509a92):
  - The noise lives in `Kernels/FogNoise.h`, shared by C++ and Slang (`UTILITY_FOG_NOISE_SLANG`), with recorded values at 5 points. P3 must guard against the compiler fusing a multiply and add into one instruction (mark it `precise`, or compare against the recorded values).
  - The normalised fBm spans about ±0.62, and the docs and tooltip now say so.
  - Fog emission is scaled by the box's density.
  - The shadow-grid spacing is approximate under non-uniform scale.
  - New 1 KB fixture: `Tests/fixtures/scene-fog-box.usda`.

- 2027-01-01 — Gate 2 (release, run 53102124762): 1919 of 1920 ctest cases passed; three render-level tests in the volume suite failed. Fixed in d289edcb57:
  - A fog box with no bound material got the default volume material's density 0 (it has no density field), so it drew nothing. It now keeps density 1, per the unbound-volume decision.
  - The dome-ambient render test's spot was too dim to lift the smoke measurably (3.4e-4 against the 0.01 check); its intensity is raised to 2000, with the check unchanged.

- 2027-01-01 — P3.T1 (code b4ce91061b):
  - `UtilityVolumeSources` now builds the frame's volume sources for both executors.
  - The GPU march (`Kernels/Volume.slang`, built with `-fp-mode precise`) runs in 256-sample dispatches, with a stop check between each, and `VolumeComposite.slang` lays the volume over the surfaces.
  - The kernel params field `slots` was renamed `shadowSlots`, because Qt's keyword macro broke Qt-including files.
  - The parity tests use a 1e-5 relative tolerance, with 1e-4 as the fallback if the float-vs-double march differs; they also check the GPU really rendered.
  - There is no GPU volume cancel test yet.
- GPU parity tolerance widened 1e-5 → 1e-4 (0cd431b4f7): gate 3 (run 53117821256) showed CPU/GPU march rounding up to 2.4e-5 relative; rounding-only, not a defect.
- Gate 3b (run 53128810773, 0cd431b4f7): release 1920/1920, NatronUtilityVolumeTest 20/20 repeats.
- P3.T2 over-budget: a volume whose grid plus self-shadow bytes exceed the GPU budget fails the frame as OverStorageRange (device Auto falls back to CPU with a node-status warning) rather than dropping only its shadow on the GPU, so GPU and CPU images never silently differ.
- Gate 4 (run 53137328632, eb2dc3403e, P3.T2): release 1920/1920 (CacheStressTest passed on retry, the flake M1191 - Gate Flakes Round 6 fixes), NatronUtilityVolumeTest 20/20.
- P7.T1 (1b9797e6d1): Raster frames with volumes leave the fused raster-shade path and use the normal raster batch, because a march inside the fused kernel cannot poll stop between dispatches; RasterShadeAccumulate.slang is unchanged.
- Gate 5 (run 53149548069, 1b9797e6d1, P7.T1): release 1920/1920, NatronUtilityVolumeTest 20/20, all six Raster* tests pass.
- P4.T1 (8b30aaf0ee): volume ids/depth come from the first sample taking transmittance below 0.5; a volume over empty background marks the pixel with a sentinel hit so film/Cryptomatte keep its values. Volumes are still marched only when Color is bound, and Zlinear/Zdistance keep the surface distance. Duplicate warning lines from the grid pool and UtilityScene were removed in favour of the stage check, with three shared helpers in DelegateSupport.
- P4.T2 (df1cc3b17f): deep volume segments are CPU-only; GPU deep with volumes returns Unsupported (Auto falls back to CPU, documented). Each volume gets at most half the pixel's Working Samples as equal stretches. In deep, volume light goes only to sample colour (no light groups/lobes; deep `volume` layer is 0).
- P8.T1 bench committed as f569e19bc7 (tools/bench/utility_volume_bench.{sh,py}); the scene .usda is generated at run time, the smoke shot reuses Tests/fixtures/volume-sphere.0001.vdb. Unverified until a release AppImage (run 53194369910) is available; that AppImage is also the 'before' side for P8.T2-T4.
- P8.T1 verified on the f569e19bc7 release AppImage, CPU (commits 4f7ed9bf9e camera authored in the stage, d8cc8f3a1f warm launches + flipped shot order + MAD-based noise band). Baseline CPU medians: base ~1.6 s, Fog Box ~14-17 s (about 9-10x base), smoke VDB ~1.6 s (about 1.1x). Self-compare (same AppImage both sides) reads within noise on every shot; default-rep bands are ~7-11% on fog but 27-39% on the short base/smoke shots, so the P8.T2-T4 admission runs use a higher BENCH_REPS and judge on the fog shot's median.
- P8.T2 anisotropy (476ba7074e; gate7 run 53197828311: 1920/1920 no retries, NatronUtilityVolumeTest 10/10). CPU bench: before f569e19bc7 vs after at g=0 (10 reps): fog 0.97x, smoke 1.08x, both within noise -> 0 costs nothing. After, g=0 vs g=0.5 (10 reps x2 interleaved, USDVolumeMaterial via USDAssignMaterial): fog 1.05x (band 7%), smoke 0.98x. The fog images differ with g, so anisotropy applied; the smoke images are byte-identical because the spot does not reach the smoke shot, so only the fog shot measures it. Admitted on CPU; the GPU-host compare runs in one cloud session with P8.T3/T4.
- P8.T3 absorption colour 64c53a4917: extinction_c = albedo_c + (1-albedo_c)(1-sqrt(absorption_c)), the formula already in USDVolumeMaterial.md. Gate8 (run 53210429465) failed only the two tint tests: the RGB march applied the grey extinction on top of the per-channel one (T*tint = exp(-tau(1+k))). Fixed in 4fe11ee660 (tint holds the full per-channel transmittance; explicit tinted flag on the GPU). Known limit: a non-absorbing volume behind an absorbing one still scatters with the grey T.
- P8.T4 emission ramp f2e2ad1bef: mapping copied from natronVolume.glslfx (16 stops, linear between stops, clamp to the range, strength x ramp, emissionColor unused when the ramp is on). The unbound default volume now glows through the fire ramp as StormVolumeDefaultMaterial does, instead of the ramp's last colour as a constant. GPU source rows grow from 13 to 26 for every volume; the bench decides whether that costs anything.
- 2027-01-01 — CPU bench on 0c0e96761a (gate11 run 53230569388: 1920/1920, known flakes CacheStress/OverlayPointMap on retry; NatronUtilityVolumeTest 10/10). Same AppImage, 20 reps interleaved, anisotropy 0: absorption colour (0.8 0.3 0.1) vs zero: fog 15.42 -> 20.49 s = 1.33x (fails the 5% rule); emission ramp vs zero: fog 1.08x (fails, marginal). Base and smoke within noise. The controls-off compare against 476ba7074e is unusable: the volume-free base shot also read 1.40x slower, so the host was loaded (load avg ~7.5 on 4 cores from other hosts' work). An opus implementer is reducing both controls' per-step cost before rerunning; a control still over 5% is reverted and documented per the rule.
- 2027-01-01 — 5ea4ee7037: per-step fades shared across a uniform volume (cached by optical depth per volume per ray) and across emission, scattering and tint, on every path including off; albedo/k precomputed; uniform-box tinted self-shadow as exp(-k*depth) (ulp-level change). Fog Box per-step: off 3 -> 1 expf, absorption 9 expf + 3 powf + 3 div -> 3 expf, ramp = off + a few multiplies. GPU shares one grey and one per-channel exp per step. Gate12 run 53242658139, then bench again.
- 2027-01-02 — Bench9 on 5ea4ee7037 (gate12 run 53242658139: 1920/1920, OverlayPointMap on retry; volume 10/10). Controls off vs 476ba7074e, 10 reps: base 1.05x, fog 0.96x, smoke 0.89x, all within noise -> off costs nothing. Absorption-on and ramp-on vs zero are inconclusive: the host loaded up mid-run (load avg 5-7 on 4 cores; noise bands 25-36%, the volume-free base read 1.09x/1.26x). Both move to one cloud VM session with the GPU compare (same AppImage, CPU and GPU, all three controls).
- 2027-01-02 — Cloud VM bench 1 (RTX 3060, Xeon E5-2673 v4 x19; run cloud-gpu-20270102T053410Z), 10 reps. Controls off, 476ba7074e vs 5ea4ee7037: fog CPU 0.99x, GPU 1.00x; base and smoke within noise -> off costs nothing on both paths. 5ea4ee7037, 2 interleaved rounds: absorption colour (0.8 0.3 0.1) vs zero: fog CPU 1.08x (slower, band 5%), GPU 1.05x (band 24%); emission ramp vs zero: fog CPU 1.03x (band 5%), GPU 1.07x (band 24%). GPU fog frames are ~0.4 s, so its band is too wide to judge; VM bench 2 reruns both at 30 reps x3 rounds before the admission call.
- 2027-01-02 (user) — **Absorption colour and the emission ramp are both admitted** despite reading just over 5% on one path: cloud VM bench 2 (cloud-gpu-20270102T054750Z, RTX 3060, 90 frames a side, 3 interleaved rounds) on 5ea4ee7037 gave absorption colour fog CPU 1.08x, GPU 1.04x; emission ramp fog CPU 1.03x, GPU 1.06x (GPU band 24%). Both cost nothing when off (bench 1). The user judges them at UAT. P8.T2-T4 checked off (anisotropy admitted earlier).

## Phase 760.1: Volume prims and NanoVDB fields

- [x] M760.P1.T1 — A volume rprim in the Utility render delegate
  - files: `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp` (`GetSupportedRprimTypes` ~895, `CreateRprim`, `GetSupportedBprimTypes`, `CreateBprim`, `GetMaterialRenderContexts`), new `Engine/Nodes/Scene/Utility/UtilityVolume.cpp/.h` (follow `UtilityMesh.cpp/.h` for sync, dirty bits, instancers and render tags), `Engine/Nodes/Scene/Utility/CMakeLists.txt`, `Engine/Nodes/Scene/Utility/UtilityScene.h/.cpp` (a `Volume` record with `addVolume` / `setVolumeFields` / `setVolumeInstances` / `setVolumeMaterialId` / `removeVolume`, in `Snapshot` beside `geometries`, versioned as geometries are)
  - approach: `HdVolume` rprim, supported type `volume`, field bprim `openvdbAsset` (`field3dAsset` is accepted and warned). Sync pulls field bindings (field name → bprim path), the prim's extent, transform, material id and visibility into `UtilityScene`, with the render-tag, categories and instancer handling meshes have. A volume with no field bindings is kept (the Fog Box case, P6) with its extent. No voxel loading yet. Make sure `GetMaterialRenderContexts()` includes `glslfx`, keeping the surface terminal handling (`UtilityMaterial.cpp`) as it is. Never name an identifier `slots`, `signals` or `emit`.
  - verify: a gtest in a new `Tests/Scene/NatronUtilityVolume_Test.cpp` (registered in `Tests/CMakeLists.txt` beside the other `NatronUtility*` tests; harness copied from `Tests/Scene/NatronUtilityMaterial_Test.cpp`) opens `scene-volume.usda` through the Utility delegate and checks the snapshot holds one volume with two named fields and its material id, and that a transform edit gives a new version. The bundled gtest is old: no `GTEST_SKIP`.
  - size: L

- [x] M760.P1.T2 — Read OpenVDB fields into cached NanoVDB grids
  - files: new `Engine/Nodes/Scene/Utility/UtilityVolumeGrid.cpp/.h`, `Engine/Nodes/Scene/Utility/UtilityVolume.cpp`, `Engine/Nodes/Scene/VolumeFields.cpp/.h` (`readGridsCached`, `boundGrids` for names, class and bounds), `Engine/Geo/NanoVdbUpload.{h,cpp}` (reuse its conversion), `Engine/Nodes/Scene/Utility/UtilityGpuLimits.h`
  - approach: for each bound field, read the grid from the asset's `filePath` (resolved at the scene time, time-sampled paths included) by `fieldName` / `fieldIndex`, and convert float, double and half scalar grids to a float NanoVDB grid; vec3 and level-set grids are not read and a warning is recorded. Load lazily on the first render, cache by (file, grid name, mtime, size) as `readGridsCached` does, drop on a path or file change. Sum the grids' bytes against the budget in `UtilityGpuLimits.h`; over it, skip with a warning (never shrink). Load off the Hydra sync thread and poll the stop flag between grids. Check the OpenVDB init order in Assumptions.
  - verify: `NatronUtilityVolumeTest.*`: the density grid of `volume-sphere.0001.vdb` has the bounds and voxel size `Tests/Scene/VolumeFields_Test.cpp` ~39 states (radius 0.5, centre x = -0.625, 1/24 voxels), the value at its centre is 1 and outside 0; a vec3 grid, a missing file and a wrong grid name each give a warning and no grid; a changed file reloads.
  - size: L

**Verification gate:** build; `NatronUtilityVolumeTest.*`; `NatronUtility*` unchanged.

## Phase 760.6: The USDFogBox node

- [x] M760.P6.T1 — USDFogBox authors a bounded haze volume
  - files: new `Engine/Nodes/Scene/USDFogBox.cpp/.h` and its `.reg.inc` (follow `Engine/Nodes/Scene/USDVolume.cpp/.h` for authoring a `UsdVolVolume`, and `USDVolumeMaterial` for the material it binds), the Scene node registration list beside `USDVolume`, new `Engine/Nodes/Scene/docs/USDFogBox.md`, `Engine/Nodes/Scene/Utility/UtilityVolume.cpp` (read the Fog Box's attributes into the volume record)
  - approach: the node authors a `UsdVolVolume` with no field bindings, an extent from its Size and Center knobs and a transform, plus `natron:fog:*` attributes for Density, Noise Amplitude (default 0), Noise Frequency, Noise Octaves (1–4) and Noise Offset (animatable, for drift), and Step Size in world units (default: box diagonal / 64). It binds a built-in `natronVolume.glslfx` material for Colour and Emission, which a downstream material assignment can replace. It also authors a guide-purpose wire box so the bounds show in the viewer (Unconfirmed in Assumptions; ask the user at the first screenshot). Verify first that UsdImaging serves a field-less volume as a volume rprim with its extent; if it does not, record why in Decisions and tag the prim with an applied schema the delegate recognises. Knob labels match script names. Docs and tooltips never name other applications.
  - verify: a gtest in `Tests/Scene/USDFogBox_Test.cpp` (registered in `Tests/CMakeLists.txt`): the node's stage holds the volume with the knob values on its attributes and the extent from Size; through the Utility delegate the snapshot holds one field-less volume with those values; a Density change gives a new version.
  - size: L

**Verification gate:** build; `USDFogBox*`, `NatronUtilityVolumeTest.*`; `USDVolume*` unchanged.

## Phase 760.2: CPU march

- [x] M760.P2.T1 — Fixed-step march with single scattering on the CPU
  - files: new `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp/.h` (the integrator, free of Hydra, testable alone), `Engine/Nodes/Scene/Utility/WavefrontCpu.cpp/.h`, `Engine/Nodes/Scene/Utility/Wavefront.cpp` (frame setup, light table ~340-411), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h/.cpp` (the `volumeStepRate` setting, default 0.25)
  - approach: per camera ray, the surface hit's `t` is the far limit. For each volume instance in range, transform the ray into grid space, clip it to the active bounds, and walk the NanoVDB tree with HDDA so inactive regions cost nothing. Inside active regions, step at voxel size × Volume Step Rate with one jitter offset per pixel per progressive pass. Extinction is the density field × the material's density. At each step, add emission and the in-scatter from every non-dome light (isotropic phase): the light's radiance × a mesh shadow ray through the existing occlusion path (shadow links and `shadowEnable` honoured) × the volume's transmittance to the light, which is 1 in this task (P2.T3 replaces it). Stop once transmittance falls below 1e-3. Composite premultiplied colour and alpha = 1 − T over the surface behind. The headlight scatters by the same rule as for meshes, without a shadow ray. Poll the stop flag per tile row. Record the profile stage under `NATRON_UTILITY_PROFILE`.
  - verify: `NatronUtilityVolumeTest.*`: the integrator alone on a constant-density box gives alpha 1 − exp(−σ·L) within 2% on a central ray, 0 on a missing ray; a surface in front is untouched and one behind is darkened by T; a spot light behind a card with a hole lights a shaft that is brighter inside the cone than outside it and dark in the card's shadow; a render of `scene-volume.usda` darkens its side of the card as `VolumeRenderCycles.TheVolumeDarkensItsSide` checks.
  - size: L

- [x] M760.P2.T2 — Density, colour and emission from the volume material on the CPU
  - files: `Engine/Nodes/Scene/Utility/UtilityMaterial.cpp/.h` (`UtilityMaterialDesc`, `utilityMaterialFromNetwork`: add a volume part), `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp`, `Engine/Nodes/Scene/Utility/WavefrontCpu.cpp`
  - approach: read the `volume` terminal's `natronVolume.glslfx` parameters `density`, `color`, `emissionStrength` and `emissionColor`, using the glslfx file's own defaults when unauthored; ignore the other parameters in this task (P8 admits or rejects them). An unbound VDB volume gets `StormVolumeDefaultMaterial`'s values (0.8 grey, density 1; strength 1 with the fire ramp's last colour as a constant when `chooseEmissionField` finds a field). Field aliases map `densityField` / `emissionField` to the bound fields as `StormVolumeDefaultMaterial::getFieldAlias` / `getEmissionFieldAlias` do, and USDVolumeMaterial's `densityGrid` / `emissionGrid` knobs give the names.
  - verify: `NatronUtilityVolumeTest.*`: render pairs differing in one control change the output as documented (doubling density gives alpha 1 − T²; colour changes the scattered colour only; emission strength 0 versus 1 lights an unlit scene); an unbound volume matches one bound to a USDVolumeMaterial left at the Storm default values.
  - size: M

- [x] M760.P2.T3 — Self-shadowing from a cached per-light transmittance grid
  - files: new `Engine/Nodes/Scene/Utility/UtilityVolumeShadow.cpp/.h`, `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp`, `Engine/Nodes/Scene/Utility/UtilityScene.h/.cpp` (cache keyed by light, volume and material versions)
  - approach: for each (light, volume) pair, build a coarse dense transmittance grid over the volume's active bounds (a quarter of the density resolution per axis, capped at 128³) by marching from each cell toward the light (along the direction for distant lights, toward the position for local ones). The march reads it trilinearly in place of P2.T1's transmittance of 1. Build lazily, polling the stop flag, and reuse it across progressive passes and frames until the light, volume or material version changes. A uniform Fog Box with noise amplitude 0 skips the grid and uses the exact exp(−σ·d) to the box exit toward the light.
  - verify: `NatronUtilityVolumeTest.*`: a sphere VDB lit from one side is darker on its far side than its near side by a margin; a uniform box's in-scatter matches the analytic single-scatter value for a distant light within 3%; a second pass with no edits rebuilds no grid (a build counter); a light move rebuilds only that light's grids.
  - size: L

- [x] M760.P2.T4 — Dome ambient term and its setting
  - files: `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp`, `Engine/Nodes/Scene/Utility/Wavefront.cpp` (dome light average colour), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h/.cpp` (`volumeDomeAmbient` setting, default on)
  - approach: when the setting is on, each step adds the dome lights' average radiance (computed once per frame from the dome texture or colour) × the volume's albedo, dimmed by the self-shadow grid's value at the sample when a grid already exists for some light (no grid is built for it). No rays.
  - verify: `NatronUtilityVolumeTest.*`: under a dome-only rig a volume is lit with the setting on and unlit (emission only) with it off; turning it off leaves a spot-lit render unchanged.
  - size: M

- [x] M760.P2.T5 — Fog Box haze and noise in the CPU march
  - files: `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp/.h`, `Engine/Nodes/Scene/Utility/WavefrontCpu.cpp`
  - approach: a field-less volume marches its box at its Step Size × Volume Step Rate. With noise amplitude 0 the segment transmittance is exact (exp(−σ·Δt)) and no noise is evaluated: a separate branch. With noise on, density = σ × max(0, 1 + amplitude × fBm(frequency × p + offset)) with up to 4 octaves of a cheap gradient noise, shared with the GPU kernel through a header both sides include or mirror bit-for-bit.
  - verify: `NatronUtilityVolumeTest.*`: a uniform box (hand-authored `.usda` fixture, a few KB) matches the analytic alpha within 1% with no jitter noise between two passes; noise amplitude 0 and 1 differ, and amplitude 0 takes the uniform branch (a counter); the noise function matches recorded values at a few fixed points.
  - size: M

**Verification gate:** build; `NatronUtilityVolumeTest.*` CPU cases; `NatronUtility*`, `USDVolumeMaterial*`, `USDFogBox*` unchanged.

## Phase 760.3: GPU path

- [x] M760.P3.T1 — NanoVDB upload and the Slang volume march
  - files: new `Engine/Nodes/Scene/Utility/Kernels/Volume.slang`, `Engine/Nodes/Scene/Utility/Kernels/UtilityTypes.slang`, `Engine/Nodes/Scene/Utility/UtilityKernels.cpp/.h` (buffer and table binding), `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp/.h`, `Engine/Nodes/Scene/Utility/GpuTracer.cpp` (shadow rays from volume samples through `recordOccluded`), `Engine/Nodes/Scene/Utility/UtilityGpuLimits.h`, `Engine/Geo/NanoVdbUpload.{h,cpp}`
  - approach: port P2.T1, P2.T2, P2.T4 and P2.T5 to a Slang kernel run after `ResolveHits` and before the surface composite, with the hit distance as the far limit. NanoVDB grids go to storage buffers through the existing upload code, read with NanoVDB's GPU accessor and HDDA. Shadow rays per light per step go through the GPU occlusion path in batches. Over the `UtilityGpuLimits` budget, a clear message in the `Tracer::Status::OverStorageRange` style. Same step positions and jitter as the CPU, so the images agree within the existing GPU parity tolerance. Poll stop per dispatch. Tests use `GPUTEST_DEVICE_OR_SKIP` as `NatronUtilityGolden_Test.cpp` does.
  - verify: `NatronUtilityVolumeTest.GpuMatchesCpu*`: `scene-volume.usda`, the uniform Fog Box and the spot-shaft scene differ from the CPU by less than the existing GPU parity tolerance (use the value from `NatronUtilityGolden_Test.cpp`); the P2.T2 control pairs give the same directions on the GPU. Slang compiles locally in the published image; otherwise the remote gate checks it.
  - size: L

- [x] M760.P3.T2 — Transmittance grids on the GPU
  - files: `Engine/Nodes/Scene/Utility/Kernels/VolumeShadow.slang` (new), `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp`, `Engine/Nodes/Scene/Utility/UtilityVolumeShadow.cpp/.h`
  - approach: build the P2.T3 grids in a compute pass (one thread per cell) into device buffers, cached under the same version keys as the CPU and rebuilt only on change; the march reads them trilinearly in software (no 3D textures exist). The uniform Fog Box keeps its exact path.
  - verify: `NatronUtilityVolumeTest.GpuMatchesCpu*` with self-shadowing on; the build counter shows no rebuild on a second pass.
  - size: L

**Verification gate:** build with GPU enabled; `NatronUtilityVolumeTest.*` GPU cases on the remote GPU gate or a GPU host; no CPU regressions.

## Phase 760.7: Raster mode

- [x] M760.P7.T1 — Unlit volume march in Raster mode
  - files: `Engine/Nodes/Scene/Utility/Kernels/Volume.slang` (an unlit entry point), the raster pass in `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp` / `UtilityRenderPass.cpp`, `Engine/Nodes/Scene/Utility/Kernels/RasterShadeAccumulate.slang`
  - approach: after the raster depth is resolved, march each pixel's view ray up to the raster depth with density darkening and emission only (no lights, no shadow rays, no transmittance grids), composited over the raster colour, accumulated across raster samples as the surface is. The Fog Box's uniform path is exact here too.
  - verify: `NatronUtilityVolumeTest.Raster*` (GPU macros): a volume darkens the card behind it and an emissive volume glows in Raster mode; a spot light changes nothing in Raster.
  - size: M

**Verification gate:** build with GPU; `NatronUtilityVolumeTest.Raster*`; existing `NatronUtilityRaster*` tests unchanged.

## Phase 760.4: Warnings, AOVs and deep

- [x] M760.P4.T1 — Volume warnings, ids and depth AOVs
  - files: `Engine/Nodes/Scene/Utility/UtilityScene.cpp` (`warnings()`), `Engine/Nodes/Scene/DelegateSupport.cpp` (`volumeWarningText`, reused with the Utility name), `Engine/Nodes/Scene/Utility/UtilityAovs.cpp`, `Engine/Nodes/Scene/Utility/UtilityCryptomatte.cpp`, `Engine/Nodes/Scene/Utility/Kernels/FilmIds.slang` if the volume's primId needs a path, `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp`, `Engine/Nodes/Scene/Utility/Kernels/Volume.slang`
  - approach: warnings for a non-OpenVDB field, an unreadable file, a missing grid, an unsupported grid type, an over-budget volume, and a `field3dAsset`, in `volumeWarningText`'s wording, shown in node status. The march records the first sample where accumulated alpha passes 0.5: its primId, instanceId and Cryptomatte hashes go to the id AOVs and its depth to the depth AOV; a pixel whose volumes never pass 0.5 keeps the surface's ids and depth. Recording only happens when those AOVs are bound.
  - verify: `NatronUtilityVolumeTest.*`: each warning appears for its fixture (the `kWrongGridName` pattern of `Tests/Scene/VolumeRender_Test.cpp` ~100); a dense volume shows its primId and depth at its centre and the card's outside it; existing `NatronUtilityAovs*` tests unchanged.
  - size: M

- [x] M760.P4.T2 — The volume AOV and deep segments
  - files: `Engine/Nodes/Scene/Utility/UtilityAovs.cpp/.h` (a `volume` AOV: the volumes' own premultiplied light and alpha), `Engine/Nodes/Scene/Utility/UtilityDeepBuffer.cpp/.h`, `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp`, `Engine/Nodes/Scene/Utility/Kernels/Volume.slang`, `Engine/Nodes/Scene/docs/NatronUtility.md` (find the renderer doc with `git grep -l "Natron Utility" Engine/Nodes/Scene/docs`)
  - approach: the `volume` AOV accumulates only the volume samples' light and alpha. With deep output on, the march writes volumetric segments (z, zback, premultiplied colour, alpha, ids), coalescing contiguous steps so each volume uses at most a fixed share of the pixel's Working Samples bins, then the existing `DeepCompaction` pass (`UtilityDeepBuffer.cpp` ~510) compacts them with its existing settings. No new deep setting. Document the AOV and the deep behaviour.
  - verify: `NatronUtilityVolumeTest.*`: beauty = surface-only beauty × T + `volume` AOV within float tolerance; a deep render of the volume scene flattens to the flat beauty within the existing deep parity tolerance (`NatronUtilityDeep*` tests show it) and never exceeds the Working Samples; a DeepHoldout of a card placed inside the volume cuts its part of the volume.
  - size: L

**Verification gate:** build; `NatronUtilityVolumeTest.*`; `NatronUtilityAovs*`, `NatronUtilityDeep*` unchanged.

## Phase 760.8: Bench and the shading controls admitted by it

- [x] M760.P8.T1 — A Utility volume bench
  - files: new `tools/bench/utility_volume_bench.{sh,py}` (follow `tools/bench/utility_raster_bench.{sh,py}`), new small scene fixtures under `tools/bench/` (a spot-lit Fog Box shot, the same shot without it, and a smoke VDB shot reusing `volume-sphere.0001.vdb` or a VDB of a few hundred KB at most), `tools/bench/README.md`
  - approach: run each shot from an AppImage with `NATRON_UTILITY_PROFILE` set and report median and p95 frame times for the CPU and GPU paths, and each volume shot's cost relative to its volume-free twin. A `--compare` mode runs two AppImages (before/after) in one sitting with one command. Keep a full run under the bench runtime budget (about 30 min on the N100 host); trim reps first.
  - verify: the bench runs end to end in the container on the CPU path and prints the table; `--compare` of the same AppImage against itself reports no difference beyond noise.
  - size: M

- [x] M760.P8.T2 — Admit or reject anisotropy
  - files: `Engine/Nodes/Scene/Utility/UtilityMaterial.cpp`, `Engine/Nodes/Scene/Utility/UtilityVolumeMarch.cpp`, `Engine/Nodes/Scene/Utility/Kernels/Volume.slang`, `Engine/Nodes/Scene/docs/USDVolumeMaterial.md`
  - approach: read `anisotropy`; a Henyey-Greenstein phase (clamped to +/-0.99) replaces the isotropic one only when it is non-zero, a branch taken once per volume, not per step. Bench before and after with P8.T1's `--compare` on the GPU host and on the CPU path. Admit if 0 costs nothing and a non-zero value costs at most 5%; otherwise revert the code and document it as not honoured by Natron Utility. Record the numbers in `## Decisions`.
  - verify: if admitted, `NatronUtilityVolumeTest.*`: forward versus back scattering under a single light changes with the sign of anisotropy, on CPU and GPU; either way the numbers are in Decisions and the docs table says whether Utility honours it.
  - size: M

- [x] M760.P8.T3 — Admit or reject absorption colour
  - files: as P8.T2
  - approach: read `absorptionColor`; when non-zero, extinction and transmittance become RGB (a per-volume branch), otherwise the grey path is unchanged. Same bench, rule and record as P8.T2.
  - verify: if admitted, `NatronUtilityVolumeTest.*`: a non-zero absorption colour tints the transmitted surface on CPU and GPU; either way the numbers are in Decisions and the docs say whether it is honoured.
  - size: M

- [x] M760.P8.T4 — Admit or reject the emission ramp and range
  - files: as P8.T2, plus `Engine/Nodes/Scene/StormVolumeDefaultMaterial.cpp` for the unbound default's fire ramp
  - approach: read `useEmissionRamp`, `emissionRangeMin/Max` and `emissionRamp0..15`; when the ramp is on, the emission field is mapped through the 16 stops (a small table per volume). Off keeps P2.T2's constant colour. Same bench, rule and record as P8.T2. If admitted, the unbound volume's default uses the fire ramp as `StormVolumeDefaultMaterial` does.
  - verify: if admitted, `NatronUtilityVolumeTest.*`: with the ramp on, the grid's centre maps to the last stop's colour and its edge to the first, on CPU and GPU; either way the numbers are in Decisions and the docs say whether it is honoured.
  - size: M

**Verification gate:** build; `NatronUtilityVolumeTest.*`; bench numbers for each control recorded in Decisions.

## Phase 760.5: Goldens, the viewer and the docs

- [ ] M760.P5.T1 — Goldens, a GUI check and the docs
  - files: `Tests/Scene/NatronUtilityGolden_Test.cpp` (add `VolumeCpu`, `VolumeGpu`, `FogBoxShaftCpu`, `FogBoxShaftGpu` following `TexturedSubdivisionCpu` / `TexturedSubdivisionGpu`), `Tests/fixtures/native-golden/NatronUtility/` (half-float compressed references, at most 64 px, a few KB each), new `Tests/gui/utility_volume.py`, `Engine/Nodes/Scene/docs/USDVolumeMaterial.md` (a Natron Utility column: which controls are honoured, per P8), `Engine/Nodes/Scene/docs/USDFogBox.md`, `Engine/Nodes/Scene/docs/NatronUtility.md` (Volume Step Rate, Volume Dome Ambient, the Raster behaviour)
  - approach: record goldens in the published image, not `natron-dev` (no EGL there), with `Tests/gui/run-gl-tests.sh` for the GPU ones under Xvfb. Check `du -sh Tests/fixtures` before and after; the new files total at most a few hundred KB. The GUI script builds a USDFogBox with a spot light shining through a card with a hole, plus a USDRender set to Natron Utility, and checks the viewer pixel in the shaft is brighter than outside and changes with the Fog Box's Density knob. It runs at 1920x1080, scale 1. Take screenshots under Xvfb (the shaft, the Fog Box's panel, the render settings) and share them, one file each, for the user's approval before the task is checked off.
  - verify: `NatronUtilityGoldenTest.Volume*` and `FogBoxShaft*` pass against the references (`--record-goldens` dirties the worktree: `git checkout Tests/fixtures` before staging anything else, never `git add -A Tests`); `Tests/gui/utility_volume.py` passes under Xvfb (first-launch update dialog pre-seeded off); the docs list the Utility column and the new settings.
  - size: L

**Verification gate:** full build with GPU; `NatronUtilityVolumeTest.*`, `NatronUtilityGoldenTest.*`, `NatronUtility*`, `USDFogBox*`, `USDVolumeMaterial*`, `VolumeRender*` (CPU and GPU); the GUI script under Xvfb with screenshots approved by the user; the bench table and P8's admission numbers recorded in Decisions; PR CI green on the release and debug-assert legs.







