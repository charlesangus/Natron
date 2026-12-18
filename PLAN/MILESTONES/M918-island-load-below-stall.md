# M918 - Island Load Below Stall

In the Scene Graph, Load Below on `/island/isDunesB` in `.local/usd/island.usda` was still showing "Composing scene" after 900 s with memory flat, while plain pxr loads the same payloads in 13.5 s (`.local/tmp/m571-island/pxr_load.py`). Found during the M571 - Prim Inspector Value Sources Island measurement on the N100 (inbox 2026-12-18, natron-executor-6, logs in `.local/tmp/m571-island/out2/`: `results.txt` shows "load below /island/isDunesB: state 2 after 900.5 s"). It is not M571 code: it looks like a stall in the payload-load or compose path. Flat memory with no progress points at a wait (a lock, a held or never-released load, a worker that is never woken) rather than slow work, but that is a guess; the first phase finds out.

The Island scene lives in the main checkout's `.local/usd/` (not in git): `island.usda` references `elements/<name>/element.usda` for each `isXxx` element, each with payloads (`geometry.usda`, `instance.usda`, `materials.usda`, `xgenInstances`).

## Scope

**In:**
- **Phase 918.1, reproduce and capture:** a repeatable repro of Load Below on `isDunesB` (and `isCoral`, which was next in the same run) that shows the stall with stack captures of every thread, the `SceneStage` load state at the stall, and a plain-pxr comparison in the same sitting.
- **Phase 918.2, diagnose:** name the cause from those stacks, with evidence. The phase ends with a short written diagnosis in this file's `## Decisions` and a rewritten Phase 918.3.
- **Phase 918.3, fix:** a fix of the cause in the load path, with a regression test that does not need the Island. The tasks there are placeholders; they are rewritten at the end of 918.2.
- The viewer stays responsive during the load, and the load cancels fast (user rule: "UI stays responsive, renders cancel fast").

**Out:**
- M571's inspector code.
- General load performance beyond the stall (admission tuning, chunking), unless the diagnosis shows it is the cause.
- Committing the Island scene or its elements to git (LFS quota; the scene stays in `.local`).

**Edge cases:**
- The stall may depend on the order of operations (Load Below issued while the first pass is composing), the instancing of the element (`xgenInstances`, native instances sharing prototypes, `SceneStage.cpp` ~356), or the payload chunk size (`SceneStage::setLoadChunk`). The repro varies these.
- The stall may not reproduce on a warm second run; the repro records both.
- N100 timing is slow; the repro must say what it measured on, and the load is expected to finish in a time of the same order as plain pxr's 13.5 s plus Natron's own overhead.

**Assumptions:**
- Load requests flow `SceneGraphPanel::requestLoad` (`Gui/SceneGraphPanel.cpp` ~1261, ~1627) -> `SceneNodeStageSource::requestLoad` (`Gui/SceneNodeStageSource.cpp` ~320, serviced on its worker ~535) or `SceneViewport::requestLoad` (`Gui/SceneViewport.cpp` ~15490) -> `SceneStage::requestLoad` (`Engine/Nodes/Scene/SceneStage.cpp` ~840) -> `SceneStage::serviceLoads` (~1114). The "Composing scene..." overlay is drawn at `Gui/SceneViewport.cpp` ~15346. P1.T2 confirms this against the stacks.

## Phase 918.1: Reproduce and capture stacks

- [ ] M918.P1.T1 — A repro script for Load Below on the Island
  - files: new `Tests/gui/m918_island_load_below.py` (skips with a message unless `ISLAND_USD` points at an existing file, so the gate never needs the Island), a runner `tools/bench/island_load_below.sh` if the existing `.local/tmp/m571-island/run.sh` pattern is worth keeping (it launches Xvfb and the AppImage with `NATRON_GUI_TEST_*` variables, pre-seeds `checkForUpdates=false`)
  - approach: start from `.local/tmp/m571-island/probe.py` (the script that logged "load below ... state 2 after 900.5 s"). Open the Island in a USDRead, load the first pass, issue Scene Graph Load Below on `/island/isDunesB`, poll the stage's load state every second, and give up after a bounded wait (the script's own limit is 10 min, not 30). Write the state at each poll, the wall time, RSS, and a flag when nothing changed for 60 s. Run `isCoral` second.
  - verify: running it on the N100 against the main checkout's AppImage reproduces the stall (or records that it did not, with the timings). The output files go under `.local/tmp/m918/`.
  - size: M

- [ ] M918.P1.T2 — Capture every thread's stack at the stall
  - files: `tools/bench/` capture helper if one is reusable (see `tools/bench/README.md`), else a small script under `.local/tmp/m918/`
  - approach: when T1's poll flags a 60 s stall, dump all thread stacks of the Natron process three times, 10 s apart (the profiling note: no `perf` in the container; `eu-stack` needs `-u root --privileged`; `/proc/<pid>/task/*/stat` shows which threads are running or waiting). Save the stacks, the thread states and the load state (`getCommittedLoads`, `hasPendingLoads`, `hasHeldLoads`, `hasOutstandingLoads` of `SceneStage`, ~1034-1075) next to each other. Release builds are stripped: if frames are bare addresses, have the diagnosing agent disassemble `Natron.bin` frames (the gate AppImage's frames) before paying for a `--debug-symbols` rebuild.
  - verify: the capture shows which thread holds what and what each other thread waits on, or that every thread is idle (itself a finding).
  - size: M

- [ ] M918.P1.T3 — Plain pxr control in the same sitting
  - files: `.local/tmp/m571-island/pxr_load.py` (reuse; no new tracked file)
  - approach: run `pxr_load.py island.usda /island/isDunesB` just before and after T1 on the same host, to give the 13.5 s figure on this machine, and run the same load with the payloads asked for in Natron's order (one chunk at a time, `setLoadChunk`) to see if chunking changes the plain time.
  - verify: the numbers are recorded in `.local/tmp/m918/README.txt` and quoted in the diagnosis.
  - size: S

## Phase 918.2: Diagnose

- [ ] M918.P2.T1 — Name the cause and write the diagnosis
  - files: this milestone file (`## Decisions`), no code
  - approach: from the stacks and load state, state the cause with the evidence (stack frames, lock names, counters), the smallest change that removes it, and a test design that reproduces it without the Island (a small stage with a payload that fails or blocks, and a `SceneStage` unit test in `Tests/Scene/SceneStage_Test.cpp`). Rewrite Phase 918.3 with concrete tasks. If the cause is a plain pxr or USD behaviour (for example a slow instance prototype composition) and not Natron's, say so and propose the Natron-side mitigation instead. Needs a stronger model than the bulk of the milestone (opus).
  - verify: the diagnosis names one cause and shows how the repro confirms it; the user is shown it before 918.3 starts if it changes the load architecture (admission, chunking, held loads).
  - size: M

## Phase 918.3: Fix (placeholder, rewritten by M918.P2.T1)

- [ ] M918.P3.T1 — Fix the stall in the load path
  - files: to be named by M918.P2.T1; likely `Engine/Nodes/Scene/SceneStage.cpp` (`requestLoad` ~840, `serviceLoads` ~1114, admission ~1000, held loads ~1016) and `Gui/SceneNodeStageSource.cpp` (~320-540)
  - approach: remove the cause named by the diagnosis. Keep loads cancellable (`cancelPendingLoads` ~935) and the UI responsive.
  - verify: a Load Below on `isDunesB` finishes in the same order of time as plain pxr; the stall repro from T1 passes; the regression test from P2.T1 fails before and passes after.
  - size: M

- [ ] M918.P3.T2 — Regression test without the Island
  - files: `Tests/Scene/SceneStage_Test.cpp` or `Tests/Scene/SceneStageLoadToKind_Test.cpp`
  - approach: the test designed in P2.T1. The bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: fails before the fix, passes after.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests`, covering `ctest -R 'SceneStage|SceneGraph'`, plus the existing `Tests/gui/scene_graph_payloads.py` and `Tests/gui/scene_graph_bulk.py` via `--gui`.
- Load Below on `isDunesB` and `isCoral` in the Island completes on the N100 in a reported time (run locally, not on the gate; the Island is not in CI), with the before and after numbers in the PR.

## Decisions

- 2026-12-18 — Scheduled as repro-first: the cause is unknown, so Phase 918.3 is a placeholder until M918.P2.T1 writes the diagnosis (planner; the inbox asked for "a repro and a stall diagnosis").
