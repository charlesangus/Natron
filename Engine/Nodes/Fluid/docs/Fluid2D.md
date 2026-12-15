# Fluid2D

Simulates smoke on a 2D grid. Source adds smoke and heat, Velocity pushes the fluid, and Collision marks cells the fluid cannot enter. Hot smoke rises, swirls and fades. The result is output as image layers, so it can be graded, merged, or used to drive other nodes.

## Inputs

| Input | Used for |
|---|---|
| Source | The image whose chosen channels add density (smoke) and temperature (heat) to the simulation every frame. Optional. |
| Velocity | An image whose first two channels are a velocity in pixels per frame, pushing the fluid. Optional. |
| Collision | An alpha mask of cells the fluid cannot enter. It is the same on every frame. Optional. |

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

A steady source holds its level: the simulation takes the larger of what is already there and what Source supplies.

**Velocity group.**
- Velocity Mode: Add pushes the fluid by the Velocity image each frame; Set replaces the fluid's velocity wherever the input is connected.
- Velocity Scale: multiplies the Velocity image. Negative values reverse it.

**Solver group.**
- Advection: how the flow carries smoke, heat and velocity along. Semi-Lagrangian is the fastest and steadiest but smooths fine detail. MacCormack (the default) keeps more detail and is limited so it cannot overshoot. BFECC also keeps detail and is slightly softer but steadier.
- Tolerance: how much squeezing or stretching of the fluid the pressure solve may leave. Smaller values keep the fluid more incompressible and take more V Cycles.
- Max V Cycles: the most pressure iterations per substep. If it runs out before reaching Tolerance, the last result is used and the node shows a warning once.
- Buoyancy: how strongly temperature lifts the fluid.
- Density Weight: how strongly density pulls the fluid down.
- Dissipation: how fast density fades. 0 keeps it forever.
- Cooling: how fast temperature fades, per frame. 0 keeps the heat forever.
- Vorticity: adds back the swirls that advection smooths out. Higher values give more small eddies.
- Turbulence: the strength of a swirling noise that stirs the fluid. 0 turns it off.
- Turbulence Scale: the size of the noise's swirls in simulation cells. Keep it at about 48 or more for noise the pressure solve has little to correct.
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
| `vel` | Two channels, x and y: the velocity in pixels per frame, ready to drive a vector blur as a motion layer. |
| RGBA | A preview of the density in every channel, so the node shows smoke when viewed. |

## How frames are simulated

The simulation runs one frame after another from Start Frame. Asking for frame 40 runs frames 1 to 40 in order unless some are already known; a progress bar shows long runs and cancelling stops them within a moment. Each frame, once simulated, is kept in memory, so:

- Scrubbing back to a frame already seen shows it at once, with no new simulation.
- Playing forward simulates one new frame per frame shown.
- Changing any control that affects the result, or the inputs, throws away the frames after Start Frame; the next view simulates again. Changing the viewer's proxy scale or region of interest does not, because the simulation does not depend on them: the stored result is resampled to the scale requested, so the look at proxy 1/2 matches the full-size look.
- Reset forces a fresh run from Start Frame even if nothing changed.

Memory use grows with the grid and the number of frames kept; Clear Cache forgets the frames held in memory.

## Baking

Bake simulates Start Frame to Bake End in order, in the background, and writes each frame to Cache File as a float EXR (use `####` or `%04d` for the frame number, for example `smoke.####.exr`). The files hold the whole simulation state, one pixel wider and taller than the grid, and are not images to view. The progress panel shows the bake and cancels it; frames already written stay.

With Load From Cache on, the node reads baked frames instead of simulating them, and simulates on from the last baked frame if you go past it. Frames baked with other settings are not used: the node warns and simulates instead. Bake again after changing settings. Clear Cache forgets the RAM frames only; the files stay.

## GPU

Each frame's steps run on the GPU when it is available and the grid is large enough to pay for it, counting the cells times the substeps. Otherwise, or if the GPU fails or is lost partway, the same steps run on the CPU. The two agree within a small tolerance, not bit for bit, so a sequence can differ in the last digits between a GPU and a CPU run.

## Tips

- Set Boundary to Closed for a box of smoke, Open for a plume that leaves the frame.
- For a source that runs only on some frames, animate the Source image; the simulation adds it every frame.
- Lower Resolution Scale while setting up a look, then raise it for the final; the shapes change with the grid, so check the final scale before delivering.
- If the node warns that the pressure solve did not converge, raise Max V Cycles or loosen Tolerance.
- Feed `vel` to a vector blur to smear a render along the smoke's motion.
