# M1113 - Geometry Mask Nodes

Member of F48 - Scatter Toolkit. Four nodes that write a 0–1 `mask` point attribute for scattering: layered noise with presets, slope and altitude, distance to curves, and distance to geometry. They share one output stage (remap ramp, operation, blend, clamp), so masks stack by chaining nodes. This is the mask half of feature parity with the Meadow scattering tools (user, 2026-12-26); every control is ported.

References and code (origin/main cd500e4239, 2026-12-26):
- Source: https://github.com/beatreichenbach/houdini-meadow (GPLv3, compatible with our GPLv3-or-later). The parameters and formulas were read out of the `.hda` files and are written down below, so nobody needs to decode them again. `node/presets.json` holds the noise presets as plain JSON.
- Noise: `Engine/Nodes/Generator/NoiseCore.h` (`noise4`, `defaultNoiseParams`, Perlin and cellular F1), used on geometry by `Engine/Nodes/Geometry/GeoAttribNoise.cpp` (~63-111).
- Closest point: `GeoBVH::closest` (`Engine/Geo/GeoBVH.h` ~:121). The solid-angle winding number exists only inside `Engine/Geo/GeoWindingLabels.cpp` (~:509).
- Knobs: `GeoAttribOpsCommon.h` (`geoOpsAdd*Knob`, `elementPositions`), `GeoGroupKnobs.h`, `KnobParametric` ramps as in `GeoSweep.cpp` (~:149 `rampOf`, ~:1070 creation), repeated rows via `Engine/Nodes/NativeKnobRepeat.h`.
- Showing an attribute on the geometry while a panel is open: `Engine/Nodes/Geometry/GeoAttribPaint.cpp` with `Gui/GeoAttribPaintTool.cpp`, and `Engine/ViewerVisualisers.h` (`GeoVisualiser`).

## Scope

**In:**
- **Shared knobs** on GeoMaskBuilder, GeoMaskByCurve and GeoMaskByGeometry: Group and Group Type; Attribute (`mask`); Enable Remap (off) with Remap ramp (linear 0→1); Operation (Set, Add, Subtract, Multiply, Divide, Maximum, Minimum; default Set); Blend (1); Clamp (on, 0–1). The result is `lerp(existing, op(existing, remap(mask)), blend)`, then the clamp. A missing attribute is created as a float point attribute at 0.
- **GeoMaskBuilder** (one input): Scale (1,1,1) and Offset (0,0,0), position `P / scale - offset`. A repeatable Noises list, each with Enable, Noise Type (Perlin, Alligator, Worley), Operation (the same seven), Scale (vector, 1), Roughness (0.5) and Remap ramp. Layers start from 0 and combine in order, each at a different offset. Presets menu (Custom plus ten built in: `streaks_0/1`, `scales_0/1`, `patches_0/1`, `islands_0/1`, `spread_0/1`) with Save, Delete and Reload; user presets live in the user settings folder. Editing a layer switches the menu to Custom. Built-in presets cannot be deleted or overwritten.
- **GeoMaskByFeature** (one input): Group, Group Type, Attribute, then two sections that apply in order.
  - Slope (on): Operation, Blend, Up (0,1,0), Use Up Attribute + Up Attribute (`up`), Compute Range button, Input Min (0), Input Max (1), Use Ramp (off) + Remap. The value is `dot(N, up)`.
  - Altitude (off): Operation, Blend, Use Altitude Attribute + Altitude Attribute (`altitude`), Compute Range, Input Min, Input Max, Use Ramp + Remap. The value is `P.y`, or the attribute.
- **GeoMaskByCurve** (inputs Geometry, Curves): Thickness (0), Radius (0), Offset (1), Force Open (off), Show Curves (off, viewer guide).
- **GeoMaskByGeometry** (inputs Geometry, Geometry to Mask By): Method (Distance from Surface, Distance Inside, Distance Outside; default Outside), Treat As (Solid, Surface), Radius (0), Show Geometry (off, viewer guide).
- While one of these panels is open, the viewer shows the mask attribute as a false-colour ramp, as GeoAttribPaint shows its painted attribute, and removes it when the panel closes.
- Docs page, icon and tab-menu entry for each node.

**Out:**
- Shadow, ambient occlusion and concavity masks: no milestone.
- Painting masks: GeoAttribPaint exists. Masks from images: M794 - Attribute From Map.
- Masks on vertices or primitives: Group Type may select them, but the attribute is always a point attribute; use GeoAttribPromote.

**Edge cases:**
- Second input missing or empty: the mask is left unchanged, with a node warning.
- Slope with no `N`: normals are computed for the test and not written.
- Input Min equal to Input Max, or Radius 0: a hard step, never a division by zero. Divide by a zero mask leaves the existing value.
- Compute Range writes the knobs once, on click, as one undo step. It never tracks the input.
- A preset file that is not valid JSON: node warning naming the file; built-ins still work.
- A zero Scale component: treated as a tiny value, no NaN.

**Assumptions:**
- Unconfirmed: our Perlin and cellular noise have a value spread close enough to the source's that the preset ramps give similar coverage after the normalisation in M1113.P1.T2. The patterns themselves will differ.

## Decisions

- 2026-12-26 — One node per tool, not folded into GeoAttribNoise or GeoDelete (user).
- 2026-12-26 — The source swaps Minimum and Maximum in its noise layers (menu order against code order). Ours do what the label says (planner).
- 2026-12-26 — Curves are evaluated directly, so Bezier curves need no resampling first; the source only warns about them (planner).
- 2026-12-31 — All tasks implemented in e28a23a3eb on milestone/m1113-geometry-mask-nodes (unbuilt; verified in the combined F48 gate). Winding-number formula moved to Engine/Geo/GeoWindingNumber.h, shared by GeoWindingLabels and GeoMaskByGeometry. Presets live in GeoMaskPresets.{h,cpp}; Save Preset reads a Preset Name knob, not a dialog. Slope/Altitude section knobs are labelled Operation/Blend/Input Min with script names slopeOperation etc. — checked against KnobLabels_Test at integration. GUI script pixel thresholds are first estimates.

## Phase 1113.1: Shared stage and noise

- [x] M1113.P1.T1 — Shared mask output stage
  - files: `Engine/Nodes/Geometry/GeoMaskCommon.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/GeoMaskCommon_Test.cpp` (new)
  - approach: a knob bundle (`GeoMaskOutputKnobs`: Attribute, Enable Remap, Remap, Operation, Blend, Clamp) and a pure function that takes the selected points and one mask value each, and applies remap, operation, blend and clamp to the float point attribute, creating it when missing. Expose the operation as its own function so layers and the feature sections reuse it.
  - verify: gtests: each of the seven operations on known values; Blend 0.5 is halfway; Clamp holds 0–1; points outside the group are untouched; dividing by 0 leaves the value.
  - size: M

- [x] M1113.P1.T2 — Mask noise functions
  - files: `Engine/Geo/GeoMaskNoise.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/GeoMaskNoise_Test.cpp` (new)
  - approach: CPU functions returning 0–1 for a position and roughness: Perlin (5 octaves through `NoiseCore::noise4`, mapped from ±0.75 to 0–1), Alligator (new: per cell, a jittered feature point with a random height and smooth distance falloff; the value is the largest contribution minus the second largest over the 27 neighbour cells; 5 octaves, 0–0.7 mapped to 0–1) and Worley (single-octave F1 distance, not remapped). Alligator stays here; `NoiseCore` and its Slang twin are not touched.
  - verify: gtests: values are finite and in range over 100k positions; the same input gives the same value; each noise is continuous (a 1e-4 step changes it by less than 1e-2); the median of each lies between 0.2 and 0.8.
  - size: M

- [x] M1113.P1.T3 — GeoMaskBuilder node
  - files: `Engine/Nodes/Geometry/GeoMaskBuilder.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoMaskBuilder.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoMaskBuilder_Test.cpp` (new)
  - approach: the knobs under Scope In with a repeatable Noises list, each layer combining through T1's operation function at position `(P / scale - offset) / layerScale + layerIndex * 1234`, then the shared output stage. No presets yet.
  - verify: gtests: one Perlin layer equals T2's function through its ramp; a disabled layer changes nothing; Set then Multiply equals the product; the layer list survives project save and load.
  - size: M

- [x] M1113.P1.T4 — Noise presets
  - files: `Engine/Nodes/Geometry/GeoMaskBuilder.{h,cpp}`, `Engine/Nodes/Geometry/GeoMaskBuilderPresets.json` (new resource), `Engine/Nodes/Geometry/docs/GeoMaskBuilder.md`, `Tests/GeoMaskBuilder_Test.cpp`
  - approach: bundle the ten presets from the source's `presets.json` as a Qt resource, recording the source and licence where the repo records copied third-party data. Presets menu, Save (asks for a name), Delete and Reload. User presets are one JSON file in the user settings folder with the same schema (`noise_type`, `op`, `scale`, `roughness`, `keys`, `values`). Loading a preset is one undo step.
  - verify: gtests: every built-in preset loads and gives a mask with both values under 0.1 and over 0.9 on a 10×10 grid; save, reload and delete round-trip in a temporary folder; editing a layer selects Custom; a broken file warns.
  - size: M

## Phase 1113.2: Feature, curve and geometry

- [x] M1113.P2.T1 — GeoMaskByFeature node
  - files: `Engine/Nodes/Geometry/GeoMaskByFeature.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoMaskByFeature.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoMaskByFeature_Test.cpp` (new)
  - approach: Slope then Altitude, each fitted from Input Min/Max to 0–1, through its ramp when on, then combined with its own Operation and Blend. The Compute Range buttons evaluate the input at the current frame off the GUI thread and set the two knobs.
  - verify: gtests: on a unit sphere the default slope mask is 1 at the top, 0 at the equator and below; altitude with Input Min -1 and Max 1 is 0.5 at the equator; Multiply combines both; Compute Range on a tilted grid gives its true range.
  - size: M

- [x] M1113.P2.T2 — GeoMaskByCurve node
  - files: `Engine/Nodes/Geometry/GeoMaskByCurve.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoMaskByCurve.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoMaskByCurve_Test.cpp` (new)
  - approach: project curves and points onto the curves' best-fit plane. `inside` is the even-odd test against closed curves (none when Force Open is on). `dc` is the distance to closed curves and `do` to open ones, each infinite when there are none. `sd = max(inside ? dc : -dc, thickness - do)`. The mask is `clamp((sd + offset * radius) / radius, 0, 1)`, or `sd >= 0` when Radius is 0. Polylines and Bezier curves, with Beziers flattened to a tolerance. Show Curves draws the curves in the viewer.
  - verify: gtests: a closed square with Radius 0 gives 1 inside and 0 outside; a square inside a square gives a hole; Radius 1 at Offset 1 reaches 0 one unit outside, and at Offset 0 one unit inside is 1; an open line with Thickness 0.5 masks a 1-wide band; a tilted copy of the setup gives the same mask.
  - size: M

- [x] M1113.P2.T3 — GeoMaskByGeometry node
  - files: `Engine/Nodes/Geometry/GeoMaskByGeometry.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoMaskByGeometry.md` (new), `Engine/Geo/GeoWindingNumber.{h,cpp}` (new), `Engine/Geo/GeoWindingLabels.cpp`, `Engine/CMakeLists.txt`, `Tests/GeoMaskByGeometry_Test.cpp` (new)
  - approach: move the solid-angle winding number out of `GeoWindingLabels.cpp` into a shared helper, with no behaviour change there. Expand packed primitives of input 2 and get the distance from `GeoBVH::closest`. Inside means an odd rounded winding number for Solid and the side the winding sign gives for Surface. The mask falls from 1 to 0 over Radius: by distance (from Surface), by depth inside (Inside; 1 everywhere outside), or by distance outside (Outside; 1 everywhere inside). Show Geometry draws input 2 as a viewer guide.
  - verify: gtests: with a unit sphere, Outside at Radius 0 gives 1 inside and 0 outside, Outside at Radius 1 gives 0.5 at half a unit away, Inside gives 0 at the centre and 1 outside; packed input matches expanded; a single grid as Surface separates above from below. The GeoBoolean tests pass unchanged.
  - size: L

## Phase 1113.3: Viewer and audit

- [x] M1113.P3.T1 — Mask display while the panel is open
  - files: `Gui/GeoAttribPaintTool.cpp`, `Engine/Nodes/Geometry/GeoMaskCommon.{h,cpp}`, `Tests/gui/m1113_mask_nodes.py` (new)
  - approach: reuse the attribute display GeoAttribPaint turns on for its paint target, through a small interface the four nodes implement (which attribute to show). It follows the Attribute knob and restores the viewer's own visualiser when the panel closes. Nothing in the geometry changes.
  - verify: Xvfb script: chain the four nodes on a hilly grid, view each one, check the grid shows the false-colour ramp with a panel open and its normal look after closing. One captioned screenshot per node.
  - size: M

- [x] M1113.P3.T2 — Parameter audit
  - files: report only (PR body); the four node headers, this milestone's Scope In
  - approach: tabulate every parameter listed under Scope In against the knob, its default and its behaviour; flag any gap.
  - verify: the table covers every listed parameter with no unexplained gap.
  - size: S

**Verification gate:** release build, full ctest including the five `GeoMask*` tests, and `--gui` running `Tests/gui/m1113_mask_nodes.py`; the audit table is in the PR body with no gaps; no docs page, tooltip or comment names the source tools or Houdini (the licence record is the exception); UAT collected at F48 - Scatter Toolkit.
- 2026-12-31 — Gate 2 fix (15a9188415): Worley returns the plain F1 distance, clamped to 0-1, instead of dividing by its 1.366 bound. The ramp keys of streaks_1, scales_1, patches_0, spread_0 and spread_1 were retuned so every built-in preset spans the mask's range; noise settings are unchanged and the licence record lists the retuned presets (PM).
- 2027-01-01 — Merged into feature/f48-scatter-toolkit with F48 batch 1: PR #912 as 4b74be6445 (gate 4 53002427493 and PR CI 53016868866 green) (PM).
