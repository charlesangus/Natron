# M894 - Pyro Checkpoint Feedback

Size M. Deps: M884.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Makes checkpoint writes and resumes visible on PyroSolver (diagnosis §6).

## Scope
**In:**
- A read-only Checkpoint Status line on the Checkpoints group: "Last written: frame N → <path>; K on disk (frames a, b, …)".
- A Show Checkpoints button that lists files with frame, size and match/stale.
- A resume info note via `postMessage` (`PyroSolver.cpp:3763`): "Resumed from checkpoint frame N (<path>); solving N+1…F".
- A resume-frame marker on the timeline cache line.

**Out:** none.

**Edge cases:**
- Folder missing: "none on disk".
- Only stale files: listed as stale, never resumed.
- Trail pruning updates the count.
- Status and button knobs stay out of the solve hash.

## Phase 894.1: Feedback
- [x] M894.P1.T1 — Status line and list
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}` (Checkpoints group `:574-646`, the write path `:4787-4801`), `Engine/Geo/Pyro/PyroCheckpoint.{h,cpp}`, `Tests/Native/PyroCheckpoint_Test.cpp`
  - approach:
    - Update the status from the write path on the main thread through the existing message plumbing. Scan the folder with `pyroFindCheckpoint`'s parser.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - After solving to 20 with interval 5, the status names frame 20 and the count equals the trail.
    - After a microsolver edit, everything is listed stale.
    - The solve hash is unchanged by the status knob.
  - size: M
- [x] M894.P1.T2 — Resume note and cache-line marker
  - files: `PyroSolver.cpp` (`:4462-4486`), `Gui/TimeLineGui.cpp`, `Tests/gui/m894_pyro_checkpoints.py` (new)
  - approach: Post the note and expose the resume frame through `GeoSolverCache` for the cache line.
  - verify: under Xvfb, the script clears the cache, requests a later frame, reads the note text and screenshots the marker. Screenshots go to the user.
  - size: M

**Verification gate:** full ctest green including `PyroCheckpoint_Test`; `Tests/gui/m894_pyro_checkpoints.py` passes under Xvfb; screenshots approved.

## Decisions
- P1.T1 and P1.T2 implemented in e43571ed4c (not yet compiled); Show Checkpoints posts the listing as an info note on the node; the status line prefixes "Save Checkpoints is off; " when saving is off. Gate 1 running (tests + GUI m894, m884_pyro_cache).
- Gate 1 (run 51478112986): ctest 1582/1582, m884_pyro_cache 97/97; m894 script hung. Root cause: loop-node info notes (refreshLoopMessage) went through Node::message, which in GUI mode opens a modal dialog and stores nothing, and re-entered PyroSolver::postMessage's mutex inside the dialog's event loop. Fixed in 907fb0ead8: info notes use setQuietInfoMessage for every loop node (loop, ForEach, GeoSolver, Pyro). Gate 2 running with loop GUI scripts m402, m404, m615.
- User pointed at M590 - Non-Modal Notifications (on main, not yet in feature/f35-pyro). Plan: after M893 lands, merge main into feature/f35-pyro, then into this branch; Show Checkpoints posts its listing through Notifications::info (a toast kept in the Messages panel); the resume note stays the node's quiet persistent message (setQuietInfoMessage), because a toast per solve would spam.
- Gate 3 (GUI-only, at 1f3c600fae): m894_pyro_checkpoints 50/50. The script's own scenario caused the gate 2 failures (bypass at frame 20 overwrote the checkpoints). The resume tick on the cache line is barely visible in the screenshot; next pass (with the M590 notification switch) makes it a clearly visible marker and adds a screenshot of PyroSolver's Checkpoints group with the status line, before screenshots go to the user.
- Main (M590) merged into feature via sync/f35-main-2026-12-23 (merge 367d793467 + openmoonray pin 7c38466cae: hdMoonray merge 0c331e5a of main's 5b0d3e19 and feature's be5fefb7, openmoonray ab7c4c7e9b96). Sync gate 1 running; merged into this branch as e579660deb. Implementer moving the listing to Notifications::info, making the resume marker visible, adding a status screenshot.
- e252198c11: Show Checkpoints posts Notifications::info (toast titled with the node label); resume marker is a filled diamond in the text colour with a background outline, drawn at the frame tick, not the cell centre (one-line revert); status and listing screenshots added.
- Sync to feature 017091e085 merged (72aa8d286e). Gate 4: m894 56/58: two frame-1 view-refresh waits around the bypass time out because main's scene view skips a refresh for an identical scene; dropped in fc69b81c78. Gate 5 (run 51593300919): ctest 1764/1764, m894 56/56, m884 97/97. Screenshots sent to the user.
- Review round 1 (Claude opus; 1 medium, 6 low) all fixed in 7167b4acf7: the listing uses the solver's resume identity, one shared stamp check, status scan on a worker thread. Gate 6 (run 51615313502): ctest 1764/1764, m894 56/56, m884 97/97. PR #795 ready; PR CI 51633854734.
- 2026-12-24: PR CI debug timed out PyroCheckpointTest (300 s; cases 16–75 s). da92c2783e drops the default checkpoint interval in the tests to 2 and cuts solved frames ~190→~70 with the same assertions; no CMake timeout change.
- 2026-12-25: Remove the checkpoint listing toast and its Show Checkpoints button; a checkpoint isn't interesting enough for a toast (user, 2026-12-25). The node status carries the information. Other screenshots (status, timeline marker, resume) accepted.
- 2026-12-25: Show Checkpoints button and toast removed (user); status line reports matching/stale/unreadable checkpoints. Combined gate gate/f35-batch-1 green; PR #795 PR CI green; merged into feature/f35-pyro as bf70d6df53.
