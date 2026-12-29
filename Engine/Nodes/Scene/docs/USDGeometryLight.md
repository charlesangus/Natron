# USDGeometryLight

Turns the meshes and volumes that Prim Pattern matches into lights: a mesh gets
`MeshLightAPI` and a volume gets `VolumeLightAPI`. The geometry then lights the scene
like a USDLight of its own shape, with the same light inputs. The node never edits the
material bound to the geometry; Material Sync Mode sets how renderers combine the two.

The node takes one optional Scene input. A blank Prim Pattern or an empty input passes
the scene through with no message. A pattern that matches nothing passes it through with
a warning that nothing is authored.

Animated knobs are written as time samples. Prim Pattern, Material Sync Mode, Light
Group, Filters, Enable Shaping, Shaping IES File and the Shadow group's Authored toggles cannot be
animated.

## Panel

The Controls tab holds Prim Pattern, Material Sync Mode, Color, Intensity, Exposure,
Normalize and Light Group, then two groups:

- **Color Temperature** (open): Enable Color Temperature and Color Temperature.
- **Contribution** (closed): Diffuse and Specular.

The Shaping And Shadow tab holds Filters, then the Shaping and Shadow groups, both open.

## Prim Pattern

- A match that is a mesh (`Mesh`) gets `MeshLightAPI`, and a match that is a volume
  (`Volume`) gets `VolumeLightAPI`. Both also get `LightAPI`'s inputs.
- Any other match, such as an Xform, a Scope, Points or BasisCurves, is left as it is,
  and the meshes and volumes below it are not searched. One warning lists up to 10 such
  paths and how many there are. To light the meshes under a group, match the meshes.
- Prims inside an instance are never matched. An instanceable Xform is an Xform, so it
  falls under the rule above.
- A prim that is already a light gets the API again, and the node's inputs replace its
  values.

## Material Sync Mode

Material Sync Mode is `light:materialSyncMode`. It sets how the light and the emission of
the material bound to the geometry combine: what the camera sees of the geometry, and what
light it casts on the rest of the scene. It is always authored.

- **Material Glow Tints Light** (`materialGlowTintsLight`, the default): the camera sees
  the geometry as its material renders it, glow included; the light inputs do not change
  that. The light cast on the scene is the material's emission colour times Color, scaled
  by Intensity and Exposure. A material that does not emit casts no light, so use this
  mode on geometry with an emissive material, and use Color to tint its light.
- **Independent** (`independent`): the camera sees the geometry as its material renders
  it, glow included. The light cast on the scene is Color, Intensity and Exposure alone,
  whatever the material emits: a material that does not emit still casts light, and a
  coloured emission does not tint it.
- **No Material Response** (`noMaterialResponse`): the material is left out entirely,
  and the geometry renders as the light alone. The camera sees it glow in Color at the
  light's brightness, and that is the light it casts; it does not reflect, refract or
  scatter light through its material. Use it to make a light panel of a mesh that has no
  emissive material.

The difference between the first two modes shows only when the material's emission is
coloured or black: with a white emission and a white Color they render alike.

## Light inputs

Color, Intensity, Exposure, Normalize, Light Group, Color Temperature, Diffuse,
Specular, Filters, Shaping and Shadow are the inputs USDLight has, authored on every
match with the same attribute names and defaults; see USDLight. These differ:

- Normalize (default on) divides the light's power by a mesh's surface area. Scaling
  or reshaping the mesh then keeps its brightness. Off, a larger mesh emits more light.
  Renderers ignore it on volumes.
- Light Group also writes the constant string primvar `primvars:cycles:lightgroup` on
  each match, beside USDLight's three attributes. Cycles groups the light of emissive
  geometry by this primvar. USDRenderSettings lists the group in each renderer's Light
  Groups, as it does for a USDLight.
- Filters is matched against the input stage. Plain paths are authored as given, as on
  USDLight.
- Shaping is offered for every match. The cone and the IES profile point along the prim's
  own -Z axis, whatever way its surface faces.

## Renderers

| Renderer       | Mesh lights | Volume lights |
| -------------- | ----------- | ------------- |
| Storm          | no          | no            |
| Cycles         | yes         | yes           |
| MoonRay        | yes         | no            |
| Natron Utility | no          | no            |

Storm and Natron Utility ignore the light inputs and cast no light from the geometry, and
Material Sync Mode changes nothing in their render. MoonRay casts no light from a
volume. Whenever the node lights a mesh or a volume,
its warning names the renderers that ignore it. The inputs are authored all the same, so
the same scene lights in each renderer that honours them.

Cycles turns the light into the emission of the geometry, with these limits:

- Normalize is ignored on volumes.
- Diffuse, Specular and Shadow are ignored; only Color, Intensity, Exposure, Color
  Temperature, Light Group and Normalize reach the emission.
- An instanced light mesh is normalized by the area of its first instance.
- A mesh whose faces are split between materials by geometry subsets keeps its
  materials' emission unchanged.
- A material whose Emission Sampling is Auto is sampled from both sides of each face.
- Under Independent and No Material Response, a volume's light fills the whole volume
  evenly.

MoonRay makes a mesh light of each light mesh. A MoonRay volume lights other geometry
only from an emission grid in its file, never from its material's emission, so MoonRay
ignores the light inputs on a volume and renders it as its material authors it. The mesh
light has these limits:

- An instanced light mesh is skipped, with a warning in the render log.
- Under Material Glow Tints Light, the light takes the emission of a UsdPreviewSurface,
  or of a MoonRay material with one emission input, such as DwaBaseMaterial; a texture
  on that emission patterns the light. The emission of a layered or mixed material does
  not reach the light, so such a mesh casts no light, with a warning in the render log.
- A mesh with no material, or with a material MoonRay is given no shaders for, renders
  with MoonRay's default material, which does not emit: under Material Glow Tints Light it
  casts no light, with a warning in the render log.
- A mesh whose faces are split between materials by geometry subsets takes its light
  from the material bound to the whole mesh.

Whether a renderer honours Shaping or Filters on a geometry light is not covered by this
table; the node warns about renderers that ignore light filters, as USDLight does.

## Example

Light a room from a ceiling panel:

- USDRead: the room, with the panel a mesh at `/Room/Ceiling/Panel` bound to a material
  that emits white.
- USDGeometryLight: Prim Pattern `/Room/Ceiling/Panel`, Intensity and Exposure set to
  taste. With the default Material Sync Mode the panel glows and lights the room in its
  material's colour; set Color to tint the light. For a panel with no emissive material,
  set Material Sync Mode to No Material Response.
