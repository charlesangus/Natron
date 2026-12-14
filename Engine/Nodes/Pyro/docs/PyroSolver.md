# PyroSolver

Tolerance: none recorded.

PyroSolver simulates smoke and fire. Its fields (density, temperature, flame and the velocity `vel`, with optional colour, alpha and speed) live on a grid of 8x8x8-voxel tiles. Each frame after **Start Frame** is solved from the frame before it: the sources merge into the fields, the forces act on the velocity, the fields move with the velocity, and a pressure solve makes the velocity divergence-free. A frame is split into substeps that each run all of these.

Before Start Frame the output is empty. From it, the output holds one VDB primitive per field the **Export Fields** list names: `density`, `temperature` and `vel` by default. Scalar fields are fog volumes and the velocity is a staggered vector grid. A **Field Guide** is never part of the output.

Solved frames are kept, in RAM and then on disk, so playing back or scrubbing does not solve them again. Any edit to a parameter or an input starts the simulation over from Start Frame.

## Inputs

- **Volumes For Sourcing** holds the VDB primitives the **Source Volumes** list reads by name, and the force volumes of the External Forces page. A plain fog volume named `density` gives density; lift needs a volume for the temperature field too.
- **Volumes Or Geometry For Collision** holds the colliders: polygons, distance VDBs, or both, which the smoke flows around as the Collision page says.

## Parameters

### Setup

- **Reset Simulation** forgets every solved frame, so the simulation solves again from Start Frame.
- **Start Frame** is the first frame solved, from an empty field. 1 by default.
- **Quick Setups** builds the nodes of a common setup around this solver and sets the parameters it needs, as one undoable step; see [Quick Setups](#quick-setups). The menu returns to None after each choice.
- **Voxel Size** is the edge of a scalar voxel, in world units. Halving it multiplies the voxels, and the cost, by eight. 0.1 by default.
- **Velocity Voxel Scale** is the velocity's voxel size as a multiple of Voxel Size. Above 1 the velocity and its pressure solve are coarser and cheaper. 1 by default.
- **Time Scale** is the simulated time a frame lasts, as a multiple of the project's frame duration: below 1 the smoke moves in slow motion. 1 by default.
- **Simulation Type** chooses how much of space is simulated:
  - **Sparse** simulates only the tiles near the smoke, and they follow it as the Bounds page says.
  - **Dense** simulates every tile of the Size and Center box.
  - **Minimal GPU** keeps the Dense box on the GPU from frame to frame with fixed substeps and static bounds. It plays back fastest, but nothing is cached, so going back solves again from Start Frame. Sources and force volumes are read once per frame of Limit Source Range and cycled. Controls it cannot honour are disabled.
  Sparse by default.
- **Use GPU** chooses where the simulation is solved:
  - **Auto** uses the GPU when one is available and the field has at least 65536 active voxels.
  - **On** always uses the GPU. Without a usable GPU the CPU solves, with a warning.
  - **Off** always uses the CPU.
  Auto by default.
- **Global Substeps** splits each frame into equal parts, each sourcing again. 1 by default.
- **Max Substeps** is the most substeps a global substep is split into to stay within CFL Condition. Minimal GPU always takes this many. 1 by default.
- **CFL Condition** is the most voxels the fastest smoke may move in one substep before the step is split further. 1 by default.
- **Advection Reflection** trades pressure solves for less energy lost when the fields move:
  - **Disabled** projects once per substep.
  - **Single Project** reflects the velocity about a half-step projection, keeping more of the swirl for one extra pressure solve.
  - **Double Project** does the same and projects the result again, so the velocity leaves divergence-free.
  Single Project by default.
- **Reflection Amount** is how much of the reflection is applied; 0 behaves as Disabled. 1 by default.
- **Cache Simulation** keeps every solved frame. Off, only the last solved frame is kept. On by default.
- **Cache Memory** is the RAM, in MB, the solved frames may hold before the least recently used go to the disk cache. 4096 by default.
- **Checkpoints** writes the simulation state to files the solver can go on from; see [Checkpoints](#checkpoints).
  - **Save Checkpoints** writes and reads checkpoints. Off by default.
  - **Base Name** starts each file name. pyro by default.
  - **Base Folder** is the folder the files go to, created when missing. Project path variables are expanded.
  - **Version** is the version in the file names. 1 by default.
  - **Checkpoint Trail Length** is how many of the newest checkpoints are kept; 0 keeps every one. 2 by default.
  - **Checkpoint Interval** is how many solved frames go between checkpoints, counted from Start Frame. 5 by default.

### Bounds

- **Limit Maximum Size** clips the simulated region to the **Size** and **Center** box. Dense and Minimal GPU always do. Off by default; the box is 4 x 6 x 4 around (0, 2, 0).
- **Padding** is the room kept around the voxels of the reference fields, in world units. 0.2 by default.
- **Reference Fields** are the fields whose voxels above **Reference Threshold** keep their surroundings simulated. `density flame` and 0.001 by default, so a source that only fills flame keeps its region simulated; `flame` is skipped while **Create Flame Field** is off.
- **Extra Fields** are fields whose tiles holding anything stay simulated, without padding. Empty by default.
- **Resize In Full Tiles** pads around whole tiles rather than around the voxels above the threshold. Off by default.
- **Extrapolate Velocity Into New Tiles** fills the tiles the region grows into with the velocity next to them, fading by **Falloff** per world unit over a band of **Blend Width** times the padding. Off by default; Falloff and Blend Width are 0.
- **Expand By Velocity** replaces Padding with **Min Padding**, grown ahead of the smoke by **Expansion Rate** and sideways by **Tangential Rate** times its speed, up to **Max Padding**. Off by default; 0.1, 1, 1 and 0.25.

The Bounds controls other than the box are used by Sparse only.

### Sourcing

- **Limit Source Range** sources only some frames of the input, for the force volumes of the External Forces page as well:
  - **Range Type** Static Frame takes every frame's sources from the input at **Frame**.
  - **Range Type** Frame Range takes them from the same frame within **Source Frame Range**, and none for the rest of each cycle of **Cycle Length** frames. The force volumes keep acting there, read at the last frame of Source Frame Range.
  Off by default; Frame Range, 1 to 24, cycle 24.
- **Source Instances** copies every source volume to each point of the input that no VDB primitive uses, placed by its `P` and turned by its `orient` about its `pivot`. Off by default.
- **Number Of Sources** is the length of the Source Volumes list. Entries apply in list order at every substep. Each has:
  - **Activation** turns the entry off without deleting it.
  - **Operation** merges the source value s into the field value f: Copy, Add, Subtract, Multiply, Divide, Maximum, Minimum, Average, Pull (f moves toward s), Blend (weighted by Source Weight and Target Weight) or None.
  - **Source Rank** says whether the entry merges a scalar or a vector. A vector source is one vector volume or three scalar volumes for x, y and z.
  - **Source Volume** names the input primitives to merge, and **Target Field** the field they merge into; `vel` is the velocity. A field the simulation lacks is created and output.
  - **Source Scale** multiplies the source. **Use Timestep** also multiplies it by the substep's length in frames at 24 frames per second.
  - **Acceleration Strength**, **Deceleration Strength** and **Direction Strength** set how fast Pull moves the field toward a larger source, a smaller source, and a vector source's direction.
  - **Use Vector Length** makes Maximum and Minimum on vectors keep the longer or shorter vector. **Avoid Negatives** stops Subtract at 0.
  2 entries by default: `density` and `temperature` with Maximum. A third entry defaults to `vel` with Pull.

### Collision

Colliders are solids the smoke flows around: the geometry or volumes on Volumes Or Geometry For Collision, and the ground planes. They are one-way: they push the smoke, and the smoke never pushes them. The pressure solve treats each voxel as part solid, part open, by how far it lies inside a collider, and makes the velocity follow the colliders' surface exactly, so no smoke flows into them however few substeps there are. That is why there is no strength or iteration control for collisions.

The colliders become two fields the simulation holds while it collides: `collision`, the distance to the nearest collider, negative inside, and `collisionvel`, that collider's velocity. They are not output unless Export Fields names them.

- **Limit Collision Range** collides only with some frames of the input:
  - **Collision Range Type** Static Frame collides every frame with the input at **Collision Frame**.
  - **Collision Range Type** Frame Range collides with the input at the same frame within **Collision Frame Range**, and with nothing for the rest of each cycle of **Collision Cycle Length** frames.
  Off by default; Frame Range, 1, 1 to 24, cycle 24.
- **Collision Type** says how the input becomes a solid:
  - **Collision Geometry** turns polygons into a solid at **Collision Voxel Size**, and uses a distance VDB on the input as it is. An open mesh collides as a thin shell around its surface.
  - **Collision Source** collides with the input's distance VDB, the one named `surface` first. Its velocity comes from a vector VDB named `v`, or else from the nearest point with a `v` attribute that no primitive uses.
  - **SDF + Volume Velocity** collides with the VDB named **Collision Sdf** and takes the velocity from the vector VDB named **Collision Velocity Volume**.
  Collision Geometry by default; `collision` and `v`.
- **Collision Voxel Size** is the voxel size polygons are turned into a solid at, in world units. 0 takes Voxel Size. Smaller keeps the thin parts of a collider; larger builds faster. 0 by default.
- **Collision Offset** grows the colliders by that many world units, or shrinks them when negative. 0 by default.
- **Collision Velocity Scale** multiplies the colliders' velocity: 0 treats moving colliders as still. 1 by default.
- **Collision Deforming Geometry** reads the colliders again every frame, so they can move and change shape. Off, they are built once, from the first frame collided with, which is faster for a collider that never moves. On by default.
- **Collision X Ground Plane**, **Collision Y Ground Plane** and **Collision Z Ground Plane** each put a flat wall across the simulation at their **Position** on that axis: **Closed Below** makes everything below it solid, **Closed Above** everything above it, and **Open** leaves no wall. They work with nothing connected to Volumes Or Geometry For Collision. Open at 0 by default.
- **Build Collision Mask** builds the collision fields from Volumes Or Geometry For Collision. Off, that input is ignored and only the ground planes collide. On by default.
- **Limit Collision Bandwidth** works out the collision fields only within **Collision Bandwidth** voxels of the colliders' surface; further out, a voxel only knows it is outside or inside. Off, every voxel takes its true distance, which is slower. On by default; 3 voxels.
- **Use Point Velocity For Collisions** moves the colliders' surface with their points: their `v` attribute, or how far they move to the next or previous frame. Not used by SDF + Volume Velocity. On by default.
- **Use Volume Velocity For Collisions** works a velocity out from how the colliders' surface moves between frames when they carry none. It only sees motion across the surface, so a collider sliding along itself reads as still. Off by default.
- **Collide With Non Sdf** collides with fog VDBs too, their surface being where they cross 0.5. Off, they are left out with a note. Off by default.
- **Correct Collisions** clears the **Fields To Correct** inside the colliders and on the solid side of closed ground planes after each step, so nothing the sources or the advection put there stays inside. The velocity is left to the pressure solve. On by default; `density temperature flame`.

Notes about the colliders, such as a missing named VDB, an open mesh collided with as a shell, or a fog volume left out, join the frame's other notes.

### Buoyancy

- **Buoyancy Scale** scales the lift of hot smoke. A temperature value T stands for Ambient Temp + T x (Reference Temp - Ambient Temp). 1 by default.
- **Ambient Temp** and **Reference Temp** are the temperatures, in kelvin, of temperature values 0 and 1. 295 and 590 by default.
- **Gravity Acceleration** and **Gravity Direction** set gravity; buoyancy lifts the other way. 9.81 along (0, -1, 0) by default.
- **Enable Density Influences Gravity** makes dense smoke fall, each voxel pulled by **Gravity Scale** x Gravity Acceleration x **Density Ramp** of its **Density Field** value remapped from **Density Range**. **Compute Range** sets the range from the last solved frame in memory. **Terminal Velocity** caps that pull; 0 has no limit. Off by default.

### Wind

- **Wind Speed** and **Wind Direction** pull the velocity toward the wind, closing 1 - 1/e of the gap per second; air outside the simulated tiles moves with it. 0 along (1, 0, 0) by default.

### External Forces

- **Scaled Forces** names vector volumes of the input holding accelerations that act in proportion to Density Field.
- **Absolute Forces** names vector volumes holding accelerations that act whatever the density.

Both are read at the frame Limit Source Range sources. In the part of a Frame Range cycle that takes no sources, they are read at the last frame of Source Frame Range and keep acting.

### Density

- **Dissipation** fades density at **Dissipation Rate**, the share lost per second: 0.1 leaves 90% after one second. Off by default; 0.1.
- **Clamp Below** sets density below **Clamp Threshold** to 0 after dissipation. Off by default; 0.001.
- **Use Control Field** scales the dissipation voxel by voxel by **Control Field** mapped from **Control Range** to [0, 1], through **Control Ramp** when **Remap Control Field** is on. **Compute Control Range** sets the range to the smallest and largest value over the active tiles of the last solved frame in memory, and keeps it when there is none. Off by default; `density`, 0 to 1.
- **Emit Density From Flame** turns flame into density: flame mapped from **Density Flame Range** (through **Density Flame Ramp** when **Remap Density Flame Range** is on), times **Density Emission Scale**, is combined by **Density Operation**, Maximum or Add (per second). **Compute Density Flame Range** sets the range from the solved flame. Off by default.

### Temperature

- **Temperature Diffusion** spreads heat to neighbouring voxels, in world units squared per second, with an implicit solve. 0 by default.
- **Cooling Rate** is the share of temperature lost per second. 0 by default.
- **Emit Temperature From Flame** turns flame into heat, mapped as for density through the Temperature Flame controls and **Temperature Emission Scale**. **Temperature Operation** Pull raises temperature toward the emission, closing 1 - 1/e of the gap per second at a **Temperature Strength** of 1; Add adds the emission per second. Off by default.

### Flame

- **Create Flame Field** adds a `flame` field that sources fill. Each voxel burns down by 1 every **Flame Lifespan** seconds, which needs Create Flame Field on. On by default; 0.5 seconds.
- **Add Expansion**, which needs Create Flame Field on, makes burning gas push outward: flame mapped from **Expansion Flame Range** (through **Expansion Flame Ramp** when **Remap Expansion Flame Range** is on), times **Flame Expansion Rate**, is written to a `divergence` field the pressure solve aims for. Expanding gas needs an open side to leave through; in a region with none, the pressure solve removes the mean and the node warns. Off by default; 1.

### Color

- **Create Cd And Alpha Fields** adds a colour field `Cd` and an `alpha` field that the smoke carries. **Default Color** and **Default Alpha** are their values outside the smoke. Off by default; white and 0.
- **Color Dissipation** closes this share of the gap to the defaults per second, alpha only while **Only Dissipate Alpha** is on. With **Remap Color Control Field** on, it is scaled by **Color Control Field** mapped from **Color Control Range** through **Color Control Field Ramp**. 0 by default.
- **Blur** spreads Cd over **Blur Radius** world units per second.
- **Sharpening** raises the contrast of Cd by this much per second of its difference from Cd blurred over **Sharpen Radius**, wherever that difference exceeds **Sharpen Threshold**. 0 by default.

### Speed And Viscosity

- **Calculate Speed Field** adds a `speed` field holding the length of the velocity at each voxel centre after the pressure solve. Off by default.
- **Viscosity** evens out the velocity of neighbouring voxels, in world units squared per second, with an implicit solve. 0 by default.

### Shape

The shaping forces break up smooth smoke. Each has an amount that is 0, and off, by default, a noise that drives it, and a threshold field that says where it acts. The noise depends only on position, time and its settings, so a result does not change with the number of threads, the tiles in use or whether the solve runs on the GPU. A threshold or control field the simulation lacks is ignored: the force then acts everywhere at full strength, except Shredding, which does nothing without its threshold field.

The noise controls are shared:

- **Mode** chooses **Continuous** noise, smooth and drifting over time, or **Block-Based** noise, constant over cubes, in layers from **Base Block Size** down to finer blocks. Blocks smaller than one voxel are left out; a Base Block Size below one voxel uses one voxel, and the node's message says so.
- **Roughness** is how strong each finer layer is next to the one before, **Lacunarity** how much finer it is, and **Max Octaves** how many layers there are. **Pulse Length** is the seconds the noise takes to change.
- **Use Control Field** scales the force by a **Control Field** mapped through its **Control Range**, and through its ramp with **Remap Control Field** on. **Compute Range** sets the Control Range from the last solved frame.

The forces:

- **Disturbance** pushes the smoke about by noise, in world units per second squared, breaking up smooth surfaces. **Reference Scale** is the size of the largest Continuous noise features. Its **Threshold Range** maps **Threshold Field** (density by default) from no to full disturbance; the default, 0.05 down to 0, disturbs the thin smoke at the edges and leaves dense smoke alone.
- **Turbulence** swirls the smoke with noise that neither adds nor removes volume, in world units per second squared. **Swirl Size** is the size of the largest swirls and **Seed** picks another pattern. It acts wherever **Threshold Field** (density by default) is above the first value of **Influence Range**; with **Use As Range** on it ramps up across the range instead.
- **Shredding** tears the smoke into wisps across its **Threshold Field**, temperature by default. Where the field is at or below the first value of **Threshold Range**, the velocity along the field's gradient is stretched, pulling the smoke apart; at or above the second value it is squashed; in between it blends from one to the other. The amount is the fraction of that velocity added or removed per second, and the noise varies it from nothing to twice the amount. Where the field is flat there is nothing to shred along, so the velocity is left alone.

**Shape Advanced** holds the hourglass filtering:

- **Hourglass Amount** smooths away the checkerboard pattern the velocity can fall into between neighbouring voxels, which shows as blocky, jittering detail. 1 removes it at every step. 0, off, by default.
- **Hourglass Scale By Divergence** filters only where the velocity expands or compresses: as much as **Hourglass Divergence Scale** times the divergence, up to Hourglass Amount, so calm regions keep their detail. **Hourglass Use Relative Divergence** measures the divergence against the local speed instead of per second, so fast and slow regions are filtered alike. Off, off and 1 by default.

**Shape Guides** draw the strength of one shaping force over the output, beside the field guide, the way the Field Guides do: from the solved frame in memory, never part of the output, and redrawn without solving again.

- **Shape Guide** chooses the force: **Disturbance**, **Turbulence**, **Shredding** or **Hourglass Filtering**. Disturbance and Turbulence draw their acceleration after the threshold and control fields, Shredding its rate per second, and Hourglass Filtering how strongly the velocity is smoothed, from its divergence. A threshold or control field the solved frame lacks is left out, so the guide draws the force ungated, and the view says so. No Guide by default.
- **Shape Guide Visualize As**, **Shape Guide Plane Orientation**, **Shape Guide Plane Position**, **Shape Guide Range**, **Shape Guide Compute Range** and **Shape Guide Divisions** work as their Field Guides counterparts do.

### Field Guides

A field guide is geometry the 3D view draws over the output, as a guide, while the solver is viewed or its settings panel is open, so you see what the solved frame holds. It is never part of the output: nothing downstream sees it and a render never includes it. It is drawn from the frame the solver already holds in memory, solved fields as they are. Changing a guide control only redraws the guide; nothing is solved again. A frame not solved yet, or no longer in memory, draws no guide until it is solved, and the view says so.

- **Field Guide** chooses what is drawn. No Guide by default.
  - **Density**, **Temperature** and **Flame** draw that field. Flame draws nothing while Create Flame Field is off.
  - **Velocity** draws a line from each sample as far as the velocity carries it in one frame, coloured by speed.
  - **Speed** draws the `speed` field when Calculate Speed Field is on, and the length of the velocity otherwise.
  - **Divergence** draws the goal divergence of the flame expansion, and nothing while Add Expansion is off.
  - **Pressure** draws a field named `pressure`. Solved frames do not keep the pressure, so without a source of that name it draws nothing.
  - **Collision** draws the distance to the nearest collider or closed ground plane, negative inside. Without a collider on Volumes Or Geometry For Collision and Build Collision Mask on, or a closed ground plane, it draws nothing.
  - **Voxel Size** draws a box one voxel across at the low corner of the active tiles.
  - **Bounding Box** draws a box around every active tile.
  - **Active Region** draws a box around each active tile.
  A guide that cannot draw, for a field the simulation lacks or a frame with no active tiles, draws nothing and the view says why.
- **Visualize As** chooses how a field guide draws the field:
  - **3D** puts a point at the centre of each cell of Guide Divisions that lies in an active tile, sized to half a cell, or a velocity line from it.
  - **Plane** draws a slice: a quad per cell with the colour of the field sampled at its centre, or a velocity line from that centre.
  Plane by default.
- **Plane Orientation** is the pair of axes the plane spans: XY, YZ or ZX. XY by default.
- **Plane Position** is a point on the plane. Only its coordinate along the plane's normal counts; the plane spans the bounds of the active tiles in the other two axes. A plane outside those bounds draws nothing. (0, 0, 0) by default.
- **Guide Range** maps field values onto the colour ramp, blue at the first value through cyan, green and yellow to red at the second; for Velocity the value is the speed. Values below the first are not drawn, and in 3D values equal to it neither, so empty air stays clear. 0 to 1 by default.
- **Compute Guide Range** sets Guide Range to the smallest and largest value the guide reads over the active tiles of the last solved frame in memory. It reads the frame in the background and sets the range once done, the node's message saying it is computing until then; pressing it again starts over. With no such frame or no active tiles it keeps the range and says so in the node's message.
- **Guide Divisions** is how many cells the guide samples along x, y and z across the bounds of the active tiles; a plane uses the two along its axes. 40, 40, 40 by default.

### Advanced

- **Minimal GPU Solve** and **Enable Sparse Solving** show whether Simulation Type is Minimal GPU or Sparse. They follow Simulation Type and cannot be changed here.
- **Quantize To Max Substeps** makes every substep a whole number of 1 / Max Substeps of the global substep, so substeps land on the same times whatever the velocity. With Max Substeps 4 and 3 substeps needed, they last 1/4, 2/4 and 1/4. Off by default.
- **Frames Before Solve** is the number of frames from Start Frame that only source and resize, with no forces, movement or pressure solve, so the sources fill the field before it moves. 0 by default.
- **Single V-Cycle For Pressure Projection** solves the pressure with one multigrid V-cycle instead of iterating to the tolerance: faster, but the velocity keeps some divergence. Off by default.
- **Reset Rule** chooses, for Sparse, which tiles changed by the bounds have the **Fields To Reset** set back to their background value at each substep:
  - **Disabled** resets nothing.
  - **Newly Occupied** resets the tiles the bounds add, whatever Extrapolate Velocity Into New Tiles put there.
  - **Newly Deoccupied** names the tiles the bounds remove. Those tiles drop their values, so they always come back at the background.
  - **Newly Occupied Or Deoccupied** does both.
  Disabled by default; Fields To Reset is `vel`.

#### Advection

The Advection group sets how the fields and the velocity are carried along the velocity each substep. The defaults are the solver's own, so a simulation made before these controls existed solves the same.

- **Advection Scheme** is how values are moved: **Semi-Lagrangian** takes one back-trace per voxel, **Modified MacCormack** estimates its error with a forward trace and adds half of it back, and **BFECC** corrects the source by the estimated error and then advects it. Modified MacCormack by default.
- **Advection Clamp Values** is what a corrected value outside the range semi-Lagrangian advection could produce becomes: **None** keeps it, **Clamp** limits it to the range of the source values the back-traced point interpolates, **Revert** takes the semi-Lagrangian value. Revert by default. Semi-Lagrangian ignores it.
- **Advection Blend** is the width of the band below each clamping limit over which the corrected value blends into the limited one, as a fraction of the source range at the voxel. 0 limits sharply, as it does by default.
- **Advection Trace Method** is the integrator of one trace step, from **Forward Euler** (first order) through **Average Of Two**, **Explicit Midpoint** and **Runge-Kutta 3** to **Runge-Kutta 4**, in increasing accuracy and cost. Explicit Midpoint by default.
- **Advection Cfl Condition** splits a trace into steps of at most this many voxels, the count taken from the speed where the trace starts. 1 by default.
- **Advection Limit Steps** and **Advection Max Steps** cap the steps one trace is split into, for the fields and velocity. On and 16 by default.
- **Advection Limit Batch Size** and **Advection Max Batch Size** cap how many fields share one trace, a vector field counting as one. Off by default, so all of them share one; 4 when on. Velocity is always advected one component at a time.
- **Advection Extra Fields** lists, separated by spaces, fields advected besides density, temperature and flame. It is separate from Extra Fields in Bounds, which keeps tiles simulated.
- **Use Field Advection Settings For Velocity** advects velocity with the settings above. On by default. Off, **Velocity Advection Scheme**, **Velocity Advection Clamp Values**, **Velocity Advection Blend**, **Velocity Advection Trace Method** and **Velocity Advection Cfl Condition** apply to velocity instead, and are greyed out while it is on.

Every advection control is part of the simulation: changing one solves the simulation again.

### Output

- **Fields To Export** is the length of the Export Fields list. Each entry has:
  - **Export** outputs the field; off keeps the entry without outputting it.
  - **Field** names a scalar or vector field, or `vel` for the velocity. A field named twice is output once; a field the simulation lacks is skipped and named in the node's message.
  - **Visualization** chooses how the viewer shows the field. **Smoke** outputs a scalar field as the fog volume it is solved as, which the viewer draws. **Invisible** sets a scalar field's grid class to unknown, so the viewer does not draw it. The values are the same either way, and vector fields are never drawn.
  3 entries by default: `density` as Smoke, `temperature` and `vel` as Invisible.

### Look

The Look page bakes the solved fields into the volumes a renderer reads, with the same controls as [PyroBakeVolume](PyroBakeVolume.md); see that page for what each one does. The bake runs after the simulation's cache, so editing a Look control bakes the solved frames again without solving them.

- **Enable Look** bakes the controls of this page into the output: the smoke, fire and emission volumes, made from every solved field and put over the exported ones. Off by default, which leaves the output as the density, temperature and velocity fields.
- **Enable Max Vis Resolution** and **Max Vis Resolution** add a coarser, proxy-purpose preview copy of each volume larger than that many voxels along its longest side, and tag the full-resolution volumes with the render purpose. The viewer's purpose display decides which is drawn, and renders use the render-purpose volume.
- The **Smoke** and **Fire** groups hold the Smoke and Fire controls of PyroBakeVolume.
- The **Material Assignment** group holds **Assign Material** and **Material Path**, which bind a USDVolumeMaterial to the output volumes through GeoToUSD. The Shadow Color, Shadow Density and Ambient Shadow Scale controls do not reach the material yet.
- The **Bindings** group names the volumes the bake reads and writes.

### Post-Process

The Output Post-Process group holds the controls of [PyroPostProcess](PyroPostProcess.md): wind added to the velocity, combining volumes, culling, resampling, flame folded into density, 16-bit floats and min/max metadata. It runs on the output after the Look bake and before the proxy-purpose copy is made. Its wind is the solver's own **Wind Speed** and **Wind Direction** from the Wind page, so the group has no wind controls of its own; **Add Wind To Velocity Field** and **Velocity Volume** are there.

## Checkpoints

With **Save Checkpoints** on, every **Checkpoint Interval** solved frames the solver writes its whole state to `<Base Folder>/<Base Name>.v<Version>.<frame>.ngeo`, the frame padded to four digits: every scalar and vector field, the staggered velocity, the active tiles, the frame, and a hash of everything the simulation depends on. After writing one it deletes the oldest checkpoints beyond **Checkpoint Trail Length**, among the frames up to the one just written.

When a frame is asked for that is not in memory, as after reopening the project or once the cache has been purged, the solver goes on from the newest checkpoint at or before that frame whose hash matches the current simulation, rather than solving again from **Start Frame**. A checkpoint saved by a different simulation, with other parameters or inputs, is ignored, and the node's info says so. The checkpoint parameters do not change the simulation, so turning them on or changing them keeps every solved frame.

The files are in the native geometry format and read back with GeoFile like any other geometry cache.

## Quick Setups

Choosing an entry of **Quick Setups** creates its nodes beside the solver, connects them, and sets the solver's parameters. Undo removes the nodes, reconnects the inputs and restores the parameters in one step. Run on a graph with no PyroSolver selected, a setup creates one first. A node that already feeds an input of the solver is merged with the new one by a GeoMerge node, so nothing already connected is lost.

- **Initialize Sources** adds a PyroSource feeding a VolumeRasterizeAttributes into Volumes For Sourcing. The VolumeRasterizeAttributes takes the solver's Voxel Size and splats every attribute the PyroSource's preset writes. A GeoPrimitive sphere at the origin feeds the PyroSource as a default emitter, so the setup solves on an empty graph; its radius is at least three of the solver's voxels, so a coarse Voxel Size still sources something. Replace it with the geometry to emit from. Initialize Explosion and the other setups that add a PyroSource do the same.
- **Initialize Smoke** does the same, sources `density` only, and turns Create Flame Field off.
- **Initialize Fire** does the same with a fire PyroSource, sources `flame` and `temperature`, and turns Create Flame Field on.
- **Initialize Explosion** is Initialize Fire, and also turns on Add Expansion, Emit Temperature From Flame and Emit Density From Flame, so the burning flame pushes the gas outward and feeds heat and smoke.
- **Add Color Source** adds a colour PyroSource and VolumeRasterizeAttributes, adds sources for `Cd` and `alpha`, and turns Create Cd And Alpha Fields on.
- **Reference Bound** adds a VDBFromPolygons that makes a `bound` fog volume from geometry, adds a Source Volumes entry that copies it into a `bound` field, and adds `bound` to Extra Fields so the tiles it covers stay simulated.
- **Setup SDF Collision** adds a VDBFromPolygons that makes a distance volume named `surface` from geometry into Volumes Or Geometry For Collision, and sets Collision Type to Collision Source.
- **Create Pyro Look** adds a PyroBakeVolume after the solver, set to Fire when Create Flame Field is on and to Smoke otherwise.
- **Create Lights** adds a distant key light and a dome fill light, merged by a USDMerge.
- **Create Lights/Cameras** is Create Lights with a camera added to the merge. The camera looks down -Z from far enough along +Z that the solver's Size and Center box fills its view.
- **Create Render Stage** adds a PyroBakeVolume after the solver (the one already there, if any), a GeoToUSD, the lights and camera of Create Lights/Cameras, a USDMerge uniting them, and a USDRender that draws the result.
- **Sharpen Volume** adds a PyroPostProcess after the solver and sets Sharpening to 1.
- **Cache Simulation** turns the solver's Cache Simulation on and adds a GeoFileCache after it. Set its Filename, then render it to write the frames.
