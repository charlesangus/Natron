# M728 - Component USD Round Trip

A member of F42 - Geometry USD Bridge Controls, added from its UAT round 1. USDToGeo → edit → GeoToUSD puts a component back where it was, with no settings to match across the two nodes.
- **Reading:** by default USDToGeo reads the selected prims in **Component** space (with Unpack on).
  - The selected root's own xform and its ancestors are removed, so the component sits at the origin.
  - The xforms between the root and each mesh, including the mesh's own ops, are baked into the points, so the component looks assembled.
- **What each primitive records:** what was baked.
  - `usdsourcepath`: the source prim's path.
  - `usdrootpath`: the root's path.
  - `usdxform`: source prim local space → detail space.
  - `usdrootxform`: detail space → world at read time.
  - `usdxform × usdrootxform` is always the prim's world matrix.
- **Writing back:** GeoToUSD in **Edit Source Prims** mode un-bakes each primitive by `inverse(usdxform)` and authors overs on the source prims.
  - The xform prims are left untouched, so the intermediate xforms and the root's own transform come back as they were.
  - Unchanged values aren't written.
  - Source prims whose geometry was deleted are deactivated.
- **What this replaces:**
  - the detail-wide `usdWorldSpace` flag, which breaks merges;
  - the `usdSource` int;
  - Flatten Transforms, Apply Inverse USD Transform and Write USD Xform on USDToGeo;
  - the matching Overlay setting on GeoToUSD.

## Scope

**In:**
- **USDToGeo `space`:** Component (default), World or Local, for both unpacked and packed reads.
  - It replaces `flattenTransforms`, `applyInverseUsdTransform` and `writeUsdXform`.
  - The four attributes are always written, as constant pages.
  - `unpack` defaults to on.
- **GeoToUSD `mode`:** Edit Source Prims (default) or Create Prims.
  - Edit Source Prims needs no other setting.
  - `otherPrimitives` and `adjustTransformsForInputHierarchy` apply to geometry with no source, and to everything in Create Prims mode.
- **No-op round trip:** a tolerance skip, so an unedited round trip authors no `points`, `normals` or `extent` opinion.
- **Deleted meshes:** they deactivate their source prim. The toggle `deactivateRemovedPrimitives` is on by default.
- **Create Prims with no Scene input:** rebuilds the source paths with a single collapsed transform each, so world placement is exact.
- **Docs:** for both nodes. The decisions in M609 and M611 that this supersedes are noted.

**Out:**
- Edits through instance proxies.
- Edits to point instancer instances, beyond the packed transform path.
- Rebuilding intermediate xform op stacks when there is no Scene input.

**Edge cases:**
- **Several roots:**
  - A root nested under another selected root folds into the outer one.
  - Disjoint roots share the frame of their nearest common ancestor, so they keep their relative placement and don't overlap (user).
- **Geometry without `usdsourcepath`:**
  - If its path is under a root present in the detail, or is relative, it is placed in that root's frame.
  - A relative path resolves against the detail's single root.
  - A root that is itself a gprim gets the new geometry as a sibling.
  - Anything else goes under Path Prefix in world space, and the node message says which rule applied.
- **Moved mesh** (path attribute ≠ `usdsourcepath`):
  - It is defined at the new path, placed through `usdrootxform`.
  - Its source prim is deactivated only if no primitive still names it.
- **Meshes with their own xform ops:** the ops are in `usdxform`, so they are baked and un-baked; the ops themselves aren't touched.
- **Animated xforms:** matrices are sampled at the cook frame (or at `importFrame` when Static), and the frame-varying check covers the whole chain. Points that only follow an animated xform un-bake to the source points and are skipped.
- **Topology changes:** found by the existing compare and authored per `topologyAttributes`. When the point count changes, the points are always written.
- **Packed reads:** the packed transform and the parent transform are expressed in detail space. Edit Source Prims mode authors `local = packed × inverse(parent)`, skipped when within tolerance.

## Phase 728.1: Read side

- [x] M728.P1.T1 — USDToGeo Space knob, Unpack on, per-primitive transform attributes
  - files:
    - `Engine/Nodes/Geometry/USDToGeo.{h,cpp}`: the knobs (~813-942), `updateEnabled` (~971-1000) and render (~1087-1099, ~1240-1273)
    - `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}`: the attribute names (~47-67), `GeoUsdReadOptions` and the `geoUsdReadPrim` attribute writes (~4710-4735)
  - approach:
    - Add `space`, and default `unpack` to on.
    - For each read prim, compute `usdxform`:
      - Component: world × inverse(World(frame root))
      - World: world
      - Local: identity
    - Also compute `usdrootxform`, and pass `usdxform` as the read's baking matrix.
    - Revive `kGeoUsdSourcePathAttr` from bd5d099d63, and add `usdrootpath` and `usdrootxform`.
    - Write all four attributes with `GeoAttribute::fill` (`Engine/Geo/GeoAttribute.h` ~378), so they are stored as constant pages.
    - Remove `usdWorldSpace`, `usdSource` and the three old knobs.
  - verify:
    - New test `Tests/Scene/GeoComponentRoundTrip_Test.cpp`, picked up by the existing glob. Its fixture is `/set/chair` (translate + rotate) › `seat` Xform (non-uniform scale) › a mesh with its own translate op.
    - Component P equals local P × prim-to-root.
    - `usdxform × usdrootxform` equals `ComputeLocalToWorldTransform` within 1e-12.
  - size: M
- [x] M728.P1.T2 — Frames for nested and several roots, packed reads, animation
  - files:
    - `USDToGeo.cpp`: the pattern match (~1174-1190), packed `appendPacked` (~1228-1231), and `unpackedMightVary` / `packedMightVary`
    - `Engine/Geo/GeoPacked.*`: only if the parent-transform setter needs a detail-space overload
  - approach:
    - Drop matched roots that have a matched ancestor.
    - Several disjoint roots share the frame of their nearest common ancestor.
    - Express the packed and parent transforms in detail space.
    - The variability check walks the chain from each mesh up to its root, plus the root's ancestors.
  - verify (same test):
    - `/set/chair1` and `/set/chair2` keep their offset.
    - A nested root yields one root.
    - An animated `seat` makes the output frame-varying, and P follows it at frames 1 and 10.
  - size: M

## Phase 728.2: Write side

- [x] M728.P2.T1 — GeoToUSD Mode and per-primitive un-bake
  - files:
    - `Engine/Nodes/Geometry/GeoToUSD.{h,cpp}`: `otherPrimitives`, `readSettings`, enable logic and `layerKey`
    - `GeoUsdConvert.{h,cpp}`:
      - `GeoUsdConvertOptions`
      - `isWorldSpace` / `usdSourceAttribute` (~591-611)
      - the partition skip list (~1906-1911)
      - `buildValues` placement (~3355-3365)
      - direction attributes (~3539)
  - approach:
    - Add `mode`.
    - In Edit Source Prims mode, a partition whose `usdsourcepath` is held by the Scene input becomes an over at that path.
      - Its points go through `inverse(usdxform)`.
      - Its direction attributes go through the inverse-transpose.
    - Create Prims mode applies the same un-bake to the `def`.
    - Without a source, `toPrim = usdrootxform × inverse(frameOf(path))`. This replaces the `usdWorldSpace` test.
    - Hide `usdsourcepath`, `usdrootpath` and `usdrootxform` from primvar export, as `usdxform` already is.
  - verify (test):
    - Lifting the seat mesh by 1 in component y moves it by 1 in component y in world space.
    - `/set/chair` and `seat` keep their ops.
    - Two USDToGeo outputs merged together round-trip.
  - size: M
- [x] M728.P2.T2 — Bit-identical no-edit (tolerance skip)
  - files:
    - `GeoUsdConvert.cpp`: the overlay trim (~2683-2720), where `points` is currently always kept, and the capture (~5059-5100)
    - `GeoToUSD.cpp`: `gather`
  - approach:
    - Capture the source prims' `points` and `normals`.
    - Skip writing the un-baked points or normals when every element is within 16·FLT_EPSILON·max(|local|, |component|) of the source.
    - `extent` follows `points`.
  - verify (test):
    - An unedited round trip of the fixture gives a flattened stage equal to the input's (text compare), including at an animated frame.
    - A 1e-3 edit is written.
  - size: M
- [x] M728.P2.T3 — New and moved geometry; packed overlay transforms
  - files:
    - `GeoUsdConvert.cpp`: `ensurePrim`, path resolution and suffixing via `geoUsdPlacedPath`, `ownTransform` / `overrideParent`
    - `GeoUsdConvert.h`: revive `GeoUsdInputScene::children` / `holds()` and `siblingParents` from bd5d099d63
  - approach:
    - Relative paths resolve against the single root, or beside it when the root is a gprim.
    - Suffixes avoid prims the input already holds.
    - Moved geometry is defined at its new path.
    - Packed parent transforms come from the stored detail-space parent.
  - verify (test):
    - A merged sphere lands under `/set/chair` in the component frame.
    - Renaming the path to `/set/chair/seat2` defines a copy.
    - A packed read with no edit authors no `xformOp` values.
  - size: M
- [x] M728.P2.T4 — Deactivate source prims of deleted geometry
  - files:
    - `USDToGeo.cpp`: record the read prims
    - `GeoUsdConvert.{h,cpp}`: the read-prims detail attribute and its merge rule
    - `GeoToUSD.{h,cpp}`: the `deactivateRemovedPrimitives` knob (default on, Edit Source Prims only)
    - the removed code in bd5d099d63, for reference
  - approach:
    - USDToGeo writes a detail string-array attribute, `usdreadprims`, listing every source prim it read.
    - GeoMerge must union it across inputs. Check how detail attributes merge, and extend the merge if it keeps only the first input's.
    - In Edit Source Prims mode, GeoToUSD authors `active = false` on each listed prim that no primitive's `usdsourcepath` still names. A prim that something was moved out of counts as removed, unless another primitive keeps it.
  - verify (test):
    - Blasting the seat mesh deactivates `/set/chair/seat/mesh` and nothing else.
    - With the toggle off, nothing is deactivated.
    - Merging two reads unions their lists.
  - size: M
- [x] M728.P2.T5 — Create Prims without a Scene input
  - files: `GeoUsdConvert.cpp` (`ownTransform`, `ensurePrim`)
  - approach:
    - Sourced partitions are defined at `usdsourcepath` with local points.
    - The prim gets one matrix op, `usdxform × usdrootxform`.
    - Its ancestors are plain Xforms (`parentPrimitiveType`).
  - verify (test): world points equal the source's world points within 1e-5.
  - size: S

## Phase 728.3: Docs, existing tests, GUI

- [x] M728.P3.T1 — Update the existing tests and docs
  - files:
    - tests: `Tests/Scene/USDToGeoControls_Test.cpp`, `GeoRoundTrip_Test.cpp`, `GeoToUSDPaths_Test.cpp`, `SceneToGeo_Test.cpp`
    - docs: `Engine/Nodes/Geometry/docs/USDToGeo.md`, `docs/GeoToUSD.md`
  - approach:
    - Port the assertions to `space` and `mode`.
    - The docs explain Component space, the two modes and deactivation, and name no other application.
    - Bundled gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify:
    - The ctest targets pass.
    - `rg 'usdWorldSpace|flattenTransforms|applyInverseUsdTransform'` over the tree returns nothing.
  - size: S
- [x] M728.P3.T2 — GUI round trip script
  - files: `Tests/gui/m728_component_roundtrip.py` (follow the pattern of `Tests/gui/m609_geotousd_paths.py`)
  - approach: USDRead (the chair fixture, written to the work dir) → USDToGeo (`/set/chair`) → GeoTransform → GeoToUSD (Scene input = USDRead) → a probe USDWrite.
  - verify:
    - The chair sits at the origin in the viewer (bbox check plus a screenshot).
    - After the edit, the world points move by exactly the edit.
    - With no edit, the flattened output equals the input.
  - size: S

**Verification gate:**
- Full ctest is green, including GeoComponentRoundTrip, USDToGeoControls, GeoRoundTrip and GeoToUSDPaths.
- `m728_component_roundtrip.py` passes in a remote `--gui` gate.
- The screenshots go to F42's round 2 UAT.

## Decisions

- 2026-12-03 — Workflow (user, F42 UAT r1): "a component can be edited 'as it appears' and go back in the usd correctly". The selected prim's own xform and its parents are removed, child xforms are baked in, and the hierarchy is stored so the component goes back where it was.
- 2026-12-03 — Knobs folded (user): USDToGeo `space` (Component/World/Local) replaces Flatten Transforms, Apply Inverse USD Transform and Write USD Xform. GeoToUSD `mode` defaults to Edit Source Prims. This supersedes M611's "Apply Inverse USD Transform kept" (2026-11-26) and M609's reference-defaults rule for this knob (2026-11-25).
- 2026-12-03 — Several roots share their common ancestor's frame (user). Deleted geometry deactivates its source prim (user). Unpack defaults to on (user).
- 2026-12-03 — Default write-back is overs onto the source prims from the Scene input. Create Prims mode with no Scene input collapses each prim's transform into one matrix op (consultant).
- 2026-12-03 — Write side implemented (29974f9896, then T3–T5). Rules settled while building:
  - Sourced geometry is always un-baked by inverse(`usdxform`), in both modes. Adjust affects only unsourced geometry.
  - A rename is a move: with deactivation on (the default), the source prim is deactivated. Turn the toggle off to keep a copy.
  - Absolute unsourced paths outside every root stay where they were written, in world space. Prefix Absolute Paths decides whether Path Prefix applies.
  - Deactivation is off when a Group is set.
  - `active` isn't time-sampled, so a prim deleted on any frame of the range is deactivated on every frame.
  - Create Prims rebuilding applies whenever there's no Scene input, in either mode.
  - Once any frame writes points or normals for a prim, every frame writes them.

  - Numbered names for unpathed geometry skip names the Scene input already holds, in every mode and Other Primitives setting; geometry meant to edit an input prim names it via `path` (gate m728-g1 caught four tests relying on the old `mesh_0` collision; fixed in 6eb0e22968).
- Gates: m728-g1 (d999079b3d..4e096716dd) GUI m728_component_roundtrip, m609, m361, m337 all pass; ctest failed only GeoToUSDAttributes (test fix above). m728-g2 on 6eb0e22968 green.
- Merged into feature/f42 as e7af649a6e (PR #520); review round 1: 3 findings fixed (eec19ffdc6), gate m728-g3 green.
- UAT round 2 (user, 2026-12-04), Kitchen_set ChairB_1 via USDRead (matchUpAxis, matchUnits) → USDToGeo defaults: the viewer shows the chair at its scene location, but downstream geometry (GeoScatter) sits near the origin and Z-up. And: no clear workflow for new geometry (scatter → CopyToPoints) to go back under the component's hierarchy at the chair's place. Under diagnosis.
- Diagnosis (UAT r2): (a) the 3D viewer converted with default options, so the no-Scene-input rebuild placed sourced geometry back in world space; viewer must draw detail space. (b) Component space stripped USDRead's upAxis/units correction; keep it (usdxform carries C, usdrootxform = C⁻¹ × World(frame)). Both being fixed.
- New geometry placement (user, 2026-12-04): "manually inputting the path up to the geo, in this example the prefix path was `<pathto>/ChairB_1/Geo`, which I would expect to be able to be overed into the usd scene in a way that we author the new geo but don't override the existing transforms on the way to it". So: unsourced geometry written at a path under existing input-stage prims is placed in that parent's frame (points carried from detail space by R × inverse(input-stage World(parent))), ancestors are plain `over`s with no transform opinions, and this works for geometry derived from a component read (scatter/copies) without requiring a merge with the read geometry — the component frame must travel with the geometry.
- No input stage needed (user, 2026-12-04): "is it not possible to author the parent xform prims 'dumb', no transforms, and then when merging the output of GeoToUSD with the master USD scene, take the opinion of the master scene for the parent xform prims but still overlay our geometry into the scene, with those transforms applied?" Yes. Edit Source Prims writes every ancestor as a plain `over` with no transform opinions, with or without a Scene input. Sourced geometry goes into its prim's local space via inverse(usdxform). New geometry at a path inside a component root goes into that root's local space, from the frame data that travels with the geometry. Composing the result over the master scene supplies the real ancestor transforms. This supersedes 2026-12-03 "Create Prims rebuilding applies whenever there's no Scene input" for Edit Source Prims mode; Create Prims keeps its collapsed-transform rebuild. Supersedes the "input-stage World(parent)" part of the placement note above. Limit: a new prim placed under an existing prim that was not read and has its own transform in the master scene picks up that transform.
- Pure file space (user, 2026-12-04): new geometry needs no frame data — "it will just naturally get that transform applied when it goes back into that position in the hierarchy". Component space therefore strips USDRead's up-axis/units correction too (component arrives in the file's own axis and units), so new geometry written as-is under the component composes correctly. Reverts the "keep C" fix in 16fdeecde9. Edit Source Prims writes new geometry as-is with plain-`over` ancestors; no detail-attribute passthrough is added to geometry nodes.
