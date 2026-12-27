# M1107 - GeoMerge Mixed Attribute Classes

Keep normals, colours and UVs when `GeoMerge` combines geometry that stores them on different classes. Asked for by the user on 2026-12-26, as a follow-on from M1104 - USDToGeo Mixed Interpolation.

Reproduced that day on the F46 - UV Editor AppImage (1282069738) with two Tantive IV meshes read by separate `USDToGeo` nodes, one with faceVarying normals and one with uniform. Each exports right on its own. Merged, the first mesh comes out with 1853 zero normals out of 1853, and the node shows no warning. The merged detail has `N` on vertices and on primitives, each zero on the other input's elements, and the export takes the primitive one.

Repro, local only, from the repo root: `TIV_ASSET=$PWD/.local/tmp/tiv-repro/full.usdc TIV_DRAW=4 TIV_ROUTE=usd .local/tmp/tools/gui-local.sh .local/tmp/tiv-repro Tests/gui/tiv_merge.py <AppImage>`, then `.local/tmp/usdinspect/venv/bin/python -I .local/tmp/tiv-repro/n.py $PWD/.local/tmp/tiv-repro/build/gui-local/tiv_merge` counts the zero normals.

## Scope

**In:**
- One class for each shading attribute across all the inputs of a merge: the finest any input uses.
- Shading attributes are numeric ones whose type is normal, colour or texture coordinate, and `N`, `Cd` and `uv` whatever their type says.
- Everything that calls `GeoMerge::merge()`: `GeoMerge`, `GeoForEachEnd`, `GeoTrail` and `GeoBoolean`.

**Out:**
- Other attributes (`id`, `pscale`, `v`, custom ones): they keep their classes as today. Nodes downstream look for them on a given class, so moving them would break graphs.
- The bridge's own records (`path`, `name`, `usdsourcepath`, `usdxform` and the rest): these sit on points for points prims and on primitives for meshes, and must stay there.
- An attribute an input doesn't have at all: it still takes its default there.

**Edge cases:**
- All inputs agree: today's result, with the first input's pages still shared.
- Vertex anywhere, or points in one input and primitives in another: everything goes on vertices.
- Detail in one input, elements in another: the detail value is spread over that input's elements.
- One input already has the name on several classes: its finest is used, and the coarser ones are dropped from the result.
- An input with points no primitive uses, such as a point cloud: its values stay on points, since it has no vertices to move them to. The other inputs still go to the finest class. Export then reads the right one per prim, through M1104.P1.T3's order.
- Types differ as well as classes: widened as today, after the move.
- Only one input connected: passed through untouched.

**Assumptions:**
- No node relies on `N` staying on points after a merge with vertex normals. M1107.P1.T1 checks the callers and the geometry tests.

## Phase 1107.1: The merge

- [x] M1107.P1.T1 — Put shading attributes on one class while merging
  - files: `Engine/Nodes/Geometry/GeoMerge.{h,cpp}` (`merge` ~cpp:622-726, the union loop ~641-666, `appendInputs` ~482, `AttributeCopy` ~255, `ClassUnion` ~87; the node description in the header), `Tests/GeoMerge_Test.cpp`
  - approach:
    - After the unions are built, find each shading attribute whose class differs between inputs and choose its class by the rules in Edge cases.
    - For each input that holds it on another class, make a copy of the detail with the attribute moved, expanding values the way M1104.P1.T1 does (share that code, in `Engine/Geo/GeoOpUtils`, rather than writing it twice). Then merge the adjusted details through the existing path, so threading, page sharing and widening stay as they are.
    - Do nothing extra when no class differs: this is the hot path for For-Each loops.
    - Check `cancelled` between inputs, and keep the result the same at every thread count.
    - Say in the node description that normals, colours and UVs go to the finest class.
  - verify: gtests for each edge case in Scope, checking every value of both inputs; `ParallelMergeEqualsSerialMerge` extended to mixed classes; a cancelled mixed merge returns nothing; all existing `GeoMerge`, `GeoForEach`, `GeoTrail` and `GeoBoolean` tests pass unchanged.
  - size: L

- [x] M1107.P1.T2 — Check the merge through export and in the viewer
  - files: `Tests/Scene/GeoComponentRoundTrip_Test.cpp` (beside `MergingTwoReadsUnionsTheirReadPrims` ~1084), new `Tests/gui/m1107_merge_normals.py`
  - approach: the gtest reads a faceVarying and a uniform mesh with two `USDToGeo` nodes, merges them and sends them back through `GeoToUSD` over the source scene. Unedited, it authors nothing. In Create Prims mode, both meshes have their own normals. The GUI script does the same with two cubes and shows the `GeoMerge` directly, then the `GeoToUSD`, checking that both cubes are lit.
  - verify: both fail with the merge fix reverted and pass with it; the GUI script passes locally through `gui-local.sh` before the gate.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui Tests/gui/m1107_merge_normals.py` is green. Then the repro above, on the gate's AppImage, reports zero normals on neither mesh.

- [ ] M1107.P1.T3 — Keep differing detail values of shading attributes
  - size: M
  - files: `Engine/Nodes/Geometry/GeoMerge.cpp`, `Engine/Geo/GeoOpUtils.{h,cpp}`, `Tests/GeoMerge_Test.cpp`, `Tests/gui/m1107_merge_normals.py`
  - approach: when inputs hold the same shading attribute (N, Cd, uv) on the detail with different values, spread each input's detail value onto its own primitives before the union (reusing `geoSpreadAttribute`); equal values stay on the detail.
  - verify: gtests — two inputs with different detail Cd merge to per-primitive Cd matching each input; equal detail values stay on the detail and share pages; a mix of detail on one input and primitive on another follows the existing finest-class rule. GUI script: two cubes with constant displayColor keep their own colours after GeoMerge and GeoToUSD.

## Decisions
- 2026-12-26 — In the Feature (user): testing and fixing `GeoMerge` ships with F68 - Geometry USD Bridge Fixes.
- 2026-12-26 — Started stacked on M1104's branch before it merged (user: work in parallel, accept some rebasing); M1106 and M1107 both edit GeoMerge.cpp.
- 2026-12-26 — Implementation (uncompiled): points no primitive uses keep their own point normals; a point-cloud detail value with a primitive target sends everything to vertex; only numeric N/Cd/uv move; inputs adjusted one at a time with cancel checks. Round-trip tests sit at the end of GeoComponentRoundTrip_Test.cpp, after the M1104 fixture they use.
- 2026-12-26 — Gated together with the other F68 members on a combined f68-integration branch (user: save runner time); each member still merges into the Feature branch by its own PR.
- 2026-12-27 — **Differing detail values (user):** two inputs whose shading attribute sits on the detail with different values keep both: each spreads onto its own primitives (P1.T3). Found by the gate-3 fixer: two separately read meshes with constant displayColor came out the first one's colour.
