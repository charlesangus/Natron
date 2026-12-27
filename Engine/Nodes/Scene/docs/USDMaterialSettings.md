# USDMaterialSettings

Tolerance: none recorded.

Sets the settings a renderer needs that are not part of a material's look: how
Cycles displaces a surface, which material label MoonRay's AOVs select by, and
the like. It works on any material, including one imported from a `.mtlx` file
or a USD file, whatever built it: a USDMaterialBuilder, a USDOpenPBR, a
USDPreviewSurface or a file read by USDRead. The settings are written as
overs in the node's own layer, so the layers it reads are not touched.

Material Pattern picks the materials, by path or pattern as in the other scene
nodes. Prims it matches that are not materials are left out; with nothing
matched the scene passes through unchanged and the node warns.

A material that reaches the scene through a USDAssignMaterial's Material input
is moved under the project's Materials Scope, so a material made at
`/Looks/Metal` is at `/materials/Looks/Metal` downstream. When the pattern is
a list of paths that match nothing, the warning names the materials in the
scope those paths most likely meant: the same path under the scope, or else
the materials there with the same name.

## Authored settings

Every setting has a toggle beside its value:

- On, the setting is authored: the node writes its value to the matched
  materials, which can force a default value over one an upstream node set.
- Off, the node leaves the setting alone and whatever the material already
  carries, or the renderer's own default, applies.

Editing a value turns its toggle on. The values are static: they cannot be
animated, and a setting has one value for the whole render.

The MoonRay and Cycles groups hold the settings of one renderer each. A
renderer ignores the other's settings, so both groups can be set on one
material.

## MoonRay

- Priority is the material's precedence where overlapping dielectrics meet. A
  lower number overrides a higher one, and 0 ignores priority. A non-zero
  priority also lets MoonRay remove the geometry's overlap with itself
  automatically.
- Material Label is the name that material and light AOVs select the material
  by.
- Record Reflected Cryptomatte makes the next surface the material reflects
  appear in the reflected cryptomatte layers.
- Record Refracted Cryptomatte makes the next surface seen through the
  material appear in the refracted cryptomatte layers.
- Casts Caustics lets light paths continue through the material's specular
  reflection and transmission, so it casts caustics onto the surfaces around
  it.
- Resolve Self Intersections, on by default, makes random walk subsurface
  scattering evaluate only the intersections where a path exits the surface,
  which resolves self-intersecting geometry.
- Enable SSS Input Normal makes subsurface scattering samples read the normal
  map too: more accurate, and possibly slower.
- Normal AA Strategy is how the normal map is anti-aliased. None uses plain
  mip-mapping. Toksvig raises the specular roughness to make up for the detail
  mip-mapping filters out.
- Normal AA Dial is how much roughness the Toksvig strategy adds.

Casts Caustics, Resolve Self Intersections, Enable SSS Input Normal, Normal AA
Strategy and Normal AA Dial exist on the DwaBase family of MoonRay materials
and some other material classes, not on every one. On a material class that
lacks one, MoonRay ignores the setting and logs a warning.

MoonRay settings go on the material's surface shader. A material with no
surface shader, such as a volume-only material, ignores them and MoonRay logs a
warning naming the material.

### Layer, mix and two-sided materials

A MoonRay layer, mix or two-sided material blends other materials. The
settings reach every material underneath it, so the whole blend is set at
once. Priority, Material Label and the two cryptomatte flags stay on the top
material instead: MoonRay reads them from the material bound to the surface it
hits, not from the materials a layer blends.

## Cycles

- Displacement Method is how the Displacement terminal moves the surface. Bump
  only shades as if displaced, True moves the geometry's vertices, so the mesh
  needs vertices dense enough to show it, and Both moves them and bumps the
  detail between them. With the toggle off, the method is not always Bump: a
  material translated from MaterialX, such as a USDOpenPBR or one read from a
  `.mtlx` file, uses True unless it sets a method of its own, and any other
  material uses Bump, Cycles' default. Turning the toggle on with the value
  left at Bump therefore switches a translated material from True to Bump.
- Emission Sampling Method is which sides of an emissive surface Cycles samples
  as a light. Auto, the default, picks from the emission; None treats the
  surface as a plain emitter that lights the scene only where rays happen to
  hit it; Front, Back and Front Back sample those sides.
- Use Transparent Shadow, on by default, lets shadow rays pass through the
  surface where it is transparent. Off, the surface casts a full shadow
  whatever its transparency.
- Use Bump Map Correction, on by default, corrects the shading normals a bump
  map gives at grazing angles, where they would face away from the camera and
  turn black.
- Volume Sampling Method is how Cycles picks the points it shades along a ray
  through the volume. Distance suits dense volumes, Equiangular volumes lit by
  nearby small lights, and Multiple Importance, the default, mixes the two.
- Volume Interpolation Method is how the volume's grids are read between their
  voxels: Linear, or Cubic, which is smoother and slower.
- Volume Step Rate scales the distance between the steps Cycles takes through a
  volume whose density varies. Lower is more accurate and slower. It takes
  effect only while the render's Volume Ray Marching is on.
- Pass Id is the material's index. Read it with the Material Index output of an
  Object Info shader node in the material's shaders.
