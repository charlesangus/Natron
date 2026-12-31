# M1193 - Baker Unnormalized Tangent Frame

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

USDBakeTextures' raster stage (`Engine/Nodes/Scene/SceneRaster.cpp` ~:1316-1321) normalizes the interpolated MikkTSpace tangent before encoding a tangent-space normal map. The MikkTSpace reference decoder — and the decoders in Cycles (`build/forks/cycles/src/kernel/svm/tex_coord.h` ~:236-300) and, after M671 - MikkTSpace Normal Map Decoding, the Natron Utility renderer — use the interpolated tangent unnormalized with `B = sign·cross(N, T)`. The mismatch leaves up to about 0.013 n·L of error on a baked map (measured in M671's `UtilityNormalMap` test simulation). Match the baker to the reference convention, then tighten `Tests/Scene/UtilityNormalMap_Test.cpp`'s tolerances.

Filed from M671 - MikkTSpace Normal Map Decoding (2026-12-30).

Blocked on: elaboration at claim time.
