# USDConstraint

Attaches the prims of its scene input that Prim Pattern names to a target prim,
and re-computes the attachment at every frame. Type picks how:

- Parent: the prims follow the target as if they were parented to it.
- Aim: the prims turn to look at the target (or at a point in world space).
- Follow Path: the prims move along a BasisCurves target.

Prim Pattern is a list of absolute prim paths separated by spaces, whose names may
use `*` (any run of characters) and `?` (any one character). Only active, defined
prims that can hold a transform match, cameras and lights included. The node does
not touch colour.

The node has two inputs. Scene is the stage that is edited and, with Target Source
First Input, the stage the target is read from. Target is optional: with Second
Input chosen, Target Prim (and Up Prim and Look At Prim, through their sources) is
read from it, and its world space is taken to be the Scene input's.

## Knobs by Type

Knobs that do not apply to the chosen Type are hidden; a knob's visibility also
follows its mode, as the lists below say.

Every Type:

- Type: Parent, Aim or Follow Path.
- Prim Pattern: the prims to constrain.
- Target Source: First Input, Second Input or Position. Position is for Aim only
  and hides Target Prim and Hide Target.
- Target Prim: the prim the matches are attached to.
- Hide Target: authors `visibility = invisible` on the target prim in the output.
  It is shown and applies only when the target comes from First Input.

Parent:

- Position, Rotation, Scale, Shear: the components taken from the target. Off
  components keep the prim's own world value. The matrix is split into translate,
  rotate, scale and shear and put back together, so a transform that cannot be
  split on some frame keeps the prim's own and the node warns.
- Maintain Offset: keeps each prim where it is at Reference Frame and moves it with
  the target from there, rather than snapping it onto the target. The offset is the
  inverse of the target's world transform at Reference Frame times the prim's world
  transform at that frame. On by default for Parent.
- Reference Frame: shown while Maintain Offset is on; default is the project's
  first frame. A frame outside the project range is read from the scene all the
  same.
- Target Offset: a translation in the target's own space, applied to the target
  before the prims follow it. Animatable.
- Relative Offset: reads the target at a shifted time, so the prims lag behind or
  lead it. With it on:
  - Offset Method: By Frame or By Time.
  - Offset Frame: frames added to the current frame (negative lags, positive
    leads). Shown for By Frame.
  - Integer Frames: rounds Offset Frame to a whole number. Shown for By Frame.
  - Offset Time: seconds added to the current time. Shown for By Time.

Aim:

- Target Position: a point in world space, shown when Target Source is Position.
  Animatable.
- Target Offset: as for Parent, applied to a target prim.
- Look At Axis: the prim's axis turned towards the target, one of +X, -X, +Y, -Y,
  +Z, -Z. Default -Z, the axis USD cameras and lights look down.
- Look Up Axis: the prim's axis turned towards the up vector, same choices. Default
  +Y. It must not lie on the line of Look At Axis.
- Up Vector Mode: X Axis, Y Axis, Z Axis (world axes), From Primitive or Custom.
  Default Y Axis.
- Up Vector: the world-space direction for Custom. Animatable.
- Up Source: First Input or Second Input, shown for From Primitive.
- Up Prim: for From Primitive, the up direction is from the prim towards this
  prim's origin.
- Twist: a turn about the look-at direction, in degrees.

Maintain Offset is off and hidden for Aim.

Follow Path:

The target is a BasisCurves prim; its first curve is sampled in world space, for
linear curves and for bezier, bspline and catmullRom bases, whether nonperiodic,
periodic or pinned. A periodic curve wraps Path Position; the normalized
parametrizations clamp to 0 to 1 on a nonperiodic curve.

- Parametrization: Normalized Distance (0 to 1, evenly by length), Normalized Knots
  (0 to 1, evenly by point), Distance From Start, Distance From End or Distance
  Point Attribute. Default Normalized Distance.
- Distance Attribute: for Distance Point Attribute, the primvar whose values Path
  Position is searched in: a float primvar, or the X of a float3 one.
- Path Position: where along the curve the prims sit, in the units Parametrization
  gives. Animatable.
- Maintain Offset: keeps each prim's offset from the placed position at Reference
  Frame. Off by default for Follow Path.
- Reference Frame: as for Parent.
- Look At Mode: None (the prims keep their own rotation), Along Path, Direction
  Attribute From Path or From Primitive. Default Along Path.
- Direction Attribute: for Direction Attribute From Path, a vector primvar of the
  curve that Look At Axis follows.
- Look At Source and Look At Prim: for From Primitive, Look At Axis points at the
  prim's origin.
- Look At Axis and Look Up Axis: as for Aim; with Along Path, Look At Axis follows
  the direction of travel.
- Look Up Mode: Up Attribute From Path, Along Path, X Axis, Y Axis, Z Axis, From
  Primitive or Custom. Default Y Axis.
- Up Attribute: for Up Attribute From Path, a vector primvar of the curve.
- Up Vector, Up Source and Up Prim: as for Aim, shown for Custom and From
  Primitive.
- Roll: a turn about the look-at direction, in degrees, to bank the prims.
  Animatable.
- With Look At Mode None the prims keep their own rotation, so the Look At and
  Look Up knobs and Roll are hidden.

Changing Type sets Maintain Offset to the new Type's default (on for Parent, off
otherwise) as part of the same undoable edit. Loading a project keeps the saved
value.

## Authoring

The result is authored as one matrix op named `xformOp:transform:` and the node's
name (with a numeric suffix if the prim already has an attribute of that name),
appended after the prim's own ops. Its value is the change that takes the prim's
world transform on the output (its own ops over its parent's transform, with any
matched ancestor already constrained) to the constrained one, so the prim lands
where the constraint puts it. A rename re-authors the op under the new name.

The prim's own ops stay in its op order with the space they had, so the handles
of the node that authors them, a USDEditTransform or the prim's creator, still edit
that node's values in the viewer: moving an aimed prim upstream moves it, and the
aim follows from its new position. What the constraint sets (the orientation of an
aim, every component of a full Parent) is overridden whatever the upstream values.

A prim whose world transform on the output cannot be inverted on some frame (a zero
scale, for example) has no such change. Its result is authored as its world matrix
behind `!resetXformStack!`, which discards its own ops and its parent's transform.

To offset a prim after it is constrained, put a USDEditTransform after this node
with Mode set to Append. Append adds its op after this node's op, so it acts in the
constrained space: a Translate of 0, 0, -2 on a prim aimed at its target moves it
two units along the look direction.

## Time sampling

When nothing that applies varies, the node authors default values. When any knob
that applies is animated, or the world transform of the prim, the target, the up
prim or the look-at prim varies (including through their ancestors), or the path's
points vary, it authors a time sample at every frame of the project range, as in
USDCamera. Relative Offset reads the target at the frame plus the offset, so it
also samples every frame. A frame loop checks for a cancel at each frame.

The authored layer is keyed on the computed matrices, so an upstream edit that
moves the target or the prim re-authors it and one that moves neither leaves it
unchanged.

## Warnings and errors

Warnings leave the scene passing through unchanged, or constrained as far as it can
be:

- Prim Pattern matches nothing, or Target Prim, Up Prim or Look At Prim is empty:
  the scene passes through unchanged.
- The target, up prim or look-at prim is missing, inactive or cannot hold a
  transform: the warning names it, and says it may be inside an unloaded payload
  when an unloaded ancestor could hold it. The scene passes through unchanged;
  payloads are never loaded to find it.
- Aim or Follow Path with no defined orientation on a frame (the target is at the
  prim, or the up direction is zero or parallel to the look direction): the prim
  keeps the previous frame's orientation (on the first frame, its own rotation) and
  the warning names the frames.
- Parent with a prim or constrained transform that cannot be split into position,
  rotation, scale and shear on some frames (a singular prim or target): those
  frames keep the prim's own transform.
- Follow Path with Maintain Offset and no defined orientation at Reference Frame:
  the offset is measured from an unturned frame, and the warning says so.
- Distance Attribute values that do not increase along the curve: the first
  segment that matches Path Position is used.

Errors set a node error and the scene action fails:

- Target Source is Position with Parent or Follow Path.
- Target Source, Up Source or Look At Source is Second Input and the Target input is
  not connected.
- The target, up prim or look-at prim is a matched prim or lies under one, so the
  constraint would move its own reference.
- Look At Axis and Look Up Axis lie on the same line.
- Distance Attribute, Direction Attribute or Up Attribute is empty where its mode
  needs it, or the primvar cannot be read from the curve.
- The target is not a BasisCurves prim (NurbsCurves and HermiteCurves are named in the
  message), or its curve is empty, has one point or has a vertex count its basis cannot use.
- A pattern entry that is not an absolute path, or USD cannot compose the input or
  author over a match.

Tolerance: none recorded.
