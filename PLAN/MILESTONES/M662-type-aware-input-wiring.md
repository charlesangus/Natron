# M662 - Type-Aware Input Wiring

When a node is created with another node selected, it wires the selected node into its preferred input,
whatever that input's type (user, 2026-11-29). So creating a USDProject3D with an image selected connects
the image to Camera. This milestone makes the choice type-aware: pick the first input whose data kind
accepts the selected node's output. It also makes Image the main input of USDProject3D, and renames
GeoCopyToPoints' inputs to **Prototype** and **Points**.

Code (origin/main, 2026-11-29):
- `Node::getPreferredInputInternal` (`Engine/NodeInputs.cpp` ~1770-1888) picks by label "Source", then
  A/B, then the first non-optional empty input, then optional non-mask, then mask. It never compares data
  kinds.
- Its callers are `NodeGraph::moveNodesForIdealPosition` (`Gui/NodeGraph05.cpp` ~209, 232, 280, 336) and
  `NodeCollection::autoConnectNodes` (`Engine/NodeGroup.cpp` ~973, 1000).
- Kinds come from `EffectInstance::getInputDataKind(int)` / `getOutputDataKind()` and
  `inputAcceptsDataKindViaAdapter` (`Engine/EffectInstance.h` ~707-716).
- `USDProject3D.h` ~108-111 declares input 0 as Image (Aux, optional) and input 1 as Camera (Scene,
  required).
- `GeoCopyToPoints.h` ~109-112 declares input 0 as Source and input 1 as Target, both geometry and
  required. No test uses those labels, and the error text at `GeoCopyToPoints.cpp` ~943 names them.

## Scope

**In:**
- Preferred input with a kind: given the upstream node's output kind, the existing order is kept but
  restricted to inputs that accept that kind, directly or via an adapter. Direct matches are preferred
  over adapter matches. If nothing accepts it, the current untyped choice is used.
- Both auto-connect directions use it: the new node fed by the selected node, and the new node inserted
  above a selected node's input.
- USDProject3D: Image becomes the main input (role Source, still optional). With nothing selected, or with
  a scene selected, Camera still gets the scene by type.
- GeoCopyToPoints: input 0 is labelled "Prototype" (the geometry copied) and input 1 "Points". The error
  text, the docs and the tooltips are updated to match. The order follows Houdini.

**Out:**
- Shift-drop pipe creation: M657 - Node Graph Creation Flow. It calls the same preferred-input function,
  so it gains typing for free.
- An audit of every multi-kind node's input order. Only the two nodes named here change, and the PR body
  lists other nodes whose choice changes under the new rule.
- Old projects with the old GeoCopyToPoints labels: no migration (no backward compat).

**Edge cases:**
- A polymorphic output (`eDataKindPolymorphic`) matches every input, so the result is today's order.
- Several selected nodes: each is wired by kind in turn, and an input taken by one is never reused by the
  next.

## Phase 662.1: Rule

- [x] M662.P1.T1 — Kind-aware preferred input
  - files: `Engine/Node.h`, `Engine/NodeInputs.cpp`, `Tests/NodeAutoConnect_Test.cpp` (new, or extend the
    existing auto-connect test; grep `getPreferredInputForConnection` under `Tests/`)
  - approach: add an overload `getPreferredInputForConnection(std::optional<DataKindEnum> upstreamKind)`
    (and the internal function). It runs the existing passes twice: first over inputs where
    `getInputDataKind(i)` equals the kind (or is polymorphic), then over inputs that accept it via an
    adapter. It falls back to the untyped pass. The no-argument overload keeps today's behaviour.
  - verify: gtests with native nodes: USDProject3D given an image picks input 0 and given a scene picks
    input 1. A Merge given an image is unchanged. An untyped call matches today's result for Blur, Merge
    and USDProject3D.
  - size: M

- [x] M662.P1.T2 — Auto-connect passes the kind
  - files: `Gui/NodeGraph05.cpp`, `Engine/NodeGroup.cpp`
  - approach: at each `getPreferredInputForConnection()` call site, pass the connecting upstream node's
    `getOutputDataKind()`. For the insert-above case, pass the kind of the input's current source.
  - verify: a GUI script, `Tests/gui/auto_connect_by_kind.py`, run under Xvfb: select a Read, create a
    USDProject3D through the Tab menu, and check the Read is on Image. Select a USDCamera, create
    USDProject3D, and check it is on Camera.
  - size: M

## Phase 662.2: Node inputs

- [x] M662.P2.T1 — USDProject3D image as the main input
  - files: `Engine/Nodes/Scene/USDProject3D.h`, `Tests/Scene/USDProject3D_Test.cpp`
  - approach: change the Image `InputSpec` role from Aux to Source and keep it optional. Check everything
    that keyed off its Aux role (the graph's input arrow placement, `isInputMask`/aux logic) still behaves
    as intended for a Source-role optional input.
  - verify: `USDProject3D_Test` passes, and a gtest checks the untyped `getPreferredInput()` is now 0.
  - size: M

- [x] M662.P2.T2 — Rename GeoCopyToPoints inputs
  - files: `Engine/Nodes/Geometry/GeoCopyToPoints.h`, `Engine/Nodes/Geometry/GeoCopyToPoints.cpp`, the
    node's doc/description string, any in-tree docs (`Documentation/` grep "CopyToPoints")
  - approach: change labels to "Prototype" (0) and "Points" (1), keeping the order. Update the error text
    to "needs geometry on both its Prototype and Points inputs" and the node description.
  - verify: `GeoCopyToPoints_Test` and `Tests/gui/m376_geo_playback.py` pass, and the input labels read
    back as Prototype and Points through Python `getInputLabel`.
  - size: M

**Verification gate:** the build passes. ctest NodeAutoConnect, USDProject3D and GeoCopyToPoints pass.
`auto_connect_by_kind.py` and the existing node-graph GUI scripts pass under Xvfb.

## Decisions
- 2026-12-06 — P2.T1: the preferred-input rule never read InputSpec roles, so an input with role Source now counts like an input labelled "Source". USDProject3D Image becomes role Source and its untyped choice becomes 0.
- 2026-12-06 — GeoCopyToPoints knob labels (Source Group, Target Group, …) stay: they match their script names, and only the input labels change.
- 2026-12-06 — Code through a1cb6dee5e on milestone/m662-type-aware-input-wiring. Gate2 run 47708604355: everything green except NodeIconCentring on USDShaderTweak.png, merged from main, which is recentred in a1cb6dee5e; that check was re-run locally rather than re-gating for one icon. A disabled USDProject3D forwards Camera through the new opt-in NodeSpec::disabledInput. PR #602, reviewed by Claude because Codex quota is spent.
- 2026-12-07 — Review round 1 (Claude): 8 fixed (effective kinds through Dot/Group, disabledInput on every pass-through path, kind-aware multi-select planner, docs), 1 declined (Shift-drop passing the kind is in scope). Gate3 run 47721841362 green: ctest 1319/1319, GUI 5/5. Merged into F44 - UI Polish Batch III as 9ca7c4ef9f (PR #602).
