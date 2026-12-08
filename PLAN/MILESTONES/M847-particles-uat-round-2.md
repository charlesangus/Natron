# M847 - Particles UAT Round 2

Fixes from the third UAT round of F19 - Particles. A new **ParticleNoise** force node replaces ParticleCurlNoise. It moves the particles with any noise the shared noise core offers (`Engine/Nodes/Generator/NoiseCore.h`, mirrored on the GPU by `Engine/Gpu/Kernels/noisecore.slang`): Perlin, Simplex, Value, Cubic, Cellular and White bases; fBm, Turbulence, Ridged and Hybrid fractals; every cellular metric and output, including the ranked ones; and the domain warps. These are read as a divergence-free **Curl** field, as three decorrelated channels (**Vector**) or as a **Gradient**. ParticleCurlNoise is removed with no backward compatibility, and everything that used it moves to ParticleNoise. The particle nodes also leave the 3D menu for a new top-level **Particles** group in the Nodes menu and the toolbox. That group keeps the ParticleLoop pair entry first and the Forces submenu. ParticleLoopBegin and ParticleLoopEnd stay in the Loop menu.

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

## Scope

**In:**
- `PLUGIN_GROUP_PARTICLES` ("Particles") as a top-level group:
  - It goes in the toolbox order right after VDB, and its toolbox icon is `natron/particle-group.svg`.
  - Every particle node's grouping moves into it, except ParticleLoopBegin and ParticleLoopEnd. The force nodes go to `Particles/Forces`.
  - The ParticleLoop pair action moves to the new group and stays first. The `particleMenuOrdered` ranking moves with it.
  - The group is added to the GROUP_ORDER lists and the GUI checks.
- ParticleNoise (`PLUGINID_NATRON_PARTICLENOISE` "ParticleNoise", in `Particles/Forces`, icon `natron/particle-noise.svg`). It has the common force knobs: Enable, Group and Scale Attribute.
  - `mode` "Mode": Force / Velocity, with `blend` "Blend".
  - `field` "Field": Curl / Vector / Gradient.
  - Placement: `amplitude` "Amplitude" with `pixelAmplitude` "Pixel Amplitude"; `frequency` "Frequency" with `pixelFrequency` "Pixel Frequency"; `offset` "Offset"; `animationSpeed` "Animation Speed".
  - Basis and fractal: `type` "Type", `fractal` "Fractal", `octaves` "Octaves", `lacunarity` "Lacunarity", `gain` "Gain", `weightedStrength` "Weighted Strength".
  - Cellular: `metric` "Metric", `output` "Output", `rank0` "Rank 0", `rank1` "Rank 1", `jitter` "Jitter", `smoothness` "Smoothness".
  - Warp: `warpType` "Warp Type", `warpAmount` "Warp Amount", `warpFrequency` "Warp Frequency".
  - `seed` "Seed".
- The ParticleNoise CPU path. Its GPU form (`particlenoise.slang`) matches the CPU bit for bit for every option that noisecore.slang implements.
- ParticleCurlNoise removal: its class, files, kernel, doc, icon, qrc and SOURCES row, tests and GUI-script uses.
- The ParticleNoise doc, a new GUI user-path script, and updated menu and toolbox checks.

**Out:**
- Changes to the other noise users: Noise, GeoAttribNoise (including its Curl type), GeoDisplace, GeoMountain, DeepNoise and the wrangle noise builtins (`pnoise`, `xnoise`, `valuenoise`, `wnoise`, `onoise`, `anoise`, `curlnoise` in `Engine/Kernel/KernelRunner.cpp` ~475-640).
- The expression-language Perlin in `Engine/Noise.{h,cpp}` (`noise()`, `FBM`, `CellNoise`, used by `PyExprUtils.cpp` and the wrangle GPU codegen). It is an older duplicate of NoiseCore's Perlin, fBm and cellular noise.
- The wrangle `curlnoise()` formula (a per-octave analytic curl with a 1/1024 step). ParticleNoise's Curl keeps the formula from ParticleCurlNoise and GeoAttribNoise.
- Porting the CPU-only NoiseCore options (Cubic, the Natural metric, the ranked cellular outputs) to noisecore.slang. A GPU port would be a later F19 milestone, filed at UAT if wanted.
- Image-generator notions: Loop Period, Reseed Per Frame, a value Offset or bias, and a Positive range.
- An "add velocity per substep" mode, and a ParticleNoise bench. No bench script references ParticleCurlNoise today.
- Moving ParticleLoopBegin or ParticleLoopEnd out of Loop. Backward compatibility of any kind, including old IDs, aliases or project upgrade.

**Edge cases:**
- **Field normalisation:** Curl and Gradient are world-space derivatives divided by max(|frequency|). Every Field is therefore O(1) and Amplitude means the same thing for all three. In 3D with frequency (1, 1, 1), Curl equals the old ParticleCurlNoise field.
- **All frequencies 0:** Curl and Gradient give a zero field, with no division by zero. Vector gives one uniform vector, sampled at Offset.
- **Negative frequency:** this mirrors the pattern; normalisation uses |frequency|.
- **Non-finite P or noise-space point:** the field is 0 on both the CPU and the GPU.
- **Curl or Gradient over White or Cellular:** finite differences across cell edges give spikes or zeros. This is allowed; the Type tooltip says that smooth bases give smooth fields.
- **2D Space:** Curl is the stream-function curl of channel 0, (∂A/∂y, −∂A/∂x, 0), which is exactly divergence-free in the plane. Gradient is (∂A/∂x, ∂A/∂y, 0) and Vector has z = 0. The pixel twins apply. The solver's planar flatten (`Engine/Geo/GeoParticles.cpp` ~389-397) is unchanged.
- **CPU-only options:** Type Cubic, Metric Natural, or a ranked Output makes `gpuFormRuns` return false with a reason that names the option. The whole loop then runs on the CPU (`ParticleLoopEnd.cpp` ~370). The tooltips say "CPU only".
- **Ranks:** clamped to [0, 3] and ordered so that Rank 0 ≤ Rank 1 (`NoiseCore.h` NoiseRanks).
- **Mode Force on massless points:** they are skipped and counted, as in the other forces. Velocity mode includes massless points. Blend × scale is clamped to [0, 1].
- **Space switch:** a change recooks the node, because `solverPlanar()` is already in the force hash (`ParticleForceCommon.cpp:267`).

**Assumptions:**
- noisecore.slang matches NoiseCore bit for bit for types 0-4, metrics 0-2, outputs 0-5, every fractal and both warps (header comment, `NoiseCore.h` ~38-46). GPU parity can therefore be bit-exact, as the curl's is today (`ParticleLoopGpu_Test.cpp` `EXPECT_EQ(0u, mismatches)`).
- Toolbox buttons and top-level menu order come from `namedGroupsOrdered` through `topLevelRank` (`GuiApplicationManager.cpp` ~1797). Adding the group there is enough.
- A VDB toolbox button exists in every build, because OpenVDB is a hard dependency. If it did not, "after VDB" would degrade to "after Geometry".
- Outside the files listed in P4, nothing references ParticleCurlNoise (`rg` at 35187d5fe3). The `CurlNoise` hits in `Engine/Kernel/*` and `Tests/GeoKernelRunner_Test.cpp` are the wrangle builtin, not the node.

## Phase 847.1: Top-level Particles menu

- [x] M847.P1.T1 — Add PLUGIN_GROUP_PARTICLES and move the particle nodes into it
  - files: `Global/Macros.h` (~285); `Global/Enums.h` (~188-199); `Gui/GuiApplicationManager.cpp` (pixmap paths ~487-525, `kSubmenuIcons` ~1363-1381, `namedGroupsOrdered` ~1397, `getIconForGrouping` ~1424-1475, `sortPluginOwnedSubmenus` ~1944); `Gui/DocumentationManager.cpp` (~56-90, ~403-421); `Engine/AppInstance.cpp` (~1925-1944); `Engine/Nodes/Loop/LoopPair.{h,cpp}` (h:63 comment, cpp:64); the `NodeSpec.grouping` of ParticleEmit, ParticleEmitImage, ParticleInteract, ParticleCollide, ParticleKill, ParticleWrangle, ParticleRender and the seven force nodes; `Tests/gui/m820_particle_menu.py`, `Tests/gui/m820_particle_loop_defaults.py` (~189-207), `Tests/gui/m158_nodes_menu.py` (`NAMED_ORDER` :57)
  - approach:
    - `#define PLUGIN_GROUP_PARTICLES "Particles"` after `PLUGIN_GROUP_VDB`.
    - Groupings become `PLUGIN_GROUP_PARTICLES`, or `PLUGIN_GROUP_PARTICLES "/Forces"` for the forces. ParticleLoopBegin and ParticleLoopEnd stay `PLUGIN_GROUP_LOOP`.
    - The ParticleLoop `LoopPairKind` group becomes `PLUGIN_GROUP_PARTICLES`.
    - Insert the group after VDB in `namedGroupsOrdered`, and after Geometry in both DocumentationManager lists and in `exportDocs`. Add `QT_TR_NOOP(PLUGIN_GROUP_PARTICLES)` and `PLUGIN_GROUP_PARTICLES "/Forces"`.
    - Add `NATRON_PIXMAP_PARTICLES_GROUPING` → `natron/particle-group.svg` and a `getIconForGrouping` branch.
    - `kSubmenuIcons`: drop the `3D/Particles` row and key Forces as `PLUGIN_GROUP_PARTICLES "/Forces"`.
    - `sortPluginOwnedSubmenus` matches the path `PLUGIN_GROUP_PARTICLES`.
    - The scripts change `["3D", "Particles"]` to `["Particles"]` and the matching message text. `NAMED_ORDER` gets "Particles" after "VDB". The m820 icon check now asserts the top-level Particles action's icon.
  - verify: `LoopPair_Test` passes. GUI `m820_particle_menu.py`, `m820_particle_loop_defaults.py`, `m158_nodes_menu.py` and `m615_loops.py` pass. `rg -n 'PLUGIN_GROUP_3D "/Particles|"3D", "Particles"|3D/Particles'` over the tree is empty.
  - size: M
- [x] M847.P1.T2 — Toolbox check for the Particles button
  - files: `Tests/gui/toolbar_group_icons.py`
  - approach: Find the "Particles" button as the script finds Raw and Loop (~64-81). Assert that its icon is not null, and that its Alpha8 mask differs from the puzzle, 3D and Loop masks. Assert that it sits right after the VDB button. Save the toolbar screenshot as today. Update the docstring.
  - verify: GUI `Tests/gui/toolbar_group_icons.py` passes.
  - size: M

## Phase 847.2: ParticleNoise on the CPU

- [x] M847.P2.T1 — The ParticleNoise field sampler
  - files: `Engine/Nodes/Particles/ParticleNoiseField.{h,cpp}` (new), `Tests/Native/ParticleNoise_Test.cpp` (new; the Native tests are globbed)
  - approach:
    - `ParticleNoiseFieldParams` holds `NoiseCore::NoiseParams` (the stream-0 seed), `NoiseRanks`, field (Curl / Vector / Gradient), planar, and frequency and offset as `std::array<double, 3>`. It also holds `w = (float)(time × animationSpeed)`.
    - `std::array<float, 3> particleNoiseField(const ParticleNoiseFieldParams&, const std::array<double, 3>& p)` computes q = p × f + offset in double.
    - Channels are NoiseCore streams k at seed + k × 1013. This reuses GeoAttribNoise's `kStreamStride` (`GeoAttribNoise.cpp` ~58-118); expose the constant there rather than copying it.
    - Vector: three samples at (float)q.
    - Curl in 3D: exactly the double operations of `curlAt` (`GeoAttribNoise.cpp` ~120-140), with step 0.01, then each component ÷ max|f|.
    - Gradient: the same central differences on channel 0. In 2D, see Edge cases.
    - Sample through `NoiseCore::noise4(prm, coord, ranks)`. Non-finite p or q gives 0.
    - Document the operation order in the header, because P3.T1 mirrors it.
    - `bool particleNoiseGpuSupported(const NoiseParams&, std::string* reason)` is false for Cubic, Natural or a ranked output.
    - The tests use the old gtest: `TEST_F` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: these `ParticleNoise_Test` cases pass:
    - `CurlIsDivergenceFree`: the numerical divergence is under 1e-3 of |field| for Perlin and Simplex, in 3D and 2D.
    - `CurlMatchesTheWorldCurlOverMaxFrequency`
    - `GradientMatchesFiniteDifferences`
    - `VectorChannelsAreDecorrelated`: channel k equals `noise4` at seed + k × 1013.
    - `ZeroFrequencyGivesNoNaN`
    - `NonFiniteGivesZero`
    - `EveryTypeAndOutputIsFinite`: this covers all 6 types and all 11 outputs.
    - `GpuSupportFlagsTheCpuOnlyOptions`
  - size: M
- [x] M847.P2.T2 — Draw the ParticleNoise icon
  - files: `Gui/Resources/Icons/natron/particle-noise.svg` (new), `Gui/Resources/Icons/SOURCES.txt`, `Gui/GuiResources.qrc`
  - approach: Draw a noise field (wavy flow lines with dots) on a 24×24 Lucide grid. Use `stroke="currentColor"`, width 2, round caps and joins, as the M820 particle icons do. It must read differently from `particle-force.svg` and `particle-wind.svg`. Add a SOURCES row ("Natron custom … Lucide-grid | GPL-2.0-or-later") and a qrc entry.
  - verify: `xmllint --noout` passes on the file. `rg` finds the file in both SOURCES.txt and the qrc.
  - size: M
- [x] M847.P2.T3 — The ParticleNoise node, CPU path
  - files: `Engine/Nodes/Particles/ParticleNoise.{h,cpp,reg.inc}` (new; the reg files are globbed, `Engine/CMakeLists.txt:88`), `Tests/Native/ParticleNoise_Test.cpp`, `Tests/gui/m820_particle_menu.py` (`FORCE_IDS`)
  - approach:
    - Model the node on ParticleCurlNoise (`ParticleCurlNoise.{h,cpp}`) and derive from `ParticleForceNode` only. P3 adds the GPU form.
    - Add the knobs in the Scope order. Each label is the readable script name.
    - Defaults: Mode Force, Field Curl, Type Perlin, Fractal fBm, Octaves 3, Lacunarity 2, Gain 0.5, Weighted Strength 0, Amplitude 1, Pixel Amplitude 100, Frequency (1, 1, 1), Pixel Frequency (0.01, 0.01, 0.01), Animation Speed 1, Blend 1. The cellular and warp defaults come from `defaultNoiseParams()`.
    - Reuse the Noise node's option ids, labels and tooltips (`Noise.cpp` ~314-345). Add Cubic, Natural and the ranked outputs, with "CPU only" in their tooltips.
    - Visibility: pixel or 3D knobs by `solverPlanar()`; Blend for Velocity only; cellular knobs for Cellular; Rank 0 and Rank 1 for ranked outputs; Smoothness for Smooth F1; fractal knobs when the fractal is not None; warp knobs when Warp Type is not None.
    - `apply()` calls `particleForceApply` with `particleNoiseField(point.position)`. Force adds scale × amplitude × field. Velocity blends v toward amplitude × field by clamp(scale × blend, 0, 1), as `ParticleCurlNoise.cpp` ~98-113 does. `time` is the substep time.
    - Write the NodeSpec description. Add "ParticleNoise" to `FORCE_IDS`.
  - verify: these `ParticleNoise_Test` cases pass: `ForceAddsScaledField`, `VelocityBlendsTowardField`, `GroupAndScaleAttributeRestrict`, `MasslessSkippedInForceMode`, `AnimatesContinuouslyInTime`, `SamplesAtEachSubstepsTime` (in a ParticleLoop), `PixelTwinsUsedIn2DOnly` and `PlanarCurlHasNoZ`. GUI `m820_particle_menu.py` passes.
  - size: M

## Phase 847.3: GPU form

- [x] M847.P3.T1 — particlenoise.slang and ParticleNoise's GPU form
  - files: `Engine/Gpu/Kernels/particlenoise.{slang,cmake}` (new; fragments are globbed), `Engine/Nodes/Particles/ParticleNoise.{h,cpp}`, `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach:
    - Port `particlecurlnoise.slang` and its host side (`ParticleCurlNoise.cpp` ~120-310) to the new field. Use `-fp-mode precise` and softdouble for every double operation, in the CPU's order.
    - Lavapipe rules:
      - The parameter block (NoiseParams, ranks, field, planar, the column indices, w) and the double constants go in storage buffers uploaded with `uploadWords`. Push constants carry only the band's `first`.
      - Use one `noise4` call site, inside one `[loop]` over the sample count read from the storage block: Vector 3, 3D Gradient 6, 3D Curl 18, 2D 4.
      - Never write a local array at a variable index. Keep the previous sample in a scalar and add each difference to named float or Dbl accumulators through selects.
      - Use one exit point, with no early `return` in the helpers.
    - Derive from `ParticleGpuForm`. `gpuFormRuns` uses `commonGpuFormRuns` and `particleNoiseGpuSupported`.
    - The work charge scales with the sample count × octaves; `kCurlWork` is the reference.
  - verify: `ParticleLoopGpu_Test`: `NoiseMatchesTheCpu` is bit-exact across these cases: each Field in 3D and 2D; Simplex with six octaves; Value with Ridged; Cellular with Manhattan and F2 − F1; Smooth F1; White Vector; a Perlin warp; Velocity with a clamped Blend; group and scale. `CpuOnlyNoiseDeclinesTheGpuForm` names the option in the reason. The CI lavapipe leg compiles the kernel within the first-submit wait, with GPU frames greater than 0.
  - size: L
- [x] M847.P3.T2 — Graph-level GPU parity for ParticleNoise
  - files: `Tests/Native/ParticleLoopGpu_Test.cpp`
  - approach: Mirror `ParticleLoopGpuGraphTest, CurlNoiseMatchesTheCpu` (~2121) with a ParticleNoise node in a real ParticleLoop, in 3D and 2D. Add a case where Type Cubic makes the loop run on the CPU, and the plan reason names ParticleNoise. Extend `ParticleLoopGpuTest, PixelTwinsUsedIn2DOnly` with ParticleNoise. Use the old gtest.
  - verify: `ParticleLoopGpuGraphTest.NoiseMatchesTheCpu`, `ParticleLoopGpuGraphTest.CpuOnlyNoiseRunsTheLoopOnTheCpu` and `ParticleLoopGpuTest.PixelTwinsUsedIn2DOnly` pass.
  - size: M

## Phase 847.4: Remove ParticleCurlNoise

- [x] M847.P4.T1 — Move every user of ParticleCurlNoise to ParticleNoise
  - files: `Tests/Native/ParticleForces_Test.cpp` (curl cases ~941-1100 and the curl case in `PixelTwinsUsedIn2DOnly` ~805), `Tests/Native/ParticleLoopGpu_Test.cpp` (`CurlNoiseMatchesTheCpu` ~1388 and ~2121), `Tests/gui/m406_particle_forces.py` (~1-16, ~141), `Tests/gui/m412_image_particles.py` (~6, ~196-200), `Tests/gui/m820_particle_menu.py` (`FORCE_IDS`)
  - approach:
    - Delete the curl tests that P2 and P3 cover with ParticleNoise cases.
    - The GUI scripts create "ParticleNoise" on Field Curl. Rescale the old `pixelAmplitude` by max(pixelFrequency), because of the new normalisation, so the motion stays the same.
    - Drop ParticleCurlNoise from `FORCE_IDS`.
  - verify: `ParticleForces_Test`, `ParticleLoopGpu_Test` and `ParticleNoise_Test` pass. GUI `m406_particle_forces.py`, `m412_image_particles.py` and `m820_particle_menu.py` pass. `rg -n 'ParticleCurlNoise' Tests` is empty.
  - size: M
- [x] M847.P4.T2 — Delete ParticleCurlNoise
  - files: `Engine/Nodes/Particles/ParticleCurlNoise.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/docs/ParticleCurlNoise.md`, `Engine/Gpu/Kernels/particlecurlnoise.{slang,cmake}`, `Gui/Resources/Icons/natron/particle-curl-noise.svg`, its rows in `Gui/GuiResources.qrc` (~295) and `Gui/Resources/Icons/SOURCES.txt` (~217)
  - approach: `git rm` the files and remove the two rows. Fix any remaining include or comment, such as ParticleNoise comments that cite the old kernel.
  - verify: build plus a full ctest pass. `rg -n 'ParticleCurlNoise|PARTICLECURLNOISE|particlecurlnoise|particle-curl-noise'` over the tree (excluding `.plan`) is empty.
  - size: S

## Phase 847.5: Docs and user path

- [x] M847.P5.T1 — ParticleNoise doc
  - files: `Engine/Nodes/Particles/docs/ParticleNoise.md` (new), the other particle docs that name the 3D menu or curl noise
  - approach:
    - Document the inputs and every knob by its label: Field and its normalisation, each Type, Fractal, the cellular options and Warp. Mark the CPU-only options and say that they run the whole loop on the CPU.
    - Cover the 2D pixel twins and the 2D stream-function curl, Mode and Blend, and the Particles menu location.
    - No external product names.
  - verify: every ParticleNoise script name appears in the doc (an `rg` per name, listed in the report). `rg -n 'CurlNoise|3D/Particles' Engine/Nodes/Particles/docs` is empty.
  - size: M
- [x] M847.P5.T2 — GUI user path for ParticleNoise
  - files: `Tests/gui/m847_particle_noise.py` (new)
  - approach:
    - 3D case: select the default grid and trigger Particles → ParticleLoop from the top-level Nodes menu. Insert ParticleNoise from Particles/Forces between ParticleEmit and End on defaults, and play frames 1-48. Assert no node errors, and that the mean displacement differs from the same loop without the noise.
    - 2D case: a Constant → ParticleLoop, then ParticleNoise on defaults and ParticleRender. Assert visible particles that spread from their emission positions.
    - Switch Field to Vector and then Gradient, and assert each cooks.
    - Save screenshots of the Particles menu, the Forces submenu and both cases to `$NATRON_GUI_TEST_OUT`.
  - verify: GUI `Tests/gui/m847_particle_noise.py` passes.
  - size: M

**Verification gate:** full ctest, including `ParticleNoise_Test`, `ParticleForces_Test`, `ParticleLoopGpu_Test` (the GPU parity cases, bit-exact), `ParticleLoop_Test`, `ParticleLoop2D_Test`, `NoiseCore_Test`, `NoiseCoreGpu_Test` and `LoopPair_Test`, with GPU frames greater than 0 on the lavapipe leg. A remote gate with `--gui` must pass `Tests/gui/m405_particles.py`, `m406_particle_forces.py`, `m412_image_particles.py`, `m820_particle_menu.py`, `m820_particle_loop_defaults.py`, `m847_particle_noise.py`, `m158_nodes_menu.py`, `toolbar_group_icons.py` and `m615_loops.py`. Finally, `rg -n 'ParticleCurlNoise|particlecurlnoise|particle-curl-noise|3D/Particles|PLUGIN_GROUP_3D "/Particles'` over the tree (excluding `.plan`) is empty.

## Decisions

- 2026-12-08 — A ParticleNoise node gives easy access to all of the project's noise functionality and replaces ParticleCurlNoise while keeping its curl-noise behaviour (user, F19 UAT round 3).
- 2026-12-08 — The Particles menu becomes a top-level menu rather than a 3D submenu (user, F19 UAT round 3). ParticleLoopBegin and ParticleLoopEnd stay in Loop, as the user chose earlier.
- 2026-12-08 — Toolbox position is right after VDB (planner). Particles consume Geometry and VDB output (VDB volume emission, M820), so 3D, USD, Geometry, VDB, Particles keeps the scene and geometry families together, ahead of Deep.
- 2026-12-08 — ParticleNoise exposes the full NoiseCore (planner). The CPU-only options (Cubic, Natural, ranked outputs) are included to honour "all of our noise functionality". When one is chosen, the GPU form declines and the loop runs on the CPU, so the kernel does not grow. Porting them to Slang is out of scope.
- 2026-12-08 — Field Curl / Vector / Gradient (planner). Curl and Gradient are divided by max(|frequency|), so Amplitude means the same for every Field. Pixel Amplitude becomes 100, which equals the M820 default of 10000 × 0.01. In 2D, Curl uses the stream function of one channel, so it is divergence-free in the plane.
- 2026-12-08 — Knob vocabulary (planner):
  - Basis, fractal, cellular and warp knobs use the Noise node's script names (`type`, `fractal`, `octaves`, `lacunarity`, `gain`, `weightedStrength`, `metric`, `output`, `jitter`, `smoothness`, `warpType`, `warpAmount`, `warpFrequency`, `seed`). The labels follow the label rule ("Warp Type", not "Warp").
  - Placement keeps the particle and geometry vocabulary: `frequency`/`pixelFrequency`, a spatial `offset`, `animationSpeed`, `amplitude`/`pixelAmplitude`.
  - `gain` replaces ParticleCurlNoise's `roughness`.
- 2026-12-08 — Mode stays Force / Velocity with Blend. Velocity with Blend 1 is "set velocity". No dt-free "add velocity" mode (planner).
- 2026-12-08 — The CPU samples the field per point inside `particleForceApply` rather than through a temporary GeoAttribNoise attribute. The GPU kernel mirrors that sampler bit for bit and follows the lavapipe rules: storage-buffer parameters, one sampling site, no variable-index array writes, a single exit (planner).
- 2026-12-08 — Pixel and 3D knobs both stay visible on ParticleNoise, as on every other force (body nodes get no notice of the solver's Space change); in 2D, Curl and Gradient normalise by the largest of |frequency x| and |frequency y| only; Warp Amount defaults to 0.5 like the Noise node (PM, on implementer questions).
- 2026-12-08 — Review round 1 (Claude, Codex out of quota): 7 findings fixed (92484a7cd2, cbd9bd1dd0); gate run 48040193384 green (ctest), GUI run 48030920417 green. The 3D menu disappears: the particle nodes were its only entries.
- 2026-12-08 — PR CI 48049000296 green; merged into feature/f19-particles as f39f53f2a2 (#627).
