# M952 - Kernel Function Catalogue

One machine-readable catalogue of the kernel language: every builtin function (core, geometry, volume and parameter functions) with each overload's parameter names and types, its result, a summary, per-parameter descriptions and the contexts it is available in; plus keywords, types, builtin variables per context and the standard attributes. It is the single source that the reference docs (M953 - Kernel Language Reference), the editor's highlighting (M954 - Kernel Code Editor And Highlighting), completion (M955 - Kernel Autocompletion) and signature help (M956 - Kernel Signature Help And Hover Docs) read, so none of them can drift from the language. A coverage test ties the catalogue to the code: a builtin added to a binding without a catalogue entry fails ctest.

## Scope

**In:**
- `Engine/Kernel/KernelCatalogue.json`, bundled as a Qt resource the same way `kernel.json` is (`Engine/CMakeLists.txt` ~220, `PREFIX "/Kernel"`), and a loader `Engine/Kernel/KernelCatalogue.{h,cpp}` with a typed, read-only, lazily loaded singleton.
- Entries for every function today's parser and bindings accept: the core builtins dispatched in `KernelParser.cpp` (the `n == "…"` chain ~3285-3830, the `unaryMaths` map, `KernelCoreFunction` in `KernelTypes.h` ~290), `GeoKernelBinding::buildFunctionTable()` (`Engine/Geo/GeoKernelBinding.cpp` ~120, about 100 rows, `ch*` at ~196) and `GeoVolumeKernelBinding` (`Engine/Geo/GeoVolumeKernelBinding.cpp` ~142-157).
- Builtin variables per context (geometry: `GeoKernelBinding.cpp` ~1758; volume: `GeoVolumeKernelBinding.cpp` ~85-99), the standard attributes (`knownAttributeType`, `KernelParser.cpp` ~255) and the type keywords and reserved words (`typeKeyword` ~85, `isReservedWord` ~104).
- A name list of the parser's core builtins, declared next to their dispatch, so the coverage test can check the catalogue against it.

**Out:**
- Any rendering of the catalogue (docs, tooltips, popups): M953 - Kernel Language Reference onward.
- The image and pyro contexts: M484 - Image Kernel Binding And Wrangle and M890 - Pyro Field Wrangle add their own entries when they land; the coverage test makes them.
- The kernel graph's node library (`kernel.json`): it describes graph nodes, not language builtins.
- Changing any builtin's behaviour or signature.

**Edge cases:**
- Overloads that differ only in result type (`noise`, `rand`, `ident`, the binding readers): one catalogue overload per result type, with a note that the context picks the result type.
- Variadic functions (`printf`-style) and output parameters (`outputParam`): the schema carries `variadic` and per-parameter `output` flags matching `KernelFunctionSignature`/`KernelParameter`.
- Names in `isUnsupportedFunction` (~120 reserved names) are not catalogued unless some binding provides them.
- The particle context uses the geometry binding: it is a context alias in the catalogue, not a copy of the entries.

- Parameter names: signatures in the code carry only types, so the catalogue introduces names. They are our own descriptive names (`geometry`, `point`, `primitive`, `position`, `amount`), consistent across every function that takes the same kind of argument, not names borrowed from other applications.
- Depth: every overload gets a one-sentence summary, a named and described parameter list and its result; an `example` only where usage isn't obvious from the signature (topology changes, noise families, `ch*`, arrays, output parameters).
- Coverage is a hard gate: a builtin, builtin variable or context without a catalogue entry fails ctest, so later milestones that add builtins (M484 - Image Kernel Binding And Wrangle, M890 - Pyro Field Wrangle) write their entries in the same change.

## Decisions

- 2026-12-20 — Catalogue format is a bundled JSON file checked by a ctest coverage test (user, grill): readable and editable by anyone, readable by docs tooling, and drift is caught by the test rather than by refactoring the parser's if-chain into a table.
- 2026-12-20 — Summary and described parameters for every overload, examples only where useful (user, grill).
- 2026-12-20 — Parameter names are our own descriptive names, not borrowed conventions (user, grill).
- 2026-12-20 — A missing catalogue entry fails ctest, not a warning (user, grill).
- 2026-12-24 — `KernelParserTest.KernelDirectoryIncludesNoGeometryHeaders` scans only C++ sources (`.h/.hpp/.cpp/.cc/.inl`), since the catalogue JSON lives in `Engine/Kernel/` per Scope; accepted deviation from the test's previous scan-every-file form (review finding, PR #784).

## Phase 952.1: Schema, loader and coverage test

- [x] M952.P1.T1 — Catalogue schema, loader and resource
  - files: new `Engine/Kernel/KernelCatalogue.h`, `Engine/Kernel/KernelCatalogue.cpp`, `Engine/Kernel/KernelCatalogue.json`, `Engine/CMakeLists.txt` (resource next to `kernel.json`), `Engine/Engine.pro` if the TU list is mirrored there
  - approach: JSON object with `contexts` (id, label, aliases, builtin variables with type and description), `types`, `keywords` (each with a one-line description), `attributes` (name, type, description), and `functions` (name, contexts, category such as Geometry/Maths/Noise/String/Parameter/Volume, summary, `overloads` of {result, params [{name, type, output, description}], variadic, description?}, optional `example`). Loader parses it once with `QJsonDocument` into plain structs (`KernelCatalogueFunction`, `KernelCatalogueOverload`, …) and exposes lookups by name and by context: `functionsFor(contextId)`, `function(name)`, `variablesFor(contextId)`, `keywords()`, `types()`, `attributes()`. Types are written in kernel spelling (`float`, `vector`, `int[]`, …) and parsed into `KernelType`. Seed the JSON with three functions (`removepoint`, `clamp`, `volumesample`) so the loader has data; the full population is Phase 952.2.
  - verify: new `Tests/KernelCatalogue_Test.cpp` loads the resource, finds the three seeded functions with the right overload count, parameter names and parsed types, and `functionsFor("volume")` includes `volumesample` but not `removepoint`. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M

- [ ] M952.P1.T2 — Core builtin name list and coverage test
  - files: `Engine/Kernel/KernelParser.cpp`, `Engine/Kernel/KernelParser.h`, `Tests/KernelCatalogue_Test.cpp`
  - approach: declare a `kernelCoreFunctionNames()` list in the parser beside the dispatch, holding every name the core chain and `unaryMaths` accept; add a debug-only check is not enough (debug builds define NDEBUG), so the test does the checking. Coverage test cases, each listing every missing or mismatched name in its failure message: (a) every `GeoKernelBinding` function-table overload has a catalogue overload in context `geometry` with identical parameter types, output flags, result and variadic flag; (b) the same for `GeoVolumeKernelBinding` and context `volume`; (c) every name in `kernelCoreFunctionNames()` is catalogued for every context; (d) every catalogued function, for each context it lists, compiles in a generated one-line snippet calling its first overload with default-constructed arguments of the declared types (`kernelCompile` with that context's binding); (e) every builtin variable each binding reports is catalogued for that context. Until Phase 952.2 populates the JSON, cases (a)–(c) and (e) are expected to fail: register them in this task but gate them behind a `KERNEL_CATALOGUE_COMPLETE` compile definition the test CMake sets only from P2.T3 on, so this task's verify is self-contained.
  - verify: with the definition off, `ctest -R KernelCatalogue` passes (seed entries compile, case (d)); building the test once locally with `-DKERNEL_CATALOGUE_COMPLETE` prints the full list of uncatalogued names (record the count in the task's commit message).
  - size: M

## Phase 952.2: Populate the catalogue

- [x] M952.P2.T1 — Catalogue the core builtins, types and keywords
  - files: `Engine/Kernel/KernelCatalogue.json`
  - approach: one entry per core builtin (maths, vector and matrix, noise family including `onoise`/`anoise`/`curlnoise`, string, quaternion, `fit*`, `smooth`, `rand`), every type keyword and reserved word, written from the parser's implementation (read each branch for argument order, defaults and edge behaviour, e.g. `fit` with a zero-width source range, `normalize` of a zero vector). Follow the naming and depth rules in Scope (own descriptive parameter names, consistent across functions). Summaries are one sentence; parameter descriptions say units and ranges where they matter. Add a short `example` where usage isn't obvious from the signature. Plain, readable English; never mention other applications.
  - verify: with `-DKERNEL_CATALOGUE_COMPLETE` built locally, coverage case (c) passes and case (d) passes for every core entry.
  - size: M

- [x] M952.P2.T2 — Catalogue the geometry, particle and parameter functions
  - files: `Engine/Kernel/KernelCatalogue.json`
  - approach: using the naming and depth rules in Scope, one entry per `GeoKernelBinding::buildFunctionTable()` row (topology: `addpoint`, `removepoint`, `addprim`, `addvertex`, `setpointattrib`, `point`, `prim`, `nearpoint(s)`, groups, `ch*` and `chramp`, …), written from `GeoKernelBinding.cpp`/`GeoKernelTopology.cpp`, including the deferred-topology behaviour (what a removal does to `@ptnum` within the same run) and the input-number parameter. Builtin variables (`ptnum`, `numpt`, `Frame`, `Time`, `TimeInc`, …) and the standard attributes (`P`, `N`, `v`, `Cd`, `uv`, `orient`, `id`, `name`, …) with types and meanings. The `particles` context is an alias of `geometry`.
  - verify: coverage cases (a) and (e) for geometry pass with `-DKERNEL_CATALOGUE_COMPLETE`; case (d) passes for every geometry entry.
  - size: M

- [x] M952.P2.T3 — Catalogue the volume functions and switch the coverage test on
  - files: `Engine/Kernel/KernelCatalogue.json`, `Tests/CMakeLists.txt` (or the test's CMake block), `Tests/KernelCatalogue_Test.cpp`
  - approach: entries for `volumesample`, `volumegradient`, `volumeindex`, `volumeres`, the volume `ch*` set and the volume builtin variables (`ix`, `iy`, `iz`, `resx/y/z`, `dPdx/y/z`, `center`, …) from `GeoVolumeKernelBinding.cpp`. Then set `KERNEL_CATALOGUE_COMPLETE` for the test target permanently and delete the gating `#ifdef`s, so every coverage case runs in CI.
  - verify: `ctest -R KernelCatalogue` passes with every case active; temporarily commenting out one catalogue entry makes case (a), (b) or (c) fail naming it (checked locally, not committed).
  - size: M

**Verification gate:**
- A remote `build.sh fast --tests` gate passes, including `ctest -R 'KernelCatalogue|KernelParser|GeoKernel|GeoWrangle|VolumeWrangle|ParticleWrangle'`.
- No builtin behaviour changed: `KernelParser`, `GeoKernelRunner`, `GeoWrangle` and `VolumeWrangle` tests pass unmodified.
