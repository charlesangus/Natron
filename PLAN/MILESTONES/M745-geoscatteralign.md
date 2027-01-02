# M745 - GeoScatterAlign

Last member of F48 - Scatter Toolkit. A port of Houdini's Scatter and Align: scatter points sized and
spaced for instancing, with orientation, scale and variant attributes, ready for GeoCopyToPoints. Every
control is ported.

Code (2026-12-03):
- GeoScatter after M742 - GeoScatter Houdini Parity (density, relax, transfer); GeoCopyToPoints (M680 -
  CopyToPoints 2.0 Parity) consumes `orient`, `pscale`, `N`, `up` and variant attributes.
- Houdini: `.local/docs/houdini/nodes/sop/scatteralign.md` (Inputs: Scatter Surface, Constraint Points;
  modes Scatter on Surface / Add Attributes to Existing Point Cloud / Scatter Around Constraint Points;
  By Size / By Density / By Point Spacing; Orientation tab: alignment axes, targets, rotation, rotation
  around normal; Point Generation: noise, relaxation; Attributes tab).

## Scope

**In:**
- GeoScatterAlign with both inputs and every parameter on its Houdini tabs (Scatter, Orientation, Point
  Generation, Attributes), labels matching script names.
- Point generation reuses GeoScatter's core (extracted into a shared helper, no behaviour change to
  GeoScatter).
- Output attributes as Houdini names them (`orient`, `pscale`, variant/tag attribute).

**Out:**
- Instancing itself (GeoCopyToPoints exists).

**Edge cases:**
- Add Attributes to Existing Point Cloud with no surface input: works from the points alone, as Houdini.
- Constraint points with no surface: node error.

## Phase 745.1: Node

- [x] M745.P1.T1 — Shared scatter core
  - files: `Engine/Geo/GeoScatterCore.{h,cpp}` (new), `Engine/Nodes/Geometry/GeoScatter.cpp`,
    `Engine/CMakeLists.txt`
  - approach: move GeoScatter's sampling, relax and transfer into a helper with a params struct;
    GeoScatter becomes a thin wrapper.
  - verify: `GeoScatter_Test` passes unchanged.
  - size: M

- [x] M745.P1.T2 — GeoScatterAlign knobs and point generation
  - files: `Engine/Nodes/Geometry/GeoScatterAlign.{h,cpp,reg.inc}` (new),
    `Engine/Nodes/Geometry/docs/GeoScatterAlign.md` (new), `Engine/CMakeLists.txt`,
    `Tests/GeoScatterAlign_Test.cpp` (new)
  - approach: the full knob set; the three scatter modes and By Size/Density/Point Spacing through the
    shared core, constraint-point mode, noise-driven density and relaxation; `pscale` per the size mode.
  - verify: gtests: By Point Spacing keeps every pair ≥ spacing after relax; constraint mode places points
    only within the constraint radius.
  - size: L

- [x] M745.P1.T3 — Orientation and attributes
  - files: `Engine/Nodes/Geometry/GeoScatterAlign.cpp`, `Tests/GeoScatterAlign_Test.cpp`
  - approach: Orientation tab: alignment axis from N/X/Y/Z/custom/attribute, target direction, random
    rotation ranges and rotation around normal, written as `orient`; Attributes tab outputs and the
    variant/tag attribute.
  - verify: gtests: align to N gives `orient` mapping +Y (or the chosen axis) to N; rotation around normal
    keeps that axis; copying a cone onto the points with GeoCopyToPoints points every cone along N.
  - size: M

- [x] M745.P1.T4 — Parameter audit
  - files: report only (PR body); `.local/docs/houdini/nodes/sop/scatteralign.md`,
    `Engine/Nodes/Geometry/GeoScatterAlign.h`
  - approach: list every Houdini parameter and the matching knob with default; flag any gap.
  - verify: the table covers every parameter heading in the doc.
  - size: S

**Verification gate:** release build, full ctest; audit table in the PR body with no gaps; screenshot of
instanced cones on a sphere shared; UAT collected at F48 - Scatter Toolkit.
- 2027-01-01 — Implemented in 79c6cc8c6b (milestone/m745-geoscatteralign). T1 adapted: M742 already exposes `scatterGeometry()`, so no core split and GeoScatter.cpp is untouched. Parameter audit: all 70 reference parameters present with labels and defaults; duplicate names renamed Scatter Around Group and Spacing Scale Mode, plus Coverage Scale Mode. The spacing test enables Remove Overlapping at tolerance 0, since relax alone can't guarantee minimum spacing; a string `tag` attribute replaces the variant attribute. Screenshot of oriented copies on a sphere pending the integration build (PM).
- 2027-01-01 — Review round 1: By Point Spacing guarantees the minimum spacing only with Remove Overlapping on (the spacing test enables it at tolerance 0); relax alone spreads points toward Spacing but isn't asserted, as relax has no hard bound. Parameter count: the reference doc has 73 parameter headings; GeoScatterAlign defines those 73 plus Coverage Scale Mode (PM).
- 2027-01-01 — Screenshots accepted (user). Merged into the F48 branch with batch 2: PR #950 as e799184cd3 (gate 3 53176533507 + PR CI 53205660603 green).
