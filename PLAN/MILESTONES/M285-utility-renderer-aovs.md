# M285 - Utility Renderer AOVs

Expose Natron Utility's full output set through Hydra AOV descriptors and deliver it to
USDRender through M256 - Delegate AOV Selection, of which this renderer is the first full
client: data AOVs (depth, position, normals, UV, motion vectors, ids, albedo, coverage, any
primvar), lighting lobes, light groups, and Cryptomatte. Once delivered, a new USDRender
defaults to Natron Utility.

## Scope

**In:**
- Data AOVs: `depth` (USDRender convention), `Zlinear`, `Zdistance`, `P` (world), `Peye`, `N` (shading, world), `Ng`, `Neye`, `uv`/`st`, `motionFwd` and `motionBwd` (screen-space pixels per frame, plus Nuke's Distance / Velocity / normalized modes as a setting), `primId`, `instanceId`, `albedo`, `coverage`, `primvars:<name>`.
- Lighting AOVs: diffuse, specular, reflection, refraction, emission, shadow (unshadowed − shadowed), each direct-lit as M281/M282 compute them, summing to `color`.
- Light-group AOVs: one per UsdLux `lightgroup` value (lights with no group go to a default group).
- Cryptomatte: object (prim path), material and asset (model root) levels, ranked ID/coverage pairs at a `Cryptomatte Depth` setting (default 6), with the standard name, hash, conversion and manifest metadata.
- Filter-aware accumulation: data AOVs use closest-sample or average per their kind (ids and depth never filtered across surfaces).
- USDRender default renderer becomes Natron Utility for newly created nodes; the 3D viewer stays on Storm.

**Out:**
- The AOV selection UI and the AOV→layer mapping mechanism — M256 - Delegate AOV Selection.
- A Cryptomatte keyer node — M290 - Native Cryptomatte Keyer.
- Deep versions of these AOVs — M286 - Utility Renderer Deep Output.
- Diffuse GI AOVs — none (no diffuse GI); reflection and refraction AOVs carry the renderer's specular bounces.

**Edge cases:**
- Unselected AOVs cost nothing: the shading stage only computes bound AOVs (bitmask).
- Motion vectors on a static frame or zero shutter: zero vectors (not missing).
- Pixels with no hit: depth +inf (USDRender's existing convention), ids 0, Cryptomatte empty.
- A primvar AOV naming a primvar a prim lacks: zero for that prim; no warning.
- Over 6 overlapping ids per pixel: the lowest-coverage ids beyond the depth are dropped, per the Cryptomatte spec.
- Existing projects whose USDRender saved Storm keep Storm; only new nodes default to Natron Utility.

**Assumptions:**
- M256 - Delegate AOV Selection settles a mechanism that can carry delegate-specific AOV names and per-AOV metadata (Cryptomatte manifests); if it can't, M285 is re-planned with the user.
- Natron images can carry per-layer metadata into EXR writes (the Cryptomatte manifest keys); confirm against the native Write's metadata support.

## Phase 285.1: AOV production

- [x] M285.P1.T1 — AOV registry and generic data-AOV film path
  - files: `Engine/Nodes/Scene/Utility/UtilityAovs.{h,cpp}` (new), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp`, `Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp`, `Engine/Nodes/Scene/Utility/Wavefront.h`, `Engine/Nodes/Scene/Utility/UtilityRenderBuffer.{h,cpp}`, `Engine/Nodes/Scene/Utility/Kernels/FilmPick.slang`, `Engine/Nodes/Scene/Utility/Kernels/FilmAovPack.slang`, `Engine/Nodes/Scene/Utility/Kernels/FilmIdsTable.slang`, `Tests/Scene/NatronUtilityAovs_Test.cpp`
  - approach: one table of AOV name → HdAovDescriptor (format, clear value, kind: filtered or closest/heaviest-sample) in UtilityAovs; GetDefaultAovDescriptor (UtilityRenderDelegate.cpp:772) serves it. Replace the four hard-coded outputs (WavefrontAovs bools Wavefront.h:189-197, WavefrontTile arrays :201-214, AovFilm's _depth/_primId/_instanceId UtilityRenderPass.cpp:129-330, UtilityDeviceAovs' fixed planes UtilityRenderBuffer.h:231-292, the FilmIdsTable pick-plane constants) with a bitmask and indexed planes. Filtered kinds reuse the colour path (FilmScatter / addSample(...,true)); closest kinds reuse FilmPick. color/depth/primId/instanceId keep their current output.
  - verify: gtest, CPU and GPU — every registry name returns a valid descriptor and an unknown one an invalid descriptor; binding only `color` gives an aovs() mask with no data bits and allocates no pick planes; existing NatronUtility* tests stay green.
  - size: L

- [x] M285.P1.T2 — Geometric data AOVs
  - files: `Engine/Nodes/Scene/Utility/Kernels/AovData.slang` (new module), `Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang`, `Engine/Nodes/Scene/Utility/Kernels/Surface.slang`, `Engine/Nodes/Scene/Utility/Kernels/PreviewSurface.slang`, `Engine/Nodes/Scene/Utility/UtilityKernels.h`, `Engine/Nodes/Scene/Utility/UtilityMesh.{h,cpp}`, `Engine/Nodes/Scene/Utility/Wavefront.cpp`, `Engine/Nodes/Scene/Utility/UtilityAovs.cpp`, `Tests/Scene/NatronUtilityAovs_Test.cpp`
  - approach: at the primary hit, write Zlinear, Zdistance, P, Peye, N, Ng, Neye, uv/st, albedo, coverage and primvars:<name> into the T1 planes, only for set mask bits. Primvar AOVs need UtilityMesh to carry the named primvar as a channel (today it carries only st/unwrap ones, UtilityMesh.h:99-140); a prim lacking it gives zero. depth already exists.
  - verify: gtest — P and N on a unit sphere match the analytic values; a primvar AOV returns an authored constant and zero on a prim without it; a miss gives the clear values.
  - size: L

- [x] M285.P1.T5 — Motion-vector AOVs
  - files: `Engine/Nodes/Scene/Utility/Kernels/AovData.slang`, `Engine/Nodes/Scene/Utility/Wavefront.cpp`, `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp`, `Engine/Nodes/Scene/Utility/UtilityAovs.cpp`, `Tests/Scene/NatronUtilityAovs_Test.cpp`
  - approach: motionFwd/motionBwd project the hit's object-space point through its instance's motion rows and the camera at shutter open/close or ±1 frame (cameraAt Wavefront.cpp:1267, wavefrontCameraSteps, _motionRows Wavefront.cpp:1063-1086); a mode render setting selects pixels/frame, distance, velocity or normalized; a static frame or zero shutter gives (0,0).
  - verify: gtest — a cube translating 10 px/frame gives motionFwd (10,0) on its pixels and 0 on the static background; zero shutter gives zero vectors.
  - size: M

- [x] M285.P1.T3 — Lighting lobes and light groups
  - files: `Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang`, `Engine/Nodes/Scene/Utility/Kernels/ShadeLights.slang`, `Engine/Nodes/Scene/Utility/Kernels/Lights.slang`, `Engine/Nodes/Scene/Utility/UtilityLight.{h,cpp}`, `Engine/Nodes/Scene/Utility/UtilityKernels.h`, `Engine/Nodes/Scene/Utility/UtilityAovs.cpp`, `Tests/Scene/NatronUtilityAovs_Test.cpp`
  - approach: split each light contribution (ShadeSurface.slang:255-259) by lobe into filtered planes; contributions arriving after a specular bounce (ShadeSurface.slang:314-374) go to reflection/refraction, so the lobes still sum to `color`. UtilityLight reads the UsdLux lightgroup into a per-light group index; the registry accepts `lightgroup:<name>` by pattern (no group → default group). Hydra has no way for a delegate to advertise new AOV names, so group names are matched by pattern, not published on sync.
  - verify: gtest — the lobe AOVs sum to `color` within 1e-4 with a reflective surface in view; lights in groups `key` and `fill` give two AOVs that sum to `color`.
  - size: L

- [x] M285.P1.T4 — Cryptomatte AOVs and manifests
  - files: `Engine/Nodes/Scene/Utility/UtilityCryptomatte.{h,cpp}` (new), `Engine/Nodes/Scene/Utility/Kernels/Cryptomatte.slang` (new, plus slang_add_kernel in `Engine/Nodes/Scene/Utility/CMakeLists.txt`), `Engine/Nodes/Scene/Utility/UtilityScene.{h,cpp}`, `Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp`, `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp`, `Engine/Nodes/Scene/Utility/UtilityAovs.cpp`, `Tests/Scene/NatronUtilityAovs_Test.cpp`
  - approach: at sync, UtilityScene keeps per-prim object/material/asset path hashes (HydraRender::primPathHash, HydraRenderImpl.h:179) in a kernel table; per sample, accumulate (hash, filter weight) into a fixed per-pixel top-N table; write ranked pairs as Crypto<Level>00..NN 4-channel AOVs. GetRenderStats (UtilityRenderDelegate.cpp:891) publishes `aovMetadata:<aov>` = {name, hash, conversion, manifest}.
  - verify: gtest — two prims each half-covering a pixel give two ranks of ≈0.5; more than 6 overlaps keeps the 6 highest; the render stats map both names to their hashes.
  - size: L

## Phase 285.2: Delivery

- [x] M285.P2.T1 — Natron Utility AOVs through USDRender, written to EXR
  - files: `Engine/Nodes/Scene/USDRender.cpp`, `Engine/Nodes/Scene/AovLayers.cpp`, `Engine/Nodes/Scene/docs/USDRender.md`, `Tests/Scene/USDRender_Test.cpp`, `Tests/Scene/AovLayers_Test.cpp`
  - approach: add layouts and channel names for Zlinear, Zdistance, Ng, motionFwd/Bwd, albedo, coverage, lightgroup:*, Crypto*NN (AovLayers.cpp:159-191). In USDRender.cpp:2722-2729, emit Cryptomatte keys as `exr/cryptomatte/<7-hex>/{name,hash,conversion,manifest}` rather than `aov/<layer>/…`, so OiioWriteSupport.cpp:1074-1079 writes standard header attributes. Expose the motion-vector mode as a Utility render setting; document the AOV list.
  - verify: gtest — RenderVars N, motionFwd and CryptoObject give those layers with the right channel names; a native Write EXR carries cryptomatte/<id>/manifest and decodes two prims with a reference-decoder reimplementation in the test.
  - size: M

- [x] M285.P2.T2 — Natron Utility as the USDRender fallback renderer
  - files: `Engine/Nodes/Scene/USDRender.cpp`, `Engine/Nodes/Scene/docs/USDRender.md`, `Tests/Scene/USDRender_Test.cpp`
  - approach: the Renderer knob now defaults to Scene Default (USDRender.cpp:259,271), which falls back to Storm when the settings prim names none (USDRender.cpp:820-827 and 1597-1600). Change USDRender's fallback to Natron Utility when available, else Storm; update the tooltip (USDRender.cpp:251-256) and docs. Leave USDRenderSettings' Default Renderer (Storm, USDRenderSettings.cpp:182-196) alone, because the viewer also reads natron:renderer (Gui/SceneViewport.cpp:1772).
  - verify: gtest — a new node with no natron:renderer renders with Natron Utility; an explicit Storm choice stays Storm; with the delegate forced unavailable it falls back to Storm.
  - size: M

**Verification gate:** full build and ctest green on both backends; a multi-AOV render is written to EXR and opened in the viewer per layer under Xvfb, screenshots shared with the user.

## Decisions

- 2026-11-01 — **Lobes plus light groups (user).**
- 2026-11-01 — **Cryptomatte in this milestone (user);** the keyer is M290 - Native Cryptomatte Keyer.
- 2026-11-01 — **AOVs go through M256 - Delegate AOV Selection (user):** no interim per-AOV toggles.
- 2026-11-01 — **New USDRender nodes default to Natron Utility (user)** once this milestone lands; the viewer stays Storm.
- 2026-12-03 — **Freshness re-plan (PM, consultant):** the Utility film already had a fixed four-output AOV path (color, depth, primId, instanceId) and `Film.slang` was split into Film* kernels, so P1.T1 generalises that path; motion vectors split out as P1.T5; Cryptomatte EXR decoding moved to P2.T1; P2.T2 retargeted to the Scene Default fallback. Both assumptions hold, the EXR one only with `exr/cryptomatte/...` keys.
- 2026-12-03 — **Scene Default falls back to Natron Utility (user):** USDRender's Scene Default renderer resolves to Natron Utility (Storm when it is unavailable), so existing projects left on Scene Default switch too; this supersedes the 2026-11-01 "only new nodes" wording. An explicit renderer choice is never changed.
- 2026-12-03 — P1.T2 implemented in aad74ac784 (unbuilt; gates with P1.T5). Limits recorded for review: one `primvars:<name>` AOV per render (the film keeps the first binding; a second name re-syncs meshes); uv and st both carry the material's st primvar; albedo is the PreviewSurface diffuse colour. The GPU batch memory estimate gap it left is folded into P1.T5.
- 2026-12-03 — P1.T5 implemented in cf3706ee1b (unbuilt). PM calls: no ±1-frame mode, since transform motion is only sampled within the shutter and the delegate has no fps; vectors span frame time to shutter close (fwd) and open (bwd), scaled per frame. Modes: Distance = pixels moved while the shutter is open, Velocity = view-space x/y units per frame, Normalized = pixels per frame over window size. Only the Camera projection produces vectors; spherical, cylindrical and UV unwrap give zero (tooltip says so). The GPU batch estimate now counts the data-AOV planes.
- 2026-12-03 — P1.T3 implemented in ee3b38a55d (unbuilt). PM calls: lights read `lightgroup`, then `cycles:lightgroup`, so Cycles-authored scenes keep their groups; ungrouped lights, surface emission, Project3D plates and unlit colour go to `lightgroup:default`; each dome background goes to its dome's group; shadow gathers on bounced paths too; direct-path specular is the shadowed total minus diffuse (so coat lands there); bounces carry the AOV mask so bounce light reaches the lobes.
- 2026-12-03 — P1.T4 implemented in fc0dbccd0f (unbuilt), with the T5 namespace compile fix (gate run 47048390659 failed on it). Departures for review: the top-N table lives in the film on the host (both backends feed it per tile; one id float per ray per level on the device), and Cryptomatte buffers bypass addSample; each pixel holds 2×depth slots, then the lightest is replaced; asset level = innermost ancestor with a "model" container, else the top-level ancestor (unverified); instanced prototypes may hash the prototype path; every bound layer carries its level's full manifest.
- 2026-12-03 — Gate green on 9144d8310a (run 47116636777): ctest 1165/1165, `Tests/gui/m285_utility_aovs.py` 72/72. Fixes found by the gate: Qt `slots` macro clash, missing include, vector AOVs getting RGB channels (AovLayers), light groups read without the `inputs:` prefix (UtilityLight), Utility missing from the AOV checklist (DelegateSupport), and a stale viewer layer menu after a provisional answer (USDRender now corrects provisional layer lists once a spec is cached, at most one refresh). Follow-ups filed to the inbox: provisional settings summary staleness; settings prims with no camera silently yielding no AOVs.
- 2026-12-03 — **Screenshots approved (user)** (gate run 47116636777: rgba, depth, N, P, motionFwd, albedo, diffuse, specular, lightgroup key/fill, CryptoObject00, Scene Default). Review round 1 (Codex): 3 major + 1 minor fixed in b2de5133df; gate7 green with main merged (47131658772).
- 2026-12-03 — Merged to main as PR #513 (5f5be4d296) after gate10 (1184/1184, GUI 72/72) and PR CI green on fb44d49c20 (main with M725 and F22 merged in). This unblocks M286 - Utility Renderer Deep Output for F24 - Deep Rendering.
