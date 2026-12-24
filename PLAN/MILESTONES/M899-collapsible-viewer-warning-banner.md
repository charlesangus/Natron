# M899 - Collapsible Viewer Warning Banner

Requested by the user on 2026-12-18. The viewer's persistent-message banner (`ViewerGL::drawPersistentMessage`, `Gui/ViewerGL.cpp` ~:1318-1368, built by `updatePersistentMessageToWidth` ~:3979-4027) draws every upstream node's message word-wrapped, one line per row, across the top of the viewer. With a few nodes warning, it covers much of the image, and nothing hides it. This milestone lets the user fold the banner to one summary line per viewer, and adds a preference that starts banners folded.

## Scope

**In:**
- A per-viewer collapsed state. Collapsed, the banner draws one line: `"<n> warning(s)[, <m> error(s)] — <first message's first line, elided to fit> ▸"`. Expanded, it draws every message as today, with `▾` at the right end of the first row.
- Clicking the banner's chevron (or anywhere on the collapsed line) toggles the state. The click is consumed, so it never reaches the viewer's pick, pan or interact handling.
- A Preferences bool, `viewerMessagesCollapsed`, "Viewer Messages Collapsed", default off. New viewers start in that state, and an open viewer keeps its own state once toggled.
- Banner colour still follows the M326 rule: yellow when every message is a warning, red otherwise, collapsed or not.
- A GUI test script.

**Out:**
- Dismissing individual messages (not chosen, user 2026-12-18).
- Keeping errors expanded: collapse applies to errors and warnings alike (the user did not pick "errors never hide fully", 2026-12-18). The summary line still counts errors and turns red.
- Node graph badges and captions (M452 - Node Error And Warning Display): unchanged.
- Banner colours or font.
- Saving the collapsed state in the project or layout: none, it lives with the open viewer only.

**Edge cases:**
- New messages arriving while collapsed: the viewer stays collapsed and the counts update. Nothing auto-expands.
- All messages cleared, then new ones: the viewer's last toggled state applies.
- One message: `"1 warning — <its first line> ▸"`.
- A very narrow viewer: the summary elides the message part first, and always keeps the counts and the chevron.
- Messages identical across nodes are deduped today, and the counts use the deduped list.
- HiDPI: hit-testing uses the same `_screenPixelRatio` scaling as the drawing.

**Assumptions:**
- The 3D viewer mode draws its banner through the same `ViewerGL::drawPersistentMessage`. P1.T2 confirms this, and adds the same path for the 3D viewer if it does not.

## Decisions

- 2026-12-24 — The scene (3D) viewer has no node warning/error banner: a tab showing a scene hides the ViewerGL and shows `SceneViewport`, which draws only its own camera warning. The Assumption's fallback ("add the same summary there") would mean building a new banner in the Hydra viewport, so it is left out here and filed as M1056 - Scene Viewer Warning Banner.
- 2026-12-24 — A zero count is omitted from the summary ("2 errors — …"), and singular/plural are spelled out ("1 warning", "3 warnings").
- 2026-12-24 — Review round 1 (PR #788): a double-click on the banner now toggles once, not twice, and never reaches overlays. Two fast clicks on the chevron count as one toggle. While the toggle press is held, other buttons are swallowed. The collapsed line's hit area spans the viewer width but leaves out the colour-space inset.
- 2026-12-24 — (user) The chevron is left-aligned, collapsed and expanded. When collapsed, the banner is only wide enough for the counts (for example "2 warnings, 1 error"), not full width, and shows no message text.
- 2026-12-24 — (user) Approved the redone layout: left chevron, and a collapsed banner sized to its counts.
- 2026-12-24 — Merged into F51 as 5c20a5cf03 (PR #788). Gate 3 (run 51594765313): GUI m899 70/70 and m326 30/30. ctest was green once the killed shard 1 was re-run.

## Phase 899.1: Banner

- [x] M899.P1.T1 — Viewer Messages Collapsed preference
  - files: `Engine/Settings.h`, `Engine/Settings.cpp`
  - approach: Add a `KnobBool` `viewerMessagesCollapsed`, "Viewer Messages Collapsed", default false, on the viewer page beside `staleCueStyle` (`Settings.cpp` ~:1302), with a tooltip ("New viewers show node warnings and errors as one summary line; click it to expand"). Add a getter `Settings::isViewerMessagesCollapsed()` following the neighbouring getters.
  - verify: syntax-check both files. The knob appears in the settings file round trip (an existing Settings save/load test, if one covers viewer knobs, passes).
  - size: M

- [x] M899.P1.T2 — Collapsed summary line in the banner
  - files: `Gui/ViewerGL.h`, `Gui/ViewerGL.cpp`, `Gui/ViewerGLPrivate.h`, `Gui/ViewerGLPrivate.cpp`
  - approach:
    - Add `bool persistentMessagesCollapsed` to `ViewerGLPrivate`, initialised from `appPTR->getCurrentSettings()->isViewerMessagesCollapsed()`.
    - Add a public `setPersistentMessagesCollapsed(bool)` / `arePersistentMessagesCollapsed()` pair that calls `updatePersistentMessage()`.
    - In `updatePersistentMessageToWidth`, count warnings and errors from the deduped list. When collapsed, push the single summary line from Scope, eliding the message part with `QFontMetrics::elidedText` so the counts and chevron always fit. When expanded, append " ▾" to the first wrapped row.
    - Store the chevron's screen rect (right end of the first row) in the private struct for P1.T3.
    - Keep the `natronPersistentMessages` property listing every message, so tests and scripts still see all of them.
    - Confirm the 3D viewer uses this path; if it doesn't, add the same summary there.
  - verify: syntax-check. The m326 GUI script still passes, since its default is expanded.
  - size: M

- [x] M899.P1.T3 — Click toggles the banner
  - files: `Gui/ViewerGL.cpp` (`mousePressEvent` ~:2269)
  - approach:
    - At the top of `mousePressEvent`, before any pick, pan or overlay handling, hit-test a left click against the chevron rect when expanded, or against the whole summary line when collapsed.
    - On a hit, toggle the collapsed state, accept the event and return.
    - Show `Qt::PointingHandCursor` over the hit area in `mouseMoveEvent`, and restore the previous cursor on leaving it.
    - Hit-test in the same pixel-ratio-scaled coordinates the banner draws with.
  - verify: syntax-check. The GUI script in P2.T1 covers behaviour.
  - size: M

## Phase 899.2: GUI check

- [x] M899.P2.T1 — GUI script for collapse and the preference
  - files: `Tests/gui/m899_viewer_banner_collapse.py`
  - approach: Model it on `Tests/gui/m326_viewer_warning_banner.py`: two SlitScan warnings plus a missing-file Read error into a Merge and a Viewer. Steps:
    1. The default is expanded: the banner height covers every wrapped line.
    2. Click the chevron: the banner is one line high, red, and `natronPersistentMessages` still lists three messages.
    3. Click the collapsed line: it expands.
    4. A pixel probe below the one-line strip shows the image, not banner yellow or red, while collapsed.
    5. With the `viewerMessagesCollapsed` preference set, a newly created viewer starts collapsed.

    Save a screenshot per step (full window plus a viewer crop).
  - verify: passes in the remote GUI gate (`build.sh --gui Tests/gui/m899_viewer_banner_collapse.py,Tests/gui/m326_viewer_warning_banner.py`).
  - size: M

**Verification gate:** the remote GUI gate passes with both scripts above, and ctest is green. Collapsed and expanded screenshots are shared with the user (one file each) and OK'd before sign-off. A UAT AppImage with a steps .md is ready.
