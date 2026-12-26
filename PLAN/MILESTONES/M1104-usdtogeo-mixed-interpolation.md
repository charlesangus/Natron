# M1104 - USDToGeo Mixed Interpolation

Read normals and other primvars correctly when the meshes in a scene store them in different ways. This is why "the normals are all broken" after `USDToGeo` on Tantive IV (user, 2026-12-26).

41 of its 57 meshes have faceVarying normals, 11 uniform and 5 vertex. Read together, the detail ends up with `N` on vertices, primitives and points at once, each holding zeros wherever another class had the data. `GeoUsdConvert` tries the primitive class first, so the zeros win. Measured with `USDToGeo` → `GeoToUSD` in Create Prims mode on `.local/tmp/tiv-repro/full.usdc`: 46 of 57 meshes come out with all-zero normals, and the ship draws black. The file's own normals are fine.

The fix gives each attribute one class for the whole read, the finest any prim needs, and puts it back as it was on export.

## Scope

**In:**
- One class per attribute name in an unpacked `USDToGeo` read: normals, every imported primvar, widths and imported custom attributes.
- An unedited round trip still writes nothing, so a uniform normal read as a vertex attribute goes back as uniform.
- A sensible winner when a detail still has one name on several classes.

**Out:**
- `GeoMerge` of details that hold `N` on different classes: M1107 - GeoMerge Mixed Attribute Classes.
- Packed reads: each packed prim keeps its own USD data.
- Boolean primvars, which are read as groups.

**Edge cases:**
- All prims agree: the class is the one used today, and nothing changes.
- Any prim uses faceVarying, or some use vertex and others uniform: the attribute goes on vertices. Point and primitive values are copied to the corners, which loses nothing.
- Constant on some prims, varying on others: the constants join the varying class, whatever Promote Constants says.
- Constant everywhere: Promote Constants decides, as today.
- `Points` prims have no vertices, so theirs stay on points. A mesh read with them must not take the points' zeros: see M1104.P1.T3.
- Curves: per-corner and per-point both go back as `vertex`.
- Same name with different types on two prims: skipped with a warning, as today.
- An attribute whose interpolation differs between frames: the class may differ by frame, as today.

**Assumptions:**
- Scanning the prims' primvar metadata before reading costs little next to reading their values. Promote Constants already does a heavier scan.

## Phase 1104.1: Reading and writing

- [x] M1104.P1.T1 — Pick one class per attribute before reading
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}` (`GeoUsdReadOptions` ~h:950; `classFor` ~cpp:7196, `constantFor` ~7156, `readConstant` ~7175, normals ~7267, widths ~7328, custom attributes ~7249), `Engine/Nodes/Geometry/USDToGeo.cpp` (the shared-constants scan ~1408, the read loop ~1425), `Tests/Scene/USDToGeoControls_Test.cpp`
  - approach:
    - Add a helper beside `geoUsdReadConstants()` that returns, for one prim, each attribute name with the class it would be read to, without reading values. Honour the same import patterns and renames (`st` → `uv`, normals → `N`, widths → `pscale`).
    - In `USDToGeo`, combine the answers over all prims by the rules in Edge cases into a name → class map, and pass it in `GeoUsdReadOptions`. Only names whose classes disagree go in the map.
    - In `geoUsdReadPrim()`, when the map moves a value to vertices, expand it first: primitive values by face, point values through the vertex's point, constants to every corner. Then the existing `readValue()` writes it. Keep the expansion in `Engine/Geo/GeoOpUtils`, as M1107 - GeoMerge Mixed Attribute Classes uses it too.
    - `USDToGeo`'s hash needs nothing new, as the map follows from the input scene.
  - verify: gtests: two meshes with faceVarying and uniform normals read to vertex `N` only, every value right, none zero; vertex plus uniform gives vertices; constant plus faceVarying gives vertices; a `Points` prim keeps point `N`; prims that agree give the same detail as before; `st` and `displayColor` behave like normals.
  - size: L

- [x] M1104.P1.T2 — Put attributes back at the interpolation they had
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}` (`GeoUsdInputPrim` ~h:215, `geoUsdCaptureInputScene` ~cpp:7497, the constant collapse ~3266-3276), `Tests/Scene/GeoComponentRoundTrip_Test.cpp`
  - approach: capture each input value's interpolation, not just whether it is constant. When the detail's class is finer than the input's and every element of the coarser class holds one value, plan the property at the input's interpolation, as the existing collapse to constant does. If an edit made the values differ, write the finer interpolation. Compare with the same tolerance the unchanged-value check uses.
  - verify: gtests: an unedited round trip of a scene with mixed normals and mixed `st` authors nothing on any mesh; changing one corner's `N` on the uniform mesh writes faceVarying normals on that mesh only; changing `N` evenly across a face writes uniform normals.
  - size: M

- [x] M1104.P1.T3 — Prefer the finest class when a name is on several
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.cpp` (`classes` ~2944-2976 and the `used.insert` warning ~3281), `Engine/Nodes/Geometry/docs/GeoToUSD.md`, `Tests/Scene/GeoUsdConvert_Test.cpp`
  - approach: for meshes and curves, try vertex, then point, then primitive, then detail, instead of the reverse. The first to claim a USD property still wins, and the rest still warn. This is the order viewers of this kind of geometry normally use. Check every reader of `classes` for a dependence on the old order, such as the property order in written files, and update only expectations that change for this reason.
  - verify: gtests: a mesh with vertex and primitive `N` exports the vertex one with a warning naming `N`; a read of a mesh and a `Points` prim, both with normals, exports both right; existing `GeoUsdConvert`, `GeoSceneIndexParity` and `GeoToUSD*` tests pass.
  - size: M

- [x] M1104.P1.T4 — Document the class rule and check it in the viewer
  - files: `Engine/Nodes/Geometry/docs/USDToGeo.md`, new `Tests/gui/m1104_mixed_normals.py`
  - approach: add a short docs section on which class an attribute lands on when prims differ. The GUI script writes a USD file with three cubes whose normals are faceVarying, uniform and vertex. It shows the USDRead (`initialDraw` 4), then the USDToGeo, then a GeoToUSD in Create Prims mode, and checks that each cube is lit and none is black.
  - verify: the GUI script fails on main and passes on the branch, locally through `gui-local.sh` first.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui Tests/gui/m1104_mixed_normals.py` is green. Then `.local/tmp/tiv-repro/Tests/gui/tiv_full.py` on the gate's AppImage with `full.usdc` (`TIV_PATTERN=/root TIV_ROUTE=over TIV_DRAW=4`) draws the ship lit, and `cmp2.py` reports no mesh with zero normals.

## Decisions
- 2026-12-26 — Implementation (24cc98df17, uncompiled): a mesh or curve whose class would be primitive reads to vertices when a Points prim holds the same name, so the points prim's zeros cannot hide its values; a curve read beside Points now gets constants on vertices even under Promote Constants Primitive (test updated); a primitive-class dict claims a customData key before a detail one.
- 2026-12-26 — Gated together with the other F68 members on a combined f68-integration branch (user: save runner time); each member still merges into the Feature branch by its own PR.
