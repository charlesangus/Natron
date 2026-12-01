# GeoPointDeform

Tolerance: none recorded.

GeoPointDeform deforms the Geometry input by how a point cloud moves from the Rest Points input to the Deformed Points input, for example a low resolution proxy driving a detailed model. Both point inputs must have the same points. When both have an integer id point attribute, points are matched by id, so the deformed points may come in any order; every rest id must then appear once in each input. Otherwise they are matched by point number.

## Mode

- **Capture And Deform** (default) captures the points and deforms them.
- **Capture** only captures: it writes the capture attributes (below) and leaves the points where they are.
- **Deform** deforms by the capture attributes already on the Geometry, as a Capture node upstream wrote them, so the capture can be inspected or edited in between. Without them it captures as the other modes do.

The capture attributes are two point array attributes: capturePoints holds the rest points capturing each point (their ids when matching by id, else their point numbers) and captureWeights their weights. A Deform node fails when only one of them is present, when their lengths differ on a point, or when they name a rest point the Rest Points do not have.

## Capture

Each point in **Group** (empty is every point) is captured by the nearest **Max Points** rest points within **Radius**. A point captured by fewer than **Min Points** takes that many nearest rest points however far they are, which can tear the result but leaves no point behind.

**Falloff** sets how a rest point's weight falls with its distance: **Inverse Distance** weighs one over the squared distance, **Elendt** the kernel (1 - t²)² of the distance over the radius, which reaches zero at the radius. The weights of a point sum to 1.

With a **Piece Attribute** (a string or integer point attribute on both the Geometry and the Rest Points), points are captured only by rest points with the same value, so separate pieces deform independently. Without one, **Pre-Separate Pieces** does the same with the Geometry's connected pieces: each rest point belongs to the piece of the Geometry point nearest it. The local transforms of the deformation also use only rest points of the same piece.

The weights depend only on the selected points' positions, the pieces, the rest points and these settings (in Deform mode, on the capture attributes instead). They are captured once and kept, so animating only the deformed points re-applies them without capturing again.

## Deformation

Each rest point gets a local transform from how its nearest rest points moved relative to it. With **Rigid Projection** on it is a rotation; off, it is the linear transform that best fits that motion, including stretch and shear. A point moves to the weighted blend of where its capture points' local transforms carry it, so a rigid motion of the point cloud, rotation included, moves the geometry rigidly.

**Attributes To Transform** names the float point and vertex attributes that move with the points, as a list of names with * and ? wildcards and ^ to leave a name out; the default * takes all of them. Each moves by its type: a point attribute like P, a vector by the local transforms, a normal by their inverse transpose keeping its length, and a quaternion (x y z w) by the blended rotations. N counts as a normal and a four-component orient as a quaternion even without a type; attributes of other types and sizes are left alone. A vertex attribute follows its point.

**Recompute Affected Normals** recomputes the N point attribute on the points of polygons that have both deformed and undeformed points (for example at the edge of the Group), from the polygons around each point, since transformed normals no longer fit there.

**Delete Capture Attributes** (on by default) leaves capturePoints and captureWeights out of the deformed output; off, they are written for use downstream.

**Enable Mask** scales the deformation by **Mask**, multiplied per point by the first component of **Mask Attribute** when it is set: 0 leaves a point where it is, 1 deforms it fully.
