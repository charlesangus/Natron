# M642 - Pause At Loop Wrap

Pausing at a playback loop wrap leaves the view a frame behind (PM, 2026-11-26, from M600 - Native Geometry UAT Round 2). In loop mode, `getNextFrameToPlay` (`Engine/OutputSchedulerThread.cpp` ~:667-:720) moves the timeline from the last frame to the first. Pausing right after calls `ViewerTab::startPause` (`Gui/ViewerTab10.cpp:296`), which aborts rendering first (:315), killing frame 1's evaluation. So the timeline shows frame 1 while the 3D view still shows the last frame. Seeking to 1 then does nothing, because `TimeLineGui::seek` (`Gui/TimeLineGui.cpp:969-981`) returns early when the time is unchanged. A pause should leave the view on the timeline's frame.

## Scope

**In:**
- After a pause, the 2D and 3D viewers show the timeline's current frame, whichever frame the abort interrupted.

**Out:**
- Playback scheduling and frame-dropping behaviour.

**Edge cases:**
- **Pause not at a wrap:** same rule; if the aborted frame was the timeline's frame, it is re-rendered.
- **Viewer already showing the timeline's frame:** no extra render.
- **Bounce mode:** same fix.

## Decisions

- 2026-12-05 — Fix (905198ab05): `ViewerTab::renderTimelineFrameWhereStale()` re-renders any non-playing viewer whose displayed frame (`ViewerGL::getCurrentlyDisplayedTime()` in 2D, the geometry layer's served frame in 3D) differs from the timeline, after the pause/stop abort and on a same-time `TimeLineGui::seek`; the decision is `viewerNeedsCurrentFrameRender` in `Engine/DisplayedFrame.h`. A USD scene input has no tracked displayed frame and gets no re-render. "Fails on main" is checked by running the new GUI script against M631's main AppImage via `--from-run`.

- 2026-12-05 — Review round 1 (Claude Opus; Codex 7d quota spent), 10 findings, all fixed in 367d320a20. The first fix skipped the viewer that was playing because its scheduler still read as busy right after the abort. Now `pausePlayback()` records each playing viewer's timeline frame, and `onEngineStopped` restores it once the scheduler is really idle, so the restore lands after the scheduler's own `timelineGoTo(getLastRenderedTime())`. The paused frame wins over the rollback, which also means a mid-playback 2D pause now ends on frame N+1 instead of rolling back to N. The trivial `DisplayedFrame` gtest was removed. The GUI script now requires that the bug condition happened in at least one round; its 2D pass may be timing-sensitive.

- 2026-12-06 — Gate 3 green (run 47612648083): the bug condition was reached and resynced in every round. Review round 2 (Claude Opus): 1 medium, 6 low. On the medium one the user decided that a pause stops on the frame the timeline reached, usually one past the image on screen, so the current behaviour stays and that finding is declined. The lows are being fixed.

- 2026-12-06 — Review round 2 closed: 5 findings fixed and 2 declined, one on the user's decision and one because the test can't be made deterministic. Gate 4 green, PR CI green (debug and release). Merged as fb72e219b9 (#574).

## Phase 642.1: Re-render after the pause's abort

- [x] M642.P1.T1 — Re-render the timeline's frame after a pause aborts it
  - files: `Gui/ViewerTab10.cpp` (`startPause` :296-:320, `abortRenderingAutoRestart` ~:502), `Engine/OutputSchedulerThread.cpp` (`ViewerCurrentFrameRequestScheduler` ~:3667), `Gui/TimeLineGui.cpp` (`seek` :969-981); a playback test in `Tests/` (find the one around `getNextFrameToPlay`, or add one) and a GUI script in `Tests/gui/`
  - approach: after the pause's abort, compare the frame each viewer last displayed with the timeline's current frame and request a render of the current frame when they differ. Leave `seek`'s early return, but make it check the displayed frame rather than only the timeline time, so a manual seek to the same frame also recovers. A GUI script plays a short loop with a 3D view, pauses just after a wrap (hook the frame-changed signal), and checks the displayed frame number.
  - verify: the GUI script passes 10 of 10 under Xvfb and fails on main; `ctest -R "Playback|OutputScheduler"` green
  - size: M

**Verification gate:** full build and ctest green; the GUI check passes on a remote GUI run.
