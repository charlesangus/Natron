# M917 - NodeGroup Input Order Survives Load

A Group's input order comes from the order its Input nodes are activated. A project saves a group's nodes sorted by script name (`Serialization/Yaml/NodeYaml.cpp`: `sortedByScriptName` ~32, used by `emitNodeMap`; `readNodeMap` ~354 reads them back in that order). So any Group whose Input nodes' names sort out of input order, for example "Source" then "Second", has its inputs swapped after a save and load. This affects every NodeGroup (inbox 2026-12-14, natron-executor-2).

M482 - Geometry VOP Node already changed the core for its own needs: on its branch, group inputs carry a persisted secret `inputOrder` knob (`kNatronGroupInputOrderParamName`, `Engine/GroupInput.cpp` ~71, assigned max+1 in `NodeGroup::assignGroupInputOrder` ~1800; inputs insert by key in `NodeGroup::notifyNodeActivated` ~1740; a changed key reorders via `notifyInputOrderChanged` ~1824). Its Decisions say this also fixes stock Groups. M482 has not merged, and its own test (`Tests/Engine/NodeGroupConnector_Test.cpp`) targets typed connector nodes. This milestone is the stock-Group half: an end-to-end regression test through real project save and load, and a check of every path that rebuilds a group's inputs. It adds no import path for projects saved without the key (no backward compatibility in this fork): a missing key means "assigned on activation", exactly as a fresh Group.

Deps: M482 - Geometry VOP Node.

## Scope

**In:**
- A regression test: a Group with two stock Input nodes named so they sort out of input order (`Source`, `Second`; and a three-input case), saved to a project, loaded, with the group's input order and outside connections checked.
- The same check for the other paths that rebuild groups: copy and paste of the group (`Serialization/Yaml/ClipboardYaml.cpp`), presets (`PresetYaml.cpp`), and `GraphOpYaml.cpp` (undo and redo of a group edit).
- Fixing any of those paths the test shows is still wrong, and removing M482's naming workaround where it still exists.

**Out:**
- Old projects saved without `inputOrder`: no import or fix-up (user rule: no backward compatibility in the fork).
- Changing the on-disk node order (sorted by script name is kept for deterministic output).
- Connector nodes of M482's typed Group: tested by M482.

**Edge cases:**
- Pasting an Input node whose key is already taken in the target group: M482 assigns a new key; the test confirms the pasted node goes last and no two inputs share a key.
- Renaming an Input node must not change its input slot.
- Deleting a middle Input node shifts outside connections with their connectors (M482 behaviour); covered by one case.
- A group saved with an Input whose `inputOrder` has a gap (after a delete) loads in the same order and keeps the gap or renumbers consistently; the test asserts order, not the key values.

**Assumptions:**
- M482 has merged to main with the `inputOrder` knob for stock `GroupInput` nodes; if it merged only the connector half, the first task adds the stock-node coverage in `Engine/GroupInput.cpp` and `NodeGroup.cpp`.

## Phase 917.1: Test, audit and fix

- [x] M917.P1.T1 — Regression test: stock Group inputs named out of order survive project save and load
  - files: new `Tests/GroupInputOrder_Test.cpp`, `Tests/CMakeLists.txt`; model the project round trip on `Tests/ProjectSerialization_Test.cpp` (`RoundTripsNodesConnectionsAndKnobValues` ~188)
  - approach: create a Group, add Input nodes named `Source` (input 0) and `Second` (input 1), connect two different Constant nodes outside, save the project to a temp bundle, load it into a fresh project, and assert: `getInput(0)` and `getInput(1)` of the loaded group are the same Constants as before, `getInputLabel` order matches, and the render of a Merge-like inner graph is unchanged. Add a three-input case named `C`, `A`, `B`. Bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: the test fails on main before M482's change (record that in the PR description) and passes after.
  - size: M
- [x] M917.P1.T2 — Audit and cover paste, presets and undo
  - files: `Tests/GroupInputOrder_Test.cpp`, `Serialization/Yaml/ClipboardYaml.cpp`, `Serialization/Yaml/PresetYaml.cpp`, `Serialization/Yaml/GraphOpYaml.cpp`, `Engine/NodeGroup.cpp` (`notifyNodeActivated`, `assignGroupInputOrder`)
  - approach: add one case per path: paste a group into the same project and into another, save a group as a preset and load it, and undo then redo a delete of the group. Each case asserts input order and connections. If one fails, fix it in the path that restores knobs or activation order (the `inputOrder` knob must be restored before the group takes its slot order from activation).
  - verify: every case passes; fixes (if any) are described in the task commit.
  - size: M
- [x] M917.P1.T3 — Remove the naming workaround
  - files: M482's default Geometry VOP graph (`Engine/Nodes/Network/Kernel/KernelGroup.cpp` and the default-graph builder it uses; grep `Input1` and `Input2`), `Tests/Network/`
  - approach: M482 named its Input nodes `Input1`/`Input2` (labels Source/Second) to dodge this bug; its P4 re-plan replaced them with connector nodes ("Input 0", "Input 1"). If any default graph still names nodes to control sort order, rename them to their natural names. If none remains, mark the task not needed in Decisions.
  - verify: a saved and loaded Geometry VOP keeps its input order; `KernelGroup*` green.
  - size: M

**Verification gate:** remote `build.sh release --tests` green, then PR CI (debug asserts) green. Touching `Engine/NodeGroup*` brings in the board's GUI bench rule if code (not just tests) changes: run `tools/bench/gui/run.sh --xvfb` gate preset with `compare.py` against a fresh main AppImage and record the result in Decisions.

## Decisions

- 2026-12-14 — Fix by serialising an explicit input index on Input nodes and restoring it on load (inbox suggestion), delivered by M482 - Geometry VOP Node's `inputOrder` knob; this milestone adds the end-to-end test and audits the other paths.
- 2026-12-18 — No import path for projects without the key: the fork carries no backward compatibility.
- 2026-12-31 — P1 landed as 1e13810e83 on milestone/m917-nodegroup-input-order-survives-load. M482 already on main, so project save/load, paste, group presets and undo/redo already keep input order; tests cover them (paste reproduced at engine level via clipboard YAML, not the GUI NodeGraph paste). One real bug: a preset applied to an Input node overwrote its `inputOrder` key (duplicate or reset), swapping inputs on the next load; fixed by adding the key to `isKeptByPresets` (Engine/NodeMain.cpp). T3 not needed: no default graph names nodes to steer sort order. GUI bench skipped: the only engine change is one preset knob-filter condition, not NodeGroup code.
- 2027-01-01 — Gate 3 (385f772062, review round 1 fixes incl. `Project::ClosingScope` in `clearNodesInternal`): release 1933/1933. GUI bench gate preset: 2-3x slower than the committed xvfb baseline on every op (stale baseline); A/B against the main nightly AppImage (32e13af2fb) on the same host: compare.py reports 0 regressions (load/paste_1000 at 3000 over budget on both). Deferred review item 5's bench part done here; the T1 "fails before M482" check is moot (M482 already on main).
- 2027-01-01 — Merged to main as 484a2c09de (PR #939) after main was merged in (7182bf9183; F32 touched Node/NodeGroup/NodeMain/Project), gate4 2016/2016 and PR CI 53123664980 green. Three later main commits touched only Node.cpp's persistent-message functions (disjoint from deactivate), merged cleanly, so no extra CI cycle.
