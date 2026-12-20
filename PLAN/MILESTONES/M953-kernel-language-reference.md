# M953 - Kernel Language Reference

Full user documentation of the kernel language, shown in the in-app Help of every node that runs kernel code. A hand-written language guide covers the syntax and concepts; the function, variable and attribute reference is generated at runtime from the catalogue built in M952 - Kernel Function Catalogue, filtered to the node's context, so the docs list exactly what that node accepts and stay current as builtins are added. Today the only reference is a hand-kept section of `Engine/Nodes/Geometry/docs/GeoWrangle.md`, duplicated in part in `VolumeWrangle.md` and `ParticleWrangle.md`.

## Scope

**In:**
- A language guide `Engine/Kernel/docs/KernelLanguage.md`, bundled as a resource: snippets and run-over classes, types and arrays, literals, operators and precedence, swizzles, implicit conversions, control flow, user functions (by-reference parameters, no recursion), `@` attributes (prefixes `f@ i@ v@ p@ s@ u@ 2@ 3@ 4@ d@`, `[]` arrays, `@opinput1_`), reading parameters with `ch*`, deferred topology changes, contexts and what differs between them, GPU execution and its single-precision caveat, compile and run errors, and worked examples per context. Source material: the grammar comment in `Engine/Kernel/KernelParser.h` (~30-70), the existing GeoWrangle/VolumeWrangle/ParticleWrangle docs, the lexer (`KernelLexer.cpp` ~142-173) and the tests.
- A renderer `KernelCatalogue::renderReference(contextId)` producing Markdown: functions grouped by category with each overload's signature, parameter table and example; builtin variables; standard attributes.
- Each kernel-code node's Help page = its own short node doc + the guide + the generated reference for its context, assembled in `Node::makeDocumentation` (`Engine/NodeDocumentation.cpp` ~139, bundled-docs branch ~215).
- Trimming the duplicated language sections from `GeoWrangle.md`, `VolumeWrangle.md` and `ParticleWrangle.md`, keeping their node-specific parts.
- The kernel graph's Code node (`KernelCodeNode`, `Engine/Nodes/Network/Kernel/KernelStructureNodes.cpp` ~213) gets the guide and the reference for its graph's context.

**Out:**
- The published docs site page: M389 - Node Reference Export exports the wrangle Help pages (which now carry the reference) with every other node; a standalone site page is its task M389.P1.T4.
- Rendering in the code editor (tooltips, popups): M956 - Kernel Signature Help And Hover Docs.
- Image and pyro contexts: their milestones (M484 - Image Kernel Binding And Wrangle, M890 - Pyro Field Wrangle) register their nodes for the same Help assembly.

**Edge cases:**
- A function available in several contexts appears in each context's reference; the volume context's reference omits geometry topology functions.
- Markdown in catalogue descriptions (inline code) renders through the same path as the node docs (no raw HTML).
- The guide refers to node names in prose; it never names other applications.

**Assumptions:**
- `Node::makeDocumentation` can append resource Markdown after the bundled node doc without changing how other nodes' Help renders (it already appends `:/Docs/Nodes/<PluginID>.md`).

## Phase 953.1: Guide and generated reference

- [ ] M953.P1.T1 — Write the kernel language guide
  - files: new `Engine/Kernel/docs/KernelLanguage.md`, `Engine/CMakeLists.txt` (bundle as `:/Docs/Kernel/KernelLanguage.md`)
  - approach: the sections listed under Scope In, each with short runnable examples. Every example must compile: list them in a fenced-code convention (```` ```kernel geometry ````, ```` ```kernel volume ````) that P2.T2's test extracts. Plain, readable prose in the style of the existing node docs; no comparisons with other applications.
  - verify: the file is in the resource (`ctest -R KernelCatalogue` gains a case that opens `:/Docs/Kernel/KernelLanguage.md` and finds every `##` section heading listed in Scope In).
  - size: M

- [ ] M953.P1.T2 — Render the catalogue as a per-context reference
  - files: `Engine/Kernel/KernelCatalogue.h`, `Engine/Kernel/KernelCatalogue.cpp`, `Tests/KernelCatalogue_Test.cpp`
  - approach: `std::string renderReference(const std::string& contextId)` writing `## Functions` with a `###` per category, each function's overloads as `` `vector removepoint(int geohandle, int point_number)` ``-style signature lines (result, name, typed and named parameters, `&` on outputs, `...` on variadic), a parameter table, the description and the example; then `## Builtin variables` and `## Attributes` tables. Deterministic order (category order fixed in the catalogue, then name).
  - verify: gtest renders `geometry` and checks `removepoint`'s signature line and parameter table text exactly, and that `volume` output has `volumesample` and lacks `removepoint`.
  - size: M

## Phase 953.2: Help pages

- [ ] M953.P2.T1 — Assemble kernel nodes' Help from guide and reference
  - files: `Engine/NodeDocumentation.cpp`, `Engine/Nodes/Geometry/docs/GeoWrangle.md`, `Engine/Nodes/Geometry/docs/VolumeWrangle.md`, `Engine/Nodes/Particles/docs/ParticleWrangle.md`, the effect classes of GeoWrangle, VolumeWrangle, ParticleWrangle and KernelCodeNode
  - approach: add a virtual on the effect (`EffectInstance::kernelLanguageContext()` returning an empty string by default) that the four nodes override (`geometry`, `volume`, `particles`, and for KernelCodeNode its graph's target). In `makeDocumentation`, after the node's own doc, when the context is non-empty append the guide resource and `renderReference(context)`. Remove the language sections now covered by the guide from the three wrangle docs, keeping Inputs, Parameters and node-specific notes and adding one line pointing at the reference below.
  - verify: gtest (in `Tests/KernelCatalogue_Test.cpp` or a new `Tests/KernelHelp_Test.cpp`) creates each of the four nodes in a test app and checks `makeDocumentation(false)` contains the node doc's first heading, the guide's `## Types` heading and a context-specific function (`removepoint` for GeoWrangle, `volumesample` for VolumeWrangle). `NatronRenderer --export-docs` on a fast build still exits 0.
  - size: M

- [ ] M953.P2.T2 — Compile every documented example
  - files: `Tests/KernelCatalogue_Test.cpp`
  - approach: extract every ```` ```kernel <context> ```` block from the guide resource and every catalogue `example`, and `kernelCompile` each with that context's binding (a geometry binding over a small detail carrying `P`, `N`, `Cd`, `id`, a volume binding over a small grid). Failure lists the block's first line and the compile error.
  - verify: `ctest -R KernelCatalogue` passes; breaking one example locally fails naming it.
  - size: M

- [ ] M953.P2.T3 — Help page screenshots for review
  - files: new `Tests/gui/m953_kernel_help.py`
  - approach: open GeoWrangle's and VolumeWrangle's Help pages in the app under Xvfb and capture each (one file per screenshot, shared with the user for sign-off), scrolled to the guide and to the function reference.
  - verify: script passes in a remote `--gui` gate run; screenshots sent to the user.
  - size: M

**Verification gate:**
- A remote `build.sh fast --tests --gui Tests/gui/m953_kernel_help.py` gate passes, including `ctest -R 'KernelCatalogue|KernelHelp|GeoWrangle|VolumeWrangle|ParticleWrangle'`.
- The user approves the Help page screenshots.
