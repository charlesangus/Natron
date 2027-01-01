# M1114 - Point Prune Cluster And Transform

Member of F48 - Scatter Toolkit. Four nodes that turn scattered points into dressed instances: GeoPrune removes points by a mask, GeoCluster assigns prototype indices in natural clumps, GeoPrototypes assigns prototypes from a second input, and GeoPointTransform orients the points and randomises their position, rotation and scale. Their output feeds GeoCopyToPoints and GeoToUSD. This is the point half of feature parity with the Meadow scattering tools (user, 2026-12-26); every control is ported.

References and code (origin/main cd500e4239, 2026-12-26):
- Source: https://github.com/beatreichenbach/houdini-meadow (GPLv3). The formulas were read out of the `.hda` files and are written down below.
- Random values: `geoRandomBits` (`Engine/Nodes/Geometry/GeoAttribRandomize.h` ~:87). Noise: `Engine/Nodes/Generator/NoiseCore.h`.
- Knob helpers: `GeoAttribOpsCommon.h`, `GeoGroupKnobs.h`, `KnobParametric` ramps as in `GeoSweep.cpp` (~:149, ~:1070), repeated rows via `Engine/Nodes/NativeKnobRepeat.h`, tables via `KnobRowTable` (`GeoAttribPaint.cpp` ~:614).
- Consumer: GeoCopyToPoints reads `N`, `up`, `orient`, `pscale`, `scale` and a piece attribute (default `variant`; integers pick a prototype primitive by number). See `Engine/Nodes/Geometry/docs/GeoCopyToPoints.md`.

## Scope

**In:**
- **GeoPrune**: Group; Attribute (`mask`); Method (Random, Noise, Threshold); Seed Attribute (`P`; hidden for Threshold); Noise Size (0.1; Noise only); Threshold (0.5; Threshold only). A point is removed when its attribute value is less than or equal to its threshold: a random 0–1 number from the seed attribute's value, a noise value at `seed / size` with an even 0–1 spread, or the knob.
- **GeoCluster**: Group; Attribute (`index`); Attribute Type (Integer, String); Probabilities list (default two rows of Probability 1; a Value column shows for String); Size (1); Roughness (0); Blur Amount (1), the share of points that are displaced; Blur Radius (0), how far; Visualize (off), which writes a random `Cd` per value; Seed (3; shown with Visualize).
- **GeoPrototypes** (inputs Points, Prototypes; each primitive of Prototypes is one prototype): a repeatable Groups list, applied in order, each with Points Group; Point Index (Index, Name or Path Attribute) and that attribute's name (`index`, `name`, `path`); Prototypes Group; Prototype Index (Random, Index, Name or Path Attribute) with Seed (0) or the attribute's name.
- **GeoPointTransform**: Group, then:
  - Direction: Initialize Direction (on), Up (0,1,0), Use Up Attribute + Up Attribute (`up`), Direction (0, from -1 to 1).
  - Translation: Translate, Variance, Use Ramp + Probability, Snap To Surface (off), Maximum Points (10), Maximum Distance (1).
  - Rotation: Rotation, Step, Variance, Use Ramp + Probability.
  - Scale: Scale (1), Lock Ratio (XYZ, XZ, None), Variance (one value, XZ and Y, or a vector, by Lock Ratio), Use Ramp + Probability.
  - Randomness: Method (Random, Noise), Seed Attribute (`P`), Noise Size (0.1), Visualize Noise (off; writes `Cd`).
- Docs page, icon and tab-menu entry for each node.

**Out:**
- Copying geometry onto the points: GeoCopyToPoints. Instancing on a USD stage: GeoToUSD and M793 - USD Scatter Instances.
- Culling by camera: M1115 - Frustum Culling.
- Separating points that overlap: relax in M742 - GeoScatter Houdini Parity, overlap removal in M792 - Instance Overlap Removal.

**Edge cases:**
- GeoPrune with a missing Attribute: node error naming it; nothing is removed. A missing Seed Attribute errors the same way. Mask 0 always removes and mask 1 never does.
- GeoPrune drops primitives left without points; those that keep some points lose only the pruned ones.
- GeoCluster with every probability 0, or an empty list: node error. One row gives every point the first value.
- GeoPrototypes with a name or path that matches no prototype, or an empty Prototypes Group: those points are left unchanged and one warning gives the count.
- GeoPointTransform without `N`: up is used as the normal, with a node warning. `N` parallel to up: another side axis is chosen, never NaN.
- Snap To Surface with no neighbour in range: the point keeps its original position before the vertical offset is added.

## Decisions

- 2026-12-26 — One node per tool, not folded into GeoDelete or GeoAttribRandomize (user).
- 2026-12-26 — Random prototype choice is keyed on the `id` attribute when present, else the point number, as GeoAttribRandomize does, so pruning upstream does not reshuffle prototypes. The source always uses the point number (planner).
- 2026-12-26 — GeoCluster maps its noise through that noise's measured distribution, so the shares of points match the probabilities whatever the roughness (planner, from the source's lookup table).
- 2026-12-31 — All tasks implemented in cda1b4c91c on milestone/m1114-point-prune-cluster-and-transform (unbuilt; verified in the combined F48 gate). Deviations: GeoPrune deletes in Degenerate mode; GeoUniformNoise samples on a slightly rotated axis so axis-plane points spread evenly; GeoCluster/GeoPrototypes rows use NativeKnobRepeat; GeoPrototypes Name/Path mode errors when prototypes lack name/path; GeoPointTransform drops `orient` after converting to N/up, one random draw drives Translate/Rotate/Scale, forward is world +Z orthogonalised (+X when near-parallel).

## Phase 1114.1: Prune and cluster

- [x] M1114.P1.T1 — Uniform point noise helper
  - files: `Engine/Geo/GeoUniformNoise.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/GeoUniformNoise_Test.cpp` (new)
  - approach: Perlin fBm through `NoiseCore` with roughness and octaves as parameters, passed through a cumulative table built once per roughness from 64k fixed sample positions, so the output is evenly spread over 0–1. Also a function giving three independent random 0–1 numbers from an attribute value's bits, built on `geoRandomBits`. All three nodes that need randomness use this file.
  - verify: gtests: over 100k positions each tenth of 0–1 holds 10% ± 2% of the noise values at roughness 0 and 0.5; the noise is continuous; equal attribute values give equal random numbers.
  - size: M

- [x] M1114.P1.T2 — GeoPrune node
  - files: `Engine/Nodes/Geometry/GeoPrune.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoPrune.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoPrune_Test.cpp` (new)
  - approach: the knobs and rule under Scope In, evaluated on the selected points only; delete points through the same builder path GeoDelete uses.
  - verify: gtests: mask 0.3 on 100k points keeps 30% ± 1% with Random and 30% ± 3% with Noise; Threshold 0.5 keeps exactly the points above it; deleting unrelated points upstream does not change which of the rest are kept; a missing attribute errors.
  - size: M

- [x] M1114.P1.T3 — GeoCluster node
  - files: `Engine/Nodes/Geometry/GeoCluster.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoCluster.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoCluster_Test.cpp` (new)
  - approach: normalise the probabilities. For each point, take `pos = P / size`, displaced by Blur Radius in a random direction for a Blur Amount share of points. Walk the rows: row i wins when the uniform noise at an offset for that row is below `p_i / remaining`; else subtract `p_i` and go on; the last row takes the rest. Write the row number, or its Value for String. Visualize writes a random colour per value.
  - verify: gtests: rows 1:1:2 give 25/25/50% ± 3% over 100k points in a 100-unit square; neighbours 0.01 apart share a value over 95% of the time with Blur Radius 0; String writes the values; Visualize gives one colour per value.
  - size: M

## Phase 1114.2: Prototypes and transform

- [x] M1114.P2.T1 — GeoPrototypes node
  - files: `Engine/Nodes/Geometry/GeoPrototypes.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoPrototypes.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoPrototypes_Test.cpp` (new)
  - approach: number the Prototypes input's primitives. For each Groups row, collect the prototypes in Prototypes Group, pick one per selected point (randomly by seed, or by matching the point's index, name or path), and write that prototype's number, `name` or `path` to the chosen point attribute. Numbers always refer to the whole Prototypes input, so they work as GeoCopyToPoints' piece attribute.
  - verify: gtests: Random over four prototypes gives 25% ± 2% each on 10k points; a row restricted to two prototypes only uses those two; matching by name writes the right index; an unknown name warns with a count; feeding the result to GeoCopyToPoints with Piece Attribute `index` copies the chosen prototype.
  - size: M

- [x] M1114.P2.T2 — GeoPointTransform direction and randomness
  - files: `Engine/Nodes/Geometry/GeoPointTransform.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoPointTransform.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoPointTransform_Test.cpp` (new)
  - approach: all knobs, with this task's sections working. Initialize Direction blends the growth axis from the surface normal (0) to up (1) or to minus up (-1), writes it to `up`, and writes a perpendicular forward to `N`; off keeps the incoming `N` and `up`. Randomness gives each point three 0–1 numbers from T1's helper, by Random or Noise; Visualize Noise writes them to `Cd`.
  - verify: gtests: on a tilted grid Direction 0 gives `up` equal to the surface normal, 1 gives world up, 0.5 halfway; `N` is always unit length and perpendicular to `up`; a missing `N` warns and still works.
  - size: M

- [x] M1114.P2.T3 — GeoPointTransform translate, rotate and scale
  - files: `Engine/Nodes/Geometry/GeoPointTransform.cpp`, `Tests/GeoPointTransform_Test.cpp`
  - approach: each section maps the random numbers through its Probability ramp when Use Ramp is on.
    - Translate and rotate: `value ± variance / 2`, in each point's own frame (side, up, forward), with rotation rounded down to Step.
    - Snap To Surface: move sideways, replace the position with the average of up to Maximum Points input points within Maximum Distance, then add the vertical offset.
    - Scale: multiply `pscale` by Scale, and by `1 + r * variance` for XYZ; XZ and None write their factors to `scale` instead.
  - verify: gtests: Translate Y 1 moves along the point's up; Rotation Y Variance 360 with Step 90 gives four headings only; XZ lock keeps `scale` x equal to z; a ramp that is 0 everywhere gives the minimum for every point; Snap To Surface keeps points on a hilly grid within the point spacing of it.
  - size: M

- [x] M1114.P2.T4 — Parameter audit
  - files: report only (PR body); the four node headers, this milestone's Scope In
  - approach: tabulate every parameter listed under Scope In against the knob, its default and its behaviour; flag any gap.
  - verify: the table covers every listed parameter with no unexplained gap.
  - size: S

**Verification gate:** release build, full ctest including the five new tests; the audit table is in the PR body with no gaps; no docs page, tooltip or comment names the source tools or Houdini; UAT collected at F48 - Scatter Toolkit.
- 2026-12-31 — Gate 2 fix (15a9188415): GeoUniformNoise mixes the full field number into the seed, so Prune's and Transform's fields no longer give the same noise; GeoCluster rows use the repeat-group knob pattern (PM).
- 2027-01-01 — Merged into feature/f48-scatter-toolkit with F48 batch 1: PR #912 as 4b74be6445 (gate 4 53002427493 and PR CI 53016868866 green) (PM).
