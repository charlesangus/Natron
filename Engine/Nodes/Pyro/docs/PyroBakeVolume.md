# PyroBakeVolume

Tolerance: none recorded.

PyroBakeVolume turns the volumes of a pyro simulation into volumes a renderer can draw. It writes the smoke density and its colour, a scatter volume (the glow of the fire in the smoke around it) and an emission volume (scatter plus the fires), and it can tag the volumes with a material, so that GeoToUSD binds it. Put it after PyroSolver and before GeoToUSD. Volumes it does not write pass through unchanged.

The Look controls of PyroSolver's Look tab are the same controls on the same bake, so a look made here can be moved to the solver.

## Input

- **Source** holds the VDB primitives to bake, usually PyroSolver's output. Volumes are read by name; the Bindings page says which.

## Parameters

### General

- **Quick Setup** builds the nodes of a common step around this node, as one undoable step; see [Quick Setups](#quick-setups). The menu returns to None after each choice.
- **Initialize** sets the Smoke, Scatter and Fire switches and colour modes to a starting look. It changes those controls once and does not keep them in step after.
  - **Custom** leaves every control as it is.
  - **Smoke** is smoke only: scatter and both fires off.
  - **Fire** is smoke, scatter and fire, all coloured by ramps; the second fire is off.
  - **Blackbody Fire** is smoke, scatter and fire, the scatter and fire coloured as a tone-mapped physical blackbody; the second fire is off.
  Custom by default.
- **Assign Material** writes Material Path onto every output volume, so that GeoToUSD binds that material to it. Off by default.
- **Material Path** is the prim path of the material to bind, such as `/materials/fire`. The material is not created here: it must be a USDVolumeMaterial (or another Material) in the scene GeoToUSD writes into, for example one connected to GeoToUSD's Scene input. For the fire to glow in its baked colours, set that material's Emission Color Field to `emission` and its Emission Strength above 0 (see Rendering the result). With Assign Material on and the path empty, the volumes are output unbound, with a warning.
- **Enable Max Vis Resolution** also outputs a coarser copy of every volume that is larger than Max Vis Resolution voxels along its longest side. The copies are tagged with the proxy purpose and the full-resolution volumes with the render purpose. Off by default, which outputs the full-resolution volumes only, with no purpose.
- **Max Vis Resolution** is the most voxels the proxy-purpose copy has along its longest side. The render-purpose volume keeps its full resolution. 256 by default.

Max Vis Resolution adds a proxy-purpose preview volume next to the render-purpose one. Which of the two the viewer draws is decided by the viewer's purpose display, and renders use the render-purpose volume.

### Smoke

- **Enable Smoke** writes the smoke density volume, scaled by Density Scale, and the smoke colour volume. Off leaves the input's smoke volumes as they are.
- **Density Scale** multiplies the smoke volume's density. 1 by default.
- **Smoke Color** is the smoke's colour. With Smoke Color Mode at Constant it is multiplied by the diffuse volume where there is one; at Ramp, by Smoke Color Ramp.
- **Smoke Color Mode** chooses how the smoke colour volume is made: **Constant** is Smoke Color times the diffuse volume, **Ramp** reads Smoke Color Ramp at the density.
- **Density Range** is the density values mapped to the start and the end of Smoke Color Ramp; values outside are clamped.
- **Compute Range** sets Density Range from the smoke volume's values.
- **Smoke Color Ramp** is the smoke colour by density, one curve per channel. Ramp mode only.
- **Shadow Color**, **Shadow Density** and **Ambient Shadow Scale** describe how the smoke shadows the scene. The volume material does not read them yet, so they do not change a render.

### Scatter

- **Enable Scatter** writes the scatter volume: the colour of the scatter source, blurred, so light from the fire seems to spread through the smoke around it. It is added to the emission volume.
- **Intensity Scale** multiplies the scatter.
- **Hot Core Scale** brightens the scatter by its own brightness after the blur, so the core of the glow stays hotter than its edges.
- **Color Mode** chooses how the scatter source becomes a colour:
  - **Ramp** reads the colour ramp at the source value mapped from its range.
  - **Physical Blackbody** is the colour of a blackbody at the temperature the source value maps to, at a brightness of 1 or at its tone-mapped brightness.
  - **Planck Blackbody** is the colour and true relative brightness of a blackbody: 1 at 2000 K, rising steeply above.
  The blackbody modes also fade the scatter by the source value mapped from Source Range.
- **Source Range** is the scatter source values mapped to the start and the end of Scatter Color Ramp; values outside are clamped.
- **Compute Range** sets Source Range from the scatter source volume.
- **Scatter Color Ramp** is the scatter colour by source value, one curve per channel. Ramp mode only.
- **Temperature Scale** multiplies the source value before it is mapped to kelvin. Blackbody modes only.
- **Temperature At 0** and **Temperature At 1** are the temperatures in kelvin that a scaled source value of 0 and of 1 map to. Blackbody modes only.
- **Enable Tone Mapping** (Physical Blackbody only) scales the colour by the blackbody's brightness, relative to 2000 K, through a curve that compresses the bright end toward 1. Off keeps a brightness of 1 at every temperature.
- **Adaptation** multiplies the brightness before the tone curve: higher brightens the cooler parts.
- **Burn** lets the hottest parts climb past 1 instead of levelling off, burning them out to white.

### Blur

The Blur group shapes the scatter volume.

- **Blur Scatter** blurs the scatter with repeated box filters.
- **Use Blur Steps** averages several blurs, each with twice the radius of the one before and weighed by Blur Step Falloff, for a glow with a long soft tail.
- **Number Of Blur Steps** is how many blurs Use Blur Steps averages.
- **Blur Step Falloff** is the weight of each blur step relative to the one before.
- **Use World Space Radius Units** gives the blur radius in world units with Filter Radius, so it does not change with the voxel size. Off gives it in voxels with Filter Voxel Radius.
- **Filter Voxel Radius** is the box radius in voxels, rounded to whole voxels.
- **Filter Radius** is the box radius in world units, rounded to whole voxels of the scatter volume.
- **Blur Iterations** is how many times the box filter is applied.
- **Downsample** makes the scatter volume's voxels this many source voxels across, averaged, so wide blurs cost less.

### Scatter Masking and Fire Masking

Each of the two Masking groups fades its emission by a mask volume.

- **Enable Mask** fades the emission by the mask volume: full where the mask is below Mask Center minus half Mask Width, none above Mask Center plus half of it.
- **Mask Center** is the mask value at the middle of the fade.
- **Mask Width** is the span of mask values the fade covers. 0 cuts at Mask Center.
- **Use Mask Ramp** shapes the fade with the masking ramp instead of a straight line.
- **Masking Ramp** is the shape of the fade.

### Fire and Second Fire

The two pages have the same controls; the second fire adds a second flame, for example a hotter core, to the same emission volume.

- **Enable** adds this fire's emission, its colour times its intensity, to the emission volume.
- **Intensity Scale** multiplies the fire's intensity.
- **Intensity Mode** chooses how the intensity volume becomes the fire's intensity: **Constant** is its value as it is, **Ramp** reads the intensity ramp at its value mapped from Source Range.
- **Source Range** is the intensity volume values mapped to the start and the end of the intensity ramp; values outside are clamped.
- **Compute Range** sets Source Range from the intensity volume.
- **Fire Intensity Ramp** is the intensity by source value. Ramp mode only.
- **Color Mode** chooses how the colour volume becomes the fire's colour: **Ramp**, **Physical Blackbody** or **Planck Blackbody**, as for the scatter.
- **Fire Color Ramp** is the fire colour by source value, one curve per channel. Ramp mode only.
- **Temperature Scale**, **Temperatures At 0** and **At 1**, **Enable Tone Mapping**, **Adaptation** and **Burn** work as they do for the scatter.

### Bindings

Each binding names the volume it reads or writes. Defaults: `density` for the smoke, `flame` for the fire intensity, `emission` for the emission volume.

- **Smoke Volume** is the density volume read for the smoke and written back scaled.
- **Diffuse Volume** is a colour volume that tints the smoke with Smoke Color Mode at Constant. Ignored when there is none.
- **Smoke Color Volume** is the smoke colour volume written.
- **Scatter Source Volume** is the volume the scatter is made from, usually temperature or flame.
- **Scatter Volume** is the scatter volume written.
- **Scatter Mask Volume** is the volume Scatter Masking reads.
- **Fire Intensity Volume** and **Fire Color Volume** are the volumes the fire's intensity and colour are read from.
- **Fire Mask Volume** is the volume Fire Masking reads.
- **Second Fire Intensity Volume** and **Second Fire Color Volume** are the same for the second fire.
- **Emission Volume** is the emission volume written: scatter, fire and second fire summed.
- **Bake Emission Volume** writes the emission volume. Off leaves only the scatter volume holding the scatter, and the fires unbaked.
- **Bake Fire Density** raises the smoke density to the fires' intensity times Fire Density Scale where that is higher, so fire without smoke still has the density a renderer needs to draw it.
- **Fire Density Scale** multiplies the fires' intensity before Bake Fire Density compares it with the density.

## Rendering the result

Connect the output to GeoToUSD, and a USDVolumeMaterial to GeoToUSD's Scene input, and point Material Path at the material's Prim Path. The emission volume is a colour volume, so set the material's Emission Color Field to the Emission Volume's name (`emission` by default) and its Emission Strength above 0, which is 0 by default, so the volume glows in the baked colours. The fire is then drawn by any renderer that reads volume materials.

## Quick Setups

Choosing an entry of **Quick Setup** creates its nodes beside this node, connects them and sets parameters. Undo removes the nodes, restores the connections and the parameters in one step, and redo applies it again.

- **Create Material** adds a USDVolumeMaterial node, turns Assign Material on and sets Material Path to the material's prim path. The material is fed to the Scene input of the GeoToUSD node after this one; when that input already has a scene, a USDMerge joins the two, and when no GeoToUSD follows, one is added.
- **Break Material References** clears Material Path, so that no material is bound to the volumes. Assign Material and the material nodes stay as they are.
- **Create Lights** adds a key light and a fill light, merged into one scene.
- **Create Lights/Cameras** adds a key light, a fill light and a camera, merged into one scene.
- **Create Render Stage** builds this node's volumes, lights and a camera into a scene (GeoToUSD, lights, camera, USDMerge) and adds a USDRender node to draw it. This node is the look; no other PyroBakeVolume is added.
- **Sharpen Volume** acts on the PyroSolver feeding this node: it turns Sharpening on and adds a PyroPostProcess node after the solver. With no PyroSolver feeding this node, it adds the PyroPostProcess node after this one.
- **Cache Simulation** acts on the PyroSolver feeding this node: it keeps every solved frame and adds a GeoFileCache node after the solver. With no PyroSolver feeding this node, it adds the GeoFileCache node after this one.
