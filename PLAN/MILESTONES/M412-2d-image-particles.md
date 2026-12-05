# M412 - 2D Image Particles

Screen-space particles for comp, on the same POP engine as 3D (user, 2026-11-12). `ParticleSolverEnd` gains a 2D mode that keeps motion in a plane in image coordinates. `PopSourceImage` emits from an image's alpha or luma, taking `Cd` from the pixels. `ParticleRender` is an image node that draws particles as splats or image sprites, with motion blur from `v` and additive or over blending. An optional Scene camera input renders 3D particles straight to an image without Hydra (user, 2026-11-12).

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

## Scope

**In:**
- Shared prerequisite: `PopSource`'s id, birth-carry and life code is factored into `Engine/Geo/GeoParticleBirth.{h,cpp}`, and `GeoDisplace`'s image fetch and bilinear sampler into `Engine/Geo/`, so `PopSourceImage` reuses both.
- 2D mode on the particle solver (a Space knob on `ParticleSolverEnd`, with a planar step in `GeoParticles`): `force.z` zeroed before integrate and `P.z` and `v.z` zeroed after, so forces' z is ignored, positions in the image's canonical coordinates (pixels, honouring pixel aspect).
- `PopSourceImage` (a separate node, not an emission mode of `PopSource`): emit where an image's alpha or luma exceeds a threshold, with density proportional to it; `Cd` (and optionally `Alpha`) sampled from the pixels; initial velocity from a chosen vector layer.
- `ParticleRender`: input Particles (geometry), optional Sprite (image), optional Camera (scene). Splat shapes (disc, gaussian), size from `pscale`, colour from `Cd`/`Alpha`, sprites rotated by `angle`, additive or over, depth-sorted when a camera is set; motion blur by sub-frame splatting along `v` with shutter controls; output format knob.
- GPU and CPU paths for rendering.

**Out:**
- Lit particle renders (use `GeoToUSD` → USDRender).
- Volume-style particle shading (none).

**Edge cases:**
- Huge particle counts: splatting is a parallel scatter with per-tile bins; no cap.
- Particles off-screen: culled; RoI respected (render is local, unlike the sim).
- Camera given but particles in 2D mode: camera ignored with an info message.
- Sprite with alpha: premultiplied over; additive ignores sprite alpha.
- Proxy: `ParticleRender` scales positions and sizes to the requested scale.

**Assumptions:**
- Resolved: the camera projection uses `GeoCameraProjection::worldToFrame` (and `cameraMatrices`) from `Engine/Nodes/Scene/GeoCameraProjection.h`, which take a `ScenePayload`, camera path, frame, fps, aspect and fit mode.
- Birth positions use `GeoWeightedPick` (`assign`/`find` over cumulative weights) from `GeoSampler.h`.
- Soft dependency: the GUI sparks use `GeoWrangle` forces unless M406 - Particle Forces And Wrangle has landed, in which case wind and curl noise come from it.

## Phase 412.1: Shared helpers, 2D mode and emission

- [ ] M412.P1.T1 — Factor shared birth and image-sampling helpers (prerequisite)
  - files: `Engine/Geo/GeoParticleBirth.{h,cpp}`, `Engine/Nodes/Particles/PopSource.{h,cpp}`, `Engine/Geo/GeoImageSampler.{h,cpp}`, `Engine/Nodes/Geometry/GeoDisplace.{h,cpp}`
  - approach: Move `PopSource`'s id allocation (`__nextid`), birth-carry (`__birthcarry_*`) and life code into `GeoParticleBirth` and have `PopSource` call it, with no behaviour change. Factor `GeoDisplace`'s `fetchImage` result (`GeoDisplaceImage`) and bilinear sampling into `Engine/Geo/` and have `GeoDisplace` use it. This touches `PopSource.{h,cpp}` and `GeoDisplace.{h,cpp}` and runs first, before any other M412 task.
  - verify: existing `PopSource` and `GeoDisplace` tests pass unchanged; a small new test covers the shared sampler (bilinear at pixel centres and edges) and the birth helper (ids unique and never reused, carry accumulates across frames).
  - size: M
- [ ] M412.P1.T2 — Planar Space knob on `ParticleSolverEnd` and `GeoParticles`
  - files: `Engine/Nodes/Particles/ParticleSolverEnd.{h,cpp}`, `Engine/Geo/GeoParticles.{h,cpp}`, `Tests/Native/ParticleSolver2D_Test.cpp`
  - approach: A Space knob (3D / 2D) added in `initializeSolverKnobs`. In 2D, `GeoParticles::step` takes a `bool planar` parameter (or a new `GeoParticles::flatten`): zero `force.z` before integrate, and `P.z` and `v.z` after. This is the only edit M412 makes to `ParticleSolverEnd`, kept as its own small commit; M406 and M407 only read these files.
  - verify: `ParticleSolver2D_Test`: under 3D gravity in 2D mode z stays 0 for `P` and `v`; in 3D mode the result is unchanged.
  - size: M
- [ ] M412.P1.T3 — `PopSourceImage`
  - files: `Engine/Nodes/Particles/PopSourceImage.{h,cpp,reg.inc}`, `Tests/Native/PopSourceImage_Test.cpp`
  - approach: A separate node with an image input modelled on `GeoDisplace`'s `fetchImage`, using the shared sampler from M412.P1.T1. It renders the image at the requested frame and substep time and picks birth positions proportional to the chosen channel above a threshold with `GeoWeightedPick`. Ids, birth-carry and life come from `GeoParticleBirth`. It sets `P` in canonical coordinates, `Cd` from RGB, and `v` from an optional vector layer. Bundled gtest constraints apply (`INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`).
  - verify: `PopSourceImage_Test`: an image whose alpha is a left-half mask emits only in the left half; `Cd` matches the sampled pixels; ids are unique across frames.
  - size: M

## Phase 412.2: Rendering

- [ ] M412.P2.T1 — `ParticleRender` CPU splatter
  - files: `Engine/Nodes/Particles/ParticleRender.{h,cpp,reg.inc}`, `Tests/Native/ParticleRender_Test.cpp`
  - approach: An image node with a geometry input; bins particles to tiles covering the RoI, splats disc or gaussian footprints of `pscale` pixels with `Cd`/`Alpha`, or a sprite image rotated by `angle`; additive or over (over sorted by `id` for stability, which is unique and never reused). Motion blur splats N sub-samples along `v` over the shutter.
  - verify: `ParticleRender_Test`: one particle renders a disc of the right radius and colour; two overlapping particles in additive sum, in over composite; motion blur spreads energy along `v` with constant total.
  - size: L
- [ ] M412.P2.T2 — `ParticleRender` GPU path
  - files: `Engine/Nodes/Particles/ParticleRender.{h,cpp}`, `Engine/Gpu/Kernels/particlerender.slang`, `Engine/Gpu/Kernels/particlerender.cmake`, `Tests/Native/ParticleRender_Test.cpp`
  - approach: The GPU form of the M412.P2.T1 splatter, as a `.slang`/`.cmake` pair following the existing kernels (for example `aperture.{slang,cmake}`), with the same tile binning, footprints, blending and motion blur.
  - verify: `ParticleRender_Test`: GPU matches CPU within tolerance on the disc, additive, over and motion-blur cases.
  - size: L
- [ ] M412.P2.T3 — Camera projection for 3D particles
  - files: `Engine/Nodes/Particles/ParticleRender.{h,cpp}`, `Tests/Native/ParticleRender_Test.cpp`
  - approach: With a Scene camera connected, project `P` with `GeoCameraProjection::worldToFrame` (passing the `ScenePayload`, camera path, frame, fps, aspect and fit mode), scale `pscale` by perspective, depth-sort for over, and cull behind the camera.
  - verify: `ParticleRender_Test`: a particle at the camera's look-at point renders at frame centre; doubling distance halves its radius; particles behind the camera don't render.
  - size: M

## Phase 412.3: Proof

- [ ] M412.P3.T1 — GUI check and docs
  - files: `Tests/gui/m412_image_particles.py`, `Engine/Nodes/Particles/docs/PopSourceImage.md`, `Engine/Nodes/Particles/docs/ParticleRender.md`
  - approach: Sparks emitted from a Text node's alpha, blown by `GeoWrangle` forces (or M406's wind and curl noise if M406 has landed), rendered with motion blur over a plate; and the same 3D fountain from M405 - Particle Solver Core rendered through a camera.
  - verify: the script passes under Xvfb; screenshots sent with SendUserFile for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green including `PopSourceImage_Test` and `ParticleRender_Test`; `Tests/gui/m412_image_particles.py` passes under Xvfb.

## Decisions

- 2026-12-05 — **Image emission is a separate `PopSourceImage` node (user):** `PopSource`'s id, birth-carry and life code is first factored into shared helpers (`Engine/Geo/GeoParticleBirth.{h,cpp}`) in a prerequisite task at the start of M412, which also factors `GeoDisplace`'s image fetch and bilinear sampler into `Engine/Geo` for reuse. The planar Space knob is its own task, and `ParticleRender` is split into a CPU splatter task then a GPU task. (user)
- 2026-11-12 — **2D particles reuse the POP engine (user, /cat-plan grill):** a 2D solver mode, `PopSourceImage` and a `ParticleRender` image node, not a second solver.
- 2026-11-12 — **`ParticleRender` takes an optional camera (user):** 3D particles render straight to an image; Hydra stays for lit renders.

Shared design: `PLAN/DECISIONS/2026-11-12-geometry-simulation-expansion.md`.
