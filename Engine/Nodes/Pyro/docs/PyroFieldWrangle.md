# PyroFieldWrangle

PyroFieldWrangle is a pyro microsolver that runs a geometry kernel language snippet once per active voxel each substep, on the simulation's fields. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. The snippet is compiled once for the fields it binds and run on many threads; its parameters are read at every substep, so animated values change within a frame.

## Inputs

- **Input** takes the microsolver chain that runs before this node.
- **Side Input** takes geometry holding VDB volumes. PyroSolver evaluates it at the frame it solves and converts its volumes onto the simulation's tiles once for all the substeps of that frame. The snippet reads them with `volumesample(1, "name", pos)` or as `@opinput1_name`, and gets 0 where a volume does not reach or when nothing is connected.

## Snippet

`@name` reads and writes the field with that name at the voxel's centre:

- Scalar fields such as `@density` and `@temperature` are floats; vector fields such as `@Cd` are vectors.
- `@vel` is the velocity at the voxel's centre, interpolated from the velocity faces. What the snippet adds to it is spread back onto the faces, so `@vel += set(0, 1, 0) * @TimeInc;` accelerates the smoke upwards by 1 unit per second squared.
- Writing a field the simulation lacks adds it, starting at 0 everywhere: `@heat = @temperature * 2;` makes a scalar field and `v@swirl = cross(@P, set(0, 1, 0));` a vector one. Give a new vector field the `v@` prefix. `@opinput1_name` takes the type of the Side Input volume it names.

Also bound:

- `@P` is the voxel's centre in world space, `@ix`, `@iy` and `@iz` its index.
- `@Frame` is the substep's frame, fractional on every substep but a frame's last one (frame 3's two substeps see 2.5 and 3), `@Time` the simulated seconds since frame 1, each frame lasting what the solver's Time Scale is at that frame, and `@TimeInc` the substep's length in seconds. Multiply a rate by `@TimeInc` so the result does not depend on the number of substeps.

Functions:

- `volumesample(0, "name", pos)` reads a field of the simulation at any world position, trilinearly across tiles; `volumesamplev` reads a vector field. Reads at neighbouring voxels see the values from before the substep's run, so a snippet that blurs a field gives the same result on any number of threads.
- `volumesample(1, "name", pos)` and `volumesamplev(1, …)` read a volume of Side Input.
- `volumegradient(0, "name", pos)` is the gradient of a scalar field.
- `ch`, `chf`, `chi`, `chv`, `chs` and `chramp` read user parameters; **Create Parameters** adds them.

A snippet that does not compile stops the frame, and so does one that reads a field as the other kind of value, such as the float form of `volumesample` on a vector field or `volumegradient` on `vel`. The error, with its line and column, shows on this node, and the solver names the node.

A solve set to use the GPU runs the snippet on the GPU. Its GPU kernel compiles in the background the first time, and the frames solved before it is ready run on the CPU. A snippet that calls volumesample, volumesamplev, volumegradient, chs or chramp, or reads Side Input, runs on the CPU, and the solver names this node as the reason. On the GPU, a loop that runs past the GPU's iteration budget stops the frame with an error; on the CPU, cancelling the solve stops such a loop.

## Controls

- **Group** names the fields the snippet binds: space-separated globs, `^` in front of one to leave out what it matches. A field left out reads as 0 and cannot be written. `*` by default.
- **Snippet** is the code to run. Empty by default, which does nothing.
- **Writable Fields** names the fields the snippet may write, as for Group. Writing any other field is a compile error; reading is always allowed. `*` by default. `* ^vel` keeps the velocity read-only.
- **Create Parameters** adds a user parameter for each name the snippet reads with `ch`, `chf`, `chi`, `chv`, `chs` or `chramp` that the node does not have yet.
