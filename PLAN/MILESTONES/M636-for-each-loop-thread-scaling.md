# M636 - For-Each Loop Thread Scaling

The geometry For-Each loop barely scales with threads. M402 - Geometry Loops' bench cooks 10,000 connectivity pieces in 1684 ms on 1 thread and 1404 ms on 4 (1.20x). The serial sections the scout found are the first cook, `GeoMerge::merge` (`Engine/Geo/GeoForEachEnd.cpp` ~:1091, `GeoMerge.cpp:237`, :244) and `GeoForEachPieces::partition` (`GeoForEachPieces.cpp:197`). The parallel loop is `parallelForCancellable` at `GeoForEachEnd.cpp` ~:1062. The bench is `tools/bench/geo/foreach_pieces.py`, with its emitter at `Tests/Native/GeoForEach_Test.cpp:1038`. Profile where the per-piece work serialises, fix the largest serial sections, and re-bench.

## Scope

**In:**
- Piece extraction, per-iteration setup, the final merge and any lock in the For-Each cook path.

**Out:**
- Feedback (iterative) loops, which are serial by definition.
- Image loops.

**Edge cases:**
- **Order of merged pieces:** stays piece order, so results are bit-identical to the serial cook.
- **Cancellation:** stays fast; parallel merge must check abort.

**Assumptions:**
- The dev host has 4 cores; many-core numbers come from the GPU host (benches together, before and after in one sitting).

## Phase 636.1: Profile

- [x] M636.P1.T1 — Profile the 10,000-piece bench at 1, 2 and 4 threads
  - files: read-only: `Engine/Geo/GeoForEachEnd.cpp`, `GeoForEachPieces.cpp`, `GeoMerge.cpp`, `tools/bench/geo/foreach_pieces.py`; report to `build/m636/profile.md`
  - approach: time each stage (partition, per-piece setup, body cook, merge) per thread count, and take eu-stack samples (needs `-u root --privileged`) to find locks and serial sections. Check `/proc` thread states for waiting.
  - verify: profile.md gives the time per stage per thread count and names the serialising sites with file:line
  - size: M

## Phase 636.2: Parallelise

- [x] M636.P2.T1 — Parallelise the dominant serial stages from the profile
  - files: per T1, likely `Engine/Geo/GeoMerge.cpp` (`merge`), `GeoForEachPieces.cpp` (`partition`), `GeoForEachEnd.cpp`; `Tests/Native/GeoForEach_Test.cpp`
  - approach: for merge, size the output from piece counts first, then copy pieces into their offsets in parallel. For partition, a parallel histogram then scatter. Remove any lock T1 found on the per-piece path. Keep piece order. Add a test that the parallel result equals the single-threaded result exactly.
  - verify: the equality test passes; `ctest -R "GeoForEach|GeoMerge"` green; the bench at 4 threads is at least 2x the 1-thread speed on the dev host
  - size: L

- [x] M636.P2.T2 — Remove the per-piece pull overhead that still contends
  - files: `Engine/EffectInstanceRenderGeometry.cpp`, `Engine/Nodes/Loop/GeoForEach{Begin,End}.{h,cpp}`, `Engine/Nodes/Loop/GeoForEachPieces.cpp`, `Tests/Native/GeoForEach_Test.cpp`
  - approach: profile.md's "After the first fix" table: evaluate minus render minus cache grows 136 → 807 ms from 1 to 4 threads. Find the shared locks and repeated per-cook work on that path (render-args copy, identity and frames-needed caches, knob mutexes, pairing, per-piece context names) and compute them once per cook or per helper thread. Then reduce allocations in extract.
  - verify: `GeoForEach|GeoMerge` tests green; the bench at 4 threads is at least 2x the same build's 1-thread speed
  - size: L

**Verification gate:** full build and ctest green; before/after bench on the GPU host in one sitting, numbers in the PR.

## Decisions

- 2026-12-21 — No local build or eu-stack on this host, so P1 profiles on a remote runner: per-stage wall-clock and lock-wait lines behind NATRON_GEOFOREACH_BENCH (915aaff03e, Engine/Nodes/Loop/GeoForEachBench.h), bench threads {1,2,4,all}, and a new `build.sh --repeat-no-load` so the repeat step does not run a background ctest load (and --repeat-env vars no longer leak into that load). Code-reading ranking for P2: (1) ~5 global geometry-cache lock trips and a stored entry per piece; (2) serial final merge; (3) per-piece partition lookup under a global lock; (4) per-cook work repeated per piece; (5) per-piece helper scope setup; (6) partition build (cached). Baseline bench-a running.
- 2026-12-21 — P1 baseline measured (run 50827167500, 915aaff03e): 1318 / 1312 / 1512 ms at 1 / 2 / 4 threads, so 4 threads are 0.87x. The loop body is ~95% of the cook; merge is only ~65 ms. Summed geometry-cache time grows 345 → 899 → 2904 ms, confirming the cache lock as the main serialising site. Full table in build/m636/profile.md in the lane.
- 2026-12-21 — P2.T1 gate g2 (run 50833924640, ae5e3d51f9): all 1511 tests pass, two on retry (NatronUtilityGoldenTest, NatronUtilityRasterPart4). Bench 780 / 622 / 518 ms at 1 / 2 / 4 threads: 2.9x faster than before at 4 threads, but 1.50x scaling, short of the 2x target. T1 stays open and P2.T2 is added for the remaining contention.
- 2026-12-21 — P2.T2 code pushed (e26ce3c5bf), unverified until gate g3: the loop keeps one snapshot of settings, partition and unchanging inputs per cook; one-use contexts skip the action caches; knobs that never had an expression or master are read without a lock. The Knob.cpp change brings in the GUI bench rule at the gate.
- 2026-12-21 — Gate g3 (run 50852131235 attempt 2, e26ce3c5bf): bench 602 / 283 / 222 ms at 1 / 2 / 4 threads, so 2.71x scaling (target 2x met) and 6.8x faster than the baseline at 4 threads. ctest: only the new GeoForEachTest.EditsBetweenCooksAreSeen fails, at its Fetch Input step; fix in progress. GUI bench A/B base is branch bench/m636-base (04dd349461: main plus the bench timing only).
- 2026-12-21 — PR #750 review round 1 (Claude; Codex quota spent): 2 major, 1 minor, 2 nit, all being fixed. Majors: a body node feeding several consumers recooked per consumer, because one-use contexts skip the cache (fix: a per-iteration memo); feedback loops lost their caching although out of scope (fix: back to the cached names, as on main). Needs a full gate and a new bench afterwards.
- 2026-12-21 VM bench (RTX 3060 VM, 19 cores; .local/vast/runs/cloud-gpu-20261222T005107Z). PiecesBench, 10000 pieces: base ~1.9 s at 1, 2, 4 and 5 threads (flat, worse at 5); after 1.1 / 0.6 / 0.45 / 0.37 s. GUI gate preset A/B shows no regression: drag_move_50 and pan at 3000 nodes are within noise over 3 reps. paste_1000 over_budget fails on base too. After crashed in frame_step on comp-3000 in 3 of 10 runs; base crashed in 0 of 10. The cause is the project autosave serializing a node whose effect is null while it is created or destroyed (Node::isOpenFXNode via Project::autoSave_imp). That code is unchanged from main; M636 only shifted the timing. Fixed in 4212c47976: toSerialization skips nodes with no effect, and effect pointer writes take effectPointerMutex. Gate g5, then a 10x frame_step VM rerun to confirm.
- 2026-12-22 Merged as #750 (28a7f65200). VM rerun after the autosave fix: frame_step crashed 0 of 10 on this branch, 2 of 10 on main.
