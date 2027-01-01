# M1208 - GPU Tracer Mesh Buffers Memory Budget

The GPU tracer's memory budget in `GpuTracer::updateScene` (Engine/Nodes/Scene/Utility/GpuTracer.cpp ~2216-2310) sums only acceleration structures and scratch, plus points after M931 - GPU Tracer Points Memory Budget. It leaves out each triangle entry's `vertices` and `indices` buffers, so a large mesh scene can pass the budget and still exhaust device memory. Count them as well, with a test that a mesh scene is accepted at its real footprint and refused one byte under it. Found while elaborating M931.

Also from PR #933's review (finding 2, deferred): the budget counts only instanced geometries' structures and points, not resident data for uninstanced geometries, and not the old-plus-new peak while a rebuilt entry replaces a kept one. Close those gaps for structures, points and mesh buffers together so the estimate stays consistent.

Blocked on: elaboration at claim time.
