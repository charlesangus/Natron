# M673 - Connected IOR In Delegates

Deferred from the Codex review r1 on PR #417 (M650 - Delegate Preview Surface Refraction): a
UsdPreviewSurface whose `ior` input is connected (for example primvar-driven) is still handled
wrongly by both pinned delegates. The Cycles fork decides whether to build its refracting graph from
the parameter's fallback value rather than the connected value, and hdMoonray skips IOR
relationships entirely. A connected `ior` of 1 can therefore keep the refractive path or the default
IOR instead of becoming plain transparency.

## Scope

**In:**
- Cycles fork: resolve a connected `ior` (primvar reader or other upstream node) when choosing between the refracting and plain-transparency graphs, and feed the connected value to the shader.
- openmoonray/hdMoonray fork: translate a connected `ior` instead of skipping the relationship.
- Re-pin both forks in `tools/ci/local/Dockerfile` and add a connected-`ior` refraction test per delegate.

**Out:**
- MaterialX or native Cycles/MoonRay shading networks (none).
- Unconnected `ior` handling, already fixed by M650 - Delegate Preview Surface Refraction.

**Edge cases:**
- Connected `ior` that resolves to 1 with `opacity` < 1 → plain transparency, no refraction.
- Connected `ior` that varies per prim or per face (primvar) → each region refracts with its own value; when the delegate can only pick one graph per material, it builds the refracting graph whenever the connection exists and lets an IOR of 1 refract trivially.

## Phase 673.1: Fix and test

- [x] M673.P1.T1 — Connected-ior refraction tests for Cycles and MoonRay
  - files: `Tests/Scene/USDRenderPreviewRefraction_Test.cpp` (reuse `Tests/fixtures/scene-preview-refraction.usda`)
  - approach: add `renderIorFromPrimvar` modelled on `renderOpacityFromPrimvar` (~405-424): a constant `primvars:glassIor` through UsdPrimvarReader_float into `inputs:ior.connect`. Per delegate, `ConnectedIorRefracts` (1.5 → `expectRefracted`, ~217) and `ConnectedIorOfOneIsPlainTransparency` (1 → `expectSeenStraightThrough`, ~227). The bundled gtest has no GTEST_SKIP or expected-fail, so this lands in the same PR as T2.
  - verify: all four pass at the current pins (regression tests; see Decisions).
  - size: M
- [x] M673.P1.T2 — (not needed) Cycles: choose the refracting graph from a connected ior, and re-pin
  - files: Cycles fork (`.local/forks/cycles`) `src/hydra/material.cpp` (~586-605, callers ~730 and ~996) on new branch `natron/m673-connected-ior` off `9d7eccb94ea5`; `tools/ci/local/deps/pins-image.json` (cycles `version`/`url`/`asset`/`sha256`); `Engine/Nodes/Scene/Shaders/manifest/cycles.json` (`source.commit`)
  - approach: pass `IsConnected(nodeSchema, ior)` into `UpdateParameters`. When `ior` is connected, skip the fallback-value test and build the refracting graph (the ior already flows through `ShareInput`, ~366). The PM commits and pushes the fork branch and measures `sha256` with `mirror.py upload cycles`.
  - verify: T1 passes on Cycles in a remote gate (new dev-image tag); manifest drift is clean.
  - size: M
- [x] M673.P1.T3 — (not needed) (only if T1's MoonRay cases fail) MoonRay fix and re-pin
  - files: moonray/moonray `dso/material/UsdPreviewSurface` and/or hdMoonray `Material.cc`; super-repo bump; pins-image.json openmoonray `commit`/`submodule_commits`/`version`/`asset`/`sha256`; `manifest/moonray.json`
  - approach: `natron/m673-connected-ior` off ab7c4c7 (super-repo) / d9dd91a (moonray); merge, never force-push; keep the m496 line.
  - verify: T1's MoonRay cases pass on a remote gate.
  - size: M

**Verification gate:** M673.P1.T1's four connected-ior tests and all of M650 - Delegate Preview Surface Refraction's `USDRender{Cycles,MoonRay,Utility,Storm}PreviewRefraction*` tests pass on a remote release gate.
- 2026-12-29 (natron-executor-7, §5a freshness check by an opus consultant) — Pins now live in `tools/ci/local/deps/pins-image.json` plus the shader manifests, not the Dockerfile, and any pin edit means a new dev image. hdMoonray's IOR-relationship skip was removed by 9a53b43, an ancestor of the pinned 0c331e5, and MoonRay's UsdPreviewSurface reads a bindable `ior` per sample (`UsdPreviewSurface.json` ~92-97, `.cc` ~181), so MoonRay needs only regression tests and its fork work is the conditional T3. Cycles still picks its graph from the `ior` fallback (`material.cpp` ~586-602 at 9d7eccb94ea5) and gets the fix in T2: a connected `ior` always builds the refracting graph. Risk: on Cycles a connected ior of 1 then refracts trivially, and its transmission may still darken the shadow behind it (comment at ~600), so `expectSeenStraightThrough` may need a looser bound there.
- 2026-12-29 (natron-executor-7, from the implementer's source read) — No fork change: OpenUSD hands a connected input to Hydra as a connection only, with no value (`usdImaging/materialParamUtils.cpp` `_WalkGraph` ~276-338, `dataSourceMaterial.cpp` ~245-300). So at the current Cycles pin `params.Get(ior)` is empty, `ior` keeps its 1.5 default, `refracts` is true, and the primvar reader feeds the glass IOR through `ShareInput` — a connected ior already builds the refracting graph. MoonRay was fixed by 9a53b43. T2 and T3 are dropped; T1 lands as regression tests, with a looser Cycles bound on the ior-1 case if its transmission darkens the shadow.
- 2026-12-29 (natron-executor-7) — P1.T1 committed as ad18945ff7; no bound loosened. The Cycles connected ior-1 case builds the refracting graph with IOR 1, unlike the constant case, so the gate is its first real check.
