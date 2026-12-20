# M973 - Vertical Node Style GUI Bench

M524 - Vertical Node Style shipped without the GUI bench rule, because the natron-executor-4 host has no Docker. Edge now picks between curves and straight lines per pipe, and the graph runs connector hit tests on mouse move, so drag/move and graph redraw with many nodes may have regressed. Raised by natron-executor-4, 2026-12-20.

## Scope

**Out:**
- Fixing a regression: one found here goes to the inbox as a new milestone, with the numbers.

## Phase 973.1: Bench

- [ ] M973.P1.T1 — Bench M524's graph changes against main
  - files: `tools/bench/gui/run.sh` (read-only); the bench output under `.local/tmp/m973-bench/`
  - approach: on a host with Docker, get a fresh main AppImage from before M524 merged and one with it. The stored GUI bench baseline is stale, so never compare against it. Run `tools/bench/gui/run.sh --xvfb` on both in one sitting. The script detaches, so wait for each run's `<out>/*.done` before starting the next. Stay within the bench runtime budget of about 30 minutes, trimming presets and reps if needed. Compare drag/move and graph redraw with many nodes. A regression beyond run-to-run noise goes to the inbox as a new milestone with the numbers.
  - verify: a `## Decisions` entry lists both AppImages' commits, the before and after numbers per preset, and whether a regression was filed.
  - size: M

**Verification gate:** the Decisions entry with both runs' numbers exists, and any regression has an inbox entry.
