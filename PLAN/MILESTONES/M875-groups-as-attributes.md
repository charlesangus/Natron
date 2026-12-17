# M875 - Groups As Attributes

Groups are hard to see and hard to use for USD material assignment (user, 2026-12-09): the geometry spreadsheet shows no groups, wrangles reach them only through `inpointgroup`/`setprimgroup` calls, and while `GeoToUSD` already writes every primitive group as a `UsdGeomSubset` (`Subset Groups` defaults to `*`, `GeoToUSD.cpp` ~894-920, `GeoUsdConvert.cpp` ~3346-3362), `USDAssignMaterial` cannot bind a material to a subset, so users fall back to a wrangle that turns groups into a string attribute. This milestone makes groups behave like attributes wherever a user meets them, while their storage stays as separate bitsets (user, 2026-12-09): `group:<name>` columns in the spreadsheet, `@group_<name>` in wrangles and in group patterns, and material assignment on a group's subset.

## Scope

**In:**
- Spreadsheet: one 0/1 column per point, vertex and primitive group of the shown class.
- Wrangles: `@group_<name>` reads membership (0/1) and writes it (creating the group on first write) for the class the wrangle runs over.
- Group patterns: `@group_<name>=1` (and `!=`, `=0`) selects members, through the existing `@attr op value` terms.
- `USDAssignMaterial`: a `Prim Pattern` that matches a `GeomSubset` binds the material on the subset and marks the subset `familyName = materialBind`.
- Docs for the workflow: group in geometry, `GeoToUSD`, assign on the subset.

**Out:**
- Changing group storage into attributes (user chose the surface-only option, 2026-12-09).
- Edge groups in the spreadsheet and in wrangles.
- A per-group material control on `GeoToUSD` (not chosen, 2026-12-09).

**Edge cases:**
- A real attribute named `group_x` wins over the group `x` in wrangles and patterns, both read and write, so existing graphs keep working.
- A vertex wrangle reading `@group_x` sees the vertex group `x` if one exists, else the point group, else the primitive group, the same fallback order `findSource` uses for attributes (`GeoKernelBinding.cpp` ~726-755); a write goes to the run class.
- A subset that already carries a different `familyName`: assigning a material changes it to `materialBind` and posts a warning naming the old family.
- A pattern that matches both a mesh and its subsets binds each; the subset binding wins on its faces, as USD resolves it.

## Phase 875.1: Spreadsheet group columns

- [x] M875.P1.T1 — Add group columns to the geometry spreadsheet
  - files: `Engine/Geo/GeoSpreadsheet.h` (`Column::KindEnum` ~138-145), `Engine/Geo/GeoSpreadsheet.cpp` (columns built in the `GeoDetailSpreadsheetSource` constructor ~423-464, `readCells` ~583-605, `cellText` ~645-698, the switches ~590-602 and ~645-668), `Engine/GeoDetail.h` (`groupNames`, `findGroup` ~185-190), `Engine/Geo/GeoGroup.h`, `Tests/GeoSpreadsheet_Test.cpp`, `Tests/GeoSpreadsheetModel_Test.cpp`
  - approach: add `Column::eGroup` carrying the group name. After the attribute columns, add one column per `groupNames(cls)` for the shown class, titled `group:<name>`, in name order. Cells read `findGroup(cls, name)->contains(offset)` as 0 or 1. The columns are read-only like the intrinsic columns, sort and filter like int columns, and appear for the scene spreadsheet's native geometry source too if it shares this source.
  - verify: new cases build a detail with two primitive groups and a point group and check the primitive view's column titles, cell values and sort, and that the point view shows only the point group; the model test checks the cells display as integers.
  - size: M

## Phase 875.2: @group_ in wrangles and patterns

- [x] M875.P2.T1 — Bind `@group_<name>` to group membership in wrangles
  - files: `Engine/Geo/GeoKernelBinding.cpp` (`GeoKernelRun::findSource` ~726-755, `prepareSlot` ~757, the group functions `inpointgroup`/`setprimgroup` ~83-86 and ~177-182, `eSetGroup` edits ~1468), `Engine/Geo/GeoKernelBinding.h`, `Engine/Geo/GeoKernelTopology.h`/`.cpp` (`eSetGroup` ~52, ~235), `Engine/Geo/GeoKernelGpuRunner.cpp`, `Tests/GeoWrangle_Test.cpp`
  - approach: when a bound name starts with `group_`, no attribute of that name exists, and the rest names a group (by the fallback order in this milestone's Scope), bind it as a read of that group's membership (int 0/1); a write queues the same `eSetGroup` edit `setpointgroup`/`setprimgroup` queue, creating the group if absent. Reuse the code behind `inpointgroup` and `setprimgroup` rather than adding a second path. On the GPU runner, do what the existing group functions do there (run them on the GPU if they run there, otherwise fall back exactly as they do).
  - verify: new `GeoWrangle_Test` cases: a primitive wrangle with `i@out = @group_top;` matches the group; `@group_new = @P.y > 0;` in a point wrangle creates the group with the right members; an attribute named `group_top` wins over the group; a vertex wrangle reads a point group; CPU and GPU runs agree where the GPU runner is tested today.
  - size: L

- [x] M875.P2.T2 — Accept `@group_<name>` terms in group patterns
  - files: `Engine/Geo/GeoOpUtils.h`/`.cpp` (the group-pattern terms with `@attr op value` comparisons ~75, `geoSelectElements`), `Tests/GeoAttribOps_Test.cpp` or the test that covers `geoSelectElements` (find with `git grep -l geoSelectElements Tests/`)
  - approach: where an `@attr op value` term names `group_<name>`, no attribute of that name exists and a group of the class does, compare against the group's 0/1 membership. Support `=`, `==`, `!=` with 0 and 1; other operators compare the 0/1 value as an int.
  - verify: new cases select `@group_top=1`, `@group_top!=1`, `@group_top=0` on a detail with a primitive group and match the group, its complement and its complement; a real `group_top` attribute wins.
  - size: M

## Phase 875.3: Materials on group subsets

- [x] M875.P3.T1 — Let `USDAssignMaterial` bind a material to a `GeomSubset`
  - files: `Engine/Nodes/Scene/USDAssignMaterial.cpp` (knobs ~564-610, the binding code and prim-pattern traversal), `Tests/Scene/USDAssignMaterial_Test.cpp`; reference: `Engine/Geo/GeoUsdConvert.cpp` (`authorMaterials` materialBind subsets ~3917-3934)
  - approach: make the prim-pattern match include `GeomSubset` children of a mesh (check whether the traversal skips them today). For a matched subset, apply `UsdShadeMaterialBindingAPI` on the subset with the chosen material, purpose and strength, as the node does for prims, and set its `familyName` to `materialBind` (`UsdGeomSubset::GetFamilyNameAttr`), warning when it changes another family. Leave the mesh's family type as authored, else author it as `GeoToUSD`'s `authorMaterials` does for its materialBind subsets. Research `UsdShadeMaterialBindingAPI::CreateMaterialBindSubset`/`SetMaterialBindSubsetsFamilyType` in the pxr headers before writing it.
  - verify: new cases: a mesh from `GeoToUSD` with primitive groups `top` and `sides`, `USDAssignMaterial` with pattern `/geo/mesh/top` binds red and the subset's family is `materialBind`; `ComputeBoundMaterial` on the subset returns red; a Storm render (as the existing shader-render tests do through `Tests/Scene/ShaderRenderTestUtils.h`) shows red on the top faces and the mesh's material elsewhere; a subset with family `partition` gets the warning.
  - size: L

- [x] M875.P3.T2 — Document the group-to-material workflow
  - files: `Engine/Nodes/Geometry/docs/GeoToUSD.md`, the `USDAssignMaterial` doc page (find it beside the node), `Engine/Nodes/Geometry/docs/GeoWrangle.md`, the geometry spreadsheet's doc if one exists
  - approach: describe the `group:` spreadsheet columns, `@group_<name>` in wrangles and patterns, and the workflow: make primitive groups, export through `GeoToUSD` (Subset Groups), assign a material with a `USDAssignMaterial` pattern that names the subset. House doc style, no mention of other applications.
  - verify: the doc pages render in the help viewer and the doc registration test passes.
  - size: M

**Verification gate:** `GeoSpreadsheet*`, `GeoWrangle*`, the pattern tests and `USDAssignMaterial*` green on release and debug; an Xvfb screenshot of the spreadsheet showing group columns and of a viewer render with a material on a group subset shared with the user (`SendUserFile`, one file each); PR CI green.

## Decisions

- Implemented in a9c91bd347 on milestone/m875-groups-as-attributes (base feature/f52-geometry-groups-and-cleanup, fast-forwarded to main 992137e4b2).
- GPU runner: any `group_` name falls back to the CPU with the reason "group membership runs on the CPU", as the existing group functions do; a real attribute named `group_x` also forces the CPU.
- Patterns on vertices look through to point groups only, not primitive groups.
- `USDAssignMaterial` sets the mesh's materialBind family type to `nonOverlapping` when none is authored; projection placement does not apply to subsets.
- Gate 2 (run 50004385817) showed that binding matched subsets directly broke 13 `USDComponentMaterialTest`/`ComponentBuilderTest` cases: the node's default Stronger Than Descendants collection binding on the mesh then beat the subset's own binding. Fixed in 658d2bf734: matched subsets go through the same collection binding as before; M875 keeps setting the subset's `familyName` to `materialBind`, authoring `nonOverlapping` on the mesh when none is set, and warning when a subset leaves another family. The Scope edge case "a pattern matching both a mesh and its subsets binds each; the subset binding wins" is dropped in favour of the existing semantics: such a pattern binds one material to both through one collection. A pattern naming a subset path still binds that subset. The node's doc says so.

Shipped: PR #695 squash-merged into feature/f52-geometry-groups-and-cleanup as 6308b59a7e on 2026-12-17 (user OK on screenshots); main merged into the Feature branch as 1ab11ad06a.
