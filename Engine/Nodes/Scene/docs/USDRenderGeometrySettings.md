# USDRenderGeometrySettings

Tolerance: none recorded.

Sets how renderers treat geometry, prim by prim: which rays see it, whether it
is cut out of the image or catches shadows, whether it is motion blurred, how
finely it is subdivided and which of its sides render. The settings are
written as overs in the node's own layer, so the layers it reads are not
touched.

Cycles and MoonRay read the settings. Storm, the viewer's renderer, ignores
them all: the viewer shows the prims as before, and the change appears only in
a USDRender with Cycles or MoonRay.

Prim Pattern picks the prims, by path or pattern as in the other scene nodes.
Prims that are not imageable, such as materials and shaders, are left out;
with nothing matched the scene passes through unchanged and the node warns.

## Inheritance

The settings are written as constant primvars on the matched prims. A prim's
descendants inherit them unless they carry their own, so matching an Xform or
a Scope sets every gprim under it. A descendant set by another node downstream,
or by the scene itself, keeps its own value.

## Authored settings

Every setting has a toggle beside its value:

- On, the setting is authored: the node writes its value to the matched prims,
  which can force a default value over one an upstream node set.
- Off, the node leaves the setting alone and whatever the prims already
  carry, or the renderer's own default, applies.

Editing a value turns its toggle on. Every value but Holdout can be animated.

## Visibility

Each toggle says whether one kind of ray sees the prims. A prim hidden from one
kind of ray is still seen by the others, so a prim hidden from the camera still
casts shadows and shows in reflections. All are on by default, and Cycles and
MoonRay read them all.

- Camera: rays from the camera.
- Shadow: shadow rays, so off the prims cast no shadows.
- Diffuse: diffuse bounces, so off the prims light no other surface
  indirectly. MoonRay hides them from diffuse reflection and diffuse
  transmission.
- Glossy: glossy and mirror reflections. MoonRay hides them from glossy
  reflection and mirror reflection.
- Transmission: rays through refractive surfaces. MoonRay hides them from
  glossy transmission and mirror transmission.
- Volume Scatter: rays scattered inside volumes.

## Holdout And Shadow Catcher

- Holdout cuts the prims out of the image: where the camera sees them, the
  image is transparent, while their shadows, reflections and bounce light stay.
  Use it for objects a plate already shows. Cycles and MoonRay.

  For MoonRay a holdout is a material, so the node binds each gprim at or under
  a matched prim to a variant of its material. The variant sits next to the
  original, is named after it with `_holdout` added, takes everything from the
  original and is marked as a holdout; MoonRay renders it as the original for
  every ray but the camera's. The binding keeps the original's purpose and
  strength. When that binding is on an ancestor, is stronger than descendants
  and the pattern matches the ancestor, the ancestor's binding is rebound
  instead. When it is a collection binding, such as the one USDAssignMaterial
  authors, the node adds a collection binding of its own next to it, ordered
  ahead of it and holding only the matched gprims, so the gprims the pattern
  does not match keep the original material. A variant an upstream node
  already made for the same material is reused. A gprim bound to no material
  gets a holdout material in a `HoldoutMaterials` scope under the stage's
  default prim (or at the root when there is none), with the look each renderer gives a gprim with no material,
  so its shadows and bounce light do not change in either renderer.

  Some gprims cannot be rebound, and the node warns and names them: gprims
  inside a native instance, and gprims whose material is decided by a direct
  stronger-than-descendants binding on an ancestor the pattern does not match.
  A material with no surface shader, such as a volume-only material, cannot
  be made a holdout: MoonRay ignores it and logs a warning naming the
  material.

  Holdout cannot be animated, and turning it off does not undo a holdout an
  upstream node set for MoonRay.

- Shadow Catcher makes the prims catch the shadows other objects cast on them,
  and otherwise hides them, for compositing the shadows over a plate. Cycles
  only: MoonRay has no shadow catcher yet.

  Cycles puts the caught shadow in the `cycles:shadow_catcher` AOV, which a
  USDRender can output. It is a multiplier: 1 where the catcher is unshadowed
  and darker where shadow falls, so multiplying a plate by it lays the shadows
  over the plate. With a shadow catcher in the scene, the color output leaves
  the catcher itself transparent.

## Motion

- Motion Blur, on by default, lets the prims blur when the render has motion
  blur on. Off, Cycles renders the prims without blur, deformation and
  transform alike. MoonRay stops only the blur of their deformation: a prim
  whose transform moves still blurs.

## Subdivision

These replace the render's own subdivision settings for the prims. They apply
only to meshes the render subdivides.

- Dicing Rate multiplies the render's dicing rate for the prims: below 1 is
  finer, above 1 coarser. Cycles only.
- Max Subdivision Level is the most times a face may be split in half along
  each side. Cycles only.
- Mesh Resolution is how many times each side of a face is split, at most.
  MoonRay only.
- Adaptive Error is the largest distance, in pixels, the tessellation may stray
  from the smooth surface. With 0, every face is split Mesh Resolution times.
  MoonRay only.

## Cycles

- Shadow Terminator Shading Offset pushes the shading towards the light to
  soften the faceted line between light and shadow that low-polygon,
  smooth-shaded meshes show.
- Shadow Terminator Geometry Offset starts shadow rays off the surface as if
  the mesh were smooth, which removes the jagged shadow terminator on
  low-polygon meshes.
- Caustics Caster lets the prims cast caustics: light they refract or reflect
  into sharp patterns on a caustics receiver.
- Caustics Receiver lets the prims receive caustics.

A light lights caustics only with its Caustics toggle on, in USDLight.

## MoonRay

- Double Sided is which sides of the prims' surfaces render: Two Sided, the
  default, renders both; Single Sided only the side the normals face; and Mesh
  Default follows each mesh's own double-sided flag.
