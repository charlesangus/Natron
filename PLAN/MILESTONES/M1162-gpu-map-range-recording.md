# M1162 - GPU Map Range Recording

Map-driven GPU nodes record for the worst-case map range because the map's pixels are not visible when they record. Find out what that costs and whether recording for the map's real range is worth it, then fix the nodes where it is.

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: M294 - ZDefocus Engine Revisit, which brings the mechanism this would reuse (`renderContinuationReadsInput()`, `RenderContinuation::state` → `PassGpuIO::continuationState`, not on main yet) and the VM measurements of its Source probe that decide whether it pays.

**Nodes** (`Engine/Nodes/Filter/`, line numbers approximate):
- `IDefocus.cpp` (1070-1120): records halo and levels for all of Size at Black..Size, and falls back to the CPU when that halo passes 64 (542, 1081), though the CPU path uses the map's `tileRange` (1449). The largest gain.
- `IErodeDilate.cpp` (1399-1404; CPU fallback past 255 at 1899), `IBlur.cpp` (723-726; limit 512 at 752) and `EdgeBlur.cpp` (351, weight range from Source alpha) gain less.

**Investigate first (user, 2026-12-29: dig into the best solution):**
- How often these maps are rendered on the GPU in real graphs.
- What the probe costs: the map no longer fuses into the node's GPU region, and a GPU-rendered map is downloaded. Compare that with worst-case recording, and with the CPU fallback where the limit is hit.
- Whether an opt-in probe that reads the map only if it is already in host memory is worth adding.
- Any better way to get the range, such as a GPU min/max reduction. Put the options to the user with their trade-offs before building one.

Acceptance sketch:
- Measurements on a real GPU for each node, with a recommendation the user has agreed.
- With a map far narrower than the knob range, IDefocus is faster on the GPU than before and no longer falls back because of the knob range alone.
- No node is slower with a full-range map, and results match the CPU within each node's current tolerance.
