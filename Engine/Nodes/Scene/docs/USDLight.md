# USDLight

Authors a UsdLux light at Prim Path (default `/` and the node's name, such as `/USDLight1`, following renames until the path is edited). Light Type picks the prim:

| Light Type | Prim | Own knobs |
|---|---|---|
| Distant | `DistantLight` | Angle |
| Sphere | `SphereLight` | Radius, Treat As Point |
| Rect | `RectLight` | Width, Height, Texture File |
| Disk | `DiskLight` | Radius |
| Cylinder | `CylinderLight` | Radius, Length, Treat As Line |
| Dome | `DomeLight` or `DomeLight_1` | Texture File, Texture Format, Guide Radius, Pole Axis, Portals |
| Portal | `PortalLight` | Width, Height |

The node is a scene source: its only inputs are the optional Filter inputs (see Filter
Inputs). Combine it with other scenes through USDMerge, or put it under a USDXformPrim. A knob that does not belong to the chosen type is
hidden and authors nothing; its value stays on the node, so switching back finds it again.

To turn meshes or volumes already in a scene into lights, use USDGeometryLight, which
has this node's light inputs.

The transform knobs, animation and prim path rules are those of USDCamera. Every
knob can be animated, as time samples, except the choices (Light Type, Visible In Render,
Texture Format, Pole Axis), Enable Shaping, Caustics and the files (Texture File, Shaping IES File).

## Panel

The Controls tab holds Prim Path, Light Type, Color, Intensity, Exposure, Normalize and
Light Group, then four groups:

- **Shape** (open): the size and form inputs of the chosen Light Type, listed in the
  table above.
- **Color Temperature** (open): Enable Color Temperature and Color Temperature.
- **Contribution** (closed): Diffuse, Specular, Visible In Render and Caustics.
- **Transform** (open): Translate, Rotate, Scale, Uniform Scale and Rotate Order.

The Shaping And Shadow tab holds Filters, then the Shaping and Shadow groups, both open.

## Inputs on every type

- Color, Intensity, Exposure and Normalize are `inputs:color`, `inputs:intensity`,
  `inputs:exposure` and `inputs:normalize`. Normalize is on by default, so Intensity alone
  sets the brightness whatever the light's size: UsdLux scales an unnormalized light's power
  by its area, or for a distant light by its solid angle, which leaves a 0.53 degree distant
  light of Intensity 1 about 7e-5 as bright as a normalized one. Color is in the project
  working space and written unchanged; the node does no colour conversion.
- Light Group (empty by default) names the light group the light belongs to, so a renderer
  that splits its lighting by group can render this light's contribution to a layer of its
  own. USDRenderSettings lists every group on its input stage in each renderer's Light
  Groups list. A non-empty name is written to three string attributes, one for each reader:
  `inputs:lightgroup`, the shared one, `inputs:cycles:lightgroup`, which Cycles reads, and
  `moonray:label`, which MoonRay reads as the label the light's contribution is separated
  by. Line breaks in the name are dropped. Empty writes none of them. Lights that share a name share a group. The name is not
  animated.
- Diffuse and Specular (default 1) are `inputs:diffuse` and `inputs:specular`, multipliers
  on the light's effect on diffuse and specular reflection.
- Enable Color Temperature (default off) is `inputs:enableColorTemperature`. Color
  Temperature (default 6500 kelvin, shown only while Enable Color Temperature is on) is
  `inputs:colorTemperature`, and is authored only while Enable Color Temperature is on
  (or animated, since it may turn on at some frame).
- Visible In Render is Default, On or Off. Default authors nothing and leaves it to the
  renderer: a dome's environment shows as the background and every other light stays
  hidden. On and Off author `visibleInPrimaryRay`. The light still illuminates the scene
  when hidden. A dome is hidden through the render setting, so Off on one dome hides the
  environment behind every dome of the scene.
- Caustics, off by default, authors `inputs:cycles:light:use_caustics` true when on,
  and nothing when off. Only Cycles reads it: the light then produces caustics
  (manifold next-event estimation) through objects set as Caustics Caster onto
  objects set as Caustics Receiver, which USDRenderGeometrySettings authors. Cycles
  renders no caustics unless the scene has a caustics light, a caster and a
  receiver.

## Types

**Distant.** Angle (default 0.53 degrees) is `inputs:angle`, the angular diameter. The
light shines along the prim's -Z axis.

**Sphere.** Radius (`inputs:radius`) and Treat As Point (`treatAsPoint`), a hint that renderers
which benefit from non-area lighting may treat the light as a point (a zero-radius sphere);
area-only renderers can disregard it.

**Rect.** Width and Height (`inputs:width`, `inputs:height`) in the prim's XY plane,
facing -Z. Texture File (`inputs:texture:file`) maps an image over the area.

**Disk.** Radius (`inputs:radius`) of a circle in the prim's XY plane, facing -Z.

**Cylinder.** Radius and Length (`inputs:radius`, `inputs:length`) of a tube along the
prim's X axis, emitting outwards, and Treat As Line (`treatAsLine`), a hint that renderers
which benefit from non-area lighting may treat it as a line (a zero-radius cylinder);
area-only renderers can disregard it.

**Dome.** Light from a sphere at infinity.
- Texture File is `inputs:texture:file`, authored whether or not it resolves. When it does
  not resolve, the node sets a persistent warning naming the path and the light renders
  untextured; the warning clears once the path resolves or the type changes. A Rect's
  Texture File warns the same way.
- Texture Format is `inputs:texture:format`: Automatic (`automatic`), Lat-Long
  (`latlong`), Mirrored Ball (`mirroredBall`), Angular (`angular`) or Cube Map Vertical
  Cross (`cubeMapVerticalCross`).
- Guide Radius (`guideRadius`, default 100000) is the radius of the sphere a viewer draws
  the dome as; it does not change how the dome lights the scene.
- Pole Axis picks the axis the texture's poles lie on. Scene authors a `DomeLight`, which
  follows the stage's up axis. Y and Z author a `DomeLight_1` with the uniform `poleAxis`
  set to `Y` or `Z`, whatever the stage's up axis; `poleAxis` is a uniform attribute, so
  it cannot be animated. Switching Pole Axis re-defines the prim's type in the node's layer.
- Portals is a prim pattern for the `portals` relationship. A plain path is authored as a
  target as given, since portals normally come from other nodes in the graph. A plain path
  that exists in this node's own layer but is not a `PortalLight` is skipped, with a
  warning naming it. A wildcard pattern matches only prims in this node's own layer, so
  it can match only a portal this node authors; a match that is not a `PortalLight` is
  skipped, with a warning naming the first.

**Portal.** Width and Height (`inputs:width`, `inputs:height`) of a rectangle in the
prim's XY plane through which a dome's environment enters, such as a window, so the
renderer samples the dome where its light can reach the scene. A portal emits no light
of its own. MoonRay has no portal light; USDRender warns that it ignores one. See Renderer support.

## Filters

Filters is a prim pattern for the light's `filters` relationship, on the Shaping And
Shadow tab and shown for every Light Type. It attaches the light filters USDLightFilter
authors, so the filters modify this light.

- A plain path is authored as a target as given, since filters normally come from other
  nodes in the graph, merged in downstream.
- A wildcard pattern matches only prims in this node's own layer. A match that is not a
  light filter is left out, with a warning naming the first.
- Blank authors nothing.

Whether the filters change the render depends on the renderer; see USDLightFilter.

## Filter Inputs

Filter1 to Filter16 take light filters, such as those USDLightFilter authors, and attach
them to the light in one step. A new connector appears as each one is connected.

- Each light filter in an input's scene is placed under the light, keeping its name: a
  filter at `/World/Barn` on a light at `/Key` becomes `/Key/Barn`. Filters of the same
  name are renamed with a number, such as `/Key/Barn_1`. A filter nested under another
  filter comes along with it.
- Nothing else in the input's scene is placed: geometry merged in with a filter is left
  out, so it is not copied under the light.
- A placed filter is a child of the light, so its transform is relative to the light and
  follows it.
- Every light gets its own copy of a filter connected to it. To share one filter between
  lights, merge it into the scene and name it in Filters instead. A node connected to two
  Filter inputs gives the light its filters once.
- The light's `filters` relationship lists the Filters targets first, then the light
  filters of Filter1, Filter2 and so on, in the order each scene holds them. A filter
  already listed is not listed again.
- An input whose scene holds no light filter is left out, with a warning naming the
  input, such as "Filter2 holds no light filter".
- Includes, Excludes, Projector and the other relationships of a placed filter keep the
  paths they name, so they still point at the geometry of the scene around the light
  wherever the filter sat in its own scene. A path to another filter placed from the
  same input, such as a Combine filter's members, follows that filter under the light.
- With no Filter input connected the light is authored exactly as without them.
- A disabled light outputs nothing, whatever its Filter inputs hold.

## Shaping

The Shaping group, on the Shaping And Shadow tab, is hidden for Distant, Dome and Portal. Enable Shaping (default off)
applies `ShapingAPI`; while it is off nothing in the group is authored, whatever the
hidden values hold.

- Shaping Cone Angle (`inputs:shaping:cone:angle`, default 90) is the angle in degrees from the
  light's -Z axis to the edge of its cone. 90 or more leaves the light unconfined and the
  viewer draws no cone.
- Shaping Cone Softness (`inputs:shaping:cone:softness`, default 0) is the fraction of Shaping Cone Angle,
  in from the edge, where the light starts to fade.
- Shaping Focus (`inputs:shaping:focus`, default 0) concentrates the emission towards -Z.
  Shaping Focus Tint (`inputs:shaping:focusTint`, default black) is the colour off axis.
- Shaping IES File (`inputs:shaping:ies:file`) is an IES profile, authored whether or not it
  resolves, with the same persistent warning as an unresolved texture. Shaping IES Angle Scale
  (`inputs:shaping:ies:angleScale`, default 0) scales the latitude before
  sampling: positive scales from theta 0 and negative from 180 degrees, a magnitude below 1
  shrinks the angular range the profile covers and above 1 grows it, and 0 leaves it
  unchanged. Shaping IES Normalize (`inputs:shaping:ies:normalize`, default off) scales the profile
  by its total power over all solid angle, preserving the light's overall energy output.

## Shadow

Each input of the Shadow group has its own Authored toggle, off by default, shown beside
it. An input is authored only while its toggle is on, and `ShadowAPI` is applied only once
at least one toggle is on. Editing an input turns its toggle on.

- Shadow Enable (`inputs:shadow:enable`, default on)
- Shadow Color (`inputs:shadow:color`, default black)
- Shadow Distance (`inputs:shadow:distance`, default -1, no limit)
- Shadow Falloff (`inputs:shadow:falloff`, default -1, no falloff)
- Shadow Falloff Gamma (`inputs:shadow:falloffGamma`, default 1)

## Renderer support

Each renderer reads a subset of the light inputs. The table describes the renderers
with Light Unit Parity on, its default (see USDRenderSettings). An input a renderer
ignores renders as if it were not authored, and no error is raised. Natron Utility is
the reference and is not listed. The Shaping rows hold for a Sphere light and the other
rows for every light type; the notes below give the exceptions for other light types.

| Input                                        | Storm      | Cycles    | MoonRay   |
| -------------------------------------------- | ---------- | --------- | --------- |
| Cylinder, plain and normalized               | yes        | no        | yes       |
| Color Temperature                            | yes        | yes       | yes       |
| Diffuse                                      | yes        | only at 0 | only at 0 |
| Specular                                     | yes        | only at 0 | only at 0 |
| Shaping Cone Angle                           | yes        | yes       | yes       |
| Shaping Cone Softness                        | no         | yes       | yes       |
| Shaping Focus                                | yes        | yes       | no        |
| Shaping Focus Tint                           | no         | yes       | no        |
| Shaping IES File                             | no         | yes       | no        |
| Shaping IES Angle Scale                      | no         | yes       | no        |
| Shaping IES Normalize                        | no         | yes       | no        |
| Shadow Enable                                | no shadows | yes       | yes       |
| Shadow Color                                 | no shadows | no        | no        |
| Shadow Distance                              | no shadows | no        | yes       |
| Shadow Falloff                               | no shadows | no        | no        |
| Shadow Falloff Gamma                         | no shadows | no        | no        |
| Dome Texture Format: Automatic               | yes        | yes       | yes       |
| Dome Texture Format: Lat-Long                | yes        | yes       | yes       |
| Dome Texture Format: Mirrored Ball           | no         | yes       | no        |
| Dome Texture Format: Angular                 | no         | no        | no        |
| Dome Texture Format: Cube Map Vertical Cross | no         | no        | no        |

- Storm casts no shadows from scene lights, so every Shadow input has no effect there.
- Cycles has no cylinder light. A Cylinder lights nothing, and a scene with no other
  light renders under Cycles' grey world fallback.
- On Cycles and MoonRay, Diffuse and Specular switch the contribution off at 0 and
  nothing else. Any other value renders at full strength.
- Storm ignores Shaping Cone Softness: the cone has a hard edge.
- Storm applies Shaping Cone Angle and Shaping Focus to Sphere, Disk and Rect lights, but not to a
  Cylinder, which stays unshaped.
- Cycles applies Shaping Cone Angle and Shaping Cone Softness to Sphere lights only; a shaped Disk, Rect
  or Cylinder keeps its full spread.
- Cycles ignores Diffuse and Specular on a Dome.
- MoonRay renders any light with a Shaping Cone Angle below 90 as its spot light, a disk, so a
  shaped Rect or Cylinder loses its own shape.
- MoonRay's spot light has no Shaping Focus, so it ignores Shaping Focus Tint too. Storm has Shaping Focus but
  not Shaping Focus Tint.
- Only Cycles reads IES profiles. On Storm and MoonRay the light renders without one.
- Shadows are always black on Cycles and MoonRay: Shadow Color has no effect. Cycles
  also casts shadows at any distance and with any falloff. MoonRay honours Shadow
  Distance but not Shadow Falloff or Shadow Falloff Gamma.
- A Lat-Long dome texture works on every renderer, and Cycles also reads Mirrored Ball.
  Convert any other format to Lat-Long first; a conversion node is planned. Left
  unconverted, an Angular or Cube Map Vertical Cross texture lights the scene with the
  wrong colours and levels.

## Viewer guides

The viewer draws a guide for every light, imported ones included. A Portal is drawn as
its rectangle with ticks pointing inwards. A light with `ShapingAPI` and a Shaping Cone Angle
below 90 gains a cone: a circle at the guide's display length joined to the light by four
lines, and, while Shaping Cone Softness is above 0, a second dashed circle where the fade starts,
at Shaping Cone Angle times one minus Shaping Cone Softness.

Tolerance: none recorded.
