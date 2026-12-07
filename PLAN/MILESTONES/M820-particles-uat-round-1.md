# M820 - Particles UAT Round 1

Fixes and additions from the first UAT of F19 - Particles. The particle nodes lose the "Pop" prefix and become `Particle*`. The particle loop is built from the selection as `ParticleLoopBegin` → `ParticleEmit` → `ParticleLoopEnd`, named `ParticleLoop<N>`, and the Begin has one mode. `ParticleEmit` gains volume emission from SDF and fog VDB grids. `ParticleRender` gains Additive by default, pixel-sized points, sprite rotation and 3D-oriented sprite cards. Every particle node gets a themed icon. Two UAT bugs are fixed. First, point-pick markers are sized from the geometry's bounds (`Gui/GeoDisplay.cpp` ~2192-2213), so they grow as a particle cloud spreads; they are now sized in screen pixels. Second, the 2D defaults (gravity -9.8 in `PopForce.h:47`, zero velocity in `PopSourceImage.cpp` ~358) move particles less than a pixel, which also makes motion blur look broken. Pixel-scale twins of those defaults, keyed off the solver's Space, fix that. The UAT diagnosis (`build/f19uat/out2/log.txt`) found no particle doubling.

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

## Scope

**In:**
- Clean-break rename of classes, files, plugin IDs, param macros, kernels (`pop*.slang`/`.cmake`, entry names), docs, gtests, GUI scripts and bench tools:
  - ParticleSolverBegin/End → ParticleLoopBegin/End
  - PopSource → ParticleEmit, PopSourceImage → ParticleEmitImage
  - PopForce → ParticleForce, PopWind → ParticleWind, PopDrag → ParticleDrag, PopSpeedLimit → ParticleSpeedLimit, PopCurlNoise → ParticleCurlNoise, PopAttract → ParticleAttract, PopAxisForce → ParticleAxisForce
  - PopInteract → ParticleInteract, PopWrangle → ParticleWrangle, PopCollide → ParticleCollide, PopKill → ParticleKill
  - Helpers: PopForceCommon → ParticleForceCommon, PopGpuForm → ParticleGpuForm
  - ParticleRender keeps its name.
- Menu 3D/Particles: the ParticleLoop pair action first, then ParticleEmit and ParticleEmitImage, a Forces submenu (Force, Wind, Drag, SpeedLimit, CurlNoise, Attract, AxisForce), then Interact, Collide, Kill, Wrangle, Render.
- Loop pair build hook:
  - Particle Loop builds Begin → ParticleEmit → End, with the selection on Emit's Source. A selected image gives ParticleEmitImage and Space 2D.
  - Naming is `ParticleLoop<N>` on the End's Loop Name; the nodes are `ParticleLoop<N>Begin`/`ParticleLoop<N>End`.
  - ParticleLoopBegin has the previous-frame mode only. Its optional input is "Initial Particles".
  - ParticleEmit warns when its Source reaches a Begin.
- ParticleEmit volume emission:
  - Emission Type "Volume", Volume Mode Auto / Inside SDF / Fog Density, Volume Grid, Density Scale.
  - Rate Mode Total / Per Unit Volume.
  - Inside SDF includes inactive negative tiles; Fog Density uses a density-weighted CDF.
  - The CDF is cached by grid content hash.
  - Births run on the CPU in both the CPU and GPU plans.
- ParticleRender:
  - Blend defaults to Additive. Size Mode Auto / Point Size / Pscale, with Point Size 1 px.
  - Sprite rotation: Rotation Attribute (`angle`), Sprite Rotation, Rotation Random (hashed by id), Align To Velocity.
  - Sprite Orientation Screen Facing / Card. Cards are oriented in 3D by `orient`, or by `N` + `up`, and projected through the camera.
  - An info message when motion blur is on but every streak is under 1 px.
- Point-pick markers are sized in screen pixels for all native geometry. A viewer property exposes the size to GUI scripts.
- 2D-specific pixel defaults for velocity- and length-unit knobs, keyed off the solver Space. This mirrors the round-1 Pixel Pscale.
- 16 themed 24×24 SVG icons; NodeSpec.icon on every particle node; 3D/Particles and Forces submenu icons.
- Node docs for all of the above. A GUI script that follows the user path on defaults. Existing particle GUI scripts updated to the new names and flow.

**Out:**
- Drawing sprites on the GPU. `ParticleRender::canRenderOnGpu` declines any connected Sprite (`ParticleRender.cpp:1686`). Sprite rotation and cards are therefore CPU-only. The GPU path gets everything it draws today: Size Mode, Point Size, the Blend default and the info message. GPU sprite drawing is a follow-up for F19, filed at UAT if wanted.
- GPU volume emission kernels (births stay on the CPU).
- Surface Rate Mode (per unit area); Rate Mode applies to Volume only.
- Screen-pixel sizing for normals, vectors or labels. Normals and vectors keep their geometry-relative lengths; labels are already in pixels.
- Any change to the generic GeoSolverBegin/End, GeoForEach or Loop kinds beyond the shared hook plumbing. GeoSolverBegin keeps both Method modes.
- Backward compatibility of any kind: old IDs, aliases, or project upgrade.

**Edge cases:**
- **No selection:** Particle Loop still builds Begin → ParticleEmit → End. The emitter shows its existing "no source" info.
- **Several nodes selected:** the node the menu would autoconnect to (the graph's current node) goes to Source. The others are left alone.
- **Selection is an image:** ParticleEmitImage replaces ParticleEmit and the End's Space is set to 2D.
- **Selection inside a Group:** the three nodes are created in that Group.
- **Undo:** the whole build is one undo step.
- **Initial Particles connected and an emitter present:** both apply. The input is what the simulation starts from at Start Frame.
- **Emitter Source reaches a Begin:** this is a persistent warning, not an error, and the cook proceeds. It covers the Begin's own pair and any enclosing pair.
- **`ParticleLoop<N>` names:** N is the first number unused by any End's Loop Name and by any node named `ParticleLoop<N>Begin`/`End` in the collection. A user-renamed End keeps its Loop Name.
- **Volume Auto mode:** a level-set grid class → Inside SDF; anything else → Fog Density.
- **Volume grid failures:** a Source with no float VDB, an SDF with no interior, or fog with zero total density gives an info message and no births. Non-float grids are skipped with a warning naming them.
- **SDF tiles:** an inactive or active negative tile counts with its full voxel volume. Jitter is uniform inside the tile.
- **Grid transforms:** non-uniform and affine transforms place births by jittering in index space and then applying the grid transform. Per-voxel weight is the transform's voxel volume.
- **Grid size:** nothing is capped. CDF memory is O(active voxels + tiles).
- **2D Space with Volume:** births are flattened to z 0, as for the other emission types.
- **Per Unit Volume with zero volume:** zero births, no error.
- **Point Size:** it is in full-resolution pixels (a diameter) and scales with render scale.
- **Size Mode Auto:** Point Size without a usable sprite, Pscale with one. An unusable sprite (bad channels) counts as none.
- **Card in 2D Space or without a camera:** behaves as Screen Facing, with an info message.
- **Card source attributes:** with neither `orient` nor `N`, the card faces the camera. A missing `up` uses world +Y, or +Z when `N` is parallel to Y.
- **Card culling:** a card with any corner behind the camera is skipped for that motion sample. An edge-on card (projected area < 1e-6 px²) is skipped.
- **Card motion blur:** corners are reprojected per motion sample.
- **Align To Velocity:** applies to Screen Facing only, using the screen-space velocity. A zero velocity keeps the attribute angle.
- **Motion-blur info:** shown only when Motion Blur Samples > 1 and the largest projected |v| × shutter seconds is under 1 px. It is cleared otherwise.
- **Markers, projection modes:** perspective uses the camera's distance to its orbit pivot; orthographic uses the view height. Neither uses the geometry's bounds.
- **Markers, camera moves:** width-only re-authoring that does not bump the guide's version. HiDPI uses logical pixels.
- **Space changes:** switching a solver's Space recooks its emitters and forces. Their hashes already include the Space (`PopSource.cpp:984`).

**Assumptions:**
- Storm draws guide points at one world-space width per prim, with no screen-space width mode. Pixel sizing therefore means re-authoring that width when the view changes, through the existing width-only `resized` path (`GeoDisplay.cpp` ~2316).
- ParticleRender has no golden image files; its tests are analytic (`Tests/Native/ParticleRender_Test.cpp`, `ParticleRenderGpu_Test.cpp`). "Re-record goldens" therefore means updating expected values and the parity case.
- `PopSource::gpuEmit` (`PopSource.cpp:1052`) births through the same host-side `popSourceBirth`. Volume emission therefore works in the GPU plan unchanged.
- The loop pair kind name becomes `ParticleLoop`. The menu action text is the kind name, as for the GeoSolver and GeoForEach kinds.
- No backward compatibility.

## Phase 820.1: Rename

- [x] M820.P1.T1 — Rename the solver pair to ParticleLoopBegin/ParticleLoopEnd
  - files: `Engine/Nodes/Particles/ParticleSolver{Begin,End}.{h,cpp,reg.inc}` → `ParticleLoop{Begin,End}.*`; `Engine/Nodes/Particles/docs/ParticleSolver{Begin,End}.md` → `ParticleLoop{Begin,End}.md`; `Engine/Nodes/Loop/LoopPair.cpp` (kind `ParticleSolver` → `ParticleLoop`); `Engine/Nodes/Loop/GeoSolverBegin.{h,cpp}` (comments); every `ParticleSolverEnd::`/`PLUGINID_NATRON_PARTICLESOLVER*` user in `Engine/Nodes/Particles/*`; `Tests/Native/ParticleSolver{,2D,Gpu}_Test.cpp` → `ParticleLoop{,2D,Gpu}_Test.cpp`; `Tests/Native/LoopPair_Test.cpp`; `Tests/gui/m405_*.py`, `m406_pop_forces.py`, `m407_pop_collide.py`, `m412_image_particles.py`; `tools/bench/particle_gpu_bench.py`, `tools/bench/README.md`
  - approach: Use `git mv` for the files. Rename the class, the `PLUGINID_NATRON_PARTICLELOOPBEGIN`/`END` constants (IDs `ParticleLoopBegin`/`ParticleLoopEnd`), the `kParticleLoopEndParam*` macros, labels, descriptions and test fixture/class names. The Native test sources are globbed (`Tests/CMakeLists.txt:360`), so no list edit is needed. Scripts change only IDs, labels and the `createLoopPair("ParticleLoop")` kind string.
  - verify: `ParticleLoop_Test`, `ParticleLoop2D_Test`, `ParticleLoopGpu_Test`, `LoopPair_Test` pass. `rg -n "ParticleSolver|PARTICLESOLVER"` over the tree returns nothing.
  - size: M
- [x] M820.P1.T2 — Rename the emitters to ParticleEmit and ParticleEmitImage
  - files: `Engine/Nodes/Particles/PopSource{,Image}.{h,cpp,reg.inc}` → `ParticleEmit{,Image}.*`; `docs/PopSource{,Image}.md` → `ParticleEmit{,Image}.md`; references in `Engine/Nodes/Particles/*`, `Engine/Geo/GeoParticleBirth.h` (comments); `Tests/Native/PopSource{,Image}_Test.cpp` → `ParticleEmit{,Image}_Test.cpp`; `Tests/Native/GeoParticleBirth_Test.cpp`, `ParticleLoopGpu_Test.cpp`; GUI scripts and bench tools as in T1
  - approach: Rename the class, `PLUGINID`, `kPopSourceParam*` → `kParticleEmitParam*`, `kPopSourceDetailNextId`, `PopSourceParams/Step/Result/EmissionEnum` → `ParticleEmit*`, and the free functions `popSourceBirth`/`popSourceInterpolate` → `particleEmitBirth`/`particleEmitInterpolate`. The ParticleEmitImage equivalents follow the same pattern. Knob script names are unchanged.
  - verify: `ParticleEmit_Test`, `ParticleEmitImage_Test`, `GeoParticleBirth_Test`, `ParticleLoopGpu_Test` pass. `rg -n "PopSource|popSource|POPSOURCE"` returns nothing.
  - size: M
- [x] M820.P1.T3 — Rename the force nodes and their kernels
  - files: `Engine/Nodes/Particles/Pop{Force,Wind,Drag,SpeedLimit,CurlNoise,Attract,AxisForce}.{h,cpp,reg.inc}` → `Particle*`; matching `docs/*.md`; `Engine/Gpu/Kernels/popforces.{slang,cmake}` → `particleforces.*`, `popnoise.*` → `particlecurlnoise.*`, `popattract.*` → `particleattract.*`; `Tests/Native/PopForces_Test.cpp` → `ParticleForces_Test.cpp`; `ParticleLoopGpu_Test.cpp`; `Tests/gui/m406_pop_forces.py` → `m406_particle_forces.py`; `tools/bench/*`
  - approach: Rename classes, IDs, param macros, `*Params` structs, kernel files and `slang_add_kernel` target/ENTRY names (`popforces_force` → `particleforces_force`, and so on) together with their C++ lookups. Kernel fragments are globbed (`Engine/Gpu/CMakeLists.txt:25`).
  - verify: `ParticleForces_Test`, `ParticleLoopGpu_Test` pass. GUI `Tests/gui/m406_particle_forces.py` passes. `rg -n "\bPop(Force|Wind|Drag|SpeedLimit|CurlNoise|Attract|AxisForce)\b|popforces|popnoise|popattract"` returns nothing.
  - size: M
- [x] M820.P1.T4 — Rename Interact, Collide, Kill, Wrangle and the shared helpers
  - files: `Engine/Nodes/Particles/Pop{Interact,Collide,Kill,Wrangle}.{h,cpp,reg.inc}` → `Particle*`; `PopForceCommon.{h,cpp}` → `ParticleForceCommon.*`; `PopGpuForm.{h,cpp}` → `ParticleGpuForm.*` (incl. `PopGpuEmitter`, `PopGpuEmitArgs`); `Engine/Gpu/Kernels/pop{interact,collide,select}.*` → `particle{interact,collide,select}.*`; `Engine/Geo/GeoSdfCollide.{h,cpp}` (comments); matching docs; `Tests/Native/Pop{Interact,Collide,Kill,Wrangle}_Test.cpp` → `Particle*_Test.cpp`; `Tests/gui/m407_pop_collide.py` → `m407_particle_collide.py`; remaining tools
  - approach: Same pattern as T3. Finish with a tree-wide sweep of `\bPop[A-Z]\w*`, `\bpop[a-z]+_`, `kPop`, `POP` identifiers and "Pop" in particle docs and tooltips. Leave Qt "Popup" hits alone.
  - verify: `ParticleInteract_Test`, `ParticleCollide_Test`, `ParticleKill_Test`, `ParticleWrangle_Test`, `ParticleLoopGpu_Test` pass. GUI `m405_particles.py`, `m405_user_path.py`, `m407_particle_collide.py`, `m412_image_particles.py` pass. The sweep `rg` (excluding `Popup`) returns nothing.
  - size: M
- [x] M820.P1.T5 — Order 3D/Particles and add the Forces submenu
  - files: the seven force nodes' `NodeSpec.grouping` (`PLUGIN_GROUP_3D "/Particles/Forces"`); `Gui/GuiApplicationManager.cpp` (`sortPluginOwnedSubmenus` ~1839, `addNodesMenuLoopPairActions` ~2173); `Tests/gui/m820_particle_menu.py` (new)
  - approach: Add a `particleMenuOrdered[]` rank table keyed by plugin ID, with loop-pair name and grouping, mirroring `usdSubmenusOrdered` (~1808). Apply it in `sortPluginOwnedSubmenus` when the grouping is `3D/Particles`. The order is ParticleLoop pair action, ParticleEmit, ParticleEmitImage, Forces, ParticleInteract, ParticleCollide, ParticleKill, ParticleWrangle, ParticleRender, then anything unlisted alphabetically. The loop-pair action becomes plugin-owned and ranked, not appended. Forces stays alphabetical.
  - verify: GUI `Tests/gui/m820_particle_menu.py` walks the Nodes menu as `m158_nodes_menu.py` does and asserts the exact order and the Forces submenu contents. `m158_nodes_menu.py` passes.
  - size: M

## Phase 820.2: Loop building

- [x] M820.P2.T1 — ParticleLoopBegin: single previous-frame mode, "Initial Particles" input
  - files: `Engine/Nodes/Particles/ParticleLoopBegin.{h,cpp}`, `Engine/Nodes/Loop/GeoSolverBegin.{h,cpp}`, `Tests/Native/ParticleLoop_Test.cpp`
  - approach: Give ParticleLoopBegin its own `kInputs` (`"Initial Particles"`, geometry, optional). Add a protected virtual `bool offersMethod() const` (default true) to GeoSolverBegin. Its `initializeKnobs` (currently FINAL, `GeoSolverBegin.h:98`) skips creating the Method knob when the hook returns false. `getMethod()` (`GeoSolverBegin.cpp:72`) then returns `eGeoSolverBeginPrevFrame`. ParticleLoopBegin overrides the hook to false. Update the NodeSpec description.
  - verify: `ParticleLoop_Test`: `BeginHasNoMethodKnobAndFetchesPrevious`, `InitialParticlesSeedStartFrame`. `GeoSolver*` tests are unchanged and pass.
  - size: M
- [x] M820.P2.T2 — Name particle loops ParticleLoop<N>
  - files: `Engine/Nodes/Loop/LoopPair.{h,cpp}`, `Tests/Native/LoopPair_Test.cpp`
  - approach: Add `const char* blockBase = nullptr` to `LoopPairKind`; the particle kind sets `"ParticleLoop"`. In `createLoopPair`, when blockBase is set, pick the first N ≥ 1 that is free in the target collection (see Edge cases). Pass `ParticleLoop<N>Begin`/`End` as `kCreateNodeArgsPropNodeInitialName`. Set the End's `loopName` (`kGeoSolverEndParamLoopName`) to `ParticleLoop<N>` inside the same undo step.
  - verify: `LoopPair_Test`: `ParticleLoopNamesTheFirstFreeNumber` (two pairs → 1 and 2; delete 1, create → 1), `ParticleLoopSetsTheEndsLoopName`.
  - size: M
- [x] M820.P2.T3 — Particle build hook: Begin → Emit → End from the selection
  - files: `Engine/Nodes/Loop/LoopPair.{h,cpp}`, `Engine/PyAppInstance.{h,cpp}`, `Engine/typesystem_engine.xml` (~850), `Gui/GuiApplicationManager.cpp` (`createLoopPairFromNodesMenu` ~2122), `Tests/Native/LoopPair_Test.cpp`, `Tests/gui/m405_particles.py`, `m405_user_path.py`, `m406_particle_forces.py`, `m407_particle_collide.py`, `m412_image_particles.py`, `tools/bench/particle_gpu_bench.py`
  - approach:
    - Add `createLoopPair(app, kind, makeArgs, const NodePtr& source = NodePtr())` and an optional `build` hook on `LoopPairKind` that receives the pair and source. The particle hook creates ParticleEmit, or ParticleEmitImage when the source outputs an image, between Begin and End. It wires Begin → Emit's particles input → End, connects the source to Emit's Source and leaves the Begin's input empty. For an image source it sets the End's Space to 2D. It stacks positions and records everything in the open undo step.
    - The menu passes the graph's current node as source.
    - Python: `App.createLoopPair(kind, group=None, source=None)` returns begin, end, then any hook-built nodes.
    - Update every script and the bench that adds its own emitter to use the hook's instead, so births are not doubled.
    - The parameterised `LoopPair_Test` cases accept the emitter between Begin and End for the particle kind.
  - verify: `LoopPair_Test`: `ParticleLoopBuildsEmitBetweenWithSelectionOnSource`, `ParticleLoopWithImageSelectionUsesEmitImageAnd2D`, `ParticleLoopWithoutSelectionStillBuildsEmit`, `ParticleLoopIsOneUndoStep`; existing cases pass. GUI `m405_particles.py`, `m405_user_path.py`, `m406_particle_forces.py`, `m407_particle_collide.py`, `m412_image_particles.py` pass.
  - size: L
- [x] M820.P2.T4 — ParticleEmit warns when its Source reaches a Begin
  - files: `Engine/Nodes/Particles/ParticleEmit.{h,cpp}`, `Tests/Native/ParticleEmit_Test.cpp`
  - approach: In `renderGeometry` and `gpuEmit` (`PopSource.cpp` ~996/1052 pre-rename), walk Source's upstream graph (visited set, stopping at the first hit) for a `GeoSolverBegin`. If one is found, set a persistent warning. It explains that the Begin outputs the previous frame's particles, so they become emitter geometry, and says to connect the emitter geometry directly to Source. Clear the warning otherwise. Cache the walk on the input-change hash, not per substep.
  - verify: `ParticleEmit_Test`: `SourceThroughABeginWarns`, `SourceDirectDoesNotWarn`.
  - size: M

## Phase 820.3: Volume emission

- [x] M820.P3.T1 — Volume birth sampler with cached CDFs
  - files: `Engine/Geo/GeoParticleVolume.{h,cpp}` (new), `Tests/Native/GeoParticleVolume_Test.cpp` (new)
  - approach:
    - `GeoParticleVolumeCdf build(const openvdb::FloatGrid&, mode, densityScale)`. Inside SDF iterates `cbeginValueAll()` over values < 0, covering active voxels plus active and inactive tiles, weighted by voxel count × transform voxel volume. Fog Density weights each active voxel and tile by max(value, 0) × densityScale × voxel volume.
    - It stores cumulative weights plus index-space boxes, and `totalVolume` (world units³, density-weighted for fog).
    - `sample(cdf, GeoParticleRandom, i)` → world P via a binary search and uniform jitter in the box, then `indexToWorld`.
    - A process-wide cache (mutex, small LRU) keyed by `GeoVDBGrid::contentHash()`, mode and densityScale, holding `shared_ptr<const>` entries.
  - verify: `GeoParticleVolume_Test`: `SdfSamplesAllInside` (sphere level set, every sample has value < 0); `SdfCountsInactiveNegativeTiles` (wide band-less sphere: samples reach the core); `FogFollowsDensity` (two-region fog, 3:1 density → ~3:1 counts within 5% at 20k); `AffineTransformPlacesInWorld`; `EmptyInteriorGivesZeroVolume`; `CacheHitsOnSameContent`.
  - size: L
- [x] M820.P3.T2 — ParticleEmit Emission Type "Volume"
  - files: `Engine/Nodes/Particles/ParticleEmit.{h,cpp}`, `Tests/Native/ParticleEmit_Test.cpp`
  - approach:
    - Append `eParticleEmitEmissionVolume` to the enum and the `emissionType` menu.
    - New knobs, shown only for Volume:
      - `volumeMode` "Volume Mode" (Auto / Inside SDF / Fog Density)
      - `volumeGrid` "Volume Grid" (blank = every float grid of the resolved kind)
      - `densityScale` "Density Scale" (1; Fog only)
      - `rateMode` "Rate Mode" (Total / Per Unit Volume)
    - In `placeParticles` (`PopSource.cpp:258` pre-rename), gather the VDB primitives of the Source group (`geoVDBGrid`) and resolve Auto by grid class. Split births across grids by `totalVolume`, then sample with T1. Per Unit Volume multiplies Birth Rate by the summed volume.
    - Info messages per the Edge cases. Include the new knobs in `readParams` and the content hash.
  - verify: `ParticleEmit_Test`: `VolumeSdfBirthsInside`, `VolumeFogBirthsFollowDensity`, `PerUnitVolumeScalesWithVolume`, `VolumeWithNoGridIsInfo`, `VolumeIn2DIsPlanar`, `VolumeBirthsMatchInGpuPlan` (via `gpuEmit`).
  - size: M

## Phase 820.4: ParticleRender

- [x] M820.P4.T1 — Additive default, Size Mode and Point Size
  - files: `Engine/Nodes/Particles/ParticleRender.{h,cpp}`, `Tests/Native/ParticleRender_Test.cpp`, `Tests/Native/ParticleRenderGpu_Test.cpp`
  - approach:
    - Set `blend` default and `ParticleRenderParams::blend` to Additive (`ParticleRender.cpp:1209`, `.h` params).
    - Add knobs `sizeMode` "Size Mode" (Auto / Point Size / Pscale, default Auto) and `pointSize` "Point Size" (1 px, a full-resolution pixel diameter).
    - Auto resolves to Point Size without a usable sprite and Pscale with one.
    - After `particleRenderProject` (so 3D stays screen-sized), Point Size mode sets radius = pointSize × renderScale / 2 in `prepareDraw`'s caller paths for both `render` and `renderGpu` (~1650, ~1712). The GPU kernel needs no change.
    - Tests that relied on the Over default set it explicitly.
  - verify: `ParticleRender_Test`: `DefaultBlendIsAdditive`, `AutoSizeIsOnePixelWithoutSprite`, `AutoSizeIsPscaleWithSprite`, `PointSizeIgnoresDistanceIn3D`. `ParticleRenderGpu_Test`: `MatchesTheCpu` (extended with Point Size).
  - size: M
- [x] M820.P4.T2 — Sprite rotation controls
  - files: `Engine/Nodes/Particles/ParticleRender.{h,cpp}`, `Tests/Native/ParticleRender_Test.cpp`
  - approach:
    - New knobs:
      - `rotationAttribute` "Rotation Attribute" (string, default `angle`), replacing the fixed `kParticleRenderAttrAngle` read (~1080)
      - `spriteRotation` "Sprite Rotation" (degrees, added)
      - `rotationRandom` "Rotation Random" (degrees; adds a uniform ±value/2 hashed from the particle id)
      - `alignToVelocity` "Align To Velocity" (adds atan2 of the screen-space velocity, kept per motion sample)
    - Fill `ParticleRenderParticle::angle` from these. The TileDrawer rotation (~343) is unchanged.
  - verify: `ParticleRender_Test`: `RotationAttributeNamesTheAttribute`, `SpriteRotationTurnsAll`, `RotationRandomIsStablePerId`, `AlignToVelocityFollowsScreenVelocity`; `ASpriteIsTurnedByAngle` still passes.
  - size: M
- [x] M820.P4.T3 — Sprite cards oriented in 3D
  - files: `Engine/Nodes/Particles/ParticleRender.{h,cpp}`, `Tests/Native/ParticleRender_Test.cpp`
  - approach:
    - Knobs:
      - `spriteOrientation` "Sprite Orientation" (Screen Facing / Card)
      - `orientAttribute` "Orient Attribute" (`orient`, float4 quaternion)
      - `normalAttribute` "Normal Attribute" (`N`)
      - `upAttribute` "Up Attribute" (`up`)
    - Rotation from `orient`, else from `N` + `up`, else facing the camera. Sprite Rotation and Rotation Random spin the card about its normal.
    - Card mode in 3D with a camera: carry the card's two world half-axes (pscale-sized) in `ParticleRenderParticle`.
    - For each motion sample, project P ± axes through `camera.worldToFrame` and build the 3×3 homography from the four projected corners to the card's uv square. The footprint box is the corners' bounds.
    - Per pixel, invert the homography to get a perspective-correct uv and sample the sprite with `spriteTexel` (~279). Without a sprite, draw the shape as a disc or gaussian in uv.
    - Over sorts cards by depth as today. Culling per the Edge cases. CPU only.
  - verify: `ParticleRender_Test`: `CardFacingCameraMatchesScreenFacing`, `CardTiltedForeshortens` (60° about X → projected height ≈ half), `CardEdgeOnDrawsNothing`, `CardBehindCameraSkipped`, `OrientQuaternionRotatesCard`, `NormalAndUpOrientCard`, `CardIn2DIsScreenFacingWithInfo`.
  - size: L

## Phase 820.5: UAT bugs and pixel-scale defaults

- [x] M820.P5.T1 — Point-pick markers sized in screen pixels
  - files: `Gui/GeoDisplay.{h,cpp}` (~1875, ~2190-2220, ~2311), `Engine/ViewerMarkers.h` (~125-140), `Gui/SceneViewport.cpp` (`publishGeoMarkers` ~14783 and the paint that calls `paintLabels`), `Tests/GeoDisplayMarkers_Test.cpp`, `Tests/gui/m607_marker_controls.py`, `Tests/gui/m820_point_marker_size.py` (new)
  - approach:
    - Add `GeoDisplay::setViewScale(double worldPerPixel)`, called by SceneViewport whenever the camera, viewport or devicePixelRatio changes. Perspective uses 2·d·tan(fovY/2)/heightLogical at the orbit-pivot distance d; orthographic uses viewHeight/heightLogical.
    - `markerWidth` = kMarkerPixels (4) × worldPerPixel and `lineWidth` = 1.5 × worldPerPixel, replacing the bounds-diagonal block.
    - A change beyond 2% only resizes, through the existing width-only path (no point re-author, version unchanged).
    - Update the comment at `ViewerMarkers.h:123`.
    - Publish `natronGeoMarkerPixels` (marker diameter in logical pixels).
  - verify: `GeoDisplayMarkers_Test`: `MarkerWidthFollowsViewScaleNotBounds`, `ViewScaleChangeResizesWithoutReauthoring`. GUI `m607_marker_controls.py` passes. GUI `Tests/gui/m820_point_marker_size.py` passes: a grid then the same grid scaled ×10, and a particle cloud at frames 10 and 48, give the same `natronGeoMarkerPixels` (±0.5); a dolly-in leaves it unchanged while the world width shrinks.
  - size: M
- [x] M820.P5.T2 — 2D gravity and velocity defaults at pixel scale
  - files: `Engine/Nodes/Particles/ParticleForce.{h,cpp}`, `ParticleEmit.{h,cpp}`, `ParticleEmitImage.{h,cpp}` (~353-364), docs untouched (P7), `Tests/Native/ParticleForces_Test.cpp`, `ParticleEmit_Test.cpp`, `ParticleEmitImage_Test.cpp`, `ParticleLoop2D_Test.cpp`
  - approach:
    - Mirror Pixel Pscale (`PopSource.cpp:557`):
      - ParticleForce `pixelGravity` "Pixel Gravity" (0, -200, 0) px/s², used when `spaceEnclosing` is 2D. Gravity stays the 3D default.
      - ParticleEmit `pixelInitialVelocity` "Pixel Initial Velocity" (0, 100, 0) px/s and `pixelVelocityVariance` "Pixel Velocity Variance" (0) for 2D.
      - ParticleEmitImage's Initial Velocity (already in pixels) defaults to (0, 100, 0).
    - Each tooltip names its Space. Add the Space flag to ParticleForce's hash and GPU form, as the emitters do.
  - verify: `ParticleLoop2D_Test`: `DefaultMotionIsVisibleIn2D` (after 1 s at 24 fps, mean displacement > 50 px and per-frame step > 2 px). `ParticleForces_Test`: `PixelGravityUsedIn2DOnly`. `ParticleEmit_Test`: `PixelInitialVelocityIn2D`. `ParticleLoopGpu_Test` parity passes.
  - size: M
- [x] M820.P5.T3 — 2D pixel twins for the other length-unit force knobs
  - files: `Engine/Nodes/Particles/Particle{Wind,SpeedLimit,CurlNoise,AxisForce,Kill}.{h,cpp}`, `ParticleGpuForm.cpp` (params upload), `Tests/Native/ParticleForces_Test.cpp`, `ParticleKill_Test.cpp`
  - approach: The same pattern for knobs in scene length or scene length per second:
    - ParticleWind `pixelWind` "Pixel Wind" (100, 0, 0)
    - ParticleSpeedLimit `pixelMaximumSpeed` "Pixel Maximum Speed" (1000; the 3D 10 would clamp 2D motion)
    - ParticleCurlNoise `pixelAmplitude` "Pixel Amplitude" (100) and `pixelFrequency` "Pixel Frequency" (0.01 each)
    - ParticleAxisForce `pixelRadius` "Pixel Radius" (100)
    - ParticleKill `pixelSize` "Pixel Size" (100, 100, 1) and `pixelRadius` "Pixel Radius" (100)
    - Unitless and per-second knobs are untouched. The values are selected by the solver Space on both the CPU and GPU forms.
  - verify: `ParticleForces_Test`: `PixelTwinsUsedIn2DOnly` (one case per node, CPU and GPU form); `SpeedLimitDoesNotClampDefault2DMotion`. `ParticleKill_Test`: `PixelSizeIn2D`.
  - size: M
- [x] M820.P5.T4 — Info message for sub-pixel motion blur
  - files: `Engine/Nodes/Particles/ParticleRender.cpp` (~1500-1560), `Tests/Native/ParticleRender_Test.cpp`
  - approach: After projection, when `motionBlurSamples > 1`, compute the max over particles of |projected v| × (shutterClose − shutterOpen) / fps in full-resolution pixels. If it is under 1, set an `eMessageTypeInfo` persistent message saying how long the longest streak is and that blur is not visible at this speed. Clear it otherwise. This runs in both the CPU and GPU render paths.
  - verify: `ParticleRender_Test`: `SubPixelBlurShowsInfo`, `VisibleBlurClearsInfo`, `OneSampleNeverShowsInfo`.
  - size: M

## Phase 820.6: Icons

- [x] M820.P6.T1 — Draw the 16 particle icons
  - files: `Gui/Resources/Icons/natron/particle-{group,loop,emit,emit-image,force,wind,drag,speed-limit,curl-noise,attract,axis-force,interact,wrangle,collide,kill,render}.svg` (new), `Gui/Resources/Icons/SOURCES.txt`, `Gui/GuiResources.qrc`
  - approach: 24×24 viewBox, `stroke="currentColor"`, stroke-width 2, round caps and joins, no fill except `currentColor` dots, on the Lucide grid like `natron/deep-*.svg`. Add a SOURCES.txt row per file (Natron custom, GPL-2.0-or-later, naming any Lucide base) and qrc entries.
  - verify: GUI `Tests/gui/toolbar_group_icons.py` passes. `xmllint --noout` on each SVG. Every new file is listed in both SOURCES.txt and the qrc (`rg` check in the task report).
  - size: M
- [x] M820.P6.T2 — Attach icons to the particle nodes and submenus
  - files: the 16 particle node headers' `NodeSpec` (`.icon = NATRON_ICONS_PATH "natron/particle-*.svg"`), `Gui/GuiApplicationManager.cpp` (`kSubmenuIcons` ~1356: `3D/Particles` → particle-group, `3D/Particles/Forces` → particle-force), `Tests/gui/m820_particle_menu.py`
  - approach: The loop pair action takes the Begin's icon (`addNodesMenuLoopPairActions` ~2193), so ParticleLoopBegin and ParticleLoopEnd get particle-loop. Extend the menu script to assert that every particle action and both submenus have a non-null icon.
  - verify: GUI `Tests/gui/m820_particle_menu.py` and `toolbar_group_icons.py` pass.
  - size: M

## Phase 820.7: Docs and user path

- [x] M820.P7.T1 — Update the particle node docs
  - files: `Engine/Nodes/Particles/docs/*.md` (all 16), NodeSpec descriptions where they repeat doc text
  - approach:
    - ParticleLoopBegin/End: building from the selection, `ParticleLoop<N>` naming, Initial Particles, the single mode.
    - ParticleEmit: Volume, Rate Mode, the Source-through-Begin warning.
    - ParticleRender: Size Mode, rotation, Card orientation with its projection, the Additive default, the blur info.
    - 2D pixel twins on each node that has them.
    - New names throughout; knob labels as written in P2-P5. No external product names.
  - verify: `rg -n "Pop[A-Z]|ParticleSolver|PopSource" Engine/Nodes/Particles/docs` is empty. Every knob script name added in P2-P5 appears in its node's doc (`rg` per name, listed in the task report).
  - size: M
- [x] M820.P7.T2 — GUI user path on defaults
  - files: `Tests/gui/m820_particle_loop_defaults.py` (new), `Tests/gui/m405_user_path.py`
  - approach:
    - Case 3D: create the default GeoPrimitive grid, select it, trigger the Nodes menu "ParticleLoop" action, view `ParticleLoop1End`, play 1-48. Assert the three nodes and their wiring, no node errors, and scene pixels at frame 48 clearly above frame 1 (reuse `drawn_pixels` from `m405_user_path.py`). Assert `natronGeoMarkerPixels` stays within ±0.5 between frames 10 and 48.
    - Case 2D: select a Constant, then ParticleLoop → ParticleEmitImage with Space 2D. Add a ParticleRender with Motion Blur Samples 4 and view it at frame 24. Assert visible particles and no sub-pixel-blur info message.
    - Bring `m405_user_path.py` to the hook-built flow and new names.
    - Take screenshots into `$NATRON_GUI_TEST_OUT`.
  - verify: GUI `Tests/gui/m820_particle_loop_defaults.py` and `Tests/gui/m405_user_path.py` pass.
  - size: M

**Verification gate:** full ctest, including `ParticleLoop_Test`, `ParticleLoop2D_Test`, `ParticleLoopGpu_Test`, `ParticleEmit_Test`, `ParticleEmitImage_Test`, `GeoParticleBirth_Test`, `GeoParticleVolume_Test`, `ParticleForces_Test`, `ParticleInteract_Test`, `ParticleCollide_Test`, `ParticleKill_Test`, `ParticleWrangle_Test`, `ParticleRender_Test`, `ParticleRenderGpu_Test`, `LoopPair_Test` and `GeoDisplayMarkers_Test`. Remote gate with `--gui` passing these GUI scripts: `Tests/gui/m405_particles.py`, `m405_user_path.py`, `m406_particle_forces.py`, `m407_particle_collide.py`, `m412_image_particles.py`, `m820_particle_menu.py`, `m820_particle_loop_defaults.py`, `m820_point_marker_size.py`, `m607_marker_controls.py`, `m361_geo_pick.py`, `m158_nodes_menu.py` and `toolbar_group_icons.py`. Finally, `rg -n "\bPop[A-Z]\w*|ParticleSolver|\bpop[a-z]+_"` (excluding `Popup`) over the tree is empty.

## Decisions

- 2026-12-06 — Wiring: particle-specific build hook in LoopPairKind (A1). Select geometry, then Particle Loop creates Begin → ParticleEmit → End with the selection on Emit's Source. A selected image builds with ParticleEmitImage. ParticleLoopBegin has one mode (previous frame), and its optional input is "Initial Particles". Emitters warn when Source reaches a Begin. GeoSolverBegin keeps both modes (user): the menu used to wire the selection into the Begin, which turned emitter geometry into starting particles.
- 2026-12-06 — Loop naming `ParticleLoop<N>` on the End's Loop Name, nodes `ParticleLoop<N>Begin`/`End` (user).
- 2026-12-06 — Renames with the Particle prefix, as a clean break with no backward compatibility, covering classes, files, plugin IDs, kernels, docs, tests and GUI scripts. ParticleRender keeps its name. Menu order: loop, emitters, Forces submenu, Interact, Collide, Kill, Wrangle, Render (user, C1). The rename runs first so later tasks use the new names.
- 2026-12-06 — Volume emission: Emission Type Volume with Volume Mode Auto / Inside SDF / Fog Density. The SDF interior includes inactive negative tiles. Fog uses a density-weighted CDF with Density Scale. Rate Mode is Total / Per Unit Volume, the CDF is cached by grid content hash, and births run on the CPU (user, D).
- 2026-12-06 — ParticleRender: Blend defaults to Additive. Size Mode is Auto / Point Size / Pscale, with Point Size 1 px. Sprite rotation controls: Rotation Attribute `angle`, Sprite Rotation, Rotation Random hashed by id, Align To Velocity. Sprites can also be 3D-oriented cards (Sprite Orientation Screen Facing / Card, from `orient` or `N` + `up`) projected through the camera (user, E).
- 2026-12-06 — Icons: 24×24 Lucide-style themed SVGs. NodeSpec.icon on every node plus the 3D/Particles submenu icon, 16 icons, with qrc and SOURCES.txt entries (user, F).
- 2026-12-06 — Bugs: point-pick markers are sized in screen pixels for all native geometry, with a GUI check of the size. 2D defaults are rescaled to pixel scale, keyed off the solver Space as Pixel Pscale is. An info message appears when blur samples > 1 but max |v| × shutter < 1 px (user).
- 2026-12-06 — Docs and UAT: node docs updated. A GUI script follows the default user path: select grid → Particle Loop → view End → play. `m405_user_path.py` is kept on the new names (user).
- 2026-12-06 — The build hook runs for `App.createLoopPair` as well as the menu, so scripts and the UI build the same graph. Scripts that added their own emitter switch to the hook's (planner, following the A1 user decision).
- 2026-12-06 — Sprite rotation and cards are CPU-only, because the GPU path draws no sprites today (`ParticleRender.cpp:1686`). The GPU path gets Size Mode, Point Size, the Additive default and the blur info. GPU sprites would be a follow-up (planner; this narrows the user's "CPU and GPU" to what the GPU path draws).
- 2026-12-06 — 2D defaults (PM, following the user's "default motion visible" goal): Pixel Initial Velocity (0, 300, 0) against Pixel Gravity (0, -200, 0) reads as a ~225 px fountain; ParticleCurlNoise Pixel Amplitude 10000 (the field scales with frequency); pixel twins also for SpeedLimit minimum speed, AxisForce centre/falloff/speeds and Kill centre.
- 2026-12-06 — Cards are sized by pscale in world units whatever Size Mode says, and spin only by Sprite Rotation and Rotation Random (orient carries the full rotation) (implementer, reported to the user).
- 2026-12-07 — The 2D Initial Velocity default (0, 300, 0) applies to ParticleEmitImage as well as ParticleEmit's Pixel Initial Velocity (PM).
- 2026-12-07 — Review round 1 (Claude, Codex out of quota): 7 findings; 5 fixed in 2442d4ed20 (look-through markers sized from the camera, single-selection Source rule, Begin warning into Groups / follows renames / kept on birthless frames, card attributes only where cards are drawn); declined: loop-number reuse after an undone delete (linear undo frees it), ParticleEmitImage 300 px/s default.
