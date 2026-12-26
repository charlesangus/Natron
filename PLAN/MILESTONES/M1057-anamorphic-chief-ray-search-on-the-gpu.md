# M1057 - Anamorphic Chief Ray Search On The GPU

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Preparing an anamorphic lens in ZDefocus is slow, and the wait returns after every change of focus, f-stop, focal length or film back. Move the part of the chief-ray search that still runs on the CPU to the GPU. The user asked for this on 2026-12-24.

What was measured in M478 - Cinema And Vintage Lens Prescriptions (Draft quality, two cores of an N100, CPU-seconds):

- The 38 anamorphic lenses take 1816 in total, about 48 each. Nanomorph-style 35mm is the slowest at 94, the next about 58. Round lenses take one or two.
- ZDefocus defaults to High quality, which takes longer.

Where the code stands:

- `lenstable.slang` solves the chief ray itself only for symmetric tasks, on the axes. For an off-axis task the CPU solves the chief ray in a pool (`LensTable::build`) and the GPU traces only the sampling grid. By code reading, most of an anamorphic bake's time is that CPU part; profile a GPU bake first to confirm it.
- The CPU search (`chief2` with `walkOut` in `LensTable.cpp`) walks out from the last solved ray. A GPU thread per task has no neighbour's result, so the order of the work needs a design: a walk per thread, or passes from the axis outwards.
- A GPU search stops after 8,192 rays (`kChiefTraces`) and hands the point to the CPU, to avoid holding up the device. Points outside the image circle are the costly ones.
- CPU and GPU must stop at the same point: the aim tolerance is 1e-6 mm in both, because 1e-4 mm broke the parity limits.
- lavapipe compiles inside the first submit's 30 s fence wait, so the kernel's compile time matters.

Out: keeping tables on disk. It was offered beside this, and the user chose the GPU search.

Blocked on: M478 - Cinema And Vintage Lens Prescriptions landing in F13 - ZDefocus Rework.

Acceptance sketch:

- Dragging focus on an anamorphic lens at ZDefocus defaults is measured before and after on a real GPU, with a target agreed at elaboration.
- GPU tables match the CPU's within the parity limits for every bundled anamorphic lens, and the tests fail if the GPU did not solve the points itself.
- Without a double-precision GPU, results and times stay as they are.

## Decisions

- 2026-12-24 — **Order (user):** natron-executor-networked-1 picks this up as soon as M478 - Cinema And Vintage Lens Prescriptions is finished.
- 2026-12-26 — **Feature (PM):** member of F13 - ZDefocus Rework, whose branch holds the code it changes. Proposed to the user on 2026-12-24 and again on 2026-12-25 with no objection.

**Carried over from M478 - Cinema And Vintage Lens Prescriptions:** the five `LensTableGpu` tests have not passed on real AMD hardware. Two failed on a Radeon AI PRO R9700 at 0aab21746b (log `.local/m478-gpu.log`); e59385b9f0 fixes the likely cause (a rounding tie in the CPU's `aimAtStop`), not re-run there at the user's choice. Run them on RADV with this milestone's own parity check.
