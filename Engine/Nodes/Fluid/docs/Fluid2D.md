# Fluid2D

Simulates smoke and fire on a 2D grid. Source adds smoke, heat and fuel, Velocity pushes the fluid, and Collision marks cells the fluid cannot enter. Hot smoke rises, swirls and fades; fuel burns into flame, heat and more smoke. The result is output as image layers, so it can be graded, merged, or used to drive other nodes.

## Inputs

| Input | Used for |
|---|---|
| Source | The image whose chosen channels add density (smoke), temperature (heat) and fuel to the simulation every frame. Its layers can also carry a velocity for the source and a force. Optional. |
| Velocity | An image whose first two channels are a velocity, pushing the fluid. Optional. |
| Collision | An alpha mask of cells the fluid cannot enter, read on every frame, so colliders can move. A layer of it can carry how fast they move. Optional. |

All three inputs are read over the whole Format, whatever the viewer shows, and are resampled into the simulation grid, so they may be a different size from the Format.

## Controls

**Format and Resolution Scale.** The simulation domain is the Format multiplied by Resolution Scale, so a scale of 0.5 simulates on a quarter of the cells. The output is always the Format's size. Resolution Scale changes how fine the simulation is, not how big the image is. A finer grid costs more time and memory; the Info line shows the grid size and the memory it needs.

**Boundary.** What happens at the edges of the domain.
- Open: fluid flows out through the edges.
- Closed: the edges are walls and keep the fluid inside, so smoke piles up against the top.
- Padded: everything outside the domain is empty, so fluid that crosses an edge is lost.

**Source group.**
- Density Channel: the channel of Source that adds smoke. Alpha by default; Red, Green, Blue, Luminance or None are also available.
- Temperature Channel: the channel of Source that adds heat. Alpha by default. Hot fluid rises while Buoyancy is above 0.
- Fuel Channel: the channel of Source that adds fuel. None by default, so nothing burns until a channel is chosen.
- Density Source Mode, Temperature Source Mode and Fuel Source Mode: how each field meets what Source supplies.
  - Add: Source adds to what is there every frame, so a steady source builds up.
  - Max (the default): the field is raised to the Source's value where it is lower and left alone where it is higher, so a steady source holds its level.
  - Replace: the field is set to the Source's value wherever Source is above 0, lower or higher, so the inside of the source always shows exactly the Source.
- Density Source Scale, Temperature Source Scale and Fuel Source Scale: multiply what Source supplies. In Add mode the scale is the amount added per frame.
- Source Velocity Layer: a layer of Source, such as `forward`, whose first two channels are the source's own velocity. Where the source is, the fluid takes on that velocity in proportion to how much the Source adds there (density, temperature or fuel after its Source Scale, whichever is highest), up to 1, so a moving source leaves a trail that follows it rather than a static column. None (the default) adds no velocity. Without a Source image the layer is ignored and the node shows a note saying so.
- Source Velocity Scale: multiplies the velocity read from Source Velocity Layer. Negative values reverse it.

**Fire group.** Fuel burns wherever the temperature reaches Ignition Temperature.
- Ignition Temperature: the temperature at which fuel starts to burn.
- Burn Rate: how fast burning fuel is used up. The fraction burned each frame is 1 - exp(-Burn Rate). 0 turns burning off.
- Flame Lifetime: how many frames a flame takes to fade to about a third once its fuel stops burning. 0 shows flame only where fuel burns this moment.
- Heat Output: the temperature added per unit of fuel burned, so a fire rises while Buoyancy is above 0.
- Smoke Output: the density added per unit of fuel burned.
- Expansion: how much burning gas swells. The pressure solve lets the fluid spread out by this much per unit of fuel burned per frame, so flames push outwards. 0 turns it off.

**Velocity group.**
- Velocity Mode: Add pushes the fluid by the Velocity image each frame; Set replaces the fluid's velocity wherever the input is connected.
- Velocity Scale: multiplies the Velocity image. Negative values reverse it.
- Vector Units: the unit of every image vector the node reads: the Velocity image, Source Velocity Layer, Force Layer and Collider Velocity Layer, in full-resolution pixels of each image. Pixels Per Frame (the default) matches motion vectors. Pixels Per Second divides velocities by the project's frame rate and Force Layer accelerations by its square, and changing the frame rate then simulates the frames again. Substeps need no conversion: each substep moves its share of the frame.
- Collider Velocity Layer: a layer of the Collision image, such as `forward`, whose first two channels are how fast the colliders move. Their walls then push the fluid along at that velocity instead of holding it still, so a collider moving right sweeps smoke to the right. None (the default) keeps the colliders at rest. Without a Collision image the layer is ignored and the node shows a note saying so. Colliders whose shape changes from frame to frame make the pressure solver rebuild its grid hierarchy every frame and start from zero pressure, so such sims step more slowly and may need a higher Max V Cycles.
- Force Layer: a layer of Source whose first two channels are an acceleration added to the fluid's velocity each frame wherever it is not 0. None (the default) adds nothing. Without a Source image the layer is ignored and the node shows a note saying so.
- Force Scale: multiplies the acceleration read from Force Layer. Negative values reverse it.

A Source Velocity Layer, Collider Velocity Layer or Force Layer that its image does not have stops the render with an error naming the layer.

**Solver group.**
- Advection: how the flow carries smoke, heat and velocity along. Semi-Lagrangian is the fastest and steadiest but smooths fine detail. MacCormack (the default) keeps more detail and is limited so it cannot overshoot. BFECC also keeps detail and is slightly softer but steadier.
- Tolerance: how much squeezing or stretching of the fluid the pressure solve may leave. Smaller values keep the fluid more incompressible and take more V Cycles.
- Max V Cycles: the most pressure iterations per substep. If it runs out before reaching Tolerance, the last result is used and the node shows a warning once.
- Buoyancy: how strongly temperature lifts the fluid.
- Density Weight: how strongly density pulls the fluid down.
- Dissipation: how fast density fades. 0 keeps it forever.
- Cooling: how fast temperature fades, per frame. 0 keeps the heat forever.
- Wind Direction: where the wind blows to, in degrees: 0 is to the right and 90 is up.
- Wind Speed: how fast the wind blows, in pixels per frame. On a Format with non-square pixels a pixel's width counts as it is displayed (the pixel aspect ratio times its height), so Wind Direction is the angle seen in the Viewer.
- Wind Strength: how quickly the fluid takes on the wind's velocity. The share of the difference left after a frame is exp(-Wind Strength). 0 turns the wind off.
- Vorticity: adds back the swirls that advection smooths out. Higher values give more small eddies.
- Turbulence: the strength of a swirling noise that stirs the fluid. 0 turns it off.
- Turbulence Scale: the size of the noise's swirls in simulation cells. Keep it at about 48 or more for noise the pressure solve has little to correct.
- Turbulence Medium and Turbulence Medium Scale: a second, finer band of turbulence with its own noise, its strength and swirl size. 0 turns it off.
- Turbulence Small and Turbulence Small Scale: a third, finest band, its strength and swirl size. 0 turns it off.
- Turbulence Seed: changes the noise pattern without changing its character.

**Time group.**
- Start Frame: the frame the simulation starts from, empty. Frames before it show the empty start state.
- Substeps: how many simulation steps make up a frame. More substeps follow fast motion more closely and cost in proportion.
- Reset: throws away the simulated frames so the simulation runs again from Start Frame.

**Cache group.** See Baking below: Cache File, Bake End, Bake, Load From Cache and Clear Cache.

## Output layers

| Layer | Contents |
|---|---|
| `density` | One channel, the smoke density. |
| `temperature` | One channel, the heat. |
| `fuel` | One channel, the fuel not yet burned. |
| `flame` | One channel, how strongly fuel burns, fading over Flame Lifetime. Grade or colour it for the look of fire. |
| `vel` | Two channels, x and y: the velocity in pixels per frame, ready to drive a vector blur as a motion layer. |
| RGBA | A preview of the density in every channel, so the node shows smoke when viewed. |

Connect Fluid2DShade after Fluid2D to shade the density, flame and temperature layers into a coloured picture of smoke and fire.

## How frames are simulated

The simulation runs one frame after another from Start Frame. Asking for frame 40 runs frames 1 to 40 in order unless some are already known; a progress bar shows long runs and cancelling stops them within a moment. Each frame, once simulated, is kept in memory, so:

- Scrubbing back to a frame already seen shows it at once, with no new simulation.
- Playing forward simulates one new frame per frame shown.
- Changing any control that affects the result, or the inputs, throws away the frames after Start Frame; the next view simulates again. Changing the viewer's proxy scale or region of interest does not, because the simulation does not depend on them: the stored result is resampled to the scale requested, so the look at proxy 1/2 matches the full-size look.
- Reset forces a fresh run from Start Frame even if nothing changed.

Memory use grows with the grid and the number of frames kept; Clear Cache forgets the frames held in memory.

## Baking

Bake simulates Start Frame to Bake End in order, in the background, and writes each frame to Cache File as a float EXR (use `####` or `%04d` for the frame number, for example `smoke.####.exr`). The files hold the whole simulation state, one pixel wider and taller than the grid, or two pixels more than twice its height once there is fuel or flame, and are not images to view. The progress panel shows the bake and cancels it; frames already written stay.

With Load From Cache on, the node reads baked frames instead of simulating them, and simulates on from the last baked frame if you go past it. Frames baked with other settings are not used: the node warns and simulates instead. Bake again after changing settings. Clear Cache forgets the RAM frames only; the files stay.

## GPU

Each frame's steps run on the GPU when it is available and the grid is large enough to pay for it, counting the cells times the substeps. Otherwise, or if the GPU fails or is lost partway, the same steps run on the CPU. The two agree within a small tolerance, not bit for bit, so a sequence can differ in the last digits between a GPU and a CPU run.

## Tips

- Set Boundary to Closed for a box of smoke, Open for a plume that leaves the frame.
- For a source that runs only on some frames, animate the Source image; the simulation adds it every frame.
- Lower Resolution Scale while setting up a look, then raise it for the final; the shapes change with the grid, so check the final scale before delivering.
- If the node warns that the pressure solve did not converge, raise Max V Cycles or loosen Tolerance.
- For fire, choose a Fuel Channel, give Source enough temperature to reach Ignition Temperature, and connect Fluid2DShade after Fluid2D to shade the smoke and flame.
- Feed a render's `forward` vectors to Source Velocity Layer so a moving emitter drags its smoke along.
- Feed `vel` to a vector blur to smear a render along the smoke's motion.
