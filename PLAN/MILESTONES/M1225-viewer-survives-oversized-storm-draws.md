# M1225 - Viewer Survives Oversized Storm Draws

Member of F60 - 3D Viewer Performance Follow-ups: branches off and merges into `feature/f60-3d-viewer-performance-follow-ups` (PLAN-FORMAT §9b). Epic: E30. Tagged by the user's direction (2027-01-02).

Follow-up from M798 - Forest Scale Viewer Benchmark (report `tools/bench/forest/REPORT.md` on branch milestone/m798-forest-scale-viewer-benchmark; VM runs 2 and 3, 2027-01-02, RTX 3090).

- Goal: the viewer never presents an empty Storm image without saying so, and never hands the GPU a draw it cannot finish. Storm's draw items should be capped or split when instances × triangles per item exceed a per-draw limit found by measurement, so the renderer stays cancellable and the GPU is not hung or reset. When a frame still fails, the viewer reports it through `natronSceneError` and the node status. A frame fails when a timer query is unavailable or absurd, a counter wraps, there is a GL error or context reset, or an Xid. The viewer then recovers Storm's state, so later passes and modes draw again without a restart.
   - Measure the threshold first, with a VM sweep of single-mode `--modes full` runs (one Natron process per point, checked by screenshot, the bench guard and the new `<result>.xid.txt`): `--instances` 1000, 10,000 and 100,000 at ~1M triangles per tree, plus `--instances 1000000 --tris-per-tree 10000` and `--instances 10000 --tris-per-tree 1000000` to separate instance count from triangles per draw. Add a GL test that fails when a large instancer draws nothing, or when a later mode's counters are garbage.
   - Evidence: forest Full empty in all four runs (run 2 timing and sampled; run 3 nocull and opengeo, RTX 3090). `gpuHydraRender` ~1.66×10^13 ms in total. opengeo BBox after Full reads 2^32 items drawn. `natronSceneError` empty throughout. The same stage layout draws correctly at 2×10^7 triangles on llvmpipe.
   - Expected gain: no silent wrong frames. Full on heavy stages becomes slow-but-correct, or an explicit error, instead of an empty viewer at 100+ fps. The rest of the session keeps working after an oversized draw.

Blocked on: nothing; elaborate at claim.

The user chose to hold M798 - Forest Scale Viewer Benchmark until this lands, then re-run the forest (2027-01-02).
