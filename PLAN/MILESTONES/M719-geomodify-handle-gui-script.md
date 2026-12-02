# M719 - GeoModify Handle GUI Script

Deferred from the M612 - USDGeoModify Node review round 1 (PR #463): once F40 - 3D Viewer Tools (with M604 - GeoTransform Viewer Handles) and F42 - Geometry USD Bridge Controls are both on main, `Tests/gui/m612_usdgeomodify.py` should move the inner GeoTransform by dragging its viewer handle instead of setting translate through the knob.

## Scope

**In:**
- The GUI script drags the handle and keeps its knob check.

**Out:**
- Any product change.

## Phase 719.1: Drive the handle

- [ ] M719.P1.T1 — Move the inner GeoTransform by dragging its viewer handle
  - files: Tests/gui/m612_usdgeomodify.py, modelled on Tests/gui/m604_geo_handles.py
  - approach: Replace the knob-based translate with a handle drag using the m604 helpers, then keep the existing knob assertion on the resulting translate.
  - verify: The script passes under Xvfb on a main that carries F40 and F42.
  - size: M

**Verification gate:** the script passes in a remote gate with `--gui`.
