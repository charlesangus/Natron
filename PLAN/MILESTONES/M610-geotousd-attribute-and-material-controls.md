# M610 - GeoToUSD Attribute And Material Controls

The attribute, material and special-attribute side of the SOP Import port, assigned by M609 - GeoToUSD Path And Placement's control audit. That covers four groups:
- **Import data:** Author Time Samples (If Time Dependent / If Not Specifically Excluded / Never), Topology Attributes (Animated / Static / None), and attribute patterns for which attributes become USD properties, with `^` exclusion and the special tokens.
- **Materials:** binding from a `usdmaterialpath` attribute, plus material references from `usdmaterialreffile`/`usdmaterialrefprim`.
- **Special attributes:** `usdvisibility`, `usdpurpose`, `usdkind`, `usdactive`, `usdinherits`, `usdspecializes`, `usdprimtype`, `usdapischemas`, `usdinstancerpath` and `usdprototypespath`.
- **Prims from points:** a point carrying `usdprimtype` becomes a prim.

Today GeoToUSD exports every attribute except `path`, `name` and `usdSource` (`Engine/Nodes/Geometry/GeoUsdConvert.cpp` ~:1215) and authors no material bindings.

Ships on its own under E9 - USD And 3D.

## Scope

**In:**
- `authorTimeSamples` becomes a choice with the three modes; `topologyAttributes` (Animated / Static / None).
- `attributes` (pattern, default `*`), `indexedAttributes`, `booleanAttributes`, `assetPathAttributes`, `relationshipAttributes` and `setDefaultValueAttributes`, each a pattern with `^` exclusion. Token support per the audit.
- `bindMaterials` (on) reading `usdmaterialpath` (a Material prim, or another prim to copy its binding from), with GeomSubset bindings from a primitive-group `materialBind` where groups are already exported as subsets.
- The special `usd*` primitive attributes listed above.
- Prims from points with `usdprimtype`, placed by the point's transform (`P` plus `orient`/`scale`/`transform` attributes, as the instancer path reads them).
- Docs updated in `Engine/Nodes/Geometry/docs/GeoToUSD.md`.

**Out:**
- Anything M609 - GeoToUSD Path And Placement's audit assigned Out.

**Edge cases:**
- Topology None with changed topology: the topology attributes are not authored and the node warns that the counts no longer match the input.
- `usdmaterialpath` naming a prim absent from the input: the binding is still authored and the node warns.
- A pattern excluding `P`: points are not authored, which is valid for Overlay attribute-only edits.

**Assumptions:**
- Unconfirmed: groups exported as GeomSubsets keep their names, so `materialBind` can target them.

## Phase 610.1: Controls

- [x] M610.P1.T1 — Time-sample and topology modes
  - files: `Engine/Nodes/Geometry/GeoToUSD.{h,cpp}`, `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}`, `Tests/Geometry/GeoToUSDAttributes_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: Turn `authorTimeSamples` into the three-mode choice (time dependency read from the detail's cook, as today). `topologyAttributes` controls whether `faceVertexCounts`/`faceVertexIndices` (and curve counts) are time-sampled, authored as defaults, or skipped. Keep the parallel, cancellable range cook from M376.P2.T3.
  - verify: gtest: Static topology on an animated-P chain authors counts once and points per frame; None authors no counts.
  - size: M
- [x] M610.P1.T2 — Attribute patterns
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.cpp` (~:1215, attribute mapping ~`GeoUsdConvert.h`:185-189), `Engine/Nodes/Geometry/GeoToUSD.cpp`, `Engine/Geo/GeoOpUtils.{h,cpp}` (`geoNameMatchesPattern` ~:496), `Tests/Geometry/GeoToUSDAttributes_Test.cpp`
  - approach: Filter exported attributes through `attributes`, plus the typed patterns that change how a match is authored (indexed primvar, bool, asset path, relationship, default value). Use `geoNameMatchesPattern` for globs and `^`. Honour the audit's special tokens.
  - verify: gtest: `* ^Cd` drops displayColor; `assetPathAttributes=tex` authors `tex` as an asset; `indexedAttributes=name` authors an indexed primvar.
  - size: M
- [x] M610.P1.T3 — Material binding from attributes
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.cpp`, `Engine/Nodes/Geometry/GeoToUSD.{h,cpp}`, `Tests/Geometry/GeoToUSDAttributes_Test.cpp`
  - approach: With `bindMaterials` on, a primitive string `usdmaterialpath` binds the partition (or a per-value GeomSubset when values differ within a partition) via `UsdShadeMaterialBindingAPI`. A non-Material target copies that prim's binding. `usdmaterialreffile`/`usdmaterialrefprim` author a referenced Material under the partition. Unbound partitions keep whatever the input composes.
  - verify: gtest: two primitives with different `usdmaterialpath` values in one partition give two GeomSubsets bound to the two materials.
  - size: M
- [x] M610.P1.T4 — Special usd* attributes and prims from points
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.cpp`, `Engine/Nodes/Geometry/GeoToUSD.cpp`, `Engine/Nodes/Geometry/docs/GeoToUSD.md`, `Tests/Geometry/GeoToUSDAttributes_Test.cpp`
  - approach: Map `usdvisibility`, `usdpurpose`, `usdkind`, `usdactive`, `usdinherits`, `usdspecializes`, `usdprimtype`, `usdapischemas`, `usdinstancerpath` and `usdprototypespath` to their USD metadata and properties, and never export them as primvars. A point with `usdprimtype` and a `path` becomes a prim of that type, with its xform from the point. Document every special attribute.
  - verify: gtest: `usdactive=0` deactivates the prim; `usdkind=component` sets kind; a point with `usdprimtype=Xform` and `path=/p` yields an Xform at the point's position.
  - size: M

## Phase 610.2: Remaining audit controls

- [x] M610.P2.T1 — Transform, subdivision, winding, widths and default prim controls
  - files: `Engine/Nodes/Geometry/GeoToUSD.{h,cpp}`, `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoToUSD.md`, `Tests/Scene/GeoToUSDAttributes_Test.cpp`
  - approach: implement the M609 audit's remaining M610 controls on the prim side: Use XformCommonAPI (author translate/rotate/scale ops in XformCommonAPI order instead of one matrix op), Treat Polygons as Subdivision Surfaces (`subdivisionScheme` catmullClark vs none) and Subdivision Group (only primitives in the named group become subdivision meshes, splitting partitions as needed), Reverse Polygon Vertex Ordering (flip `faceVertexIndices` winding and set `orientation`), Set Missing Widths as an on/off mode over the existing `defaultPointWidth`, and Set Default Primitive (author the layer's `defaultPrim`). Every option joins the layer key, facts hash and partition signature.
  - verify: gtest per control: XformCommonAPI ops present; subdivision scheme set (and only on the group's prims); reversed winding and orientation; widths authored only with the mode on; `defaultPrim` set.
  - size: M
- [x] M610.P2.T2 — Constant, subset and custom attribute controls, UV to st
  - files: `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}`, `Engine/Nodes/Geometry/GeoToUSD.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoToUSD.md`, `Tests/Scene/GeoToUSDAttributes_Test.cpp`
  - approach: Constant Attributes (pattern: matching attributes author with constant interpolation from the first element), Subset Attributes (pattern: a string primitive attribute's distinct values become GeomSubsets), Prefix Subsets (prefix the attribute name onto those subset names), Subset Groups (pattern choosing which primitive groups become GeomSubsets; today every group does), USD Custom Attributes (pattern: matching attributes author as custom, non-primvar properties), Translate UV To ST (`uv` authors as `primvars:st`, on by default). All in the cache keys; patterns use `geoNameMatchesPattern` with `^` exclusion.
  - verify: gtest per control: constant interpolation; subsets from a string attribute, with and without prefix; only the listed groups become subsets; a custom property that is not a primvar; `uv` becomes `primvars:st` and stays `uv` with the toggle off.
  - size: M

**Verification gate:** CI green; release gate green; `GeoToUSDAttributes_Test`, `GeoToUSDPaths_Test` and the existing GeoToUSD tests pass; every control M609 - GeoToUSD Path And Placement's audit assigned to M610 is implemented.

## Decisions
- 2026-11-25 — Split from M609 - GeoToUSD Path And Placement for size; together they cover the full SOP Import audit (user chose full coverage, grill).
- 2026-12-01 — Task verifies run in one remote gate for Phase 610.1 (one build per phase; Docker unavailable this session), so tasks are checked off on commit and the gate proves them together. The new test lives at `Tests/Scene/GeoToUSDAttributes_Test.cpp`: `Tests/Geometry/` does not exist and `Tests/CMakeLists.txt` globs `Scene/*_Test.cpp`.
- 2026-12-01 — Attribute patterns (M610.P1.T2): the M609 audit names no special tokens beyond `*`/`?` and `^`, so `geoNameMatchesPattern` is used as is. Relationship attributes author a relationship named after the attribute (not under `primvars:`), targets read at plan time (not time sampled). Indexed authoring applies to `primvars:*` only. Excluding `P` drops `points` and `extent`; topology still authors.
- 2026-12-01 — Material binding (M610.P1.T3): authored at Sdf level like the rest of the converter. Mixed values give one `materialBind` GeomSubset per material (named after the material prim); curves and points can't bind per element, so the first material wins with a warning. The GeomSubset-name assumption holds (group subsets are `TfMakeValidIdentifier(groupName)`). A missing target warns only when an input scene exists to check against.
- 2026-12-01 — Special attributes (M610.P1.T4): values differing within a partition → first non-empty wins, with a warning. `usdprimtype` applies only to loose points with a `path` (new `eGeoUsdPrimTyped` partition kind); on meshes, curves and packed prims it warns and is ignored, because retyping a Mesh would orphan its properties.
- 2026-12-01 — Review round 1 (PR #448) found 12 M609-audit controls assigned to M610 that the original Scope In list had dropped (Use XformCommonAPI, Treat Polygons as Subdivision Surfaces, Subdivision Group, Reverse Polygon Vertex Ordering, Set Missing Widths mode, Set Default Primitive, Constant Attributes, Subset Attributes, Prefix Subsets, Subset Groups, USD Custom Attributes, Translate UV To ST). A port means every control, so Phase 610.2 adds them.
- 2026-12-01 — Phase 610.2 (c73f971088): Use XformCommonAPI falls back to a matrix op with a warning when the transform has shear; Treat Polygons As Subdivision Surfaces with a Subdivision Group splits a mixed prim into two sibling prims; Subset Attributes takes string or integer primitive attributes (integer subsets are always prefixed). Reverse Polygon Vertex Ordering has no effect with Topology Attributes = None (the input's own indices stay), and the node warns (PM decision: reversing values without indices would be inconsistent). If Time Dependent now reuses the first frame's gather instead of re-gathering it.
- 2026-12-01 — Review round 2 (85a28f06fe): the XformCommonAPI-vs-matrix choice is made once per prim over all authored frames (shear on any frame → matrix for every frame, one warning); a new Single Value Attributes control (`singleValueAttributes`) covers the audit's remaining attribute-type list; script names `treatPolygonsAsSubdivisionSurfaces` and `reversePolygonVertexOrdering`; node warnings now surface matrix fallbacks and subsets missing on some frames.
- 2026-12-03 — F42 UAT round 1 (user): GeoToUSD's knobs are reorganised into twirldowns, keeping the current first five (plus at most one or two essentials) above the first group. Script names unchanged. The USD → geo (transforms unwound) → USD round trip is "clumsy and confusing"; options go to the user before any change.
