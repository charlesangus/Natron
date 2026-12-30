## Pending
### 2026-12-29 — follow-up: superseded cooks erase a standing failure
- type: change-request
- refs: none (new milestone; found in M1160 - Curve Cook Test Flakes)
- Found in M1160 - Curve Cook Test Flakes. When a curve node's cook is cancelled because its own expression flipped validity, `runJob` replaces the key's recorded failure with the cancel, so that key may never reach a standing failure and the node can keep retrying across flips. Possible change: keep the running cook when the current key's failure already stands, instead of cancelling it. This changes how superseded cooks are handled in `CurveNetCookScheduler.cpp`; worth a small milestone in F32 - Curve Networks or after it ships.

### 2026-12-30 — main: network nodes refuse kernel graph builders
- type: change-request
- refs: none
- `NetworkNode::refusesInputNode()` (`Engine/Nodes/Network/NetworkNode.cpp` ~1337, from F35 - Pyro, 895548222d) refuses, on a network-kind input, any network-kind upstream that is not a `NetworkNode`. Builders that expose network ports (`KernelGroup`, the geometry kernel graph) are `NodeGroup`s, so on main a geometry kernel graph likely can't feed a geometry network node. Found in F32 - Curve Networks, where it broke a Curve Kernel Graph feeding the Curve Viewer; F32 fixes it by accepting any `NetworkPorts` upstream, which reaches main when F32 ships. If main needs it sooner, cherry-pick that change with a geometry gtest.
