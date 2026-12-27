# User control of GPU placement: one Execution knob per node

2026-12-19 — user, during M222 - User Control Of GPU Placement.

Automatic weight-based placement stays the default. The user gets one override, a per-node **Execution** knob (`execution`) with the choices Auto, CPU and GPU, on every node whose output is an image or raw data and on every Group. Viewers and Backdrops do not have it. It is the only control: there is no region-cut knob and there are no GPU Begin/End nodes.

## Rules

- **Auto** leaves the node to placement. **CPU** keeps it out of every GPU region. **GPU** puts it in a GPU region even when that region is small.
- **Forced GPU skips the pixel floor and is never shrunk.** A region with a forced-GPU member is accepted on its first judgement, whatever its weight or size, and no later gain check trims it. Auto neighbours may still join it as they would join a Heavy region; forced-CPU neighbours never do.
- **A forced-GPU node that cannot run on the GPU renders on the CPU and never fails the render.** The node shows an amber **C** badge whether the overlay is on or not, with "forced GPU, ran CPU: <reason>" in its tooltip and in the node's own, and the log gets one line per node and reason. The reasons are the placement reasons (no GPU device, no GPU path, no downscale, raw run on the CPU, invalid graph) and the runtime ones. A Group's tooltip names the child that fell back. Farm and background renders follow the same rule.
- **Runtime fallbacks are recorded too.** Running out of device memory or losing the device during a forced-GPU region sets the same badge on each forced member. It clears the next time that node's region runs on the GPU.
- **Changing Execution does not invalidate the cache.** CPU and GPU results differ only by rounding, so a cached image stays valid. The new setting shows from the next cache miss, and a cached task never gets a fallback badge. The knob is hash-exempt. Changing it asks the viewers for a placement dry run, not a render.
- **Group inheritance.** A node's effective Execution is its own value when that is CPU or GPU, otherwise the value of the nearest enclosing Group that is not Auto, otherwise Auto. A child's own CPU or GPU always beats its Group's.
- **Identity tasks** (disabled nodes, Dots, pass-throughs) follow their dependency and never get a fallback badge, so a Group forced to GPU does not badge its Dots. A forced-CPU identity task does not join its dependency's region.
- **The graph shows the outcome.** With the GPU overlay on, each rendered node has a round letter badge on its bottom edge, just left of the corner where the pass-through **P** goes: **C** for the CPU, **G** for the GPU, both when it used both. The colour says why: grey when placement chose the device, purple when Execution forced it, amber when a forced-GPU node ran on the CPU. A node that fell back shows only its amber C. With the overlay off, only the amber badge shows. A forced-CPU node that ends a region is labelled "forced CPU" on the exit.

## One control: the OFX-era knobs are deleted

The node knob `enableGPURendering` and the project knob `gpuRendering` are removed, with no compatibility layer and no import of old values. `Node::getCurrentOpenGLRenderSupport()` now decides, in order:

1. The plugin descriptor's support, when it is not Yes.
2. None, when the Preferences GL rendering switch is off (`GPUContextPool::isRenderingEnabled()`).
3. None, when the node's effective Execution is CPU. This is the per-node off switch for OpenGL rendering that `enableGPURendering` used to be.
4. Otherwise the instance's own `currentSupportOpenGLRender`.

## Rejected

- **A GPU Region knob (Auto / Start Here / End Here) as edge cuts.** Its uses are capping the VRAM a long region holds, forcing a CPU cache point mid-graph and debugging. None is needed to meet the goal, a cut is a second concept next to Execution, and per-region VRAM caps are out of scope. It can be added later without changing Execution.
- **GPU Begin and End nodes.** They clutter the graph, and scripts that edit graphs would have to know about them. Placement has no rule for them: identity tasks follow their dependency today. Their semantics are undefined for a branch that never reaches an End, a merge with one input inside the scope, nested or unmatched pairs inside Groups, and clones. Their only gain is a visible marker, which the overlay already gives.

## Rationale

- Automatic placement is right on average, but a user who knows a node belongs on one device needs a way to say so, and forcing a node is the smallest such control.
- A forced node that cannot comply must still render. A visible reason tells the user why, which is better than a silent change of device or a failed frame.
- One knob with one inheritance rule is easy to explain and to script. Two controls for one decision would disagree.
