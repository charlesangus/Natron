# PyroSolver

Tolerance: none recorded.

PyroSolver simulates smoke and fire. You give it volumes to start from, such as a ball of smoke or a patch of burning fuel, and it works out frame by frame how they move, burn and flow around things.

The solver does four jobs: it takes in the sources, burns the flame, carries everything along with the moving air, and keeps the air from piling up or thinning out. What pushes the air, such as the lift of hot smoke or a wind, comes from pyro microsolvers connected to the **Forces** input. **With nothing connected to Forces, hot smoke does not rise**; it only moves with the velocity the sources and colliders give it, and with the push of an expanding flame.

Shading is separate too: bind a [USDVolumeMaterial](../../Scene/docs/USDVolumeMaterial.md) to the solver's volumes after GeoToUSD to give them a look. General volume nodes finish them for storage: [VDBActivate](../../Geometry/docs/VDBActivate.md) culls and prunes, [VDBResample](../../Geometry/docs/VDBResample.md) resamples, [VDBVectorMerge](../../Geometry/docs/VDBVectorMerge.md) makes vectors of component volumes and [VDBConvert](../../Geometry/docs/VDBConvert.md) at 16-bit shrinks them to half floats.

## Inputs

- **Volumes For Sourcing** holds the volumes that feed the simulation. The Sourcing page picks them by name.
- **Volumes Or Geometry For Collision** holds the solid things the smoke flows around: polygons, distance volumes, or both. Optional.
- **Forces** takes a chain of pyro microsolvers. They run in every substep, the one furthest upstream first. Join two chains with [PyroMerge](PyroMerge.md). If one of them cannot run on the GPU, the frame solves on the CPU and the node says which one. Optional.

## What the simulation holds

The simulation is a set of named fields on a grid of voxels:

| Field | What it is |
| --- | --- |
| `density` | How thick the smoke is. |
| `temperature` | How hot the air is. A buoyancy microsolver reads it. |
| `flame` | How much is burning: 1 is a full flame, 0 is out. There while Create Flame Field is on. |
| `vel` | The velocity of the air. |
| `speed` | The length of the velocity. There while Calculate Speed Field is on. |
| `divergence` | How fast burning gas expands. There while Add Expansion is on. |
| `collision`, `collisionvel` | The distance to the nearest collider, negative inside, and that collider's velocity. There while something collides. |

A source or a microsolver can add more fields of any name.

## What happens in a frame

A frame is one or more substeps. Each substep, in this order:

1. The sources merge into the fields.
2. The simulated region grows or shrinks to follow the smoke.
3. The colliders are placed.
4. The flame gives off smoke and heat, and burns down.
5. The fields move with the velocity.
6. The fields are cleared inside the colliders.
7. The microsolvers on Forces run.
8. Viscosity and the pressure solve even out the velocity, keep it out of the colliders and make room for expanding gas.

Every solved frame is kept, so playing back or scrubbing does not solve it again. Changing a control or an input that affects the result starts again from Start Frame. The output is empty before Start Frame.

## Setup

- **Reset Simulation** throws away every solved frame and solves again from Start Frame.
- **Start Frame** is the first frame solved. Default 1.
- **Voxel Size** is the size of a voxel, in world units. This is the main quality control: halving it shows finer detail and takes eight times the voxels. Default 0.1.
- **Velocity Voxel Scale** makes the velocity's voxels this many times larger. Above 1 is faster and softer. Default 1.
- **Simulation Type** says how much of space is simulated. Default Sparse.
  - **Sparse** simulates only the space near the smoke, and follows it.
  - **Dense** simulates all of the Size and Center box.
  - **Minimal GPU** keeps the box on the GPU all the time and takes the same number of substeps every frame. It plays fastest, but keeps no frames, so going back solves again from Start Frame.
- **Use Gpu** says where to solve. **Auto** uses the GPU for fields of 65536 active voxels or more, **On** always uses it when there is one, **Off** never does. Default Auto.
- **Global Substeps** splits every frame into this many equal parts. Raise it when fast sources leave gaps. Default 1.
- **Max Substeps** lets fast frames split further, up to this many substeps per part. Default 1.
- **Cfl Condition** is how many voxels the fastest smoke may cross in one substep before the solver splits it. Lower is more accurate and slower. Default 1.
- **Advection Reflection** keeps more of the swirl in the smoke for some extra memory or solving. Default Single Project. The smoke moves with a divergence-free velocity in every mode.
  - **Disabled** is the fastest and loses the most swirl. It suits sims with strong expansion, such as explosions.
  - **Single Project** keeps one pressure solve per substep. It stores what each solve removes in one more velocity field and puts it back at the next substep.
  - **Double Project** adds a second pressure solve per substep and needs no extra field.
- **Reflection Amount** is how much of that effect to use. 0 is the same as Disabled. Default 1.
- **Cache Simulation** keeps every solved frame. Off keeps only the last. Default on.
- **Cache Memory** is how much RAM, in MB, the kept frames may use before older ones move to disk. Default 4096.

### Checkpoints

Checkpoints are files holding the whole state of the simulation, so a long solve can go on where it stopped, for example after you reopen the project. The solver looks for the newest one at or before the frame it needs. A checkpoint made with other settings or inputs is ignored, and the node says so. Changing these controls never throws away solved frames.

- **Save Checkpoints** writes and reads checkpoints. Default off.
- **Checkpoint Base Name** starts each file name: `<Checkpoint Base Name>.v<Checkpoint Version>.<frame>.ngeo`. Default `pyro`. The simulation of a view other than the first, or one made different by the render context variables it reads, adds a tag of its own before the frame, as in `pyro.v1.view1.0020.ngeo` or `pyro.v1.ctx<16 hex digits>.0020.ngeo`, so each keeps, lists and prunes its own checkpoints.
- **Checkpoint Folder** is where they go. It is created when missing, and may use project path variables such as `[Project]`.
- **Checkpoint Version** is the version number in the file name. Raise it to keep an earlier set. Default 1.
- **Checkpoint Trail Length** is how many of the newest checkpoints to keep. 0 keeps them all. Default 2.
- **Checkpoint Interval** is how many frames go between checkpoints. Default 5.
- **Checkpoint Status** shows the last checkpoint written in this session and the checkpoint frames on disk under the current Base Name and Version, for example `Last written: frame 20 → /sim/pyro.v1.0020.ngeo; 2 on disk (frames 15, 20)`. When none of them can be resumed from because the solve has changed since they were written, it ends in `stale: the solve changed since they were written`. When only some can, it names the stale frames, and any unreadable files, after the list, as in `; stale: frame 10; unreadable: frame 15`. Stale checkpoints are never resumed from.

## Bounds

These controls say which part of space is simulated.

- **Limit Maximum Size** keeps the simulation inside the box of **Size** and **Center**. Dense and Minimal GPU always use the box. Default off; the box is 4 x 6 x 4 around (0, 2, 0).

The other controls are for Sparse only:

- **Padding** is the space kept around the smoke, in world units. Default 0.2.
- **Reference Fields** lists the fields that count as smoke here, separated by spaces, and **Reference Threshold** the value above which they do. Defaults `density flame` and 0.001. `flame` is skipped while Create Flame Field is off.
- **Extra Fields** lists fields that keep their own space simulated wherever they hold anything, without padding. Default empty.
- **Resize In Full Tiles** pads whole blocks of 8 x 8 x 8 voxels, which is quicker and a little larger. Default off.
- **Extrapolate Velocity Into New Tiles** starts newly added space with the velocity beside it instead of still air. **Falloff** is how quickly that fades with distance, and **Blend Width** how wide the fading band is, as a multiple of the padding. Default off, 0 and 0.
- **Expand By Velocity** uses the smoke's speed instead of Padding: **Min Padding** everywhere, up to **Max Padding** for fast smoke, growing ahead of it by **Expansion Rate** and to its sides by **Tangential Rate**. Default off; 0.1, 1, 1 and 0.25.

## Sourcing

The **Source** entries feed the input's volumes into the simulation. They run in order in every substep.

- **Limit Source Range** sources only on some frames. Default off. Minimal GPU always limits them.
  - **Range Type** **Static Frame** takes the sources from the input at **Frame** all the time. **Frame Range** sources during **Source Frame Range** and then waits until **Cycle Length** frames have passed to start again. Default Frame Range, 1 to 24, cycle 24.
- **Source Instances** copies every source volume to each loose point of the input, turned by the point's `orient`. Default off.
- **Number Of Sources** is how many entries there are. Default 2: `density` and `temperature`, both with Maximum. A third starts as `vel` with Pull.

Each entry has:

- **Activation** turns it off without losing its settings.
- **Operation** says how the source and the field combine. Default Maximum for scalars.
  - **Copy**, **Add**, **Subtract**, **Multiply**, **Divide**, **Maximum**, **Minimum** and **Average** do what they say.
  - **Pull** moves the field toward the source a little at a time, which suits velocity.
  - **Blend** weighs the two by Source Weight and Target Weight.
  - **None** does nothing.
- **Source Rank** is **Scalar** for a single value such as density, or **Vector** for a velocity.
- **Source Volume** is the name of the volume to read. For a vector you may give three names, for x, y and z.
- **Target Field** is the field to change. `vel` is the velocity, and `flame` makes the source burn. A new name adds a field.
- **Source Weight** and **Target Weight** name the weights Blend uses: a volume of the input and a field.
- **Source Scale** multiplies the source. Default 1.
- **Use Timestep** makes Add put in the same amount per second however many substeps there are. Default off.
- **Acceleration Strength** and **Deceleration Strength** are how fast Pull speeds the field up and slows it down. **Direction Strength**, above 0, turns a vector toward the source separately from its length. Defaults 1, 0 and 0.
- **Use Vector Length** makes Maximum and Minimum keep the longer or shorter vector as a whole. Default off.
- **Avoid Negatives** stops Subtract at 0. Default off.

## Collision

Colliders push the smoke, and the smoke never pushes them. The solver fits the flow to the colliders' surface exactly, so there is no strength to set.

**Collision Range**

- **Limit Collision Range** collides only on some frames. **Collision Range Type**, **Collision Frame**, **Collision Frame Range** and **Collision Cycle Length** work as they do for sources. Default off.

**Source Collision**

- **Collision Type** says how to read the input. Default Collision Geometry.
  - **Collision Geometry** turns polygons into a solid, and uses a distance volume as it is. A mesh with holes collides as a thin shell.
  - **Collision Source** uses the input's distance volume, the one named `surface` first. Its velocity comes from a volume named `v`, or else from points with `v`.
  - **SDF + Volume Velocity** uses the volumes named by **Collision Sdf** and **Collision Velocity Volume**. Defaults `collision` and `v`.
- **Collision Voxel Size** is how finely polygons are turned into a solid. Lower it when thin parts let smoke through. 0 uses Voxel Size. Default 0.
- **Collision Offset** makes the colliders larger, or smaller when negative, in world units. Default 0.
- **Collision Velocity Scale** multiplies how hard moving colliders push. Default 1.
- **Collision Deforming Geometry** reads the colliders again on every frame. Turn it off for a collider that never moves, to solve faster. Default on.

**Ground Planes**

- **Collision X Ground Plane**, **Collision Y Ground Plane** and **Collision Z Ground Plane** each add an endless flat wall. **Closed Below** makes everything below it solid, **Closed Above** everything above it, and **Open** adds none. Default Open.
- **Collision X Ground Plane Position**, **Collision Y Ground Plane Position** and **Collision Z Ground Plane Position** place the walls. Default 0.

**Advanced Collision Mask**

- **Build Collision Mask** uses the collision input. Off ignores it; the ground planes still work. Default on.
- **Limit Collision Bandwidth** measures distances only within **Collision Bandwidth** voxels of the surface, which is faster. Default on, 3.
- **Use Point Velocity For Collisions** moves the colliders' surface with their points. Default on.
- **Use Volume Velocity For Collisions** works out a velocity from how the surface moves between frames, for colliders that carry none. It cannot see a surface sliding along itself, such as a spinning ball. Default off.
- **Collide With Non Sdf** also collides with fog volumes, where they reach 0.5. Default off.

**Collision Correction**

- **Correct Collisions** clears the **Fields To Correct** inside the colliders, so no smoke shows there. Default on, `density temperature flame`.

## Combustion

Source some `flame` and it burns: it leaves smoke behind, can heat the air and push outward, and goes out. With the defaults a flame leaves smoke of half its strength, so a source of flame alone is enough for a fire with smoke.

- **Create Flame Field** adds the flame. Off turns off everything on this page. Default on.
- **Flame Lifespan** is how many seconds a full flame takes to go out once it is no longer sourced. Default 0.5.

**Smoke from flame**

- **Emit Density From Flame** makes the flame give off smoke. Default on.
- **Density Operation** is **Maximum**, which raises the smoke to the emitted amount, or **Add**, which adds that amount every second. Default Maximum.
- **Density Emission Scale** is how much smoke a full flame gives off. Default 0.5.

**Heat from flame**

- **Emit Temperature From Flame** makes the flame heat the air. Turn it on to make a sourced flame rise under a buoyancy microsolver. Default off.
- **Temperature Operation** is **Pull**, which warms cooler air toward the emitted heat, or **Add**, which adds heat every second. Default Pull.
- **Temperature Strength** is how fast Pull works. Default 1.
- **Temperature Emission Scale** is how hot a full flame is. Default 1.

**Expansion**

- **Add Expansion** makes burning gas swell and push the air outward, for fireballs and explosions. The gas needs an open side to leave through; in a closed box it has nowhere to go and the node warns you. Default off.
- **Flame Expansion Rate** is how much a full flame grows per second, as a share of its volume. Default 1.

Each of the three reads the flame through its own range:

- **Density Flame Range**, **Temperature Flame Range** and **Expansion Flame Range** are the flame values that give none and all of the effect. Default 0 to 1.
- **Compute Density Flame Range** and **Compute Temperature Flame Range** set the range from the flame of the last solved frame. With no such frame the range stays as it is.
- **Remap Density Flame Range**, **Remap Temperature Flame Range** and **Remap Expansion Flame Range** shape what lies between with **Density Flame Ramp**, **Temperature Flame Ramp** and **Expansion Flame Ramp**. Default off.

**Control fields**

Each of the three can also be scaled voxel by voxel by another field of the simulation, for example to give off smoke only where the air is hot. A control does nothing while its effect is off.

- **Use Density Control Field**, **Use Temperature Control Field** and **Use Expansion Control Field** turn the control on for the smoke from flame, the heat from flame and the expansion. Default off.
- **Density Control Field**, **Temperature Control Field** and **Expansion Control Field** name the scalar field that does the scaling. Default `density`. The field is read before this step emits or burns anything, so naming `density`, `temperature` or `flame` uses its value from before the step. A field the simulation does not hold, a vector field or an empty name leaves the effect at full strength, and the node says so.
- **Density Control Range**, **Temperature Control Range** and **Expansion Control Range** are the control values that give none and all of the effect; values outside are clamped. With both equal, values from that number up give all of it and the rest none. Default 0 to 1.
- **Compute Density Control Range**, **Compute Temperature Control Range** and **Compute Expansion Control Range** set the range from the control field of the last solved frame. With no such frame the range stays as it is.
- **Remap Density Control Field**, **Remap Temperature Control Field** and **Remap Expansion Control Field** shape what lies between with **Density Control Ramp**, **Temperature Control Ramp** and **Expansion Control Ramp**, a straight line from 0 to 1 by default. Default off.

## Simulation

- **Time Scale** speeds time up or slows it down: 0.5 is half speed. Default 1. Each frame lasts what Time Scale is at that frame, so animating it changes how fast time goes from then on and leaves the time already simulated alone: the noise of the shape forces and a PyroFieldKernel's `@Time` go on from where they were.
- **Calculate Speed Field** adds the `speed` field, for shading or for a microsolver to read. Default off.
- **Viscosity** makes the gas thicker, so it moves as one and swirls less. Default 0.

**Hourglass Filtering** removes a checkerboard pattern the velocity can fall into, which shows as blocky, jittering detail.

- **Hourglass Amount** is how much of the pattern to remove in each substep. Default 0, off.
- **Hourglass Scale By Divergence** filters only where the air expands or is squeezed, so calm parts keep their detail. Default off.
- **Hourglass Use Relative Divergence** compares that with the local speed, so slow and fast parts are treated alike. Default off.
- **Hourglass Divergence Scale** is how easily the filter reaches its full amount. Default 1.
- **Visualize Filter Strength** outputs the guide field `filterStrength`: in each voxel, Hourglass Amount times how strongly the filter acts there, from 0 to the amount, and 0 outside the simulated fluid or when the amount is 0. With Double Project it holds the second filter pass. Default off. To inspect it, connect a VolumeVisualize node, set its Group to `filterStrength` and use its Plane mode to draw a slice at any position and orientation.

## Advanced

- **Minimal Gpu Solve** and **Enable Sparse Solving** show what Simulation Type is set to. They cannot be changed here.
- **Quantize To Max Substeps** makes substeps land on the same moments whatever the velocity. Default off.
- **Frames Before Solve** is how many frames only take in the sources before anything moves. Default 0.
- **Single V Cycle For Pressure Projection** solves the pressure roughly, which is faster and lets the smoke gain or lose a little volume. Default off.
- **Reset Rule** sets the **Fields To Reset** back to empty in space that Sparse has just added (**Newly Occupied**), just removed (**Newly Deoccupied**) or both (**Newly Occupied Or Deoccupied**). Removed space always comes back empty. Default Disabled, `vel`.

### Advection

These controls say how the fields are carried along by the velocity. The defaults suit most work.

- **Advection Scheme** trades sharpness for speed. **Semi-Lagrangian** is the fastest and softest. **Modified MacCormack** and **BFECC** correct its error and keep more detail. Default Modified MacCormack.
- **Advection Clamp Values** says what to do when that correction overshoots: **None** keeps it, **Clamp** limits it, **Revert** goes back to the uncorrected value. Default Revert.
- **Advection Blend** softens the switch to the limited value. Default 0.
- **Advection Trace Method** is how the path of the smoke is followed, from **Forward Euler**, the fastest, through **Average Of Two**, **Explicit Midpoint** and **Runge-Kutta 3** to **Runge-Kutta 4**, the most accurate. Default Explicit Midpoint.
- **Advection Cfl Condition** is the most voxels one step along that path covers. Default 1.
- **Advection Limit Steps** and **Advection Max Steps** cap the number of those steps. Default on, 16.
- **Advection Limit Batch Size** and **Advection Max Batch Size** cap how many fields move together. Default off, 4.
- **Advection Extra Fields** lists more fields to move, besides density, temperature and flame. Default empty.
- **Use Field Advection Settings For Velocity** moves the velocity the same way. Off, the velocity uses its own **Velocity Advection Scheme**, **Velocity Advection Clamp Values**, **Velocity Advection Blend**, **Velocity Advection Trace Method** and **Velocity Advection Cfl Condition**. Default on.

## Output

- **Fields To Export** is how many **Export Field** entries there are. Each outputs one field as a volume. Default 3: `density`, `temperature` and `vel`.
  - **Export** turns the entry off without losing it.
  - **Field** is the field's name. A field the simulation does not have is skipped, and the node says so.
  - **Visualization** says whether the viewer draws the volume: **Smoke** or **Invisible**. The values are the same either way. By default only density is drawn.

To bake the look of a fire you also need its flame: add an entry for `flame`.

After the exported fields come the guide fields of the microsolvers whose **Export Guide Field** is on, such as [PyroDisturb](PyroDisturb.md), [PyroTurbulence](PyroTurbulence.md), [PyroShred](PyroShred.md) and [PyroVortexConfine](PyroVortexConfine.md). Each is named after its node with `_guide` appended; since node names are unique only within a group, the solve fails, naming both, when two microsolvers in the Forces chain export a guide of one name. Each guide is output whether or not **Export Fields** names it, as is `filterStrength` while **Visualize Filter Strength** is on. Draw them with VolumeVisualize.

## Tips

- Nothing rises? Check that a buoyancy microsolver is connected to Forces, and that something sources `temperature` or Emit Temperature From Flame is on.
- Set up the motion with a large Voxel Size, then lower it. Smaller voxels also change how the smoke breaks up, so check again at the final size.
- When smoke leaks through a thin collider, lower Collision Voxel Size.
