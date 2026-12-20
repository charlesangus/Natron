# M960 - Volume Filter Memory And GPU Path

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised by natron-executor-8, 2026-12-18 and 2026-12-19 (refs M888 - Volume Blur And Sharpen, F35 - Pyro). The code lives on `feature/f35-pyro`.

VolumeBlur and VolumeSharpen use more memory than they need and run on the CPU only:
- `volumeFilterApply` (`Engine/Nodes/Geometry/VolumeFilterOps.cpp` ~297) builds a sparse tile field that also allocates velocity storage it never uses. Let the field be created scalar-only or vector-only for filtering.
- Each filtered grid is deep-copied twice, to keep the input's active voxels and ignore inactive values, so peak memory roughly triples per grid on large volumes. Rework this to a single copy, for example by filtering into the tile field from the active values only and writing back into one copy, when the nodes move to the GPU path (natron-executor-8, 2026-12-19).
- The nodes run CPU only. Wire them to the GPU path of `SparseTileFilter`.

Acceptance sketch:
- The peak memory of VolumeBlur on a large grid, measured before and after, drops to about one input-sized copy plus the tile field.
- VolumeBlur and VolumeSharpen run on the GPU when one is available, with CPU/GPU parity tests.
- The existing VolumeFilterNodes tests stay green.
