# M680 - CopyToPoints 2.0 Parity

Bring the native CopyToPoints node (`Engine/Nodes/Geometry/GeoCopyToPoints.{h,cpp}`, knobs in `initializeKnobs` ~767-859, per-point matrix in `TargetOrientation::matrix` ~198-310) to full parity with Houdini's Copy to Points 2.0 (user, 2026-11-30). Reference docs: `.local/docs/houdini/nodes/sop/copytopoints.md`, `.local/docs/houdini/copy/instanceattrs.md`, `.local/docs/houdini/copy/copytopoints.md`. Houdini is never named in code, docs, tooltips or comments.

Today's state (scout, 2026-11-30): source/target groups, Pack and Instance, pivot (origin/centroid), Transform Using Target Point Orientations, implicit N from polygons, and one global `targetAttributes` pattern with one global `applyTo` are present. Missing: Source Group Type, Piece Attribute, Reset Attributes, per-row attribute table with Apply To and Apply Method (copy/multiply/add/subtract/nothing), Display As, implicit N from vertex normals, material attributes, and `v`/`w` motion-blur behaviour. The `transform` attribute is applied with its 4x4 translation, where the docs say it overrides everything except the translations from `P`, `pivot` and `trans`. Tests: `Tests/GeoCopyToPoints_Test.cpp` (4 tests).

The viewer half — drawing packed copies through Hydra instancers and honouring Display As — is M623 - Native Geometry Scene Index Instancing (user, 2026-11-30).

## Scope

**In:**
- Every Copy to Points 2.0 parameter and every instance-attribute rule in instanceattrs.md.
- Display As written as the `viewportlod` packed-primitive attribute, and GeoToUSD mapping it to `UsdGeomModelAPI` drawMode.
- A params→knob audit against the docs, reported in `## Decisions`.

**Out:**
- The old (pre-2.0) Copy to Points and copy stamping: For-Each loops (F18 - Geometry Loops And Solver) cover it (user).
- Drawing copies as Hydra instancers and honouring `viewportlod` in the viewer: M623 - Native Geometry Scene Index Instancing.
- Binding materials in USD from the copied material attributes: M610 - GeoToUSD Attribute And Material Controls.

**Edge cases:**
- A target point whose piece value matches no source piece produces no copy.
- `transform` together with `orient`/`N`/`up`/`scale`: `transform` wins for rotation and scale, per the docs.
- Display As `points` and `hidden` have no USD drawMode: GeoToUSD writes drawMode `default` plus the `viewportlod` value as a custom primvar our viewer reads; other Hydra viewers draw full geometry.

**Assumptions:**
- `KnobTable` (`Engine/KnobTypes.h` ~1621; `KnobPath` in `Engine/KnobFile.h` ~343 is an example) can carry a per-row choice column; if not, T5 extends it.

## Phase 680.1: Instance attribute rules

- [x] M680.P1.T1 — Match the transform and pivot rules of the docs
  - files: Engine/Nodes/Geometry/GeoCopyToPoints.cpp, Tests/GeoCopyToPoints_Test.cpp
  - approach: Read instanceattrs.md, then fix `TargetOrientation::matrix`: `transform` (3x3 or 4x4) replaces the orientation and scale but its translation is not applied; translation comes from `P`, `pivot` and `trans` only. Check `pivot` against the documented order (translate by −pivot before rotate/scale) and fix if it differs.
  - verify: gtests: a 4x4 `transform` with a translation column places the copy at P, not P+translation; a `transform` overrides a present `orient` and `pscale`; a `pivot` of (1,0,0) with a 90° `orient` places a source point at the documented position.
  - size: M
- [x] M680.P1.T2 — Implicit N from vertex normals and Source Group Type
  - files: Engine/Nodes/Geometry/GeoCopyToPoints.cpp, Engine/Nodes/Geometry/GeoCopyToPoints.h, Tests/GeoCopyToPoints_Test.cpp
  - approach: Add the docs' vertex-normal implicit N option beside today's polygon one (average of the vertex `N` values on the point's vertices, used when the point has no `N`). Add `sourceGroupType` (guess/points/primitives) with the docs' semantics for `sourceGroup`. Knob labels are the readable script names.
  - verify: gtests: target points with only vertex normals orient copies along them; a source group of primitives copies only those primitives.
  - size: M
- [x] M680.P1.T3 — Motion-blur velocity on copies
  - files: Engine/Nodes/Geometry/GeoCopyToPoints.cpp, Tests/GeoCopyToPoints_Test.cpp
  - approach: Implement what the docs specify for `v` (and `w`, angular velocity) on target points: expanded copies get per-point `v` from the target's `v` plus `w` × offset from the target point; packed copies carry `v`/`w` on the packed primitive.
  - verify: gtests: expanded copy point velocities equal v + w × r for a known setup; packed copies carry v and w.
  - size: M

## Phase 680.2: Pieces and attributes

- [x] M680.P2.T1 — Piece Attribute matching
  - files: Engine/Nodes/Geometry/GeoCopyToPoints.cpp, Engine/Nodes/Geometry/GeoCopyToPoints.h, Tests/GeoCopyToPoints_Test.cpp
  - approach: Add `usePieceAttribute` (off) and `pieceAttribute` (default `variant`, as in the docs). When on, split the source into pieces by the primitive (or point) attribute value, and copy onto each target point only the piece whose value equals the target point's value (integer or string). With Pack and Instance, build one shared packed detail per piece value.
  - verify: gtests: three source pieces with `variant` 0/1/2 and five target points with values 2,0,1,1,9 give four copies of the right pieces, the 9 none; packed mode shares one detail per piece.
  - size: L
- [x] M680.P2.T2 — Attribute table with Apply To and Apply Method, and Reset Attributes
  - files: Engine/Nodes/Geometry/GeoCopyToPoints.cpp, Engine/Nodes/Geometry/GeoCopyToPoints.h, Engine/KnobTypes.h and Gui table-knob code only if a choice column is missing, Tests/GeoCopyToPoints_Test.cpp
  - approach: Replace `targetAttributes`/`applyTo` with a table knob `targetAttributes` whose rows are enabled, attribute pattern, apply to (points/vertices/primitives) and apply method (copy/multiply/add/subtract/nothing). The default is one row with today's pattern, copy, points. Add a `resetAttributes` button that restores the default rows, and the docs' Reset Attributes behaviour. No compatibility path for the old knobs.
  - verify: gtests: a `Cd` row with multiply onto points multiplies the copies' Cd by the target's; two rows apply in order; the reset button restores the default rows.
  - size: L
- [x] M680.P2.T3 — Material attributes on copies
  - files: Engine/Nodes/Geometry/GeoCopyToPoints.cpp, Tests/GeoCopyToPoints_Test.cpp
  - approach: Per the docs, a target point's material path (`shop_materialpath`, and our `usdmaterialpath` used by M610) and `material_override` become primitive attributes on expanded copies and attributes of the packed primitive on packed copies, regardless of the table's pattern unless a row excludes them.
  - verify: gtests: two target points with different `usdmaterialpath` give copies whose primitives carry the matching values, in both modes.
  - size: M

## Phase 680.3: Display As

- [x] M680.P3.T1 — Display As writes viewportlod; GeoToUSD writes drawMode
  - files: Engine/Nodes/Geometry/GeoCopyToPoints.cpp, Engine/Nodes/Geometry/GeoUsdConvert.cpp, Tests/GeoCopyToPoints_Test.cpp, Tests/Scene/GeoUsdConvert_Test.cpp
  - approach: Add `displayAs` (full/points/box/centroid/hidden, the docs' list), enabled only with Pack and Instance, writing a primitive string `viewportlod` on each packed primitive. In GeoUsdConvert, author `UsdGeomModelAPI` drawMode from `viewportlod` (full→default, box→bounds, centroid→origin; points and hidden → default plus a `primvars:viewportlod` string) on the prim or prototype that represents the packed copy.
  - verify: gtests: each displayAs value lands on the packed prims; GeoUsdConvert_Test reads back the drawMode and primvar for each value.
  - size: M

## Phase 680.4: Audit and docs

- [x] M680.P4.T1 — Params→knob audit and node docs
  - files: Engine/Nodes/Geometry/docs/GeoCopyToPoints.md (new or updated), Decisions section of this file
  - approach: Walk every parameter on the 2.0 docs page and every rule in instanceattrs.md, and record a table (parameter → knob/rule → status, defaults compared) in `## Decisions`. Any gap found becomes a fix in this task if trivial, or a struck note with its reason. Write the node docs (what each knob does, the attribute rules) without naming any other application.
  - verify: the audit table shows every parameter present with matching defaults; the docs page renders in the node help.
  - size: M

**Verification gate:** GeoCopyToPoints_Test and GeoUsdConvert_Test pass in ctest; the audit table in `## Decisions` has no missing parameter; PR CI green against the F21 - Geometry Operators branch. User testing happens at F21's UAT.

## Decisions

- 2026-11-30 — Full 2.0 parity, 2.0 only, shipped in F21 (user): every parameter and instance-attribute rule; the old Copy to Points and stamping stay out; the viewer half (Hydra instancers, Display As in the viewer) is M623's.
- 2026-11-30 — Display As as `viewportlod` + USD drawMode (user): other Hydra viewers honour what drawMode can express.

- 2026-12-01 (PM) — All tasks implemented in e8ab19017e (opus). Judgement calls:
  - `rot` turns the copy in world space after N/up/orient; a 4x4 `transform` drops its translation.
  - The implicit normal outranks `v`; a zero `up` falls back to the shortest rotation.
  - Expanded velocity = source v + target v + w × (p − (P + trans)).
  - The last enabled matching rule wins; material paths always go to primitives unless excluded with `^`.
  - drawMode: box → bounds, centroid → origin, the rest → default, with `model:applyDrawMode` set and a `viewportlod` primvar.
  - In an instancer, each prototype takes the first instance's Display As.

### P4.T1 params→knob audit

# M680 - CopyToPoints 2.0 Parity: parameter audit

Reference: .local/docs/houdini/nodes/sop/copytopoints.md, copy/instanceattrs.md, copy/copytopoints.md.
Reference defaults the docs do not state are from the shipped node's defaults as known; flagged "(known)".

| Reference parameter | Knob (script name) / rule | Reference default | Our default | Status |
|---|---|---|---|---|
| Source Group | sourceGroup (String) | empty | empty | ported |
| Source Group Type | sourceGroupType (Choice guess/points/primitives) | Guess from Group | guess | ported; ambiguous guess falls back to primitives as documented |
| Target Points | targetGroup (String) | empty | empty | ported (label "Target Group" kept = script name) |
| Use Piece Attribute (toggle beside Piece Attribute) | usePieceAttribute (Bool) | off (known) | off | ported |
| Piece Attribute | pieceAttribute (String) | variant (known) | variant | ported; int/string target; source prim attr, else point attr, else int = primitive number |
| Pack and Instance | packAndInstance (Bool) | off | off | ported; one packed detail per piece |
| Pivot Location | pivot (Choice origin/centroid) | Centroid (known) | centroid | ported; per-piece centroid |
| Display As | displayAs (Choice full/points/box/centroid/hidden) | Full Geometry (known) | full | ported; written as primitive string `viewportlod`; USD drawMode default/bounds/origin + primvars:viewportlod |
| Transform Using Point Orientations | useTargetOrientations (Bool) | on | on | ported; transform > orient > N/implicit N/v + up rules; rot after alignment; 4x4 translation ignored |
| Use Implicit N (instanceattrs) | useImplicitNormal (Bool) | on (known) | on | ported; vertex N average, else polygon normals |
| Reset Attributes from Target | resetAttributes (Button) | - | - | ported; restores the default rule row |
| Attributes from Target (multiparm) | targetAttributes (KnobAttributeRules table) | 1 row | 1 row | ported; replaces old targetAttributes string + applyTo choice (no migration) |
| row: enable | column Enabled | on | on | ported |
| row: Attributes | column Attributes | `*,^v,^Alpha,^N,^up,^pscale,^scale,^orient,^rot,^pivot,^trans,^transform` (known) | `* ^v ^Alpha ^N ^up ^pscale ^scale ^orient ^rot ^pivot ^trans ^transform` | ported; same set, space- or comma-separated |
| row: Apply to | column Apply To (points/vertices/primitives) | Points | points | ported |
| row: by | column Apply Method (copy/multiply/add/subtract/nothing) | Copy | copy | ported; groups: copy/intersect/union/subtract |

## Instance attributes (instanceattrs.md)

| Attribute | Status |
|---|---|
| transform (3x3/4x4) | ported; overrides orient, N, v, up, rot, scale, pscale; 4x4 translation ignored |
| orient | ported |
| N, up | ported; zero up falls back to the shortest rotation |
| v (orientation fallback) | ported; implicit N ranks above v (judgement call) |
| rot | ported; applied after alignment/orient |
| scale, pscale | ported |
| trans | ported; also the velocity spin centre |
| pivot | ported |
| v, w (motion) | ported; expanded: v_src + v + w x (p - (P+trans)); packed: primitive v, w |
| shop_materialpath, usdmaterialpath, material_override | ported; always to primitives unless a rule excludes them |

## Not ported / differences

- Display As "Point Cloud" and "Hidden" have no USD draw mode; exported as drawMode default plus the primvar.
- No reference parameter left unported.
- 2026-12-01 (PM) — Review round 1 (opus): 2 major (GUI checks read the node's persistent message, but geometry errors go only to the viewer's natronSceneError), 4 minor (new row defaulted to '*'; missing verify fixtures; combo editor untested), 1 nit (non-vector v dropped). All fixed in 31acf7715e and deb014e47f; gate green, GUI 66/66; PR CI green. Merged into F21 as #459 (ea87b1a306).
