# M795 - Instance Primvars In Delegates

Per-instance shading variation, which Clarisse did by instance id or colour. Per-point attributes must reach the PointInstancer as instance primvars. Every bundled delegate (Storm, Cycles, MoonRay, Nucleon Utility) must then shade each instance from them, through UsdPreviewSurface primvar readers and the native shader networks. Where a delegate ignores them, our fork is patched (user, 2026-12-05). This milestone also checks that emissive prototypes light the scene when instanced.

Code (origin/main, 2026-12-05):
- `Engine/Nodes/Geometry/GeoUsdConvert.cpp`: PointInstancer authoring ~:2521-2538 (protoIndices, positions, orientations). Generic primvar planning ~:1864-1942, not confirmed to cover the instancer prim.
- Shading: `UsdPrimvarReader_*` authored by `USDPreviewSurface.cpp` (~:256). Native networks: F2 - Native Shader Networks (Cycles `attribute`, MoonRay primvar nodes from the manifest).
- Delegate builds: `tools/ci/local/build-cycles.sh`, `build-moonray.sh` (the forks they pin). Utility renderer sources are in-tree (E19).

## Scope

**In:**
- GeoToUSD Point Instancer mode writes every per-point attribute chosen by its attribute controls (M610 - GeoToUSD Attribute And Material Controls) as an instance-interpolation primvar on the instancer (`primvars:<name>`, `interpolation = instance`), with `id` and the variant index included.
- Each delegate reads instance primvars for:
  - UsdPreviewSurface `UsdPrimvarReader_float/float3` on the prototype material.
  - Native readers (Cycles `attribute`, MoonRay primvar map, Utility primvar node).
- Delegates that fail get fixed in our fork or in-tree, with the patch recorded in `## Decisions`.
- Emissive prototype check: a PointInstancer of emissive spheres lights a ground plane in Cycles, MoonRay and Utility. Where a delegate does not light from instanced emissive geometry, the gap is logged under `# Open questions` as a proposed follow-up rather than fixed here.
- A note in GeoToUSD's and USDPreviewSurface's docs on driving per-instance variation.

**Out:**
- Instance-id AOVs (already in `CyclesAovs`): no change.
- Geometry-light authoring: M782 - Geometry Light Node.

**Edge cases:**
- A primvar authored on both the instancer (instance) and the prototype (constant): the instance value wins, which is the USD rule. The test covers it.
- Nested instancers: the inner instance primvar wins.

**Assumptions:**
- Unconfirmed: Storm already handles instance primvars through `HdStInstancer`, so Storm needs no patch.

## Phase 795.1: Authoring and checks

- [ ] M795.P1.T1 — Instance primvars from GeoToUSD
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.cpp`, `Tests/GeoUsdConvert_Test.cpp` (or the GeoToUSD test)
  - approach: In the packed Point Instancer path, emit the selected point attributes as instance-interpolation primvars on the instancer, typed from the attribute (float, int, vector3 → color3f for `Cd`).
  - verify: gtest. CopyToPoints with `Cd` and a float `rand` → GeoToUSD Point Instancer: the instancer has `primvars:displayColor` (from Cd) and `primvars:rand`, with instance interpolation and the right counts.
  - size: M
- [ ] M795.P1.T2 — Delegate render goldens and fixes
  - files: `Tests/InstancePrimvarRender_Test.cpp` (new), `Tests/fixtures/instance_primvars/` (small references); the delegate forks only if they fail (paths from `tools/ci/local/build-cycles.sh` / `build-moonray.sh`); the Utility renderer's instancer code if it fails
  - approach: Render a 4×4 instancer of spheres whose preview material reads `displayColor` through `UsdPrimvarReader_float3`, plus a native-network variant, in each delegate. Compare against 128 px references. Patch any delegate that renders all spheres alike.
  - verify: In each of the four delegates the 16 spheres show 16 distinct colours matching the reference within tolerance.
  - size: L
- [ ] M795.P1.T3 — Emissive instanced prototypes
  - files: `Tests/InstancePrimvarRender_Test.cpp`, docs `Engine/Nodes/Geometry/docs/GeoToUSD.md`, `Engine/Nodes/Scene/docs/USDPreviewSurface.md`
  - approach: Render emissive sphere instances over a ground plane in Cycles, MoonRay and Utility, and measure ground illumination. Write the doc notes.
  - verify: Ground pixels near the instances are brighter than a no-instance control in each delegate. Any delegate that fails is listed in the PR body and logged under the board's `# Open questions` as a proposed follow-up.
  - size: M

**Verification gate:** CI green. Release gate green with `InstancePrimvarRender_Test` passing for all four delegates. Delegate patches are listed in `## Decisions`. A four-up screenshot is shared.

## Decisions
- 2026-12-05 — Delegates that ignore instance primvars are fixed in our forks, not just documented (user, grill).
