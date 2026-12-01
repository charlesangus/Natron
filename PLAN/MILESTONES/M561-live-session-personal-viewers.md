# M561 - Live Session Personal Viewers

Viewers stay shared graph nodes, so everyone can see everyone else's viewer. On joining a live session, each user gets their own Viewer node if the shared project doesn't already have one for them, and their default viewer pane shows that personal viewer. Changing input or channels on one's own viewer then changes only that viewer (it still reaches peers as an ordinary edit of that node); Follow mirrors the leader's viewer as M106 implements it (user, 2026-11-24). Depends on M105 - Live Session Core and M106 - Live Session Presence And Undo. Member of F5 - Live Sessions V1: merges into `feature/f5-live-sessions-v1`, and its UAT happens on the Feature.

Scouting facts (2026-11-30, `origin/feature/f5-live-sessions-v1`):
- A session `userId` is a per-connection counter (`Engine/LiveSession/SessionHost.cpp:582`, `nextUserId++`), so it is not stable across sessions. The display name is typed into the Host and Join dialogs and remembered in settings (`Gui/LiveSessionDialogs.cpp:59-64`, which falls back to `$USER`). Nothing stops two peers from using the same name (`handleHello`, `SessionHost.cpp:575-597`).
- Viewer settings are real knobs (`Engine/ViewerInstance.cpp:774-1031`, `createViewerKnob` at :581), so their edits replicate as `SetKnobOp`s.
- Creating a Viewer node makes a `ViewerTab` through `GuiAppInstance.cpp:651` → `Gui::createViewerGui` (`Gui/Gui.cpp:386`) → `Gui::addNewViewerTab` (`Gui/Gui20.cpp:299`) → `TabWidget::appendTab`, which calls `makeCurrentTab` (`Gui/TabWidget.cpp:1053-1058`). A viewer a peer creates would therefore take over everyone's pane.
- When following, the follower switches its pane to the tab of the leader's `viewerNodeId` (`Gui/LiveSessionPresenceTracker.cpp:563-600`). With personal viewers, Follow shows the leader's own viewer and needs no change.
- The client loads the snapshot under `Suppress` and emits `joined()` only on the first welcome; a full resync reloads without it (`Engine/LiveSession/SessionClient.cpp:603-653`). `AppInstance::hostLiveSession` and `joinLiveSession` are at `Engine/AppInstance.cpp:2948-3001`.

## Scope

**In:**
- An `owner` string knob on the Viewer node.
- The host refuses a display name that is already in use.
- On host start, on client join and after a full resync: find the user's personal viewer, or claim or create one.
- Placement and the input template for a new personal viewer.
- A viewer created by a peer no longer takes over the local pane.
- The user's default viewer pane shows their personal viewer.
- Deleting a joined user's personal viewer when they leave.
- Headless and two-process GUI tests.

**Out:**
- Accounts or a persistent per-machine user id.
- Hiding (rather than deleting) a personal viewer while its user is away.
- Changes to Follow.
- A "show their viewer" action in the users panel.
- Viewer nodes inside groups.

**Edge cases:**
- A display name already used by a peer or the host is refused with a bye.
- A user who deleted their own viewer gets a new one on the next join, not mid-session.
- A user who leaves, or whose connection drops, has their personal viewer deleted on every peer by the host. The host's own claimed viewer is never deleted.
- A viewer saved with an owner who is not in the session when it is next hosted stays until that user joins and leaves again.
- Several viewers with the same owner (for example a copy-paste): the first in project order wins and no new one is made.
- A project with no viewer: the new one is unconnected and placed below the graph's bounding box.
- After a full resync reload the pane shows the personal viewer again.
- Ctrl+Z after joining does not remove the personal viewer.

**Assumptions:**
- A string knob on the viewer is saved, loaded and replicated like any other viewer knob. P1.T4 checks this.
- A programmatic `createNode` outside `Suppress` records its creation, position, inputs and knob sets. P1.T4 checks this.

## Phase 561.1: Ownership and creation (engine)

- [x] M561.P1.T1 — Add the Owner knob to the Viewer node
  - files: `Engine/ViewerInstance.h`, `Engine/ViewerInstance.cpp`
  - approach: `#define kViewerParamOwner "owner"`. Create a `KnobString` "Owner" through `createViewerKnob` at the end of `initializeKnobs`, with the tooltip "The display name of the live-session user this viewer belongs to. Joining a session shows you the viewer you own, or makes one. Empty: nobody's." It is visible and editable, so a renamed user can reclaim their viewer.
  - verify: compiled at P1.T5; save and load are covered by P1.T4.
  - size: M

- [x] M561.P1.T2 — Refuse a display name already in the session
  - files: `Engine/LiveSession/SessionHost.cpp`
  - approach: in `handleHello`, before giving out a `userId`, compare `hello.name` (exact, trimmed) with the host's `displayName` and every joined peer's `name`. On a match, `drop(peer, "The name '<n>' is already in this session: join with another Display Name.")`. An empty name is refused the same way. The protocol does not change, so there is no version bump.
  - verify: compiled at P1.T5; covered by P1.T4's `ADuplicateDisplayNameIsRefused`.
  - size: M

- [x] M561.P1.T3 — Find, claim or create the personal viewer
  - files: new `Engine/LiveSession/SessionPersonalViewer.h`, new `Engine/LiveSession/SessionPersonalViewer.cpp`, `Engine/CMakeLists.txt`, `Engine/AppInstance.h`, `Engine/AppInstance.cpp`, `Engine/LiveSession/SessionClient.h`, `Engine/LiveSession/SessionClient.cpp`
  - approach:
    - `findPersonalViewer(project, name)` returns the first top-level Viewer whose `owner` equals `name`.
    - `personalViewerPosition(viewerRects, graphBounds)` is a pure function. With viewers present, it returns the spot right of the right-most viewer, at that viewer's y, one node width plus the standard spacing over. With no viewer, it returns the graph bounds' bottom-left minus the spacing.
    - `ensurePersonalViewer(app, name, claimUnowned)`: (1) look for the user's viewer; (2) failing that, when `claimUnowned` is true (host only), claim the active viewer if its `owner` is empty, or else the first unowned top-level viewer, by setting `owner`; (3) failing that, create a Viewer named `Viewer_<makeNameScriptFriendly(name)>` (usual uniquifier) with `kCreateNodeArgsPropAddUndoRedoCommand=false`, no autoconnect and the computed position, set `owner`, and copy the input connections and `aInput`/`bInput` values of the first top-level viewer. All of this runs with the recorder live, so it reaches peers as ordinary ops, and inside `UndoSuppressGuard`.
    - `AppInstance` calls it after `hostLiveSession` succeeds (`claimUnowned=true`), on `SessionClient::joined` (`false`), and on a new `SessionClient::projectReloaded` signal emitted after a resync `loadProject`. It stores the node and emits a new `liveSessionPersonalViewerChanged()`. A getter `getLiveSessionPersonalViewer()` returns it.
  - verify: compiled at P1.T5; behaviour in P1.T4.
  - size: L

- [x] M561.P1.T4 — Headless personal-viewer tests
  - files: new `Tests/LiveSessionPersonalViewer_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: reuse the child-process peer pattern of `Tests/LiveSessionPresence_Test.cpp`, `TEST_F` only (old gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`; use `ASSERT_NE(..., nullptr)`). Cases: `PositionGoesRightOfTheRightMostViewer`, `PositionWithoutViewersIsBelowTheGraph` (pure function); `TheHostClaimsItsUnownedViewer` (Viewer1 + Blur1 hosted as "host" → Viewer1 owner "host", no new node); `AJoiningUserGetsAViewerOnEveryPeer` (client "alice" → `Viewer_alice`, owner "alice", on both sides, wired like Viewer1, canonical `project.yaml` equal); `LeavingDeletesTheViewerOnEveryPeer`; `ADroppedPeerLosesItsViewer`; `RejoiningMakesAFreshViewer` (one `Viewer_alice` after leave and rejoin); `ADuplicateDisplayNameIsRefused`; `TheOwnerSurvivesSaveAndLoad`; `ADuplicateOwnerPicksTheFirst`.
  - verify: compiled and run at P1.T5.
  - size: L

- [x] M561.P1.T6 — Delete a leaving user's personal viewer
  - files: `Engine/LiveSession/SessionPersonalViewer.h`, `Engine/LiveSession/SessionPersonalViewer.cpp`, `Engine/LiveSession/SessionHost.h`, `Engine/LiveSession/SessionHost.cpp`, `Engine/AppInstance.cpp`
  - approach: when the host sees a peer leave (bye or dropped connection, wherever M106 removes its presence), it calls a new `removePersonalViewer(app, name)` that deletes every top-level Viewer whose `owner` equals the leaving peer's name. The host does it, so it happens once and reaches the remaining peers as an ordinary recorded delete, inside `UndoSuppressGuard` so nobody's Ctrl+Z restores it. Never delete a viewer whose owner is the host's display name. Refused joins (duplicate name) delete nothing.
  - verify: compiled at P1.T5; P1.T4's `LeavingDeletesTheViewerOnEveryPeer` (alice joins then leaves: `Viewer_alice` gone on host and the remaining peer; Viewer1 untouched) and `ADroppedPeerLosesItsViewer`.
  - size: M

- [ ] M561.P1.T5 — Phase 561.1 build and test checkpoint
  - files: none
  - approach: remote build with `--ctest-regex` covering `LiveSessionPersonalViewer` and the LiveSession suites.
  - verify: green, including `LiveSessionPersonalViewer_Test` and the existing LiveSession suites.
  - size: M

## Phase 561.2: Panes

- [x] M561.P2.T1 — A viewer a peer creates doesn't take over the pane
  - files: `Gui/TabWidget.h`, `Gui/TabWidget.cpp`, `Gui/Gui.h`, `Gui/Gui.cpp`, `Gui/Gui20.cpp`
  - approach: add a `makeCurrent` flag (default true) to `TabWidget::appendTab` and `Gui::addNewViewerTab`. `createViewerGui` passes `!LiveSession::RemoteApply::isApplying()`. It also skips `NodeGraph::setLastSelectedViewer` while a remote edit is being applied, so the local active viewer stays put.
  - verify: compiled at P2.T4; covered by P2.T3, where the host's pane stays on Viewer1 when alice joins.
  - size: M

- [x] M561.P2.T2 — Show the personal viewer in the default viewer pane
  - files: `Gui/GuiAppInstance.h`, `Gui/GuiAppInstance.cpp`, `Gui/Gui.h`, `Gui/Gui05.cpp`
  - approach: on `liveSessionPersonalViewerChanged`, find the node's `ViewerTab` and make it current in its pane (the anchor pane unless the user moved it). Then call `Gui::setActiveViewer`. Follow is left untouched.
  - verify: compiled at P2.T4; covered by P2.T3.
  - size: M

- [ ] M561.P2.T3 — Two-process personal-viewer GUI test
  - files: new `Tests/gui/m561_personal_viewers.py`
  - approach: use the host/client file-sync scheme of `Tests/gui/m99_presence_follow.py`, host project with Read (or Constant), Blur1 and Viewer1. Steps: (1) host as "host": Viewer1 owner "host", active tab Viewer1; (2) join as "alice": client active tab `Viewer_alice`, host's active tab still Viewer1, host has a `Viewer_alice` tab, node sits right of Viewer1; (3) alice sets her viewer's `displayChannels` to R through the channel combo: host's `Viewer_alice` shows R, Viewer1 unchanged; (4) alice Ctrl+Z: `Viewer_alice` still exists; (5) alice follows host: client pane shows Viewer1; (6) alice leaves: the host's `Viewer_alice` node and tab are gone; alice rejoins: one `Viewer_alice`, current; (7) a second "alice" is refused. Save Xvfb screenshots of both windows after step 2.
  - verify: passes under the remote `--gui` run at P2.T4.
  - size: M

- [ ] M561.P2.T4 — Phase 561.2 build, full ctest, smoke and GUI test
  - files: none
  - approach: remote build `--tests --gui "Tests/gui/m561_personal_viewers.py Tests/gui/m99_presence_follow.py Tests/gui/m98_live_session.py"`.
  - verify: everything green; screenshots shared with the user and approved.
  - size: M

**Verification gate:** `LiveSessionPersonalViewer_Test`, the LiveSession suites, full ctest, smoke and PR CI are green. `m561_personal_viewers.py`, `m99_presence_follow.py` and `m98_live_session.py` pass under Xvfb, and the user approves the screenshots. UAT happens on F5 - Live Sessions V1.

## Decisions
- 2026-11-24 (user): "Each user should have their own viewer, but also be able to see other viewers. Viewers should be shared, but each user should get their own viewer created on join if they don't already have one in their shared script, and their default viewer pane populates with their personal viewer."
- 2026-11-30 (user) — Ownership is the display name, stored in a visible, editable `owner` knob on the Viewer: the session `userId` is a per-connection counter, and the display name is the only identity that lasts. The host refuses duplicate names so ownership can't be ambiguous, which costs no protocol change.
- 2026-11-30 — Naming: script name `Viewer_<script-friendly display name>`, uniquified as usual; nothing depends on the name, since ownership is the knob.
- 2026-11-30 — The host claims its active (or first) unowned viewer and creates one only if none is free; clients never claim and always find or create. (user, 2026-11-30)
- 2026-11-30 (user) — A joined user's personal viewer is deleted when they leave ("delete it"); this supersedes reuse-on-rejoin from the 2026-11-24 quote. The host deletes it so it happens once; the host's own claimed viewer is never deleted, since the session ends with the host.
- 2026-11-30 — Placement: right of the right-most top-level viewer at the same y, or below the graph if there is none. The new viewer copies the first viewer's inputs (recommended default; the user answered the lifecycle question only with "delete it").
- 2026-11-30 — Creating the personal viewer is a recorded graph edit but not an undo step, and a viewer a peer creates never takes over the local pane.
- 2026-11-30 — No member UAT task: M561 is an F5 - Live Sessions V1 member, so acceptance happens on the Feature (PLAN-FORMAT §9b).
- 2026-11-30 — Client-side ensurePersonalViewer runs queued after joined/projectReloaded, outside the RemoteApply scope, so the edit is recorded as the local user's; tests must pump the event loop. With no viewer, the new one goes at (bounds.x1, bounds.y2 + spacing): node-graph y points down, so that is below the graph.
