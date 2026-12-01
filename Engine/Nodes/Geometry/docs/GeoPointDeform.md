# GeoPointDeform

Tolerance: none recorded.

GeoPointDeform deforms the Geometry input by how a point cloud moves from the Rest Points input to the Deformed Points input, for example a low resolution proxy driving a detailed model. Both point inputs must have the same points, matched by point number.

## Capture

Each point in **Group** (empty is every point) is captured by the nearest **Max Points** rest points within **Radius**. A point captured by fewer than **Min Points** takes that many nearest rest points however far they are, which can tear the result but leaves no point behind.

**Falloff** sets how a rest point's weight falls with its distance: **Inverse Distance** weighs one over the squared distance, **Elendt** a smooth metaball kernel that reaches zero at the radius. The weights of a point sum to 1.

With a **Piece Attribute** (a string or integer point attribute on both the Geometry and the Rest Points), points are captured only by rest points with the same value, so separate pieces deform independently.

The weights depend only on the selected points' positions, the piece attribute, the rest points and these settings. They are captured once and kept, so animating only the deformed points re-applies them without capturing again.

## Deformation

Each rest point gets a local transform from how its nearest rest points moved relative to it. With **Rigid Projection** on it is a rotation; off, it is the linear transform that best fits that motion, including stretch and shear. A point moves to the weighted blend of where its capture points' local transforms carry it, so a rigid motion of the point cloud, rotation included, moves the geometry rigidly.

**Deform Normals** transforms the N point attribute with the local transforms, keeping its length. **Deform Orient** rotates the orient point attribute (a quaternion x y z w) by the blended rotations.

**Enable Mask** scales the deformation by **Mask**, multiplied per point by the first component of **Mask Attribute** when it is set: 0 leaves a point where it is, 1 deforms it fully.
