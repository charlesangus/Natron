# USDLightFilter

Authors a light filter prim at Prim Path (default `/` and the node's name, such as
`/USDLightFilter1`, following renames until the path is edited). A light filter modifies
the light that reaches the scene: it is attached to the lights it modifies through the
Filters knob of USDLight, and it can be limited to some prims with Includes and Excludes.

The node has no input and is a scene source. Either connect it to a Filter input of a
USDLight, or combine it with other scenes through USDMerge and name it in the light's
Filters knob; the filter has to be in the same scene as the light that names it, so merge
the two before the renderer.

## Type

| Type | Prim | Renderers that honour it |
|---|---|---|
| Light Filter | `UsdLuxLightFilter` | none, it is authoring only |
| Barn Door, Color Ramp, Combine, Cookie, Cookie V2, Decay, Intensity, Rod, Vdb | `UsdLuxLightFilter` with `moonray:class` | MoonRay |

Light Filter is a plain `UsdLuxLightFilter`. It has no inputs of its own, so no renderer
changes the light because of it. It is written for other tools, and as a target for the
Filters knob of USDLight.

The MoonRay types author a `UsdLuxLightFilter` with `moonray:class` set to the MoonRay
class, such as `DecayLightFilter`, and a `moonray:<name>` attribute for every input the
class has. Only MoonRay reads them; every other renderer leaves them out. Each type has a
knob for every input of its class, grouped as MoonRay groups them. A knob that does not
belong to the chosen type is hidden and authors nothing; its value stays on the node, so
switching back finds it again. An input left at its default is not written. The filter is
not authored as a typed MoonRay filter prim.

Bindings:

- Projector (Cookie, Cookie V2) is a prim pattern for the `moonray:projector`
  relationship, naming the prim that projects the cookie.
- Light Filters (Combine) is a prim pattern for the `moonray:light_filters` relationship,
  naming the filters the Combine filter merges.
- Texture Map (Cookie) is a Texture File. It authors an image map shader under the filter
  and connects it to `moonray:texture_map`. Blank authors none.

Both patterns follow the rule of Includes: plain paths are authored as given, and a
pattern matches this node's own stage.

## Transform

The Transform group (Translate, Rotate, Scale, Uniform Scale and Rotate Order) places the
filter, as it does for USDLight. Filters that have a position, such as Rod and the cookie
projector, read it from the prim's transform. The knobs and animation rules are those of
USDCamera.

## Includes and Excludes

Includes and Excludes are prim patterns that write the filter's `filterLink`
collection, as USDLightLink does for a light's links. They say which prims the filter
affects.

- Includes: the prims the filter affects; any other prim is left alone. Blank, or
  matching nothing, the filter affects everything, except Excludes.
- Excludes: the prims the filter leaves alone. Blank excludes nothing.

Plain paths are authored as given, for geometry that other nodes author. Any other
pattern is matched against this node's own stage, so it can match only prims this node's
scene holds.

Only MoonRay honours filter links. A renderer that does not honour light filters ignores
them as well.

## Attaching to a light

There are two ways:

- Connect the filter to one of the light's Filter inputs (Filter1 to Filter16). The filter
  is placed under the light, so its transform is relative to the light, and the light's
  `filters` relationship lists it. The filter keeps its name, so `/World/Barn` on a light
  at `/Key` becomes `/Key/Barn`. Each light connected to the filter gets its own copy;
  other prims merged into the same input are not copied. Includes, Excludes and
  Projector keep the paths they name, so they still point into the scene around the
  light.
- Set the Filters knob of a USDLight to the filter's prim path and merge the filter into
  the scene. The filter stays where it is, and any number of lights can name the same
  one.

A light lists its Filters targets first, then its Filter inputs in order, each filter once.
See USDLight.

## Renderers

| Renderer       | Light filters | Filter links |
| -------------- | ------------- | ------------ |
| Storm          | no            | no           |
| Cycles         | no            | no           |
| MoonRay        | yes           | yes          |
| Natron Utility | no            | no           |

A renderer that ignores filters shows the light as if it had none. No error is raised.

MoonRay honours light filters authored as Light Filter with a MoonRay class (the types
above), and the filter links of Includes and Excludes. The Light Filter type, with no
class, has no effect on any renderer.

## Examples

Fade a spot light with distance:

- USDLightFilter: Type Decay, Falloff Far on, Far Start and Far End set to the distances
  where the light starts to fade and where it is gone. At its defaults Decay changes
  nothing.
- USDLight: the filter connected to Filter1. Or, with the filter merged in, Filters set to
  the filter's prim path, such as `/USDLightFilter1`.

Keep a gobo off the floor:

- USDLightFilter: Type Cookie, Texture Map set, Projector set to the path of the camera
  the image projects from, Excludes `/World/floor`.
- USDLight Filters: the filter's prim path.
- USDMerge: the light, the filter, the projector camera and the floor.

The light projects the image onto everything except the floor.
