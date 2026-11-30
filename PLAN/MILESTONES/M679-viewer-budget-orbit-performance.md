# M679 - Viewer Budget Orbit Performance

Follow-up to M481 - Viewer Polygon Budgets (user: merge M481, follow up). `budget_orbit` on a cloud RTX 3090 with the default 20M budget (results `.local/vast/runs/cloud-gpu-20261130T153146Z`): the city scene (5.6M polys, nothing demoted) orbits at 18 fps; Island (13.8 billion polys counted, 19.9M drawn) stalls 110-127 ms per camera stop, orbits at 10.7 fps, and the budget takes ~9.5 s to apply after a stop. M481's gate wanted ≥30 fps orbit and ≤100 ms stall.

Code (on M481's branch until it merges): `SceneViewBudget::solve` (`Engine/Nodes/Scene/SceneViewBudget.cpp` ~495), `SceneDrawFilter::applyBudget` (`Engine/Nodes/Scene/SceneDrawFilter.cpp` ~2056), held boxes (`Gui/SceneDrawBoxes.cpp` ~1597), `SceneGraphModel::refresh` (`Gui/SceneGraphModel.cpp` ~1953). Bench: `budget_orbit` in `tools/bench/heavy_scene_bench.py` (README ~635), driven on a cloud VM by `build/vast-logs/m481-orbit.sh` through the cloud-gpu skill. The remaining O(scene) paths are listed in M481's Decisions.

## Scope

**In:**
- Orbit frame rate on budgeted scenes, the per-stop main-thread stall and the budget apply time.
- A considered default budget, for this GPU class and for modest GPUs.

**Out:**
- Forced draw states (M661 - Forced Geometry Draw States).
- Interaction-time stand-ins (M336 - Heavy Scene Acceptance).

**Assumptions:**
- One cloud VM at a time; benches stay within the ~30 min budget.

## Phase 679.1: Profile

- [ ] M679.P1.T1 — Profile the Storm draw and the stop path of budgeted scenes
  - files: Decisions section of this file; tools/bench/heavy_scene_bench.py if more timers are needed
  - approach: On a cloud GPU VM (cloud-gpu skill; queue with `build/vast-logs/vm-queue.sh`), run budget_orbit on city and Island with GL timer queries and a CPU sampler on the main thread. Split frame time into instanced draws, budget-box draws and the rest, and stop time into solve, applyBudget, held-box rebuild and SceneGraphModel refresh. Re-run at 5M, 10M and 20M budgets and record fps per budget, with a recommendation for the default (and what a modest GPU would need).
  - verify: the tables and the default recommendation are in `## Decisions`.
  - size: M

## Phase 679.2: Stop and apply

- [ ] M679.P2.T1 — Take the budget solve off the main thread at a camera stop
  - files: Engine/Nodes/Scene/SceneViewBudget.cpp, Engine/Nodes/Scene/SceneViewBudget.h, Engine/Nodes/Scene/SceneDrawFilter.cpp
  - approach: Run `solve` on a worker against a snapshot of the unit list and publish the result to the main thread, cancelling a solve superseded by a newer stop. The main thread only swaps in the result.
  - verify: gtest: a stop with 100k units leaves the main thread busy <10 ms; a superseded solve is cancelled and never applied.
  - size: L
- [ ] M679.P2.T2 — Make budget apply incremental
  - files: Engine/Nodes/Scene/SceneDrawFilter.cpp, Gui/SceneDrawBoxes.cpp, Gui/SceneGraphModel.cpp
  - approach: Apply only the units whose state changed: rebuild held boxes for changed units only, and refresh the Scene Graph model per changed row range instead of per chunk across the scene. Remove the O(scene) passes M481's Decisions list, one by one.
  - verify: gtest: a stop that changes 1% of 100k units touches only those units' boxes and rows (counted through test hooks); Island apply time measured in P3.
  - size: L

## Phase 679.3: Orbit

- [ ] M679.P3.T1 — Cut the orbit draw cost and set the default budget
  - files: Gui/SceneDrawBoxes.cpp, the Storm draw path P1.T1 points at, the budget default in Engine/Nodes/Scene/SceneViewBudget.cpp
  - approach: Fix what P1.T1 found dominant (e.g. draw budget boxes as one instanced draw, avoid re-uploading instance data during orbit) and set the default budget to P1.T1's recommendation.
  - verify: budget_orbit on the cloud GPU: the numbers in the gate.
  - size: L

**Verification gate:** budget_orbit on a cloud RTX 3090 (one sitting, before and after): city and Island orbit at ≥30 fps, Island stalls ≤100 ms per stop and the budget applies within 1 s of a stop; scene budget gtests pass; PR CI green.

## Decisions

- 2026-11-30 — Filed from the inbox (user: merge M481 - Viewer Polygon Budgets and follow up).
