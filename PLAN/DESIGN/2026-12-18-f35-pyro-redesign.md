# F35 - Pyro redesign: milestone breakdown (revision 2)

Placeholder IDs M881..M896; the PM assigns real IDs. All are members of F35 - Pyro (branch off and merge into `feature/f35-pyro`, Epic E22 - Simulation And Solvers). The authoritative design is `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md`, including its "Follow-up answers" (microsolvers are solver inputs, not a Begin/End block; a field wrangle; blackbody in each renderer's shader; presets build source → solver → cache → GeoToUSD → USDVolumeMaterial). No backward compatibility: round-1 nodes, pages and fixtures are deleted or replaced, never imported. Linux x86-64 only. Code, tooltips and docs never name reference applications.

Paths are relative to the F35 worktree (`.worktrees/f35`). Line numbers are from `756dd1efc2`.

Every test task: the bundled gtest is old. Use `INSTANTIATE_TEST_CASE_P` only, never `GTEST_SKIP`, never `ASSERT_TRUE(ptr)` (compare with `nullptr`). Never name identifiers `slots`/`signals`/`emit`.
Every UI task: knob labels are the readable script name (`buoyancyLift` → "Buoyancy Lift"). Xvfb screenshots go to the user, one file each, before sign-off.

## Design calls settled by this breakdown (record in the Feature's DECISIONS on approval)

1. **What a microsolver outputs: the existing network data kind.** No new connection type is needed. `eDataKindNetwork` (`Global/Enums.h:526-528`) is a kind for nodes that "join other network nodes only, and [are] never rendered, viewed or cached". A `NativeEffectBase` can already output it (`Tests/Native/NetworkKind_Test.cpp:70-108`). What the code already guarantees:
   - Kind checks refuse it on image, scene and geometry inputs and on the viewer (`NetworkKind_Test.cpp:201-235`; `Engine/ViewerInstance.cpp:3215`).
   - A Dot carries it through (`NetworkKind_Test.cpp` "ADotPassesTheNetworkKindThrough").
   - Previews skip it (`Engine/Node.cpp:6926`).
   - The geometry render path never pre-pulls it, since it skips inputs that do not produce geometry (`Engine/EffectInstanceRenderGeometry.cpp:458`).

   So a microsolver is "never rendered, only read by a downstream node". Each microsolver is a native node with `outputKind = eDataKindNetwork`. Input 0 is "Input" (network, optional, the upstream chain). Any side inputs are geometry. `mainInput = 0`, so a bypassed node passes its chain through.
2. **Refusing foreign network nodes.** Shader `NetworkNode`s share the network kind. The only check between network nodes is `NetworkNode::checkInputConnection`, which judges only when the downstream node is a `NetworkNode` and otherwise accepts (`Engine/NodeInputs.cpp:1085`, `Engine/Nodes/Network/NetworkNode.cpp:1149-1167, 1282-1292`). As things stand, a shader node could be wired into PyroSolver's microsolver input, and a microsolver into a shader port.
   - Add one generic hook, `EffectInstance::refusesInputNode(int inputNb, const Node& upstream, std::string* reason)`, checked in `Node::canConnectInput` next to the port check. Like that check, it holds while loading.
   - Microsolver inputs, and PyroSolver's Forces input, refuse anything that is not a pyro microsolver (seen through Dots). `NetworkNode` refuses a non-`NetworkNode` network upstream.
   - The solve-time walk still reports a foreign node by name, the backstop for loaded projects, as `planBody` does (`Engine/Nodes/Particles/ParticleSolverEnd.cpp:322-372`).
3. **PyroSolver stays one geometry node**, which still keeps its own series, sim cache and checkpoints (`PyroSolver.h:350-352`, `GeoSolverCache`). It has three inputs:
   - **0 Sourcing** (geometry, as today).
   - **1 Collision** (geometry, as today; `PyroSolver.h:354-356`).
   - **2 Forces** (network, optional): the microsolver chain.

   The reference input set is Objects / Advection / Sourcing / Forces:
   - Objects is the solver's own state here.
   - Advection is left out until a consumer exists: nothing advects geometry by the velocity yet.
   - Sourcing stays a geometry input with the solver's Source Volumes list (`PyroSolver.cpp:861`). Sourcing must run before the bounds resize, and the list already gives per-field operations. A sourcing microsolver chain would duplicate it at extra cost with no new capability.
4. **Chain collection.** Once per frame, at the frame's time, PyroSolver walks from input 2 upstream:
   - It follows input 0 of each microsolver and skips Dots and bypassed nodes, as `planBody` does (`ParticleSolverEnd.cpp:342-346`).
   - It enters a Group through its Output node and leaves through the matching GroupInput.
   - Running order is upstream first.
   - **PyroMerge** (variadic network inputs) runs its inputs' chains in input order, input 1 first, then continues downstream. That is the reference data-merge order. Bypassed, it runs input 1 only.
   - A foreign node, or a group with no Output, fails the frame with an error naming the node.
   - The chain must be a tree, so a node reached twice fails with "<name> is reached twice".
5. **Running the chain.** Order within each substep:
   1. source
   2. resize
   3. collision
   4. combustion + expansion (core)
   5. advect
   6. collision correction
   7. speed (when Calculate Speed Field is on)
   8. **the Forces chain**
   9. pressure projection (with viscosity)

   This follows the reference: microsolvers run "before the final pressure projection", after the active region is updated and after speed is computed. It replaces `hooks.forces`/`forcesGpu`, `pyroApplyFieldsGpu` and the temperature diffuse in `Engine/Geo/Pyro/PyroStep.cpp:385-437`.
6. **Engine interface.** `Engine/Geo/Pyro/PyroMicrosolver.h` declares `PyroMicrosolverStep`, an immutable per-substep operation with its parameters snapshotted. It has these members:
   - `residentFields()`: fields to ensure, with type and default.
   - `writesVelocity()`.
   - `gpuRuns(std::string* why)`.
   - `applyCpu(SparseTileField&, const PyroSubstep&)`.
   - `recordGpu(PyroMicrosolverGpu&, const SparseTileField&, SparseTileFieldGpu&, const PyroSubstep&)`. `PyroMicrosolverGpu` exposes the record context and `flush()`: submit, wait, then a fresh context. An implicit solve such as diffusion needs that.
   - `guideFields()`.

   The node side, `Engine/Nodes/Pyro/PyroMicrosolverNode.{h,cpp}`, is a base class with `makeStep(double substepTime, ViewIdx, const PyroMicrosolverInputs&)`. That keeps `Engine/Geo` free of node types. It follows the `ParticleGpuForm` precedent (`Engine/Nodes/Particles/ParticleGpuForm.h`).
7. **Per-substep knob values.** `makeStep` reads knobs with `geoKnobValueAt(knob, default, substepTime, view)` on the solve thread, as the solver's own reads do (`PyroSolver.cpp:3126`) and as particle bodies are planned per substep (`ParticleSolverEnd.cpp:1390`). Animated microsolver knobs are therefore sub-frame accurate, which round 1 was not (it read forces once per frame, `PyroSolver.cpp:4617`). Noise time stays absolute (`PyroSolver.cpp:4627-4631`).
8. **Side inputs** (force volumes, control fields, the wrangle's second input) are evaluated by the solver at the frame being solved, not per substep. They use `evaluateGeometry(EvaluateGeometryArgs(frame, view, byPassCache, getCurrentRenderContext()))`, exactly as Sourcing is read (`PyroSolver.cpp:3799`). They are converted to tiles once, cached by the input's content hash and the field topology, and uploaded once when they are static.
9. **CPU or GPU.** If any step's `gpuRuns` is false, the whole frame solves on the CPU, with an info note naming the node and the reason. That matches particles' refusal note.
   - Each microsolver kernel is `Engine/Gpu/Kernels/pyro_<op>.slang` importing `sparse_tiles`, registered with `slang_add_kernel(... REGISTRY NatronGpu FLAGS -fp-mode precise)`, as `Engine/Gpu/Kernels/pyro_forces.cmake:1` is.
   - The CPU path is multithreaded C++ in `Engine/Geo/Pyro/` that mirrors the kernel.
   - Field buffers are per field (`Engine/Geo/Sparse/SparseTileFieldGpu.h:128-132`).
10. **Hashing and checkpoint identity come free from input hashes.** `PyroSolver::solveHash` already folds each connected input's stored base content hash (`PyroSolver.cpp:3699-3707`). Content hashes are Merkle hashes over knobs and inputs (`Engine/Node.cpp:1281-1330`). So any microsolver knob edit, reorder, bypass or side-input change changes the solve hash. That resets the series and makes old checkpoints stale through `pyroCheckpointIdentity(series.hash, …)` (`PyroSolver.cpp:4462, 4789`). Nothing extra is hashed. M882/M884 tests prove it.
11. **Core vs microsolver.**
    - **PyroSolver keeps:**
      - Setup (Start Frame, Reset).
      - Bounds and sparse/dense.
      - Sourcing.
      - Collision, with ground planes and correction.
      - Combustion: flame burn and lifespan, emit temperature, emit density, expansion. The reference keeps combustion in the solver, and expansion feeds the projection's goal divergence (`PyroStep.cpp:383, 404-406`).
      - Simulation: Time Scale, Calculate Speed Field and Viscosity. Viscosity is part of the implicit projection (`PyroProject.h:94-108`).
      - Advanced/Advection.
      - Substeps/CFL.
      - Checkpoints.
      - Output (Export Fields, visualization).
    - **Microsolvers:**
      - PyroBuoyancy (gravity + buoyancy).
      - PyroWind.
      - PyroFieldForce (force volumes).
      - PyroVortexConfine (new).
      - PyroDissipate (any fields: density, temperature cooling, Cd/alpha, Clamp Below).
      - PyroDiffuse (implicit, any scalar; temperature diffusion and Cd blur).
      - PyroDisturb, PyroTurbulence, PyroShred.
      - PyroSharpen (density, vel, Cd).
      - PyroSpeedLimit (new).
      - PyroFieldWrangle.
      - PyroMerge.
    - **Deleted pages:** Buoyancy, Wind, External Forces, Density, Temperature, Color, Shape, Field Guides, Look, Post-Process, Quick Setups.
12. **Smoke rises from its setup, not from a hidden default.** PyroSource's default sources density + temperature (diagnosis §1). The Smoke toolset wires PyroBuoyancy. A solver whose resident fields include `temperature` but whose chain has no step that writes velocity posts an info note: "Nothing in Forces moves the smoke: connect PyroBuoyancy to make temperature rise". This is not in the hash.
13. **Shape guides become exported debug fields.** Each shaping microsolver (Disturb, Turbulence, Shred, VortexConfine) has an Export Guide Field toggle. It is off by default and in the hash, since the field only exists by solving. It writes `<scriptName>_guide` into the resident fields, and PyroSolver appends guide fields to its output whatever Export Fields says. VolumeVisualize (M891) draws them. The solver draws no guides.
14. **Fire colour.** Each renderer's shader maps temperature or flame through blackbody:
    - Cycles uses its built-in `blackbody` node.
    - Storm uses a Planck port in the volume glslfx.
    - MoonRay uses `OpenVdbMap` (temperature) → ramp tabulating Planck → `BaseVolume.emission_color`, if the M893 spike confirms that route works (see Q1).
    - No emission-colour grid is baked.
15. **Grouping.** A top-level `PLUGIN_GROUP_PYRO` "Pyro" with its own icon. It holds PyroSolver, the microsolvers, PyroSource, VolumeRasterizeAttributes and the toolsets. General volume nodes stay in VDB.

## Board order and deps

| ID | Name | Size | Deps |
|---|---|---|---|
| M881 | Pyro Toolbar Group | M | — |
| M882 | Pyro Microsolver Interface | L | M881 |
| M883 | Pyro Field Pass Split | L | M882 |
| M884 | PyroSolver Core With Forces Input | L | M882, M883 |
| M885 | Pyro Force Microsolvers | L | M884 |
| M886 | Pyro Dissipate And Diffuse Microsolvers | M | M884 |
| M887 | Pyro Shaping Microsolvers | L | M884 |
| M888 | Volume Blur And Sharpen | M | — |
| M889 | Pyro Sharpen And Speed Limit Microsolvers | M | M884, M888 |
| M890 | Pyro Field Wrangle | L | M884 |
| M891 | Volume Visualize | M | — |
| M892 | Volume Activate, Vector And Precision Ops | M | M884 |
| M893 | Volume Look In USDVolumeMaterial | L | M884 |
| M894 | Pyro Checkpoint Feedback | M | M884 |
| M895 | Pyro Toolsets | L | M881, M885, M886, M887, M889, M893 |
| M896 | Pyro Redesign Audit, Proof And UAT | M | M885–M887, M889–M895 |

M888 and M891 can start at once. M892, M893 and M894 run alongside the microsolver milestones.

---

# M881 - Pyro Toolbar Group

Size M. Deps: none.

Adds a top-level Pyro toolbar entry with its own icon, replacing the VDB/Pyro submenu, and removes every in-node setup menu. It is first because every later pyro node registers in this group.

## Scope
**In:**
- `PLUGIN_GROUP_PYRO` "Pyro" replacing `PLUGIN_GROUP_VDB_PYRO` (`Global/Macros.h:293`). The five round-1 nodes move to it (`PyroSolver.h:374`, `PyroSourceNode.h:183`, `PyroBakeVolume.h:299`, `PyroPostProcess.h:121`, `VolumeRasterizeAttributes.h:79`).
- A `pyro.svg` icon.
- A third extra root in geometry toolbar mode (`Gui/GuiPrivate.cpp:653` holds two).
- The documentation group.
- Deleting `PyroQuickSetups.{h,cpp}` and every Quick Setup / Initialize menu: PyroSolver `:366-378`, PyroSource Initialize (`PyroSourceNode.cpp:750-760`), and PyroBakeVolume `:1157-1177`.
- PyroSource's default becomes density + temperature.

**Out:**
- Toolsets (M895).
- Microsolver nodes (M882 onwards register into the group).

**Edge cases:**
- Pyro also shows as a top-level entry in universal mode.
- The node-creation tab menu lists "Pyro/…" paths.

## Phase 1.1: Group and menu removal
- [ ] M881.P1.T1 — Pyro group, icon and toolbar root
  - files: `Global/Macros.h`, `Gui/GuiApplicationManager.cpp` (~1389, 1421, 1467, 1974), `Gui/GuiPrivate.cpp:653`, `Gui/DocumentationManager.cpp:91,425`, `Gui/Resources/Images/natron/pyro.svg` (new), resource qrc, the five node headers' `.grouping`, `Tests/gui/m881_pyro_toolbar.py` (new)
  - approach: Mirror the Particles top-level wiring and grow the extra-roots array to three. Keep `PLUGIN_GROUP_VDB` for the general volume nodes.
  - verify: under Xvfb, `m881_pyro_toolbar.py` finds the Pyro button with its icon in geometry and universal modes, listing the five nodes, and finds no VDB/Pyro submenu. Screenshots go to the user.
  - size: M
- [ ] M881.P1.T2 — Delete in-node setup menus; PyroSource smoke default
  - files: `Engine/Nodes/Pyro/PyroQuickSetups.{h,cpp}` (delete), `PyroSolver.cpp:366-378` and `runQuickSetup` (`:3355`), `PyroSourceNode.cpp` (Initialize menu, `pyroSourcePresetAttributes` `:750`), `PyroBakeVolume.cpp:1157-1177`, `Tests/Native/PyroQuickSetups_Test.cpp` (delete), `Tests/gui/m548_pyro_explosion.py` (delete), CMake lists, `Tests/Native/PyroSourceNode_Test.cpp`
  - approach:
    - Remove the menus, their builders and the `USDLight` include.
    - PyroSource has no Initialize menu. Its default attribute list is density + temperature (temperature 1).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`, compare with `nullptr`.
  - verify: the build compiles with no `PyroQuickSetups` references; `PyroSourceNode_Test` asserts a fresh PyroSource rasterizes both `density` and `temperature`.
  - size: M

**Verification gate:** full ctest green; `Tests/gui/m881_pyro_toolbar.py` passes under Xvfb; screenshots approved by the user.

---

# M882 - Pyro Microsolver Interface

Size L. Deps: M881.

Builds the connection, the engine interface, the chain walk and the stepper slot that every microsolver uses. It is proven with test microsolvers. Round-1 PyroSolver keeps working: the old hooks stay until M884 removes them.

## Scope
**In:**
- The knob destination map.
- The `refusesInputNode` hook (design call 2).
- The `PyroMicrosolver.h` engine interface and `PyroMicrosolverGpu`.
- A new `PyroStepHooks::microsolvers` slot run after advection and collision correction, and before projection (design call 5). It sits alongside the old hooks.
- The `PyroMicrosolverNode` base class.
- The chain walk (`PyroMicrosolverChain`), including Groups and `PyroMerge`.
- The side-input tile cache.

**Out:**
- Wiring the slot into PyroSolver and deleting the old hooks (M884).
- Real microsolvers (M885–M890).

**Edge cases:**
- An empty chain: the slot is a no-op, and results are bit-identical to no slot.
- A step adds a field mid-series: it is ensured at its default before the first substep that has the step.
- Abort is polled between steps.
- A step whose `gpuRuns` is false makes the caller solve the frame on the CPU (the slot reports it; M884 posts the note).
- A Dot, or a bypassed microsolver, is skipped. A bypassed PyroMerge runs input 1 only.
- A Group in the chain is entered through its Output; a Group with no Output fails, naming it.
- A node reached twice (a diamond): fails, naming it.

**Assumptions:**
- A grand-input (a microsolver's geometry side input) evaluates correctly through `evaluateGeometry` under the solver's render context, as direct inputs do (`PyroSolver.cpp:3799`). M882.P2.T3 proves it.

## Phase 2.1: Connection and interface
- [ ] M882.P1.T1 — Knob destination map
  - files: `Engine/Nodes/Pyro/PyroSolver.cpp`, `PyroSourceNode.cpp`, `PyroBakeVolume.cpp`, `PyroPostProcess.cpp` (all read), `.local/tmp/f35/knob-map.md` (report only, never committed)
  - approach: List every `createKnob`/`geoAdd*Knob` by page (`PyroSolver.cpp:338-411` and the initializers `:464-2213`), each with one destination: PyroSolver page, microsolver node and knob, general node and knob, USDVolumeMaterial knob, or dropped with a reason. Give new script names and labels (label = readable script name). This is the checklist for M884–M893 and M896.
  - verify: every knob created in the four files appears exactly once (grep count equals row count).
  - size: M
- [ ] M882.P1.T2 — Input-node refusal hook
  - files: `Engine/EffectInstance.h`, `Engine/NodeInputs.cpp:1085`, `Engine/Nodes/Network/NetworkNode.{h,cpp}`, `Engine/PyNode.cpp:481`, `Tests/Native/NetworkKind_Test.cpp`
  - approach:
    - Add `virtual bool refusesInputNode(int inputNb, const Node& upstream, std::string* reason) const` (default false), called in `Node::canConnectInput` after the port check with the upstream seen through Dots, and returning a new `eCanConnectInput_refusedNode`.
    - `NetworkNode` refuses a network-kind upstream that is not a `NetworkNode` and not a GroupInput.
    - `PyNode` reports the reason, as it does for ports.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: new `NetworkKind_Test` cases:
    - A test network node whose input refuses another test network node class returns `eCanConnectInput_refusedNode`, also through a Dot.
    - The existing cases still pass.
    - A `NetworkNode` refuses a non-`NetworkNode` network upstream.
  - size: M
- [ ] M882.P1.T3 — Engine microsolver interface and stepper slot
  - files: `Engine/Geo/Pyro/PyroMicrosolver.h` (new), `Engine/Geo/Pyro/PyroStep.{h,cpp}`, `Tests/Native/PyroMicrosolverStep_Test.cpp` (new), Tests CMake
  - approach:
    - Declare `PyroMicrosolverStep` and `PyroMicrosolverGpu` per design call 6.
    - Add `std::vector<std::shared_ptr<const PyroMicrosolverStep>> microsolvers` to `PyroStepHooks`. Run it after collision correction (host path), and record it after `pyroCorrectCollisionsGpu` and before `_projectGpu.step` (device path, `PyroStep.cpp:418-430`). Ensure resident fields before the first substep.
    - Test steps: add-constant to a scalar, a read-neighbour blur (uses `flush()`), add-to-velocity, and an ensure-new-field step.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroMicrosolverStep_Test`:
    - Step order changes results as expected.
    - CPU and GPU agree within 1e-5 per test step (lavapipe leg).
    - An empty list is bit-identical to no slot.
    - The new field exists at its default.
    - An abort between steps leaves `stats.substeps` consistent.
    - The velocity step's divergence is removed by the projection.
  - size: L

## Phase 2.2: Node side
- [ ] M882.P2.T1 — PyroMicrosolverNode base and PyroMerge
  - files: `Engine/Nodes/Pyro/PyroMicrosolverNode.{h,cpp}` (new), `Engine/Nodes/Pyro/PyroMerge.{h,cpp,reg.inc}` (new), plugin registry, CMake, `Engine/Nodes/Pyro/docs/PyroMerge.md`
  - approach:
    - The base class has a `NodeSpec` with `outputKind = eDataKindNetwork`, input 0 "Input" (network, optional), `mainInput = 0` and grouping `PLUGIN_GROUP_PYRO`.
    - It overrides `refusesInputNode` so network inputs accept pyro microsolvers only, and declares `makeStep` and `sideInputs()`.
    - PyroMerge has variadic network inputs "Input 1…" and no knobs.
    - Nodes have no settings-free shortcuts: every microsolver gets the standard bypass.
  - verify: covered by M882.P2.T2's test. The build compiles and PyroMerge shows in the Pyro menu.
  - size: M
- [ ] M882.P2.T2 — Chain walk
  - files: `Engine/Nodes/Pyro/PyroMicrosolverChain.{h,cpp}` (new), `Tests/Native/PyroMicrosolverChain_Test.cpp` (new)
  - approach:
    - `pyroCollectMicrosolvers(const NodePtr& head, double time, std::vector<const PyroMicrosolverNode*>*, std::string* reason)` follows the walk rules in design call 4. It is modelled on `planBody` (`ParticleSolverEnd.cpp:309-382`): it skips Dots and disabled nodes, enters a Group through its Output node, and leaves through the matching GroupInput.
    - Test microsolver classes are registered in the test.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroMicrosolverChain_Test`:
    - A→B→C gives order A,B,C.
    - A Dot and a bypassed B are skipped.
    - A merge of (A→B, C) gives A,B,C, and with the merge bypassed gives A,B.
    - A Group around B gives the same order.
    - A diamond fails with "reached twice" naming the node.
    - Connecting a non-microsolver network test node is refused at connect time. Injected while loading, it fails the walk with its name.
  - size: M
- [ ] M882.P2.T3 — Side-input tile cache
  - files: `Engine/Geo/Pyro/PyroSideInputCache.{h,cpp}` (new), `Engine/Geo/Sparse/SparseTileVDB.{h,cpp}` (read), `Tests/Native/PyroSideInputCache_Test.cpp` (new)
  - approach:
    - A cache keyed by (input content hash, frame when the input is time-varying, voxel size, topology identity) holds converted tiles and, on GPU, the uploaded buffers.
    - It evaluates a microsolver's side input through `evaluateGeometry` with the solver's render context (design call 8).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - A static VDB side input of a test microsolver converts once over 10 frames × 4 substeps.
    - An animated one converts once per frame.
    - A grand-input evaluated under the solver's context returns the same detail as a direct evaluation.
  - size: M

**Verification gate:** full ctest green including `NetworkKind_Test`, `PyroMicrosolverStep_Test`, `PyroMicrosolverChain_Test` and `PyroSideInputCache_Test`, on CPU and on the lavapipe GPU leg. All round-1 Pyro tests stay green.

---

# M883 - Pyro Field Pass Split

Size L. Deps: M882.

Splits round-1's fused per-voxel field update and force/shape passes into independent engine passes. Each pass has a CPU function and a Slang entry, and each is a `PyroMicrosolverStep` implementation the nodes wrap. Round-1 functions stay as test oracles and are deleted in M884.

## Scope
**In:**
- Passes for:
  - combustion (core: burn, emit temperature, emit density, expansion divergence)
  - dissipate (named fields, with an optional control field and Clamp Below)
  - diffuse (implicit multigrid, any scalar or Cd)
  - buoyancy + gravity
  - wind
  - force volumes
  - disturbance, turbulence, shredding
- Each pass has `-fp-mode precise` Slang kernels importing `sparse_tiles`, a mirrored multithreaded CPU path and step adaptors.

**Out:**
- Vortex confinement, speed limit and sharpen (new kernels in M885 and M889).
- Wrangle codegen (M890).
- Node UI (M884–M887).

**Edge cases:**
- Cooling is dissipation of `temperature` toward 0 (ambient, in the normalized temperature). It is checked against round-1 `coolingRate` (`PyroFields.h:101`) as the oracle.
- The Cd blur is diffusion with standard deviation per second. It is checked against `pyroFilterColor` (`PyroFields.h`).
- A pass naming a missing field: the field is ensured at its background, or the step is a no-op for read-only fields. The step reports this as a note string.

## Phase 3.1: Passes
- [ ] M883.P1.T1 — Combustion and dissipate passes
  - files: `Engine/Geo/Pyro/PyroCombustion.{h,cpp}`, `Engine/Geo/Pyro/PyroDissipate.{h,cpp}` (new), `Engine/Gpu/Kernels/pyro_combustion.{slang,cmake}`, `pyro_dissipate.{slang,cmake}` (new), `Tests/Native/PyroFieldPasses_Test.cpp` (new)
  - approach:
    - Lift the pointwise kernel's flame section and the dissipation/Clamp Below/cooling/Cd-dissipation sections (`PyroFields.h` order comment, `pyroApplyFieldsPointwise`, `pyro_fields.slang`) into separate passes.
    - Dissipate takes a list of (field, rate, control).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroFieldPasses_Test`:
    - Each pass equals `pyroApplyFieldsPointwise` with only its feature enabled, within 1e-6 on CPU.
    - GPU matches CPU within 1e-5.
    - Dissipation matches exp(-rate·t) analytically.
  - size: L
- [ ] M883.P1.T2 — Diffuse pass
  - files: `Engine/Geo/Pyro/PyroDiffuse.{h,cpp}` (new, from `pyroDiffuseTemperature` and `_fields.diffuseGpu`), `Tests/Native/PyroFieldPasses_Test.cpp`
  - approach:
    - Generalise the temperature diffusion to any scalar field and to Cd per component.
    - The GPU step uses `PyroMicrosolverGpu::flush()` for the implicit solve.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Temperature results equal `pyroDiffuseTemperature` within the solver tolerance.
    - Cd diffusion of a delta spreads symmetrically.
    - GPU matches CPU.
  - size: M
- [ ] M883.P1.T3 — Force passes as steps
  - files: `Engine/Geo/Pyro/PyroForces.{h,cpp}`, `Engine/Gpu/Kernels/pyro_forces.slang`, `Tests/Native/PyroForces_Test.cpp`
  - approach:
    - Split `PyroForceSettings` (`PyroForces.h:48-65`) into buoyancy+gravity and wind settings. Wind also sets the velocity background, as `PyroSolver.cpp:4620-4623` does.
    - Force volumes take tiles from the M882 side-input cache instead of the Sourcing input's names.
    - Each gets a step adaptor.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroForces_Test` is rewritten so that each step equals round-1 `pyroApplyForces`/`pyroApplyForceVolumes` with only its feature on, and GPU matches CPU.
  - size: M
- [ ] M883.P1.T4 — Shape passes as steps
  - files: `Engine/Geo/Pyro/PyroShape.{h,cpp}`, `Engine/Gpu/Kernels/pyro_shape.slang`, `Tests/Native/PyroShape_Test.cpp`
  - approach:
    - Make disturbance, turbulence and shredding (`PyroShape.h:88-127`) independent steps, each with an optional guide-field output (design call 13): the effect's mask written to a named scalar.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - `PyroShape_Test` (rewritten): each step equals `pyroApplyShape` with only it active.
    - With a seed, results are deterministic.
    - The guide field equals the mask the step applied.
    - GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroFieldPasses_Test`, `PyroForces_Test` and `PyroShape_Test`, on CPU and the lavapipe GPU leg.

---

# M884 - PyroSolver Core With Forces Input

Size L. Deps: M882, M883.

PyroSolver becomes the core solver with a Forces microsolver input. Every per-substep option leaves it, and round-1's fused passes are deleted.

## Scope
**In:**
- Inputs: Sourcing, Collision, and Forces (network).
- Pages kept, per design call 11: Setup, Bounds, Sourcing, Collision, Combustion (from Flame, `:1577`), Simulation (Time Scale, Calculate Speed Field, Viscosity), Advanced/Advection, Checkpoints, Output.
- Per-frame chain collection and per-substep `makeStep` (design calls 4 and 7).
- The CPU-fallback note.
- The info note for "nothing moves the smoke" (design call 12).
- Guide-field export.
- Combustion defaults that fix round-1 defects: Emit Density From Flame on, operation Max, scale 0.5 (diagnosis §3).
- Deleting:
  - The Buoyancy, Wind, External Forces, Density, Temperature, Color, Shape, Field Guides, Look and Post-Process pages, and their members (`_look`, `_post`, guides).
  - `PyroGuides.{h,cpp}` and `PyroGuides_Test` (solver-only).
  - The fused passes (`pyroApplyFieldsPointwise`, `pyroApplyFieldsGpu`, `pyro_fields.slang`) and the `forces`/`forcesGpu` hooks.
  - The force-volume entries of the Sourcing list.
  - `Tests/gui/m542-m546` (replaced in M885–M887 and M895).

**Out:**
- The microsolver nodes (M885–M890).
- Checkpoint status UI (M894).
- Deleting `PyroBake.*` and `PyroPost.*`, which still serve PyroBakeVolume and PyroPostProcess (M893, M892).

**Edge cases:**
- Forces disconnected: advect and project only.
- A foreign node in a loaded project: the frame fails, naming it.
- A microsolver edited mid-series: the solve hash changes, the series resets and checkpoints are stale.
- Two shaping nodes exporting guides: names come from the script names, so they are distinct.
- The GPU is refused by one step: that frame solves on the CPU, with a note naming the node. The next frame tries the GPU again.

## Phase 4.1: Solver
- [ ] M884.P1.T1 — Forces input, chain run and notes
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}` (`kInputs` `:354-356`, `pullsInputInRender` `:3649`, the substep loop `:4560-4690`), `Tests/Native/PyroSolver_Test.cpp`
  - approach:
    - Add input 2 "Forces" (`eDataKindNetwork`, optional, `InputTime::Any`), refusing non-microsolvers via `refusesInputNode`. `pullsInputInRender` is true for it.
    - Collect the chain per frame, build steps per substep, and fill `hooks.microsolvers`. Side inputs go through the M882 cache.
    - Report failures with `fail()`/`postMessage` (`:3763-3780`).
    - Test microsolvers come from M882.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroSolver_Test`:
    - With an add-velocity test microsolver, the density centroid moves.
    - The solve hash changes on a microsolver knob edit, a reorder, a bypass and a side-input edit.
    - Inserting a Dot does not change results.
    - With no microsolver writing velocity, the solver posts the note when temperature is present.
    - GPU matches CPU.
  - size: L
- [ ] M884.P1.T2 — Strip pages and fused passes
  - files: `PyroSolver.{h,cpp}` (pages listed in Scope; `readForceSettings`, `readShapeSettings`, `readFieldSettings`, `readGuideSettings`, `readShapeGuideSettings`, `refreshEnabledKnobs`), `Engine/Geo/Pyro/PyroFields.{h,cpp}`, `PyroStep.{h,cpp}`, `Engine/Gpu/Kernels/pyro_fields.*`, `Engine/Nodes/Pyro/PyroGuides.{h,cpp}` (delete), `Tests/Native/PyroFields_Test.cpp` (delete; covered by `PyroFieldPasses_Test`), `PyroGuides_Test.cpp` (delete), `PyroSourcing_Test.cpp`, `PyroCombustion_Test.cpp`, `Tests/gui/m54[2-6]_pyro_*.py` (delete), CMake
  - approach:
    - Remove the per-substep pages and their readers, and move Combustion and Simulation onto new pages per the knob map. The stepper runs N3's combustion pass as the core stage.
    - The Sourcing list keeps field entries only.
    - Rewrite `Engine/Nodes/Pyro/docs/PyroSolver.md` fresh.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - The build has no references to the deleted symbols.
    - `PyroCombustion_Test`: a fuel ball burns into flame, makes density by default, and expands (positive divergence integral).
    - `PyroSourcing_Test` passes.
    - Every M882 knob-map row assigned to PyroSolver exists, with its label equal to the readable script name.
  - size: L
- [ ] M884.P1.T3 — Checkpoint identity over the chain
  - files: `PyroSolver.cpp` (`:4462`, `:4789`), `Engine/Geo/Pyro/PyroCheckpoint.{h,cpp}`, `Tests/Native/PyroCheckpoint_Test.cpp`
  - approach:
    - No new hashing (design call 10). The test proves it.
    - Resume rebuilds the chain and the side-input cache.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroCheckpoint_Test`, rewritten with a test microsolver connected:
    - Solve to 20 with interval 5, clear the cache and request 22. Only 21–22 are stepped, and frame 22 equals an uninterrupted run.
    - Editing the microsolver knob makes the checkpoints stale, with the existing info message.
  - size: M
- [ ] M884.P1.T4 — Timeline cache GUI script
  - files: `Tests/gui/m841_pyro_timeline_cache.py` → `Tests/gui/m884_pyro_cache.py`
  - approach: Port to PyroSource → PyroSolver with a test-free chain: a PyroMerge with nothing connected.
  - verify: under Xvfb, scrubbing does not re-solve, and bypassing the PyroMerge resets the cache line.
  - size: M

**Verification gate:** full ctest green including `PyroSolver_Test`, `PyroCombustion_Test`, `PyroSourcing_Test` and `PyroCheckpoint_Test` on CPU and lavapipe; `Tests/gui/m884_pyro_cache.py` passes under Xvfb.

---

# M885 - Pyro Force Microsolvers

Size L. Deps: M884.

Adds four microsolvers:
- `PyroBuoyancy`: gravity + buoyancy from temperature, with density-weighted gravity and terminal velocity.
- `PyroWind`.
- `PyroFieldForce`: force volumes from a geometry side input, Scaled or Absolute.
- `PyroVortexConfine`: new.

## Scope
**In:**
- Every control the knob map assigns to them, from round-1 Buoyancy/Wind/External Forces (`PyroSolver.cpp:1138-1245`).
- Vortex Confinement: amount, control field and remap, and Export Guide Field.
- Docs.

**Out:**
- A standalone force-volume generator outside the solver (not planned).

**Edge cases:**
- Buoyancy with no `temperature`: the field is ensured at 0, so there is no lift, plus a note.
- A force volume outside the bounds is sampled as 0.
- A FieldForce with no side input is a no-op with a note.
- A wind change updates the velocity background in the same substep.

## Phase 5.1: Nodes
- [ ] M885.P1.T1 — PyroBuoyancy and PyroWind
  - files: `Engine/Nodes/Pyro/PyroBuoyancy.{h,cpp,reg.inc}`, `PyroWind.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroForceNodes_Test.cpp` (new)
  - approach:
    - Subclass `PyroMicrosolverNode` and wrap the M883 steps. Knobs are read in `makeStep` at substep time. Labels are the readable script names.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: `PyroForceNodes_Test`:
    - PyroSource (density+temperature) → PyroSolver with Buoyancy: the centroid rises.
    - Adding Wind drifts it along +x.
    - A Buoyancy Lift keyed 0→2 within one frame changes the result versus a constant (sub-frame reads).
    - GPU matches CPU.
  - size: M
- [ ] M885.P1.T2 — PyroFieldForce
  - files: `PyroFieldForce.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroForceNodes_Test.cpp`
  - approach:
    - Geometry side input "Force Volumes" (VDB vector or vel.x/y/z), Mode Scaled/Absolute, Scale, and Density Field, per the round-1 external-force knobs. Conversion goes through the M882 cache.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - A static volume converts once per series.
    - Results equal round-1 force-volume output for the same inputs (recorded constants).
    - GPU matches CPU.
  - size: M
- [ ] M885.P1.T3 — PyroVortexConfine
  - files: `Engine/Geo/Pyro/PyroVortex.{h,cpp}`, `Engine/Gpu/Kernels/pyro_vortex.{slang,cmake}` (new), `PyroVortexConfine.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroForceNodes_Test.cpp`
  - approach:
    - Compute vorticity w on the staggered lattice at voxel centres, then N = ∇|w|/|∇|w||, then f = ε·h·(N×w) scattered to faces. Two kernels, flushed between them.
    - Add a control field and remap, and Export Guide Field (|w|).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - On a decaying vortex ring, enstrophy after 24 frames is higher with confinement than without.
    - Amount 0 is bit-identical to no node.
    - GPU matches CPU within 1e-5.
  - size: L

**Verification gate:** full ctest green including `PyroForceNodes_Test` (CPU and lavapipe); `Tests/gui/m885_pyro_forces.py` passes under Xvfb (PyroSource → PyroSolver ← Buoyancy → Wind; solve 24 frames; the bounds grow upward and drift +x; screenshot to the user).

---

# M886 - Pyro Dissipate And Diffuse Microsolvers

Size M. Deps: M884.

Adds the `PyroDissipate` and `PyroDiffuse` microsolvers.

## Scope
**In:**
- **PyroDissipate:**
  - A multi-row field list (Field, Rate, Control Field and remap). Defaults: `density` 0.1; `temperature` 0.5 (cooling).
  - Clamp Below and its threshold.
  - Cd/alpha toward a default colour, with Only Dissipate Alpha.
- **PyroDiffuse:** a field list (Field, Rate in world units² per second; default `temperature` 0), Tolerance and Max Iterations.
- Round-1 Density, Temperature and Color knobs per the map.

**Out:**
- Cd sharpening (M889).

**Edge cases:**
- An empty list: no-op.
- A vector field named: per component.
- A missing field: a no-op note, never created.

## Phase 6.1: Nodes
- [ ] M886.P1.T1 — PyroDissipate
  - files: `Engine/Nodes/Pyro/PyroDissipate.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroFieldNodes_Test.cpp` (new)
  - approach:
    - Wrap the M883 dissipate step. Labels are the readable script names.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Density decays as exp(-rate·t).
    - Temperature cools below the source value away from the source.
    - The control field masks the effect.
    - GPU matches CPU.
  - size: M
- [ ] M886.P1.T2 — PyroDiffuse
  - files: `PyroDiffuse.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroFieldNodes_Test.cpp`
  - approach:
    - Wrap the M883 diffuse step.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: total temperature is conserved within tolerance while the peak drops; GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroFieldNodes_Test` (CPU and lavapipe); `Tests/gui/m886_pyro_fire.py` passes under Xvfb (PyroSource flame+temperature → PyroSolver ← Buoyancy → Dissipate, 36 frames: flame present, density rising from combustion, temperature cooling above the flame; screenshot to the user).

---

# M887 - Pyro Shaping Microsolvers

Size L. Deps: M884.

Adds the `PyroDisturb`, `PyroTurbulence` and `PyroShred` microsolvers, each with Export Guide Field. These replace the round-1 Shape page and Shape Guides (`PyroSolver.cpp:1846-2030`).

## Scope
**In:**
- Every Shape-page control per node, including Shape Advanced (`:1952`) where it applies to that force.
- Control fields and threshold fields.
- Export Guide Field (design call 13).
- Docs.

**Out:**
- Drawing guides (M891).
- Vortex confinement (M885).

**Edge cases:**
- On the GPU path the guide is read back with the frame output only, never per substep.
- Base Block Size is clamped to the voxel size, with the round-1 note (`PyroShape.h:135`).
- Two nodes of one type with the same seed give identical noise. The doc says to change the seed.

## Phase 7.1: Nodes
- [ ] M887.P1.T1 — PyroDisturb and PyroTurbulence
  - files: `Engine/Nodes/Pyro/PyroDisturb.{h,cpp,reg.inc}`, `PyroTurbulence.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroShapeNodes_Test.cpp` (new)
  - approach:
    - Wrap the M883 steps. Noise time is absolute (`PyroSolver.cpp:4627-4631`).
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Results with a seed are deterministic and equal the M883 step oracle.
    - The control field masks the effect.
    - GPU matches CPU.
  - size: M
- [ ] M887.P1.T2 — PyroShred and guide export
  - files: `PyroShred.{h,cpp,reg.inc}` (new), `PyroSolver.cpp` (append guide fields to the output in `exportOutput` `:3204`), docs, `Tests/Native/PyroShapeNodes_Test.cpp`
  - approach:
    - The solver collects `guideFields()` from the frame's steps and exports them after Export Fields.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - With the toggle on, the output holds `<scriptName>_guide`. With it off, there is no guide and the solve hash differs.
    - Shred equals its oracle.
    - GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroShapeNodes_Test`; `Tests/gui/m887_pyro_shape.py` passes under Xvfb (Disturb with Export Guide Field → output into VolumeVisualize once M891 has landed, else the viewer's VDB display); screenshot to the user.

---

# M888 - Volume Blur And Sharpen

Size M. Deps: none.

Adds general `VolumeBlur` and `VolumeSharpen` geometry nodes for any VDB, built on sparse-tile filter kernels that M889 reuses inside the solver.

## Scope
**In:**
- `Engine/Geo/Sparse/SparseTileFilter.{h,cpp}` and `Engine/Gpu/Kernels/sparse_filter.{slang,cmake}`: separable box/gaussian blur, and unsharp sharpen with a threshold.
- Two VDB-group nodes with Group (grid-name pattern), Radius, Radius Units (Voxels/World), Iterations and a mask input.

**Out:**
- Solver-side sharpening (M889).

**Edge cases:**
- Level sets: blur is refused with a message. Use VDBSmoothSDF.
- Vector grids: filtered per component.
- An empty grid: passes through.

## Phase 8.1: Filters and nodes
- [ ] M888.P1.T1 — Sparse filter kernels
  - files: `Engine/Geo/Sparse/SparseTileFilter.{h,cpp}`, `Engine/Gpu/Kernels/sparse_filter.{slang,cmake}` (new), `Tests/Native/SparseTileFilter_Test.cpp` (new)
  - approach:
    - Blur over tiles using the 27-neighbour table (`SparseTileFieldGpu.h:122`). Sharpen is v + amount·(v − blur(v)), gated by the threshold.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - A delta blurs to the expected kernel weights.
    - A constant is unchanged by sharpen.
    - Results across a tile seam equal a dense reference.
    - GPU matches CPU.
  - size: M
- [ ] M888.P1.T2 — VolumeBlur and VolumeSharpen nodes
  - files: `Engine/Nodes/Geometry/VolumeBlur.{h,cpp,reg.inc}`, `VolumeSharpen.{h,cpp,reg.inc}` (new), docs, `Tests/Native/VolumeFilterNodes_Test.cpp` (new)
  - approach:
    - The pipeline is VDB → tiles (`SparseTileVDB`) → filter → VDB, keeping name, class and transform. Labels are the readable script names.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: VDB metadata is kept; values match the kernel test; a level set is refused with the message.
  - size: M

**Verification gate:** full ctest green including `SparseTileFilter_Test` and `VolumeFilterNodes_Test`.

---

# M889 - Pyro Sharpen And Speed Limit Microsolvers

Size M. Deps: M884, M888.

Adds two microsolvers:
- `PyroSharpen`: Fields default `density vel`, plus Cd with its own threshold. It fixes the missing density/velocity sharpening (diagnosis §5).
- `PyroSpeedLimit`: new.

## Scope
**In:**
- Sharpen: Fields, Amount (rate per second), Radius, Threshold and Control Field. It takes over round-1 Cd sharpening (`PyroFields.h` `sharpening`, `sharpenRadius`, `sharpenThreshold`).
- Speed Limit: Max Speed, Mode (Clamp / Soft) and Control Field.

**Out:**
- Viscosity, which stays in PyroSolver (design call 11).

**Edge cases:**
- Sharpening `vel` runs per face component on the staggered lattice.
- Threshold 0 sharpens everywhere.
- Speed limit on faces: limits the face component by the interpolated centre speed, so it is never above the limit after the step.

## Phase 9.1: Nodes
- [ ] M889.P1.T1 — PyroSharpen
  - files: `Engine/Geo/Pyro/PyroSharpen.{h,cpp}` (new, using `SparseTileFilter`), `Engine/Nodes/Pyro/PyroSharpen.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroLimitNodes_Test.cpp` (new)
  - approach:
    - Per substep: v += rate·dt·(v − blur(v)). The GPU path uses M888 kernels with `flush()` between the blur and the apply.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Density edge contrast after 12 frames is higher than without.
    - The `vel` path runs on faces.
    - Cd equals round-1 `pyroFilterColor` sharpening.
    - GPU matches CPU.
  - size: M
- [ ] M889.P1.T2 — PyroSpeedLimit
  - files: `Engine/Geo/Pyro/PyroLimit.{h,cpp}`, `Engine/Gpu/Kernels/pyro_limit.{slang,cmake}` (new), `PyroSpeedLimit.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroLimitNodes_Test.cpp`
  - approach:
    - A pointwise clamp or soft limit.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: the maximum centre speed is ≤ the limit after the step; with the limit above the maximum, the result is bit-identical; GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroLimitNodes_Test` on CPU and lavapipe.

---

# M890 - Pyro Field Wrangle

Size L. Deps: M884.

`PyroFieldWrangle` runs a kernel-language snippet once per active voxel each substep, on the solver's resident fields. It reuses the geometry kernel language front end that `VolumeWrangle` uses (`Engine/Nodes/Geometry/VolumeWrangle.h:40-43`). The existing GPU codegen targets point attributes only (`Engine/Geo/GeoKernelBinding.cpp:1892`, `GeoKernelGpuRunner.cpp:368`), so the field target is new.

## Scope
**In:**
- Snippet, Group (field pattern) and Writable (field pattern), as VolumeWrangle.
- User ch() parameters.
- Bindings: `@density`, `@temperature`, `@Cd`, and `@vel` read and written at the voxel centre (interpolated from faces, scattered back as a delta). `@P`, `@ix/@iy/@iz`, `@Time` and `@TimeInc` = substep dt.
- A second geometry input readable by `volumesample(1, …)`.
- **CPU:** a `KernelRunContext` over `SparseTileField` tiles, multithreaded per tile.
- **GPU:** a new `KernelGpuTarget` for sparse fields. Pointwise bindings are columns. Field buffers are gathered into the column buffer and scattered back, so the codegen in `Engine/Kernel/KernelGpuCodegen.h:56-124` stays unchanged. Compiles happen in the background, as `ParticleWrangle::gpuFormReady` does (`ParticleWrangle.h:104-108`).
- Export Guide Field is not offered (the snippet can write any field).

**Out:**
- Neighbour reads of the resident fields on the GPU. `volumesample(0, …)` makes `cpuOnlyReason` non-empty, and that frame solves on the CPU with a note naming the node.
- Field creation of new vector types beyond scalar/vec3.

**Edge cases:**
- A compile error: a node error with the line, and the frame fails.
- A write to a non-writable field: a compile error.
- A snippet that writes nothing: a no-op step.
- A new field written: ensured as a resident field (scalar 0 or vec3 0) and advected only if it is listed in the Advection fields.
- Runaway loops: the GPU jump budget (`kKernelGpuJumpBudget`) fails the frame with a message.

**Assumptions:**
- Gather/scatter costs about two pointwise passes per substep, which is acceptable next to the pressure solve.

## Phase 10.1: CPU
- [ ] M890.P1.T1 — Sparse-field kernel binding (CPU)
  - files: `Engine/Geo/Pyro/PyroFieldKernel.{h,cpp}` (new; mirrors `Engine/Geo/GeoVolumeKernelBinding.{h,cpp}`), `Tests/Native/PyroFieldKernel_Test.cpp` (new)
  - approach:
    - Lay out bindings from the resident field names. Run `kernelRun` per active voxel, with the tile-parallel path in a `KernelRunWorker` per thread.
    - `volumesample(0, …)` reads resident fields trilinearly across tile neighbours. `volumesample(1, …)` reads the side input from the M882 cache.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - `@density *= 0.5` halves density.
    - `@vel += set(0,1,0)*@TimeInc` equals the add-velocity test step.
    - A neighbour read across a tile seam equals a dense reference.
    - A write to a non-writable field is a compile error.
  - size: L
- [ ] M890.P1.T2 — PyroFieldWrangle node
  - files: `Engine/Nodes/Pyro/PyroFieldWrangle.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroFieldWrangle_Test.cpp` (new)
  - approach:
    - A microsolver with a snippet knob (the same editor as VolumeWrangle), Group, Writable, user parameters and side input 1. `makeStep` compiles (cached per layout key) and snapshots ch() values at substep time.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - In a solve, `@density *= 0.99` equals PyroDissipate at the matching rate within 1e-5.
    - A snippet edit changes the solve hash.
    - A compile error shows on the node and the solver names it.
  - size: M

## Phase 10.2: GPU
- [ ] M890.P2.T1 — Sparse-field GPU target
  - files: `Engine/Geo/Pyro/PyroFieldKernelGpu.{h,cpp}` (new), `Engine/Gpu/Kernels/pyro_field_columns.{slang,cmake}` (new; gather/scatter), `Tests/Native/PyroFieldKernel_Test.cpp`
  - approach:
    - Implement a `KernelGpuTarget` with pointwise bindings as columns, `@Time`/ch() as uniforms, and `volumesample(0,…)` unsupported (CPU reason).
    - Record gather → generated kernel → scatter, then wire `gpuRuns` and `gpuReady` into the step.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - The `@density`, `@vel` and ch() cases match the CPU within 1e-5 on lavapipe.
    - A `volumesample(0,…)` snippet reports the CPU reason naming `volumesample`.
    - A runaway loop fails with the budget message.
  - size: L

**Verification gate:** full ctest green including `PyroFieldKernel_Test` and `PyroFieldWrangle_Test` on CPU and lavapipe; `Tests/gui/m890_pyro_wrangle.py` passes under Xvfb (a wrangle adding swirl to vel visibly bends a rising plume; screenshot to the user).

---

# M891 - Volume Visualize

Size M. Deps: none.

Adds a general `VolumeVisualize` node in the VDB group that draws a slice plane, points, vectors or bounds for any VDB grid. The code is generalised from round-1 `PyroGuides.cpp` into new engine code; it never edits `PyroGuides.*`, which M884 deletes.

## Scope
**In:**
- `Engine/Geo/VolumeGuides.{h,cpp}`.
- A node with Group (grid pattern), Mode (Plane/Points/Vectors/Bounds), Plane Axis/Offset, Range, Color Ramp and Guides Only, output as display geometry.

**Out:**
- Producing solver debug fields (M887).

**Edge cases:**
- Level sets: the plane shows the SDF sign.
- Vector grids in Plane mode: magnitude.
- Several grids: one guide per matching grid, offset and labelled.
- An empty grid: nothing drawn, no error.

## Phase 11.1: Engine and node
- [ ] M891.P1.T1 — VolumeGuides engine
  - files: `Engine/Geo/VolumeGuides.{h,cpp}` (new, generalised from `Engine/Nodes/Pyro/PyroGuides.cpp`), `Tests/Native/VolumeGuides_Test.cpp` (new)
  - approach:
    - Take `GeoVDBGridBaseConstPtr` and settings, with no solver types.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: each mode gives the expected primitive and point counts for a known 16³ grid.
  - size: M
- [ ] M891.P1.T2 — VolumeVisualize node
  - files: `Engine/Nodes/Geometry/VolumeVisualize.{h,cpp,reg.inc}` (new), docs, `Tests/gui/m891_volume_visualize.py` (new)
  - approach: Pass the input through and add guide geometry; Guides Only drops the input. Labels are the readable script names.
  - verify: under Xvfb, a VDBRead fixture's slice, vectors and bounds show in the viewer. Screenshots go to the user.
  - size: M

**Verification gate:** full ctest green including `VolumeGuides_Test`; `Tests/gui/m891_volume_visualize.py` passes under Xvfb; screenshots approved.

---

# M892 - Volume Activate, Vector And Precision Ops

Size M. Deps: M884.

Covers what remains of PyroPostProcess (`Engine/Geo/Pyro/PyroPost.h:52-90`) with general nodes, then deletes it. It depends on M884 because the solver's Post-Process page used `PyroPost` until then.

## Scope
**In:**
- `VDBActivate`: activate by bounds or reference grid, cull below a threshold, prune.
- `VDBVectorMerge` and `VDBVectorSplit`.
- A half-float option in VDBConvert precision (`VDBConvert.cpp:273-276`).
- Deleting `PyroPostProcess.*`, `PyroPost.*` and `PyroPost_Test`.

**Out:**
- Resample (VDBResample exists), min/max (VDBAnalysis), flame into density (VolumeWrangle), same-name combine (VDBCombine), and add wind (VolumeWrangle).

**Edge cases:**
- Merge with mismatched transforms: resample to the first grid's transform.
- Half precision on a level set: allowed.

## Phase 12.1: Nodes
- [ ] M892.P1.T1 — VDBActivate
  - files: `Engine/Nodes/Geometry/VDBActivate.{h,cpp,reg.inc}` (new), docs, `Tests/Native/VDBActivate_Test.cpp` (new)
  - approach:
    - Use OpenVDB `tools::activate`, `deactivate` and `pruneInactive`.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: the culled voxel count matches expectations; bounds mode clips; prune reduces the leaf count.
  - size: M
- [ ] M892.P1.T2 — VDBVectorMerge and VDBVectorSplit
  - files: new node files, docs, `Tests/Native/VDBVector_Test.cpp` (new)
  - approach:
    - Convert `<name>.x/y/z` ↔ `<name>`, with a name-pattern knob.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: a split → merge round trip is exact.
  - size: M
- [ ] M892.P1.T3 — Half precision and PyroPostProcess removal
  - files: `Engine/Nodes/Geometry/VDBConvert.cpp`, `Engine/Nodes/Pyro/PyroPostProcess.{h,cpp,reg.inc}` (delete), `Engine/Geo/Pyro/PyroPost.{h,cpp}` (delete), `Tests/Native/PyroPost_Test.cpp` (delete), the VDBConvert test, CMake
  - approach:
    - Add a "16" option that writes half storage through the existing VDB file path.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: a written .vdb reports half; the build has no PyroPost references.
  - size: M

**Verification gate:** full ctest green including `VDBActivate_Test`, `VDBVector_Test` and the VDBConvert test.

---

# M893 - Volume Look In USDVolumeMaterial

Size L. Deps: M884.

Moves PyroBakeVolume's look into `USDVolumeMaterial`, with blackbody in each renderer's shader. It also fixes the viewer default shading, then deletes PyroBakeVolume. It depends on M884 because the solver's Look page used `PyroBake` until then.

## Scope
**In:**
- **Viewer fix** in `Engine/Nodes/Scene/StormVolumeDefaultMaterial.cpp:555-571`:
  - Emission names become `emission`, `flame`, `flames`, `fire`; `temperature` and `heat` never glow by default.
  - The density fallback never picks `flame` (`:526-549`).
- **USDVolumeMaterial gains:**
  - Emission Mode: Grid / Ramp / Blackbody.
  - Blackbody: Temperature Field, Kelvin range (Min/Max), Intensity, and Normalize.
  - A second emission (Field, colour or ramp, Strength).
  - A scatter emission grid binding.
- Authored per renderer:
  - Cycles: the `blackbody` node (`Engine/Nodes/Scene/docs/shaders/cycles/cycles_blackbody.md`).
  - Storm: a Planck function ported into the volume glslfx.
  - MoonRay: `OpenVdbMap` → a ramp tabulating Planck → `BaseVolume.emission_color`, if the spike passes (Q1).
- Deleting `PyroBakeVolume.*`, `Engine/Geo/Pyro/PyroBake.*`, `PyroBake_Test` and `Tests/gui/m547_pyro_look.py`.

**Out:**
- Proxy split / Max Vis Resolution: dropped; VDBResample covers it.
- Generating the scatter grid (M895 toolsets use VolumeBlur).

**Edge cases:**
- Blackbody with no temperature grid bound: no emission and a node warning.
- A MoonRay render with a Blackbody material when the spike fails: per the Q1 answer.
- A temperature grid normalized 0–1 (as the solver writes it): the Kelvin range maps 0 → Min and 1 → Max.

**Assumptions:**
- MoonRay's `OpenVdbMap` can read a grid of the bound volume, including volumes served from memory (m802), and `BaseVolume.emission_color` accepts a map binding. The manifest lists both nodes (`Engine/Nodes/Scene/Shaders/manifest/moonray.json`); M893.P1.T1 proves it.

## Phase 13.1: Spike and viewer
- [ ] M893.P1.T1 — MoonRay blackbody route spike
  - files: `.local/tmp/f35/moonray-blackbody-spike.md` (report only), scratch USD under `build/`
  - approach: Author by hand a MoonRay volume material that drives emission_color from OpenVdbMap(temperature) through a RampMap, on a file VDB and on a served volume. Render one frame each.
  - verify: the report shows both renders, plus a yes/no for file and served volumes. On "no", the PM raises Q1's fallback with the user before M893.P2.T2.
  - size: M
- [ ] M893.P1.T2 — Viewer default emission
  - files: `Engine/Nodes/Scene/StormVolumeDefaultMaterial.cpp`, `Tests/Native/StormVolumeDefaultMaterial_Test.cpp`
  - approach:
    - Edit the name list and the density fallback.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: a density+temperature volume has no emission; a volume with `flame` emits from `flame`; a flame-only volume does not use `flame` as density.
  - size: M

## Phase 13.2: Material
- [ ] M893.P2.T1 — Blackbody in Cycles and Storm
  - files: `Engine/Nodes/Scene/USDVolumeMaterial.{h,cpp}`, the Storm volume glslfx, `Tests/Native/USDVolumeMaterial_Test.cpp`
  - approach:
    - Add Emission Mode and the Blackbody knobs (labels are the readable script names). Port the Planck colour from `PyroBake.h` (`kPyroBakeReferenceKelvin`) into the glslfx, and author the Cycles `blackbody` → emission colour graph.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - The authored USD has the expected shader graph per mode and renderer.
    - A Storm render of a temperature ramp increases monotonically in luminance and shifts red → white.
  - size: L
- [ ] M893.P2.T2 — Blackbody in MoonRay
  - files: `USDVolumeMaterial.cpp` (MoonRay authoring), `Tests/Native/USDVolumeMaterial_Test.cpp`
  - approach:
    - Author the spike's route, with the Planck ramp tabulated at the Kelvin range. On Q1's fallback, implement the chosen option instead.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: the authored MoonRay graph matches the expectation; a MoonRay render of the ramp fixture is monotonic (GPU host or CI leg that has MoonRay).
  - size: M
- [ ] M893.P2.T3 — Second emission, scatter emission and bake deletion
  - files: `USDVolumeMaterial.cpp`, `Engine/Nodes/Pyro/PyroBakeVolume.*` (delete), `Engine/Geo/Pyro/PyroBake.*` (delete), `Tests/Native/PyroBake_Test.cpp` (delete), `Tests/gui/m547_pyro_look.py` (delete), `Tests/gui/m893_volume_look.py` (new), CMake
  - approach: Add a second emission and a scatter emission as extra grid bindings with colour and strength, then delete the bake.
  - verify: under Xvfb, the GUI script renders fire with blackbody and scatter in Storm. Renders go to the user. The build has no PyroBake references.
  - size: M

**Verification gate:** full ctest green including `StormVolumeDefaultMaterial_Test` and `USDVolumeMaterial_Test`; `Tests/gui/m893_volume_look.py` passes under Xvfb; renders approved; spike report attached to the PR.

---

# M894 - Pyro Checkpoint Feedback

Size M. Deps: M884.

Makes checkpoint writes and resumes visible on PyroSolver (diagnosis §6).

## Scope
**In:**
- A read-only Checkpoint Status line on the Checkpoints group: "Last written: frame N → <path>; K on disk (frames a, b, …)".
- A Show Checkpoints button that lists files with frame, size and match/stale.
- A resume info note via `postMessage` (`PyroSolver.cpp:3763`): "Resumed from checkpoint frame N (<path>); solving N+1…F".
- A resume-frame marker on the timeline cache line.

**Out:** none.

**Edge cases:**
- Folder missing: "none on disk".
- Only stale files: listed as stale, never resumed.
- Trail pruning updates the count.
- Status and button knobs stay out of the solve hash.

## Phase 14.1: Feedback
- [ ] M894.P1.T1 — Status line and list
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}` (Checkpoints group `:574-646`, the write path `:4787-4801`), `Engine/Geo/Pyro/PyroCheckpoint.{h,cpp}`, `Tests/Native/PyroCheckpoint_Test.cpp`
  - approach:
    - Update the status from the write path on the main thread through the existing message plumbing. Scan the folder with `pyroFindCheckpoint`'s parser.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - After solving to 20 with interval 5, the status names frame 20 and the count equals the trail.
    - After a microsolver edit, everything is listed stale.
    - The solve hash is unchanged by the status knob.
  - size: M
- [ ] M894.P1.T2 — Resume note and cache-line marker
  - files: `PyroSolver.cpp` (`:4462-4486`), `Gui/TimeLineGui.cpp`, `Tests/gui/m894_pyro_checkpoints.py` (new)
  - approach: Post the note and expose the resume frame through `GeoSolverCache` for the cache line.
  - verify: under Xvfb, the script clears the cache, requests a later frame, reads the note text and screenshots the marker. Screenshots go to the user.
  - size: M

**Verification gate:** full ctest green including `PyroCheckpoint_Test`; `Tests/gui/m894_pyro_checkpoints.py` passes under Xvfb; screenshots approved.

---

# M895 - Pyro Toolsets

Size L. Deps: M881, M885, M886, M887, M889, M893.

Adds toolbar toolsets in the Pyro group that build networks (PyPlug toolsets: `Engine/Plugin.h:334`, `Gui/Resources/PyPlugs/SplitAndJoin.py`). Each builds source → solver (with its microsolver chain) → GeoFileCache → GeoToUSD → USDVolumeMaterial. None creates a light, camera or render stage.

## Scope
**In:**
- **Smoke:** a GeoPrimitive sphere → PyroSource (density + temperature) → PyroSolver. Forces: PyroBuoyancy → PyroDissipate (density 0.1, temperature 0.5) → PyroDisturb (light). Material: density only, no emission. It rises.
- **Fire:**
  - Source: flame + temperature.
  - Combustion: Emit Density From Flame on (Max, scale 0.5).
  - Forces: Buoyancy → Dissipate (temperature 0.3–0.6) → Turbulence.
  - Material: Blackbody from temperature, with a second emission from flame.
- **Explosion:**
  - Source Activation keyed on for 2–3 frames.
  - Flame Expansion Rate about 5–10.
  - Source temperature about 2–3, with a short Flame Lifespan.
  - Density Add, scale > 1.
  - Forces: Buoyancy → Dissipate (cooling about 0.5) → Disturb → Shred → Sharpen (density, vel).
  - Material: Blackbody, plus scatter from a VolumeBlur of the emission.
- **Colour Smoke:** Smoke plus a Cd source and Diffuse (Cd).
- **Collision:** VDBFromPolygons into the selected PyroSolver's Collision input.
- **Cache:** inserts GeoFileCache after the selected PyroSolver.
- Each toolset has an icon. Values are starting points (diagnosis §1–§3).

**Out:**
- Tuning beyond plausibility, which happens in UAT.
- Lights, cameras and render stages.

**Edge cases:**
- A node is selected: Smoke/Fire/Explosion/Colour Smoke use it as the emitter geometry.
- Run twice: names are unique.
- One undo removes the whole network.
- Collision or Cache with no PyroSolver selected: a message and nothing created.

## Phase 15.1: Toolsets
- [ ] M895.P1.T1 — Smoke, Fire and Colour Smoke
  - files: `Gui/Resources/PyPlugs/PyroSmoke.py`, `PyroFire.py`, `PyroColorSmoke.py` (new), icons, resource registration, `Tests/gui/m895_pyro_toolsets.py` (new)
  - approach: Python toolsets using the node API with `getGrouping()` "Pyro". Connect microsolvers through input 2. The undo group wraps the build.
  - verify: under Xvfb, each builds the expected node types and links. Smoke's density centroid rises by frame 24. Fire has non-zero density and its Storm render emits only where flame or hot.
  - size: M
- [ ] M895.P1.T2 — Explosion, Collision and Cache
  - files: `Gui/Resources/PyPlugs/PyroExplosion.py`, `PyroCollision.py`, `PyroCache.py` (new), icons, `Tests/gui/m895_pyro_toolsets.py`
  - approach: Values from diagnosis §2; Collision and Cache act on the selected solver.
  - verify: in the same script:
    - Explosion's bounds grow faster than Fire's over frames 1–12.
    - Explosion's density is above Fire's at frame 24.
    - Temperature has cooled after the burst.
    - One undo clears each network.
  - size: M

**Verification gate:** `Tests/gui/m895_pyro_toolsets.py` passes under Xvfb; screenshots of each toolset at frame 24 approved by the user.

---

# M896 - Pyro Redesign Audit, Proof And UAT

Size M. Deps: M885, M886, M887, M889, M890, M891, M892, M893, M894, M895.

## Scope
**In:**
- A params→knob audit against the M882 knob map, the reference solver and the reference microsolver control lists used.
- An end-to-end headless/interactive equivalence check.
- A chain-overhead profile (informational, not a gate).
- A docs pass.
- A fresh rewrite of the UAT steps.

**Out:**
- New features found by the audit (new members via /cat-plan).

## Phase 16.1: Audit and proof
- [ ] M896.P1.T1 — Control audit
  - files: all Pyro node sources (read), `.local/docs/houdini/nodes/dop/{pyrosolver_sparse,gasbuoyancy,gaswind,gasdissipate,gasdiffuse,gasdisturb,gasturbulence,gasshred,gasvortexconfinement,gaslimit,gasfieldwrangle,fieldforce}.md` (read), `.local/tmp/f35/redesign-audit.md` (PR body only, never committed)
  - approach: Mark each control present, missing, or dropped with a reason. Check that every label equals the readable script name.
  - verify: every knob-map row is resolved, and nothing is missing without a reason.
  - size: M
- [ ] M896.P1.T2 — End-to-end explosion check
  - files: `Tests/gui/m896_pyro_explosion.py` (new)
  - approach: Explosion toolset → GeoFileCache headless for 48 frames → GeoToUSD + USDVolumeMaterial Blackbody → Storm frame 24.
  - verify: the headless cache equals the interactive result hash for hash; renders go to the user.
  - size: M
- [ ] M896.P1.T3 — UAT steps rewrite
  - files: `build/appimages/Natron-f35-pyro.md`
  - approach: Rewrite fresh for the input-chain shape. Sections:
    - The toolbar and each toolset.
    - Microsolver reorder, bypass and PyroMerge reset the cache.
    - Sharpen visible on density.
    - A wrangle edit.
    - VolumeVisualize on a guide field.
    - Volume ops replacing post-process.
    - Material Blackbody and second emission per renderer.
    - The viewer shows no glow from temperature on smoke.
    - **Checkpoints, explicitly:**
      1. Enable with interval 5 and solve to 20.
      2. Read the status line (frame, path, count) and check the files on disk.
      3. Use Show Checkpoints.
      4. Purge the cache and request frame 22.
      5. Read the resume note and the cache-line marker.
      6. Edit a microsolver knob: the checkpoints are listed as stale and not resumed.
    - A "Round 2+" section.
  - verify: every round-1 defect in the 2026-12-18 decision has a step that would catch it.
  - size: M

**Verification gate:** full ctest green; `Tests/gui/m896_pyro_explosion.py` plus every n*_pyro/volume GUI script passes under Xvfb; the audit has no unexplained gaps; UAT doc reviewed.

---

## Open questions for the user

- **Q1. MoonRay blackbody fallback.** USDVolumeMaterial notes that MoonRay reads emission only from the grid bound as `field:emission` and cannot colour by a grid (`USDVolumeMaterial.cpp:332, 391-393`). The planned port is `OpenVdbMap` → Planck ramp → `emission_color`, and the M893 spike tests it. If the spike fails, for example for served in-memory volumes, which fallback?
  - (a) An in-tree MoonRay volume shader DSO built against `NATRON_MOONRAY_PREFIX`. Exact blackbody, but L-sized and a new build artefact.
  - (b) MoonRay uses a flat Emission Color times the flame grid, with a warning on the node. Cheap, but no colour gradient in MoonRay.
  - (c) An emission-colour grid authored for MoonRay only. Exact, but it brings back the baked grid the user rejected.
  - Recommendation: (a) if the spike fails only for served volumes; otherwise (b) now, with (a) filed.
