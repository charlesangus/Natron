# GeoBend

Tolerance: none recorded.

GeoBend bends, twists, tapers and stretches points about a capture axis, and can limit the deformation to the capture region.

## Capture region

**Capture Origin**, **Capture Direction** and **Capture Length** define the region the deformation is measured along: it starts at the origin and runs along the direction for the length. The direction need not be unit length. **Group** limits which points are deformed; empty is every point.

With **Limit Deformation to Capture Region** on, points before the start or past the end follow the frame at that end rigidly. Off, bend, twist and taper continue past the ends.

## Deformation

**Bend** is the angle in degrees the axis turns through over the capture length. The axis curves into an arc as long as the stretched capture length, so a unit length bent by 90 degrees has a radius of 2/pi.

The axis curves toward the **Up Vector** (the part of it across the direction) when **Use Up Vector** is on. Off, an arbitrary direction across the axis is used.

**Twist** turns the cross-section about the axis by that many degrees over the capture length. **Taper** is the scale across the axis at the end of the region; it is 1 at the start and changes linearly. **Squash Stretch** scales the region along the axis, and **Volume Preservation** scales the cross-section by the inverse square root of that, in proportion, so 1 keeps the volume constant.

## Vectors

**Modify Vectors** rotates the normals and the other vector typed point attributes with three components by the rotation of the local frame at each point, so they keep facing the same way relative to the surface. Taper and stretch do not change them.
