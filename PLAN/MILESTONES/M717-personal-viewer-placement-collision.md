# M717 - Personal Viewer Placement Collision

Deferred from the M561 - Live Session Personal Viewers review (PR #439, round 1): `Engine/LiveSession/SessionPersonalViewer.cpp:170` computes personal-viewer placement independently from each client's snapshot. Two clients joining before either creation reaches the other both place their viewers beside the same right-most viewer, and the host accepts both recorded positions, leaving overlapping personal viewers. M561 is in F5 - Live Sessions V1, so this waits for F5's landing.

## Scope

**In:**
- No two personal viewers end up at the same position after near-simultaneous joins.

**Out:**
- The host creating clients' viewers, which contradicts the M561 decision that clients find or create their own.

## Phase 717.1: Host-side placement fix

- [ ] M717.P1.T1 — Have the host rewrite accepted personal-viewer CreateNode positions that collide
  - files: Engine/LiveSession/SessionPersonalViewer.cpp and the host-side CreateNode acceptance path (grep for where the host records accepted positions), Tests/LiveSession
  - approach: When the host accepts a CreateNode for a personal viewer, place it beside the right-most viewer in the host graph at that moment, so a second arrival lands beside the first rather than on it. Clients keep creating their own viewers.
  - verify: gtest: two clients create personal viewers against one stale snapshot; the host graph ends with distinct, non-overlapping positions.
  - size: L

**Verification gate:** the new live-session gtest passes and the existing personal-viewer tests pass; PR CI green.
