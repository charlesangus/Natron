# M641 - Quiet Info Messages

`USDToGeo.cpp` (~:426) posts its info through an info-type persistent message, which is never stored on the node. On a render thread it reaches only the error log; on the main thread it opens a modal dialog (`Engine/Node.cpp:7218-7220`) that can block a re-render. M418 - VDB Conversion Ops fixed the same problem in VDBFromPolygons and VDBFromParticles by adding the node's quiet info message (`setQuietInfoMessage`, `Engine/Node.cpp` ~:7247). That API exists only on F22 - Native VDB's branch, so this milestone waits for F22 to land. Then move USDToGeo onto it, and audit the other nodes that post info-type persistent messages; `Engine/Nodes/Scene/USDRender.cpp:1438` posts one on every render.

## Scope

**In:**
- Every node posting an informational (not error or warning) persistent message, moved to the quiet info message.
- `Node::postPersistentMessage` stores info messages quietly in the GUI as batch mode already does, so a node that clears a warning by posting an info message clears it everywhere (M514 - Utility Raster Mode finding, 2026-11-27).

**Out:**
- The general non-modal notification system (M590 - Non-Modal Notifications).
- Warning and error messages.

**Edge cases:**
- **A node that really needs the user's attention:** stays a warning, not quiet info; the audit says which.
- **A hidden node inside a group posting info:** the group's forwarded message is stored quietly too, never shown as a dialog.

## Phase 641.1: Move to quiet info

- [x] M641.P1.T1 — List every node that posts an info-type persistent message (f2c053c9f6, m641-quiet-info-messages)
  - files: read-only: `grep` for `setPersistentMessage` with the info message type across `Engine/`, `Gui/`; list to `build/m641/info-audit.md`
  - approach: per call site, note the node, the message, whether it runs on a render thread, and whether quiet info fits or it should be a warning.
  - verify: the list covers every call site with file:line and a verdict
  - size: S
- [x] M641.P1.T2 — Move USDToGeo, USDRender and every other listed node to the quiet info message (f2c053c9f6, m641-quiet-info-messages)
  - files: `Engine/Nodes/Geo/USDToGeo.cpp` (~:426), `Engine/Nodes/Scene/USDRender.cpp` (~:1438), and each call site in T1's list; the nodes' tests
  - approach: replace the info-type persistent message with `setQuietInfoMessage` (and its clear) per T1's verdicts. Add a test that USDToGeo's info lands on the node without a dialog, mirroring M418's VDBFromPolygons test.
  - verify: the new test passes; the nodes' existing tests pass; under Xvfb, cooking USDToGeo on the main thread opens no dialog
  - size: M

- [x] M641.P1.T3 — Store info messages quietly in Node::postPersistentMessage (f2c053c9f6, m641-quiet-info-messages)
  - files: `Engine/Node.cpp` (`postPersistentMessage` ~7307, `setQuietInfoMessage` ~7248), `Tests/` test of the node message state
  - approach: in the GUI branch, replace the `eMessageTypeInfo` hand-off to `message()` with the same path as `setQuietInfoMessage`: `storePersistentMessage(eMessageTypeInfo, ...)`, then emit `persistentMessageChanged()` when it changed. Keep the group forwarding and the destroyed-node and silent-creation early returns. Every caller that posts info then stores it, and a later info replaces an earlier warning.
  - verify: a gtest posts a warning and then an info message on a node and expects the info stored (`hasPersistentMessage`, type info) with the warning gone. Batch mode behaves as before. The nodes' existing message tests pass.
  - size: M

- [x] M641.P1.T4 — GUI check: a clean render after a warning clears the warning (abe01714ac, m641-quiet-info-messages)
  - files: `Tests/gui/m641_quiet_info_messages.py` (new)
  - approach: under Xvfb, pick a node from T1's list that posts a warning and later an info message (for example USDToGeo with an unreadable and then a readable input). Make it warn, check the node shows the warning, fix the input so it renders cleanly, and check the warning is cleared with no modal dialog open.
  - verify: the script passes under Xvfb on the milestone build.
  - size: M

**Verification gate:** full build and ctest green; GUI script `Tests/gui/m641_quiet_info_messages.py` passes under Xvfb; no informational dialog appears during a GUI check that cooks USDToGeo and USDRender.

## Decisions
- 2026-12-24 — Review round 1 (PR #790): moving the 16 info sites to `setQuietInfoMessage` dropped the destroyed/silent-node guards, group forwarding and the OFX null/identity guards. Reverted them to `setPersistentMessage(eMessageTypeInfo)`; `postPersistentMessage` stores info quietly and `setQuietInfoMessage` now forwards to it — one guarded path (460bf9cd70). The site list in build/m641/info-audit.md still names the sites, but they are no longer edited. The GUI branch is unreachable from gtests (always background), so the GUI script carries the regression check.
- 2026-12-24 — `Node::getPersistentMessage` appends to its out-param (upstream contract); every product caller passes a fresh string, so it stays as is. The gtest that reused one string was fixed instead (b014793f0d).

- 2026-12-24 — Audit (PM, from implementer): 16 direct info sites moved to the quiet info message; 8 runtime-typed sites (loops, solvers, Raw, Cryptomatte, Precomp, GeoKernelGraph inner) are covered by T3's postPersistentMessage change. USDRender already used setQuietInfoMessage. ParticleSolverEnd.cpp:1585 posts a body error as info, a candidate to raise to a warning later.
