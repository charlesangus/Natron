# M1059 - SplineWarp Warp Page Fits

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

`Tests/gui/m274_splinewarp_controls.py` "[pages-fit] the Warp page fits without scrolling vertically" fails on main: the Warp page needs a vertical scrollbar (range 63, viewport 595x899), where M308 - Knob Label Cleanup's gate 4 had range 0 (610x929). M324 - SplineWarp STMap And IDistort Outputs (#732, 2026-12-23) added Output UV, Output UV Layer, Output Vector, Output Vector Layer and Map rows to the page and did not update m274. Found in M907 - Main GUI Script Failures gate 5 (run 51604058442; screenshots in the main checkout's `.local/tmp/ne4-m907-gate5-gui/gui-m274_splinewarp_controls-*/m274-page-warp.png`). Decide whether the outputs belong on their own page or group (so Warp fits at the 1920x1080 minimum screen) or the check should change; layouts must fit 1920x1080.

Blocked on: a UI call on where M324's output rows live (a layout change in SplineWarp's page spec, or an accepted scroll), to be made at elaboration with the user.

Acceptance sketch:
- m274_splinewarp_controls.py passes with zero FAIL lines on main.
- The Warp page fits without scrolling at the default 1920x1080 layout, or the check is changed with the user's agreement.
