# M1069 - Shared GPU Runtime Acquisition

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Follow-up from M960 - Volume Filter Memory And GPU Path's review (PR #827, finding 3, deferred), filed 2026-12-25 by natron-executor-8.

The GPU start-up sequence (wait for context init, `recoverIfLost`, `holdRuntime`, warn when On and unavailable) is copied in `PyroSolver::chooseGpu` (Engine/Nodes/Pyro/PyroSolver.cpp), `volumeFilterChooseGpu` (Engine/Nodes/Geometry/VolumeFilterOps.cpp) and `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp`. Factor it into one helper on the GPU context side and switch the three callers to it, with no behaviour change.

Blocked on: F35 - Pyro landing. Two of the three copies are on its branch, and M960 - Volume Filter Memory And GPU Path wrote the newest one.

Acceptance sketch:
- One helper owns runtime acquisition; the three callers use it.
- Existing PyroSolver, VolumeFilterNodes and Wavefront GPU tests stay green.
