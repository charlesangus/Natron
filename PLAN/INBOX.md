## Pending
### 2026-12-29 — follow-up: superseded cooks erase a standing failure
- type: change-request
- refs: M1160
- Found in M1160 - Curve Cook Test Flakes. When a curve node's cook is cancelled because its own expression flipped validity, `runJob` replaces the key's recorded failure with the cancel, so that key may never reach a standing failure and the node can keep retrying across flips. Possible change: keep the running cook when the current key's failure already stands, instead of cancelling it. This changes how superseded cooks are handled in `CurveNetCookScheduler.cpp`; worth a small milestone in F32 - Curve Networks or after it ships.
