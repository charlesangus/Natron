# M483 - Particle Kernel Graph Node

`ParticleKernelGraph` is the graph twin of `ParticleWrangle` (M406's PopWrangle, renamed). It subclasses `GeoKernelGraph` the way `ParticleWrangle` subclasses `GeoWrangle`: runs over points only, sits in the Particles menu, compiles against `GeoKernelBinding` on points (the binding M406 left unchanged), and its Context, Input and Output nodes list the particle attributes. Like ParticleWrangle it is a `ParticleGpuForm`, so the solver keeps the particles resident on the GPU across it (M409 - Particle GPU Path).

Acceptance sketch:
- A ParticleKernelGraph adding curl noise to `force` matches the equivalent ParticleWrangle snippet bit for bit inside a particle solver, on the CPU and on the GPU.
- ParticleKernelGraph runs inside the particle solver wherever ParticleWrangle can, on the GPU wherever ParticleWrangle's snippet would.

## Scope

**In:**
- The `ParticleKernelGraph` node, particle globals and the particle-specific nodes the binding offers.
- Context nodes (Context, Input, Output, Read From Input) built per kernel context, so each graph's Tab menu lists only its own.
- A GPU form shared with ParticleWrangle.
- A GPU form for `curlnoise()` (user, 2026-12-19), which also moves ParticleWrangle's curl-noise snippets onto the GPU.

**Out:**
- New kernel operators: M482 - Geometry VOP Node owns the library.
- Particle-specific function nodes: the binding has none (ParticleWrangle uses `GeoKernelBinding` unchanged).
- Image and channel contexts: M485 - Image VOP Node, M488 - Channel Operators And Channel VOP.

**Edge cases:**
- Run Over: hidden and always points, as in ParticleWrangle (`runsOverPointsOnly`). Group still applies.
- An empty network passes the particles through, and on the GPU it records nothing (the same as a blank snippet). A new graph is empty (user, 2026-12-19).
- The particle Output writing `dead`: allowed, and removed by `GeoParticles::removeDead` as for ParticleWrangle's `i@dead = 1`.
- Read Attribute's default-if-missing on the GPU path: generated against the resident particles' attributes (`ParticleGpuState::source()`). If that source differs from the one `gpuFormReady` compiled, the form fails and the block runs on the CPU for that frame, with the usual info message.
- Input 1 connected: `gpuReadsSideInputs` is true and the Second geometry is uploaded each substep, as in ParticleWrangle.
- A ParticleKernelGraph outside a solver: cooks once per frame with `@TimeInc` = 1/fps, as GeoKernelGraph does.

**Assumptions:**
- Not yet checked: `generateKernelCode` is safe to call from the solve thread, as `getExtraContextReads` already does.

## Phase 483.1: Particle context

- [x] M483.P1.T1 — Context nodes built per kernel context
  - files: Engine/Nodes/Network/Kernel/KernelContext.{h,cpp}, Engine/Nodes/Network/Kernel/KernelContextNodes.{h,cpp}, Engine/Nodes/Network/NetworkBuilder.{h,cpp}, Engine/AppManager.cpp, Tests/Network/KernelContextNodes_Test.cpp
  - approach: `registerKernelContextPlugins` is `call_once` over a single context (KernelContextNodes.cpp:517-535), so Context, Input and Output get the geometry ports for good. Add `KernelContext::getId()` ("geo", "particle"). Register the context-shaped layouts once per context: geometry keeps `kernel_Context`/`kernel_GraphInput`/`kernel_Output`/`kernel_ReadFromInput`, and other contexts use `kernel_<id>_<Name>` IDs with the same labels. Read Attribute and Write Attribute stay shared. `NetworkBuilder::hostsPlugin` (NetworkBuilder.cpp:88) refuses a context-bound plug-in whose context differs from `findKernelContext` of the builder, looking through nested Groups; grep every caller that filters plug-ins for a builder (Tab menu, toolbar mode) and make sure all go through it. `populateNewGraph` and codegen pick IDs through the context. Labels stay plain (user decision).
  - verify: gtest `KernelContextNodes*` with a test context registered alongside geometry: each builder's `hostsPlugin` and a Group nested inside it host only their own context's Context/Input/Output/Read From Input. The geometry suites `GeoKernelGraph*:KernelCodegen*:KernelGroup*` are unchanged and green.
  - size: L

- [x] M483.P1.T2 — `ParticleKernelContext` and the ParticleKernelGraph node on the CPU
  - files: Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}, Engine/Nodes/Particles/ParticleKernelGraph.{h,cpp} (new), Engine/AppManager.cpp, Gui/GuiApplicationManager.cpp, Tests/Native/ParticleKernelGraph_Test.cpp (new)
  - approach: Route the `GeoKernelContext::instance()` uses in GeoKernelGraph.cpp (308, 356, 440, 494, 503, 618, 636, 709) through `getKernelContext()`. Un-FINAL the id, label, description, grouping, `getKernelContext` and `populateNewGraph`. Add a virtual `runsOverPointsOnly()` that hides Run Over, mirroring GeoWrangle.h:149. `ParticleKernelContext` binds as geometry points (`createGeoBinding(eGeoAttribClassPoint)`). Builtins: ptnum, numpt, Frame, Time, TimeInc. Standard attributes use the `kGeoParticleAttr*` names (GeoParticles.h:39-48): P, v, force, id, age, life, mass, pscale, dead, Cd, Alpha. `ParticleKernelGraph : GeoKernelGraph` is labelled "Particle Kernel Graph", uses `PLUGIN_GROUP_PARTICLES`, reuses the `natron/particle-wrangle.svg` icon, is registered with `registerBuilderPlugin`, and is listed right after ParticleWrangle in `particleMenuOrdered` (GuiApplicationManager.cpp:1916-1926). A new graph is empty (Context and Output only). View Code works unchanged through the `dynamic_cast<GeoKernelGraph*>` (KnobGuiButton.cpp:259, KernelCodeDialog.cpp:239).
  - verify: gtest `ParticleKernelGraph*`: Run Over is hidden and the node runs over points whatever it holds. The Context node lists age/life/v/force/TimeInc. Inside a solver built like `ParticleSolverGpuGraphTest::sourceAndGravity` (ParticleSolverGpu_Test.cpp:2159), Input 0 P → Curl Noise → Add with Input 0 force → Output force matches a ParticleWrangle carrying `v@force += curlnoise(vector4(@P * f + o) + set(0,0,0,e), oct, lac, gain) * amp;` (the template at kernel.json:796) bit for bit over 24 frames on the CPU, and `@TimeInc` equals ParticleWrangle's. Fixtures are built in code.
  - size: L

## Phase 483.2: GPU path

- [x] M483.P2.T1 — Extract ParticleWrangle's resident GPU form into a shared helper
  - files: Engine/Nodes/Particles/ParticleKernelGpuForm.{h,cpp} (new), Engine/Nodes/Particles/ParticleWrangle.{h,cpp}
  - approach: A pure refactor. The compile threads, teardown waiter and abort-polled wait (ParticleWrangle.cpp:38-172), the `Resident` plan memo (:174, :218) and the bodies of `gpuResidentAttributes`/`gpuReadsSideInputs`/`gpuFormRuns`/`gpuFormReady`/`recordGpuForm` (:239-420) move into a helper. The helper takes a setup callback that returns (program, options, blank, compileError) and the Second input. ParticleWrangle's behaviour and `delayGpuCompileForTests` stay exactly as they are.
  - verify: `ParticleWrangle*:ParticleSolverGpu*` unchanged and green under lavapipe.
  - size: M

- [x] M483.P2.T2 — ParticleKernelGraph as a `ParticleGpuForm`
  - files: Engine/Nodes/Particles/ParticleKernelGraph.{h,cpp}, Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}, Tests/Native/ParticleSolverGpu_Test.cpp
  - approach: Add a `GeoKernelGraph::kernelSetup(time, view, attributeExists, …)` (codegen, parameters plus `nodeParameters`, `_cook.compile`, `fillRunOptions`) that both `renderGeometry` and the GPU form use. ParticleKernelGraph implements `ParticleGpuForm` through P2.T1's helper. `planBody` (ParticleSolverEnd.cpp:349) already picks it up through `dynamic_cast`. Codegen at record time uses `state.source()` attributes; `gpuFormRuns`/`gpuFormReady` use the cooked-attribute memo (`useCookedAttributes`, GeoKernelGraph.h:244). An inner node whose code has no GPU form produces the solver's "Ran on the CPU" note naming the graph.
  - verify: `ParticleSolverGpuGraphTest`: a graph adding a Noise node's output to force matches the CPU (`expectGpuSolveMatchesTheCpu`) and its GPU solved-frame count is > 0. A For Loop graph runs the block on the CPU with the message, as `AnUnsupportedWrangleRunsTheBlockOnTheCpu` (:2496) does. A graph reading Input 1 matches the CPU.
  - size: L

- [x] M483.P2.T3 — GPU form for `curlnoise()`
  - files: Engine/Nodes/Network/Kernel/KernelGpuCodegen.cpp (curlnoise falls through to "has no GPU form" at :853), the kernel GPU noise include under Engine/Gpu/Kernels/ that holds `fullnoise`'s GPU form, Tests/Native/ParticleSolverGpu_Test.cpp, the kernel GPU codegen tests
  - approach: Port the CPU `curlnoise()` (find its implementation behind the kernel function table) to the GPU form, built on the same GPU noise `fullnoise` uses, with the same argument overloads and the same finite-difference or analytic derivative the CPU uses, so results match within the noise parity tolerance the `fullnoise` GPU form is held to. Mirror existing kernel structure; avoid lavapipe pitfalls (no push-constant-bounded loops with variable-index array fills, no early returns inside inlined helpers).
  - verify: kernel GPU codegen test: `curlnoise` compiles for the GPU and matches the CPU over a grid of inputs (all overloads) within the `fullnoise` GPU tolerance. `ParticleSolverGpuGraphTest`: the P1.T2 curl-noise graph and the equivalent ParticleWrangle snippet both run on the GPU (solved-frame count > 0) and match the CPU within that tolerance.
  - size: L

## Phase 483.3: Proof

- [x] M483.P3.T1 — Docs, menu check and GUI workflow script
  - files: Engine/Nodes/Particles/docs/ParticleKernelGraph.md (new), Tests/gui/particle_kernel_graph_workflow.py (new), Tests/gui/m820_particle_menu.py
  - approach: Write fresh docs with a tolerance line like ParticleWrangle.md, and no other product named. Add `ParticleKernelGraph` after ParticleWrangle in `PARTICLES_ORDER` (m820_particle_menu.py:43-46). The GUI script reuses `shader_graph_util.py`: create a solver from the Particles menu, add ParticleKernelGraph in the body, dive in, check Tab lists the particle Context but not the geometry one, wire curl noise into force, play to frame 24 and check that P moves compared with the graph bypassed, then open View Code. Take 1920x1080 screenshots of the graph, the panel and View Code.
  - verify: `Tests/gui/particle_kernel_graph_workflow.py` and `Tests/gui/m820_particle_menu.py` pass under the remote `--gui` run.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --appimage --gui "Tests/gui/particle_kernel_graph_workflow.py Tests/gui/m820_particle_menu.py Tests/gui/geo_kernel_graph_workflow.py Tests/gui/kernel_group_ports.py"` is green, including `ParticleKernelGraph*:ParticleSolverGpu*:ParticleWrangle*:KernelContextNodes*:KernelCodegen*:KernelGroup*:GeoKernelGraph*`. A GUI bench A/B is recorded in Decisions if the diff touches `Gui/NodeGraph*`, `Gui/NodeGui*`, `Engine/Knob*` or `Engine/NodeGroup*`. Screenshots go to the user, then a UAT AppImage with a same-basename steps `.md` covering the acceptance sketch.

## Decisions

- 2026-12-14 — (user) Kernel graph containers are `<Context>KernelGraph`: `ParticleKernelGraph` (not PopVOP), `ImageKernelGraph`, `ChannelKernelGraph`. Inner nodes use plain names (Read Attribute, Write Attribute, Read From Input, Context, Code, Select, Group, If, For Loop, While Loop), so the particle globals appear as outputs of the Context node, not Global. Decided in M482 - Geometry VOP Node. The milestone title still says "VOP"; consider renaming it.
- 2026-12-19 — Elaborated after M482 and M406 merged (main 72d3367cd3). PopWrangle shipped as `ParticleWrangle : GeoWrangle, ParticleGpuForm` (ParticleWrangle.h:53-55); the Pop* nodes are now Particle*. The particle binding is `GeoKernelBinding` on points with no particle-specific functions, so no extra nodes. Particle globals are Context outputs taken from `kGeoParticleAttr*`.
- 2026-12-19 — The context nodes' ports are fixed at registration by one context (`registerKernelContextPlugins`, call_once, KernelContextNodes.cpp:517); input port sets come only from layouts (NetworkNode.h:286-304), so dynamic ports can't add particle Output inputs. P1.T1 registers per context instead; M485 and M488 reuse it.
- 2026-12-19 — ParticleKernelGraph subclasses GeoKernelGraph (the ParticleWrangle precedent): View Code for free (KnobGuiButton.cpp:259), one cook.
- 2026-12-19 — GPU path in: M409 is done and `planBody` accepts any `ParticleGpuForm` (ParticleSolverEnd.cpp:349).
- 2026-12-19 — **User answers (AskUserQuestion):** renamed to Particle Kernel Graph Node; per-context Context/Input/Output nodes; a new graph is empty; the GPU form of `curlnoise()` is done here (P2.T3) rather than in a separate stub. Planner default kept: reuse the ParticleWrangle icon.
- 2026-12-19 — "Empty" default read as the geometry graph's: Input 0, Input 1 and Output with no processing nodes. With no Input nodes the graph has no inputs and cannot sit in a solver chain (implementer, P1.T2).
- 2026-12-19 — Phase 483.1 done: 86c01417aa, 5fd2755ad4, 7072b0d0d4. Gate 3 (run 50576482666) 1509/1509 (USDRenderMoonRayDeepTest retry); gate 2 GUI m820/geo_kernel_graph_workflow/kernel_group_ports green. Emitters seed from the node's name (GeoParticleBirth.cpp ~187), so parity tests share one emitter and swap the body.
- 2026-12-20 — Phase 483.2 done: 20c0ea410f, 4ede013bc7. Gate 5 (run 50584061577) 1509/1509 (NatronUtilityGoldenTest.TexturedSubdivisionGpu retry). curlnoise() GPU form follows the CPU line for line (central difference 1/1024); held to the fullnoise tolerance 1e-5.
- 2026-12-20 — Phase 483.3 done: 864e2b12e2, 3832819794, a49f485a04. Gate 6 (run 50589593437) 1509/1509 (retries: NatronUtilityGoldenTest, USDRenderMoonRayDeepTest, NatronUtilityRasterPart4), m820 35/0, geo_kernel_graph_workflow 166/0, kernel_group_ports 49/0; particle_kernel_graph_workflow 75/0 on GUI re-gates 50595382043 and 50596057730. Screenshots sent to the user. Docs registered in NatronEngine_NODE_DOCS (the other Particles docs are not listed there).
- 2026-12-20 — Review round 1 (PR #737, Codex): 3 findings, all fixed in 7db970994a. Major: record regenerated code from the real attributes and silently compiled a new plan mid-record. Record now uses only a finished compile of the same program; otherwise it returns a new `eParticleGpuDeclined`, which the solver reports as the usual "Ran on the CPU" note **without** the refuse latch (a failure latch would keep every graph that reads a missing attribute on the CPU for good). Test `ParticleSolverGpuGraphTest.AGraphReadingAMissingAttributeWaitsForItsCompile`.
- 2026-12-20 — Gate 9 (run 50597054096, 7db970994a): 1509/1509 (NatronUtilityRasterPart4 retry), 4 GUI scripts green. UAT staged: build/appimages/Natron-m483-particle-kernel-graph-node.{AppImage,md}.
- 2026-12-21 — (user) UAT approved. Main merged in (84670f0bd4), PR #737 marked ready for its final PR CI.
- 2026-12-22 — Merged to main as a7513106c6 (PR #737) after PR CI run 50966287487.
