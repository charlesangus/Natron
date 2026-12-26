# M1012 - USD Light Link Script Row Waits

Fix the `Tests/gui/usd_lightlink.py` "[3 row buttons]" timing flake: in gate run 50948744284 (M567 - USD Light Linking gate, after merging F38), 8 checks failed because a row added with Add After and then edited straight away had not reached the stage before the next check; the same SHA passed all 267 checks in gate 50969294597. The script exists only on the F38 branch (M567 - USD Light Linking is done there, not on main), so it was split out of M906 - Gate Flakes Round 2 (its P10.T4), which works on main.

## Phase 1012.1: Fix

- [x] M1012.P1.T1 — Wait for the stage after Add After and after each row edit
  - files: `Tests/gui/usd_lightlink.py` (the "[3 row buttons]" section, on the F38 branch); `Engine/Nodes/Scene/` light-link row handling only if the wait shows a product race
  - approach: after Add After and after each row edit, process events and poll until the stage shows the edit (the row's authored value read back), with `POLL_TIMEOUT_S` as guard. If the stage never shows the edit within the guard in some runs, it is a queued-write race in the product: fix it with a regression test.
  - verify: 10 consecutive passes of `usd_lightlink.py` in remote GUI gates (fast), zero FAIL lines; the 8 checks fail with the wait removed and a 200 ms delay on the render write.
  - size: M

**Verification gate:** 10 consecutive green remote GUI runs of `Tests/gui/usd_lightlink.py` on the F38 branch.
- 2026-12-26 — Merged into F38 - Scene Authoring And Lighting as 2959c13792 (#833). Regate 3/3 at 264 checks each; PR CI 51906678448 green.
