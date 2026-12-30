# ParticleKernelGraph

Tolerance: exact to float rounding on the CPU; the GPU form of `curlnoise()` matches the CPU to 1e-5, as the other noise functions do.

ParticleKernelGraph builds a program for the particles from a network of nodes instead of a
snippet of code. Put it in the body of a particle solver, between a ParticleSolverBegin and a
ParticleSolverEnd, for the forces and effects no other node gives. Dive into it to add nodes and
connect their ports; the nodes make one program that runs once for every particle, many at a
time. It is a GeoKernelGraph that always runs over points and lives in the Particles menu, so it
uses the same kernel nodes, types and controls.

A new graph is empty: it holds Input 0, Input 1 and an Output, with no nodes between them. An
attribute connected to the Output is written back to the particle; an attribute left unconnected
keeps its value.

## Inputs

- **Particles** (Input 0) are the particles the program reads and changes, usually the output of
  the ParticleSolverBegin above or of the nodes before this one.
- **Second** (Input 1) is optional geometry the program can read but not change, through the
  Input 1 node, or a Read From Input node with its Input control on Input 1: targets to steer to
  or a surface to sample. Read Attribute reads the particle itself, from Input 0.

## Controls

- **Run Over** is hidden: the program always runs over points.
- **Group** limits the run to a group of points. Particles outside it keep their values.
- **View Code** shows the code the network generates, with the lines of the selected nodes
  highlighted and the line of a compile error marked.

## The Context

The Context node, and the Input 0 and Input 1 nodes, read the particle the program runs for. Their
outputs are

- `ptnum`, the particle's number, and `numpt`, the number of particles;
- `Frame` and `Time`, the substep's frame and time, between whole frames when there are several
  substeps, and `TimeInc`, the length of one substep in seconds;
- the particle's attributes: `P`, `v` (velocity), `force`, `id`, `age`, `life`, `mass`, `pscale`,
  `dead`, `Cd` and `Alpha`.

Input 0 reads input 0's particles. Input 1 reads the point of the second geometry with the same
number as the particle, and its `numpt` is that geometry's number of points. The Output has a
port for each attribute above.

## In a particle solver

The loop runs the body once per substep. Each substep starts with every particle's `force` at
zero; the nodes in the body add to it, and ParticleSolverEnd then moves the particles by their
`v`, changes `v` by `force / mass`, and ages them.

- Add to `force` rather than replacing it, so the forces of the nodes before this one are kept: add
  the Context's `force` to what the graph computes and connect the sum to the Output's `force`.
- Connecting `v` to the Output changes the particle's speed at once, before this substep moves it.
  Connecting `P` moves it directly; ParticleSolverEnd still adds `v` times the substep's length
  afterwards.
- Connecting a non-zero `dead` removes the particle at the end of the substep.
- A particle without `mass` has a mass of 1.

## On the GPU

When the solver runs on the GPU the particles stay resident on it between substeps, and the graph
runs on them there with no copy to the CPU. A node with no GPU form, such as a loop, makes the
graph's block run on the CPU instead, and the node reports why. The result is the same; only the
speed changes. Replace the node with ones that have a GPU form to keep the solver on the GPU.

## Example

Push the particles with a curl noise field, so they swirl without gathering: connect Input 0's
`P` to a Curl Noise's position, add the Curl Noise's value to Input 0's `force` with an Add set
to vectors, and connect the sum to the Output's `force`. Raise the Curl Noise's Amplitude to push
harder, and animate its Evolution to change the field over time.
