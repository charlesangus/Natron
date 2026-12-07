# M838 - Scene Index Option Compare

`GeoSceneIndex::update` decides whether a new convert is "the same source" as the one it serves with `sameOptions()` (`Engine/Nodes/Geometry/GeoSceneIndex.cpp` ~659, used at ~1531), and when it is, adopts the old convert's unchanged partitions (`adoptUnchangedPartitions`), whose signatures hash the detail only. `sameOptions()` compares just `rootPath`, `packedMode`, `defaultPointWidth` and `inputScene`, but `GeoUsdConvertOptions` (`Engine/Nodes/Geometry/GeoUsdConvert.h` ~276) has about 45 fields since F42 - Geometry USD Bridge Controls added the bridge controls. Harmless today, because the viewer passes only default-option converters, but a converter with any other option changed would be treated as unchanged and serve stale prims. Found while merging main (F42) into F41 - Native Geometry Scene Index. This milestone compares every option and tests that a changed option re-serves. Origin: inbox entry 2026-12-06T21:30:00Z. It starts after F41 lands, so it works on the Feature branch's code (`feature/f41-native-geometry-scene-index`).

## Scope

**In:**
- An equality over every `GeoUsdConvertOptions` field that changes what a convert authors, used by `sameOptions()`.
- A test that fails for each field changed alone, and a guard that fails the build when a field is added without being compared.

**Out:**
- Changing which converters the viewer builds.
- Serving a convert authored over an input scene: `update()` still refuses it (`GeoSceneIndex.cpp` ~1521), so `inputScene` stays compared by pointer.
- Option hashing for the partition signatures, which hash the detail only by design.

**Edge cases:**
- `aborted` (a `std::function` the building render owns, cleared once construction is done) cannot be compared and does not change what is authored: excluded, with a comment saying why.
- Vector fields (`pathAttributes`, `matrixTransforms`, `keptValues`) compare by contents, in order.
- `defaultPointWidth` is a double compared exactly: a different value is a different convert.
- Options that differ only in a field that does not change authored output (none known beyond `aborted` and `volumeDirectory`'s cache location) are still treated as different, which costs one rebuild and never serves stale data.

**Assumptions:**
- F41 - Native Geometry Scene Index has landed, or its branch carries `GeoSceneIndex`; M626 - Native Geometry Viewer Bench And Checks is its last member, so this milestone is ordered after M626.
- Unverified: `volumeDirectory` and `prototypeViewportLod` change authored values and so count as compared fields.

## Phase 838.1: Compare every option

- [ ] M838.P1.T1 — Compare every convert option in sameOptions
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.h` (`GeoUsdConvertOptions` ~276), `Engine/Nodes/Geometry/GeoUsdConvert.cpp`, `Engine/Nodes/Geometry/GeoSceneIndex.cpp` (`sameOptions` ~659)
  - approach: add `bool geoUsdConvertOptionsEqual(const GeoUsdConvertOptions&, const GeoUsdConvertOptions&)` in `GeoUsdConvert.cpp` comparing every field (SdfPath, enums, bools, doubles, strings, vectors; `inputScene` by pointer; `aborted` skipped with a one-line comment giving the reason) and call it from `sameOptions()`. Put a `static_assert(sizeof(GeoUsdConvertOptions) == <current size>)` beside it, with a comment that a new field must be added to the comparison and the size updated, so a field added later cannot be forgotten silently.
  - verify: syntax-check `GeoUsdConvert.cpp` and `GeoSceneIndex.cpp`; the comparison covers every member listed in the struct (checked by reading the struct against the function in review).
  - size: M

- [ ] M838.P1.T2 — A changed option re-serves
  - files: `Tests/Scene/GeoSceneIndex_Test.cpp` (next to `NewOptionsOverTheSameDetailDirtyWhatTheyChange`, ~801), `Tests/Scene/GeoSceneIndexFixtures.h` if a fixture detail is needed
  - approach: a table-driven test: for each option field, change that field alone on a detail whose output it affects (rotating `reversePolygons`, `translateUvToSt`, `polygonsAsSubdivision`, `kindAuthoring`, `topology`, `setMissingWidths`, `useXformCommonAPI`, `attributes`, and so on, picking a detail that makes the field matter), call `update()` with the changed convert, and assert the observer got dirty or added/removed entries and the served prim differs from before. A second case checks identical options still send nothing (`AnIdenticalDetailSendsNothing`'s sibling). For fields whose effect needs a heavier detail (VDB, instancing, input-scene dependent fields), a direct test of `geoUsdConvertOptionsEqual` that flips the field and expects false is enough. Use INSTANTIATE_TEST_CASE_P for the table; the bundled gtest is old, so no GTEST_SKIP.
  - verify: the new cases pass in the phase's batch build and fail when `sameOptions()` is temporarily reverted to the four-field comparison (local edit, not committed).
  - size: M

**Verification gate:** the new `GeoSceneIndex` cases and the existing `GeoSceneIndex*` and `GeoUsdConvert*` tests pass in one batch build (`build.sh fast --tests`); PR CI green.
