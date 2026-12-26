# M1106 - Removed Attributes Stay Removed

Make deleting an attribute in geometry delete it from the scene. Today, delete `N` between `USDToGeo` and `GeoToUSD` and nothing is written for it, so the source prim's own normals show through and the delete seems to do nothing. The user hit this clearing broken normals off Tantive IV (2026-12-26).

`GeoToUSD` gets a Block Removed Attributes knob, on by default: attributes that `USDToGeo` read and that are now gone are blocked on the prims they came from. It is the attribute counterpart of Deactivate Removed Primitives, from M728 - Component USD Round Trip. `GeoAttribDelete` (M874 - GeoAttribDelete Node) is already on main, so no promote workaround is needed to delete one.

## Scope

**In:**
- A record, written by `USDToGeo`, of the attributes it read.
- The Block Removed Attributes knob on `GeoToUSD`, on by default, in Edit Source Prims mode with a Scene input.
- Blocks for normals, primvars, primvar indices, widths, velocities, accelerations and imported custom attributes.
- `GeoMerge` keeping the record of every input.

**Out:**
- Removing the attribute from the source file. A block hides it for everything downstream.
- Create Prims mode: those prims carry only what the geometry has.
- Blocking without a Scene input: `GeoToUSD` can't see which prims have the attribute, so it blocks nothing.
- Removed groups and face subsets.

**Edge cases:**
- The attribute moved to another class or was made again by `GeoNormals`: it still exists by name, so nothing is blocked.
- The attribute was renamed: the old name is blocked and the new one written.
- Import Primvars left the attribute out of the read: it isn't in the record, so it is never blocked.
- Subset patterns: an attribute that GeoToUSD's Attributes pattern excludes isn't blocked, whether or not it still exists.
- One prim has the attribute and another doesn't: only the first gets a block.
- Two reads merged, only one of which read the attribute: only prims that have it on the Scene input are considered, and only if the merged geometry has no attribute of that name.
- An inherited primvar: blocked only on a prim that authors it itself.
- Geometry saved to a cache before this change, with no record: nothing is blocked.

**Assumptions:**
- Storm, Cycles and MoonRay all treat a blocked `normals` as absent and compute their own. M1106.P1.T3 checks Storm; USD itself reports no value for a blocked attribute.

## Phase 1106.1: Record and block

- [x] M1106.P1.T1 — Record what USDToGeo read
  - files: `Engine/Geo/GeoPacked.h` (~92, beside `kGeoUsdReadPrimsAttr`), `Engine/Nodes/Geometry/USDToGeo.cpp` (`writeReadPrims` ~75), `Engine/Nodes/Geometry/GeoMerge.cpp` (~705), `Engine/Nodes/Geometry/GeoUsdConvert.cpp` (the skip list ~3132), `Engine/Nodes/Geometry/docs/USDToGeo.md`, `Tests/Scene/USDToGeoControls_Test.cpp`
  - approach: add a detail string array, `usdreadattributes`, with one entry per attribute read, giving the USD property name and the geometry name (`normals N`, `primvars:st uv`), sorted and without repeats. Fill it from the name → class scan M1104 - USDToGeo Mixed Interpolation adds. `GeoMerge` joins the lists as it does `usdreadprims`. Never export it.
  - verify: gtests: the record matches what was read, with Import Primvars and Translate st To uv on and off; merging two reads joins the lists; `GeoToUSD` writes no primvar for it.
  - size: M

- [x] M1106.P1.T2 — Block them in GeoToUSD
  - files: `Engine/Nodes/Geometry/GeoToUSD.{h,cpp}` (`deactivateRemovedPrimitives` ~409 as the model for the knob, its enabling and hashing), `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}` (options ~h:277, property plans after ~cpp:3300, the volume-field block ~3083 as the model), `Engine/Nodes/Geometry/docs/GeoToUSD.md`, `Tests/Scene/GeoToSceneOverrides_Test.cpp`
  - approach: add `blockRemovedAttributes`, labelled "Block Removed Attributes", after Deactivate Removed Primitives, on by default, enabled in the same mode. For each partition that goes back to a prim the Scene input holds, take each recorded property that the prim has a value for, whose geometry name is on no class of the detail and which the Attributes pattern allows. Plan an `SdfValueBlock` default of the attribute's own type, and block `<primvar>:indices` too when the primvar is indexed. Capture the attribute's type with the input scene. Blocks must count as part of the partition's signature, so that toggling the knob or deleting the attribute updates the viewer.
  - verify: gtests: each edge case in Scope; `HasValue()` is false on the composed prim for normals and for an indexed `st`; time samples below are hidden too; the knob off gives today's result; an unedited round trip still writes nothing.
  - size: L

- [x] M1106.P1.T3 — Check the delete in the viewer
  - files: new `Tests/gui/m1106_removed_attributes.py`
  - approach: write a USD cube whose normals all point the wrong way, so it draws dark. Build USDRead (`initialDraw` 4) → USDToGeo → GeoAttribDelete (vertex `N`) → GeoToUSD, with the USDRead also on the Scene input, into the viewer. Check that the cube is lit after the delete, dark with the knob off, and lit again with it on.
  - verify: the script passes locally through `gui-local.sh`, then on the gate.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui Tests/gui/m1106_removed_attributes.py` is green, including M1104 - USDToGeo Mixed Interpolation's round-trip tests.

## Decisions
- 2026-12-26 — Blocking (user): a deleted attribute is blocked in the scene, with a knob that is on by default, over leaving it off by default or keeping today's behaviour.
- 2026-12-26 — Scene input needed: blocking without one would mean recording every attribute of every prim read, which is large on production scenes.
- 2026-12-26 — Started stacked on M1104's branch before it merged (user: work in parallel, accept some rebasing); M1106 and M1107 both edit GeoMerge.cpp.
- 2026-12-26 — Implementation (uncompiled): the record is `usdreadattributes`, listing only attributes that exist after the read; velocities and accelerations added to the M1104 class scan as point class; blocks use the attribute's own type plus an IntArray block on `:indices` when authored.
- 2026-12-26 — Gated together with the other F68 members on a combined f68-integration branch (user: save runner time); each member still merges into the Feature branch by its own PR.
