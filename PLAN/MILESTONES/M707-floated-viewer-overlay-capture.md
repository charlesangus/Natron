# M707 - Floated Viewer Overlay Capture

`Tests/gui/m172_gl_context_loss.py` fails deterministically on main: `[host-overlay] floated` and `floated-twice` measure 0 text pixels (docked measures 1496, need 448), and results.txt notes "could not save .../m172-host-overlay-floated.png". Both `widget.grab()` and the screen-grab fallback returned null for the floated 2D `ViewerGL`, so either the floated viewer is zero-size/uninitialised when captured, or it really stops drawing after floating. Seen on M699's gates and reproduced on the F21 build (run 46806367451) without M699. Inbox 2026-12-02T04:30.

## Scope

**In:**
- Find whether the viewer (a floated 2D viewer stops drawing its host overlay, or never becomes visible/sized) or the script (captures before the floated window is shown/exposed, grabs the wrong widget) is wrong, and fix that side. Suspects since M172: M514, F28, M481, F29 viewer/float changes.
- If it is a product bug (a user floating a viewer sees no overlay), fix the viewer and keep the script's check.

**Out:**
- Loosening the pixel threshold.

## Phase 707.1: Fix

- [x] M707.P1.T1 — Make the floated-viewer host-overlay check capture a drawn viewer
  - files: `Tests/gui/m172_gl_context_loss.py` (the host-overlay floated cases and its grab helper), the float path (`grep -rn "floatPane\|FloatingWidget" Gui`), `Gui/ViewerGL*.cpp` (paint/overlay, grabFramebuffer), recent history `git log --oneline -- Gui/ViewerGL.cpp Gui/FloatingWidget.cpp Gui/TabWidget.cpp`
  - approach: Read how the script floats the viewer and grabs it, and what the float path does to the GL widget (reparenting a QOpenGLWidget recreates its context and FBO). Decide which side is wrong from code evidence; add diagnostics to the script (widget size, isVisible, window handle) so the gate log shows the state if it still fails. Record the cause in Decisions.
  - verify: GUI gate `--gui "Tests/gui/m172_gl_context_loss.py"` passes, including `[host-overlay] floated` and `floated-twice`, with text pixels >= 448.
  - size: M

## Decisions
- 2026-12-02 (PM, from the implementer's trace) — Product bug: `TabWidget::floatPane` closed the splitter (moving the sibling pane up) before `FloatingWidget::setWidget` read the pane's size, so the floated window took the squashed post-layout size (full width, little height); beside a tall viewer the floated viewer's image area was 0 px and both grabs returned null. The pane's docked size is now taken first and the window is at least that size (clamped to the screen). The script notes each floated widget's size, visibility, exposure and frame count in results.txt without waiting on or checking them: a wait on that state timed out on the runner although the logged state met it (the guitest `until` runner treats an exception in a predicate as false).
- 2026-12-02 (PM) — Merged as PR #484 (d8eff8b1d0) after two green PR CI attempts on run 46924353890 (attempts 2 and 4; attempt 3 lost to a runner image-pull failure).
