# Overlay warp approaches (M435 - Overlays Deform Through Warps)

2026-12-03 · M435.P0.T1 write-up

**Machine:** cloud VM, Xeon E5-2699 v4 @ 2.2 GHz, 21 threads, 49 GB RAM, RTX 5060 Ti (GL 4.6, NVIDIA 580.95). Full bench, median of ≤20 reps. Scene 2048×1080, 4 px tolerance, 72 anchors. Build: release AppImage of `c7d1ae1da5` (milestone/m435-overlays-deform-through-warps). Run log: `.local/vast/runs/cloud-gpu-20261203T121951Z/out/overlay_warp.txt`. Bench code: `Engine/OverlayWarpBench.cpp`, driven by `tools/bench/overlay_warp_bench.sh`.

## Per-redraw cost, ms, at 1 / 100 / 500 shapes

| chain | (a) CPU exact | (b) grid lookup | (c) GPU (VBO upload at 500) | (d) threaded (a) |
|---|---|---|---|---|
| lens | 1.9 / 72 / 339 | 0.009 / 0.41 / 2.0 | 0.03 / 0.03 / 0.05 (1.4) | 9.9 / 61 / 286 |
| spline | 391 / 11 530 / 58 000 | 0.009 / 0.41 / 2.0 | 0.04 / 0.04 / 0.05 (1.3) | 217 / 783 / 3 662 |
| stmap | 3.2 / 143 / 636 | 0.009 / 0.51 / 2.2 | 0.04 / 0.04 / 0.05 (1.3) | 14 / 125 / 564 |
| all | 488 / 12 860 / 66 040 | 0.009 / 0.46 / 2.4 | 0.04 / 0.04 / 0.05 (1.2) | 231 / 902 / 4 143 |

Exact mapping of the 72 anchors: 0.5 / 117 / ~1 / 120 ms (lens / spline / stmap / all), about 7 µs, 1.6 ms and 15 µs per point.

## Chain-change cost, ms (LensDistortion c3 nudge), 1 / 100 / 500 shapes

(b) and (c) include the threaded grid rebuild.

| chain | (a) | (b) | (c) | (d) |
|---|---|---|---|---|
| lens | 2.1 / 70 / 339 | 38 / 37 / 42 | 40 / 38 / 36 | 7.3 / 56 / 276 |
| all | 412 / 12 890 / 65 060 | 1 836 / 1 960 / 2 290 | 1 933 / 1 922 / 1 948 | 227 / 869 / 4 120 |

Grid build, single-threaded / threaded ms: lens 42 / 40, spline 10 880 / 759, stmap 265 / 221, all 28 940 / 1 822. GPU lattice upload 0.05–5.9 ms.

## Accuracy at 500 shapes, curve error max / p99 px

(d) matches (a) exactly (0 mismatches).

| chain | (a) | (b) | (c) |
|---|---|---|---|
| lens | 0.002 / 0.002 | 0.11 / 0.10 | 0.11 / 0.10 |
| spline | 0.17 / 0.011 | 0.43 / 0.25 | 0.37 / 0.25 |
| stmap | 0.14 / 0.09 | 6.08 / 3.24 | 9.44 / 6.03 |
| all | 0.21 / 0.11 | 3.82 / 2.10 | 11.56 / 5.39 |

Vertex error for (b) and (c) stays ≤ 0.49 px; their curve error comes from coarse cells and (c)'s fixed 8 px pre-subdivision, which cannot adapt as `mapPolyline` does.

## Pen inverse mapping, 200 events

Cells: µs per event; failures; max error px.

| chain | Newton through forward | leg-wise inverse | inverse grid (threaded build ms) |
|---|---|---|---|
| lens | 77; 0; 4e-7 | 6.8; 0; 3e-9 | 0.02; 0; 0.12 (36) |
| spline | 17 220; 0; 1e-6 | 131; 0; 1e-6 | 0.02; 0; 0.36 (118) |
| stmap | 4 282; 38; 1e-6 | 10.5; 0; 1e-4 | 0.03; 0; 0.49 (287) |
| all | 500 800; 33; 1e-6 | 155; 0; 1e-4 | 0.02; 0; 0.48 (435) |

## Observations

- **Per-point setup dominates (a), not the warp maths.** Each `SplineWarp::mapOverlayPoint` re-runs `readSettings` and `computeWarp`, then inverts numerically through a freshly built `SplineWarpField` (`Engine/Nodes/Transform/SplineWarp/SplineWarp.cpp` ~1529-1576); LensDistortion re-reads settings and runs `getGeometry`/`buildModel` per point (`LensDistortion.cpp` ~804-836); STMap likewise (`STMap.cpp` ~489). Hence 1.6 ms per SplineWarp point and 391 ms for a single shape. Every approach that samples the exact map pays this, grid builds included.
- **(a) scales linearly with shapes** (≈50 output vertices per shape, 25k at 500). Mapping is canonical to canonical, so panning is free with a cache keyed on (chain hash, time, zoom bucket); only a chain change, zoom-bucket change or edited primitive forces a remap.
- **(d) helps only where per-point work is heavy:** 16× on spline with 21 threads, but 1.2× on lens and 1.1× on stmap, which points to serialised per-point setup (likely knob reads). Hoisting the setup should unlock parallel scaling. (d) shares the global pool with renders.
- **The grid's build cost rules it out on a knob drag:** 1.8–2.3 s per all-chain rebuild on 21 threads (0.76 s spline), and its ≤ 2.4 ms lookup redraw is no better than a cached (a), since it also rebuilds on every chain change. STMap edges cost it up to 6 px.
- **GPU vs CPU:** (c) draws in ~0.05 ms flat, but a chain change costs the same as (b) and its fixed pre-subdivision is the least accurate (11.6 px max). A cached CPU result already draws at matrix-path cost.
- **Pen:** Newton through the forward chain is unusable (up to 0.5 s per event on all, nesting SplineWarp's own inversion; 17–19% failures on STMap). The leg-wise inverse is exact to 1e-4 px with no failures at ≤ 155 µs. The inverse grid is fast but needs a 36–435 ms threaded build.

## Missing 4-core figure

No N100 run: Docker was unavailable on the dev host. N100 single-core speed is roughly this Xeon's (±30%), so the single-threaded (a) rows carry over about 1:1. Today, (d) on 4 cores gives at best ~3.5× on spline: ~16 s to remap 500 shapes through the all chain, ~8–10 s for an all-chain grid build (consistent with the 10–21 s seen on a 4-vCPU CI runner). Without prepared maps no approach keeps a modest machine responsive on a SplineWarp chain; with them the gap to the VM is the thread count only.

## Recommendation

Matches the planned CPU per-vertex pipeline.

- **Draw-list geometry:** (a), run as (d) on the pool off the GUI thread, cached per primitive by (list version, chain hash, time, zoom bucket), so dragging one Roto shape remaps ~50 vertices, not the list. Until a remap lands, draw the last good result or a coarser tolerance (the milestone's heavy-chain edge case).
- **Prerequisite:** a prepared per-leg map built once per (chain hash, time) that hoists settings, the lens model, the warp and its field out of `mapOverlayPoint`.
- **Handles and anchors:** exact `mapPoint` through the prepared map. **Pen:** the leg-wise inverse (`chain.inverted()`), seeded from the last preimage; no forward-chain Newton, no inverse grid.
- **OFX fallback (P2.T1):** its 32×32 grid (1 089 forward-mapped points) needs the same hoisting; today ≈1.7 s single-threaded through a SplineWarp.

## Gate budget (targets; confirm by re-running this bench after the prepared maps land)

On the gate runner, for M434's `overlay_draw` extended with these chains:

- GUI thread spends ≤ 2 ms per frame on overlay mapping, whatever the chain.
- Cached redraw at 500 shapes within 10% of the matrix path.
- Full threaded remap after a lens nudge at 500 shapes: ≤ 50 ms for lens and stmap, ≤ 250 ms for spline and all (today 276 / 564 / 3 662 / 4 120 ms).
- Remapping only the dragged shape: ≤ 16 ms on every chain.
- Pen inverse: ≤ 1 ms per event on all, 0 failures, ≤ 0.01 px.
- Curve error p99 ≤ 0.5 px, max ≤ 1 px (today ≤ 0.11 / 0.21).

Risks: the remap budgets assume hoisting removes most per-point cost (unmeasured); the lens/stmap contention cause is inferred, not profiled; the N100 figures are extrapolations.
