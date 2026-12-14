# M841 - Pyro Timeline Cache Display

The timeline's cache line and the viewer's solved-frame display know only `GeoSolverEnd`, so the frames `PyroSolver` keeps never show on the timeline. This milestone makes both read the frames kept by either solver through one interface. Origin: inbox entry 2026-12-05T23:40:00Z (change-request), a follow-up deferred from M542 - PyroSolver Node And Sourcing's review (PR #571). It is a member of F35 - Pyro; the code is on `feature/f35-pyro`, where `Engine/Nodes/Pyro/PyroSolver.{h,cpp}` lives (it is not on main yet), and the scouting below was done there at 713d7d9fa7.

What the code does today. `TimeLineGui::refreshCachedFrames` (`Gui/TimeLineGui.cpp` ~1511-1555) adds, for each of the viewer's two active inputs, the frames of every `GeoSolverEnd` found by `GeoSolverEnd::upstreamOf` (`Engine/Nodes/Loop/GeoSolverEnd.cpp` ~348) through `getKeptFrames()` (~333), true meaning in RAM and false meaning spilled to disk. `ViewerTab` (`Gui/ViewerTab.cpp` ~1950-1953) asks each upstream `GeoSolverEnd` `outputKeptFrame(frame)` (~376) to set the info widget's "showing a kept simulation frame" flag. A render that solved or kept frames tells the timelines through `GeoSolverWalks::notifyKeptFramesChanged` (`Engine/Nodes/Loop/GeoSolverWalk.cpp` ~98), which emits a cache-entry signal that rebuilds the line; `GeoSolverEnd::resetSimulation` also calls it. `PyroSolver` has the same kept frames in a `GeoSimCache` (`getSimCache()`, `_simCache`, with `GeoSimCache::frames(series)` giving the RAM/disk map) but has no output-series record, no `getKeptFrames`, builds its walk progress with `notifyKeptFrames` false (`PyroSolver.cpp` ~2636, `GeoSolverWalks::Progress progress(&_walks, false)`), and does not notify on reset or on a hash change that drops frames. `GeoSolverWalks` (the helper M542 extracted) holds the progress panel and cancel state, not the kept-frame queries, so the shared piece has to be a small interface both solvers implement; GeoSolverWalks keeps the notification.

## Scope

**In:**
- A solver-cache interface (kept frames of the series last rendered, whether a frame was shown from the kept frames) implemented by `GeoSolverEnd` and `PyroSolver`, and an upstream walk that finds every implementer.
- `TimeLineGui` and `ViewerTab` reading through the interface.
- `PyroSolver` recording its last-rendered series and shown frame, and telling the timelines when its kept frames change: after a solved frame, after Reset Simulation, and after an edit drops the frames of the old hash.
- A GUI script that checks the timeline after playing a PyroSolver from frame 1 to 24, after an edit and after a reset.

**Out:**
- Showing PyroSolver's resident (in-flight) solver state or its GPU buffers on the timeline: only the frames its `GeoSimCache` keeps.
- The Pyro quick setups and checkpoints work of M548 - Pyro Quick Setups And Checkpoints.
- Any change to what `GeoSolverEnd` shows, beyond reading it through the interface.
- Changing the cache budget or spill behaviour.

**Edge cases:**
- Both solvers in one graph (a `GeoSolverEnd` upstream of a `PyroSolver`, or the reverse): the line shows the union of their frames, as it does now for several `GeoSolverEnd`s. A frame in RAM in one and on disk in the other shows as RAM (`std::map::insert` keeps the first; the union rule is made explicit in the timeline code by M841.P1.T1).
- A viewer showing a node that is not downstream of any solver: no change and no cost beyond the walk.
- PyroSolver in background mode: `notifyKeptFramesChanged` is a no-op there (`appPTR->isBackground()`), as for GeoSolverEnd.
- A frame evicted from the cache while the timeline shows it: it leaves the line on the next rebuild; the eviction does not need its own notification, and the next walk's report refreshes it, which M841.P3.T1 confirms.

**Assumptions:**
- `GeoSimCache::frames(series)` is cheap enough to call on each cache-line rebuild: it is what `GeoSolverEnd::getKeptFrames` already does.
- F35 - Pyro's branch is the base for the work; the milestone is a member of the Feature, so it ships to `feature/f35-pyro` and not to main.

## Phase 841.1: One interface for kept frames

- [x] M841.P1.T1 — Define the solver-cache interface and move `GeoSolverEnd` onto it
  - files: `Engine/Nodes/Loop/GeoSolverCache.h` (new, next to `GeoSolverEnd.h`), `Engine/Nodes/Loop/GeoSolverEnd.h` (~120-170), `Engine/Nodes/Loop/GeoSolverEnd.cpp` (~333-392), `Gui/TimeLineGui.cpp` (~51, ~1534-1541), `Gui/ViewerTab.cpp` (~52, ~1950-1953), `Tests/Native/GeoSolver*_Test.cpp` (find the existing GeoSolverEnd suite)
  - approach: add `class GeoSolverCache` with `virtual std::map<int, bool> getKeptFrames() const = 0` (true in RAM, false spilled), `virtual bool outputKeptFrame(int frame) const = 0`, and `static std::vector<std::shared_ptr<GeoSolverCache>> upstreamOf(const NodePtr&)`, whose body is the `GeoSolverEnd::upstreamOf` walk (visited set, stack over every input) with `std::dynamic_pointer_cast<GeoSolverCache>` on each node's effect instance. `GeoSolverEnd` inherits it and keeps its own `upstreamOf` only if other callers need it (grep first; otherwise delete it). Switch the timeline and the viewer tab to the interface, with no behaviour change for `GeoSolverEnd`, and write the union rule (RAM wins over disk when two solvers keep the same frame) as a comment-free explicit merge in `refreshCachedFrames`. Add a unit test that `upstreamOf` finds a solver through two intermediate nodes and a branch, and finds none for a null node.
  - verify: the existing GeoSolverEnd suites and `Tests/gui/m404_geo_solver.py` (its playback and seek sections) stay green; the new walk test passes.
  - size: M

**Phase 841.1 gate:** the GeoSolverEnd suites and `m404_geo_solver.py` green in a remote gate.

## Phase 841.2: PyroSolver keeps and reports its frames

- [x] M841.P2.T1 — PyroSolver implements the interface
  - files: `Engine/Nodes/Pyro/PyroSolver.h` (~234, the members ~581-594), `Engine/Nodes/Pyro/PyroSolver.cpp` (the render path ~2540-2640, `_simCache->insert` ~2822, `onNodeHashChanged` ~2019, `resetSimulation` ~1931), `Engine/Nodes/Loop/GeoSolverEnd.cpp` (the model: `recordOutput` ~396, `getKeptFrames` ~333, `outputKeptFrame` ~376)
  - approach: give PyroSolver the same output record GeoSolverEnd has (`_outputSeries`, `_outputFrame`, `_outputKept`, `_hasOutput` under a mutex) and set it at each return of a frame, with `kept` true when the frame came from the cache or the resident state and false when this render solved it (follow `GeoSolverEnd::recordOutput`'s calls at ~713, ~726, ~735 and ~776 for what each case means). `getKeptFrames()` returns `_simCache->frames(series)` for the recorded series; `outputKeptFrame(frame)` as in GeoSolverEnd. The series is the one built at ~2540 (`getContextFreeRenderHash`, `getCurrentRenderContextKey`, view).
  - verify: a unit test in `Tests/Native/PyroSolver_Test.cpp`: render frames 1 to 6 of a small solver through the engine, then `getKeptFrames()` holds 1 to 6 and `outputKeptFrame(6)` is false right after the render that solved it and true when frame 3 is asked again from the cache; after an edit (a hashed knob) `getKeptFrames()` for the new series is empty until it renders.
  - size: M

- [x] M841.P2.T2 — PyroSolver tells the timelines when its kept frames change
  - files: `Engine/Nodes/Pyro/PyroSolver.cpp` (`GeoSolverWalks::Progress progress(&_walks, false)` ~2636, `resetSimulation` ~1931, `onNodeHashChanged` ~2019 and the `_simCache->retainHash` / `retainOnly` calls ~2549, ~2824), `Engine/Nodes/Loop/GeoSolverWalk.cpp` (~98-123, the `Progress` notify rate limit)
  - approach: build the walk's Progress with `notifyKeptFrames` true, so each solved frame is reported at most once per `kReportInterval` (off the main thread) and the last one on destruction, as GeoSolverEnd does at ~760. Call `GeoSolverWalks::notifyKeptFramesChanged(0)` in `resetSimulation`, as GeoSolverEnd does at ~412, and where a hash change drops the old hash's frames (`onNodeHashChanged`, ~2024) so an edit clears the line without waiting for the next render. Keep notifications off the cooking thread's lock paths: the helper only emits a signal.
  - verify: the unit test above extended: a counter on the cache-entry signal (or a probe on `notifyKeptFramesChanged`) shows at least one notification during a six-frame walk, one on reset and one on a hash change; the existing PyroSolver suites stay green.
  - size: M

**Phase 841.2 gate:** the PyroSolver suite green in a remote gate (CPU and GPU legs).

## Phase 841.3: The timeline and viewer show them

- [x] M841.P3.T1 — Timeline and viewer read both solvers; end-to-end GUI script
  - files: `Gui/TimeLineGui.cpp` (`refreshCachedFrames` ~1511), `Gui/ViewerTab.cpp` (~1950), `Tests/gui/m841_pyro_timeline_cache.py` (new), the graph and GPU switches from `Tests/gui/m542_pyro_smoke.py` (~30-100: GeoPrimitive sphere, VDBFromPolygons, PyroSolver, GeoToUSD, Viewer1; `USE_GPU_OFF`), the cache-line reading from `Tests/gui/m178_cache_line.py` (the `natronCachedFrames` and `natronCachedFramesInRAM` properties of `TimeLineGui`, ~58-75)
  - approach: with T1 and P2 in place the GUI code already reads through the interface; this task confirms the cache line rebuilds on a PyroSolver's notifications (the signal path `GeoSolverWalks::notifyKeptFramesChanged` to `refreshCachedFrames`) and fixes anything that does not, for example the viewer's input walk starting at `node->getInput(input)`. The script builds the m542 graph with Use GPU off (CPU is deterministic and needs no device), project range 1-24, plays 1 to 24 and reads `natronCachedFrames`: it must hold 1 to 24 (check 1 to 24 are present and in the RAM set while the cache budget allows), the info widget's kept-frame flag set when frame 10 is shown again, then an edit of a hashed knob (Buoyancy Scale) must clear the line to at most the current frame, and Reset Simulation must clear it too. Take a screenshot of the timeline with frames cached for the sign-off.
  - verify: `build.sh --gui Tests/gui/m841_pyro_timeline_cache.py` passes with zero `FAIL` lines; `m542_pyro_smoke.py` and `m178_cache_line.py` stay green.
  - size: M

**Verification gate:** one remote gate with the GeoSolverEnd and PyroSolver suites and `--gui` over `Tests/gui/m841_pyro_timeline_cache.py`, `Tests/gui/m404_geo_solver.py`, `Tests/gui/m542_pyro_smoke.py` and `Tests/gui/m178_cache_line.py`, zero FAILED/FAIL lines; the timeline screenshot of a played PyroSolver 1-24 is shared with the user before the milestone is marked done; PR CI green.

## Decisions

- 2026-12-14 — **Notification counts tested in the GUI script, not natively (PM):** native tests run with `appPTR->isBackground()` true, where `notifyKeptFramesChanged` is a no-op, so P2.T2's signal-count check moves to P3.T1's script (edit and reset must clear the timeline). No production test hook added.
- 2026-12-14 — **Review round 1 (Codex, PR #656):** 2 findings fixed in 778b5ca392. Solved-frame commits now go through `commitOutput` under `_commitMutex`, which reset and hash change also take; a commit whose reset generation or hash is stale is refused. A reset or edit on the main thread can wait for one in-flight frame insert (at most one spill write).
