# USDScatterInstances

Tolerance: none recorded.

USDScatterInstances scatters points over the meshes of a scene and authors a point instancer with one instance per point. Masks remove points, the transform controls place and orient the instances, and prototype groups pick what each instance draws. The result is an Xform at **Prim Path** (`primPath`, default `/` followed by the node's name, such as `/USDScatterInstances1`) holding a `UsdGeomPointInstancer` named `pointinstancer`.

The node has five inputs: the **Scene** holding the meshes, the **Prototypes** scene, and three images, **Density Map**, **Scale Map** and **Peak Map**, that the map controls can read as "Input 2", "Input 3" and "Input 4". Each map control takes either one of those names or an image file; a file is read at its luminance. A map naming an input that is not connected is an error.

## Scatter

- **Execution Mode** (`executionMode`): Author PointInstancer, the only mode. It authors positions, orientations, scales and prototype indices on the instancer.
- **Up Axis** (`upAxis`, default Y): the world's up direction, which the prototypes' own up axis is aligned to. Each prototype faces down the next axis (Z for Y up).
- **Enable Camera** (`enableCamera`, default off) and **Camera Path** (`cameraPath`, default empty: the scene's first camera) give the camera the Camera mask and Camera Projection texture coordinates use. Either needs Enable Camera, and fails without a camera.

### Source geometry

- **Prim Pattern** (`primPattern`) names the meshes to scatter over. Matched prims that are not meshes are left alone. A blank pattern, or one matching nothing, authors an empty instancer with a warning.
- **Animation** (`animation`, default None):
  - None: the meshes are read at the first frame of the project's range and nothing is animated.
  - Rigid Transforms: the instances follow each mesh's transform at every frame, and their scales stretch with it.
  - Deforming Transforms: points are placed on the **Rest Primvar** (`restPrimvar`, default `rest`) positions when the meshes have them, then follow the deforming surface at every frame. Meshes whose topology changes over the range fall back to Rigid Transforms with a warning.
- **Tex Coord Source** (`texCoordSource`, default Geometry): Geometry looks the maps up at the meshes' **Tex Coord Primvar** (`texCoordPrimvar`, default `st`); Camera Projection looks them up where the camera sees each point in its frame.

### Scattering

**Point Count Method** (`pointCountMethod`, default Number of Instances):

- Number of Instances: **Scatter Count** (`scatterCount`, default 1000) points spread over the meshes by area. **Enable Scatter Count Map** (`enableScatterCountMap`, default off) spreads them by **Scatter Count Map** (`scatterCountMap`, default `Input 2`), and **Enable Scatter Count Primvar** (`enableScatterCountPrimvar`, default off) by the mesh primvar **Scatter Count Primvar** (`scatterCountPrimvar`, default `density`).
- Instance Density: **Scatter Density** (`scatterDensity`, default 1) points per unit of area, multiplied by **Scatter Density Map** (`scatterDensityMap`, default `Input 2`) when **Enable Scatter Density Map** (`enableScatterDensityMap`, default off) is on and by **Scatter Density Primvar** (`scatterDensityPrimvar`, default `density`) when **Enable Scatter Density Primvar** (`enableScatterDensityPrimvar`, default off) is on. **Scatter In Texture Space** (`scatterInTextureSpace`, default off) spreads the points evenly over the texture coordinates instead of the surface.
- Face Centroids: one point at the centre of each face. **Enable Scatter Faces Map** (`enableScatterFacesMap`, default off) keeps the faces whose centre reads 0.5 or more in **Scatter Faces Map** (`scatterFacesMap`, default `Input 2`); **Enable Scatter Faces Primvar** (`enableScatterFacesPrimvar`, default off) does the same with **Scatter Faces Primvar** (`scatterFacesPrimvar`, default `mask`).

**Max Point Limit** (`maxPointLimit`, default 1000000) caps the number of points. **Relax Iterations** (`relaxIterations`, default 10) pushes the points apart for an even spread. **Scatter Seed** (`scatterSeed`, default 0) picks a different spread, mask draws and prototype picks.

## Masks

Every mask gives each point a value from 0 to 1. The values multiply, and a point is kept with that probability, so soft masks thin the points out rather than cutting them. Each mask has an invert toggle that keeps what it would remove. The masks are evaluated at the first frame.

- **Up Axis Direction** (`upAxisDirection`, default off) keeps points whose surface normal is within **Max Angle** (`maxAngle`, default 45) degrees of the up axis, or of the reversed axis with **Reverse Direction** (`reverseDirection`, default off). **Cast Shadows** (`castShadows`, default off) also removes points the scattered meshes cover when seen from along the up axis. **Invert Direction** (`invertDirection`, default off).
- **Ambient Occlusion** (`ambientOcclusion`, default off) casts **Occlusion Rays** (`occlusionRays`, default 16) rays over the hemisphere of each point, up to **Max Ray Distance** (`maxRayDistance`, default 1). The share that hits the scene is remapped from **Input Min** (`inputMin`, default 0) and **Input Max** (`inputMax`, default 1) to 0 and 1. **Invert Occlusion** (`invertOcclusion`, default off).
- **Enable Camera Mask** (`enableCameraMask`, default off) keeps the points the camera sees. **Camera Mask Padding** (`cameraMaskPadding`, default 0) widens the frame by that fraction of its size, half on each side. **Enable Camera Mask Near** (`enableCameraMaskNear`, default off) removes points nearer the camera than **Camera Mask Near** (`cameraMaskNear`, default 0.1); **Enable Camera Mask Far** (`enableCameraMaskFar`, default off) removes those farther than **Camera Mask Far** (`cameraMaskFar`, default 1000). **Invert Camera Mask** (`invertCameraMask`, default off).
- **Enable Points Mask** (`enablePointsMask`, default off) removes points within **Points Mask Radius** (`pointsMaskRadius`, default 1) of the instances of the point instancers named by **Points Mask Prims** (`pointsMaskPrims`), fading out over **Points Mask Falloff** (`pointsMaskFalloff`, default 0). **Points Mask Use Scales** (`pointsMaskUseScales`, default off) multiplies the radius by each instance's largest scale. **Invert Points Mask** (`invertPointsMask`, default off).
- **Enable Objects Mask** (`enableObjectsMask`, default off) removes points inside or within **Objects Mask Offset** (`objectsMaskOffset`, default 0) of the meshes named by **Objects Mask Prims** (`objectsMaskPrims`), fading out over **Objects Mask Falloff** (`objectsMaskFalloff`, default 0). **Objects Mask Bounding Box** (`objectsMaskBoundingBox`, default off) measures from each mesh's world bounding box instead. **Invert Objects Mask** (`invertObjectsMask`, default off).

Rays and distances ignore the prototypes grafted from the second input.

## Transforms

- **Surface Blend** (`surfaceBlend`, default 0) blends each instance's up axis from the world's up axis (0) to the surface normal (1), varied by up to **Surface Blend Variation** (`surfaceBlendVariation`, default 0) either way. **Spread Angle** (`spreadAngle`, default 0) tilts it in a random direction by up to that many degrees.
- Each instance faces along the axis after the up axis, or along the mesh vector primvar **Direction Primvar** (`directionPrimvar`, default `direction`) with **Enable Direction Primvar** (`enableDirectionPrimvar`, default off). It then spins about its up axis by **Spin** (`spin`, default 0) degrees, varied by up to **Spin Variation** (`spinVariation`, default 180) either way and rounded to a multiple of **Spin Increments** (`spinIncrements`, default 0: no rounding). **Enable Spin Map** (`enableSpinMap`, default off) multiplies the spin by **Spin Map** (`spinMap`, default `Input 3`).
- The uniform scale is **Scale** (`scale`, default 1), varied by up to **Scale Variation** (`scaleVariation`, default 0) of itself either way. **Enable Scale Map** (`enableScaleMap`, default off) multiplies it by **Scale Map** (`scaleMap`, default `Input 3`), and **Scale From Scatter** (`scaleFromScatter`, default off) by the point's spacing in the relaxed scatter.
- **Peak Offset** (`peakOffset`, default 0) moves each instance along its up axis, varied by up to **Peak Variation** (`peakVariation`, default 0) either way and multiplied by **Peak Map** (`peakMap`, default `Input 4`) with **Enable Peak Map** (`enablePeakMap`, default off).
- **Alignment Seed** (`alignmentSeed`, default 0) picks different random transforms without moving the points.

## Prototypes

**Add Prototypes From Second Input** (`addPrototypesFromSecondInput`, default on) copies the root prims of the Prototypes input under **Prototypes Root** (`prototypesRoot`, default empty: `<Prim Path>/pointinstancer/Prototypes`).

**Proto Groups** (`protoGroups`, default 1) sets the number of groups. Each group's **Prim Pattern** names its prototypes; a blank pattern takes every child of Prototypes Root. The instancer's `prototypes` are every group's prims, in order, each once. **Proto Group Method** (`protoGroupMethod`, default Weights) picks each instance's group:

- Weights: at random, each group as likely as its **Weight** (default 1).
- Texture Maps: the group number, from 0 and rounded, read from **Proto Group Map** (`protoGroupMap`, default `Input 2`).
- Primvars: the group number read from the mesh primvar **Proto Group Primvar** (`protoGroupPrimvar`, default `protogroup`).

Within its group an instance's prototype is picked at random. Weights never pick a group that holds no prim. An instance whose group holds no prim is left out, with a warning, so every instance has a prototype.

## Shading

**Assign Material** (`assignMaterial`, default off) binds the material at **Material Path** (`materialPath`) to the instancer, for **Material Purpose** (`materialPurpose`, default All Purpose) with **Material Strength** (`materialStrength`, default Weaker than Descendants).

The instancer carries vertex-interpolated primvars `id`, `protoid` (the prototype index) and `protogroup` (the group index). **Random Primvars** (`randomPrimvars`, default 0) adds more: each has a **Name** (default `random`), a **Type** (Float, Int, Color or Vector) and per-component **Min** (default 0) and **Max** (default 1), and takes a random value per instance. **Primvar Seed** (`primvarSeed`, default 0) picks different values.

## Over time

With Animation None, positions, orientations and scales are authored once, as defaults. Otherwise they are time samples at every frame of the project's range, less the frames that repeat their neighbours; meshes that cannot move over the range get defaults only. The instancer's `extent` is authored alongside. The points, masks, groups and random draws are decided at the first frame and kept, so instances never pop in or out.

## Not yet supported

Removing overlapping instances is not available yet.
