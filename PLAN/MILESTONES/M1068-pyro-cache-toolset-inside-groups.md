# M1068 - Pyro Cache Toolset Inside Groups

Follow-up from M895 - Pyro Toolsets' review (PR #826, finding 4, deferred), filed 2026-12-25 by natron-executor-8.

`add_cache` in `Gui/Resources/PyPlugs/pyroToolsets.py` collects readers from `app.getChildren()`, the project root only. When the selected PyroSolver sits inside a Group, its downstream readers are missed and the cache may be created in a different collection from the solver. Python cannot ask which group a node belongs to, so this needs a binding (e.g. a node's parent collection) and the toolset switched to it.

Acceptance sketch:
- Running the Cache toolset on a PyroSolver inside a Group finds that group's readers and creates the cache nodes in the same group.
- The GUI test covers the in-group case.

## Scope

**In:**
- A Python binding returning a node's containing collection (the Group node, or the app at the project root), e.g. `Effect.getContainerGroup()`.
- `add_cache` in `Gui/Resources/PyPlugs/pyroToolsets.py` searches the selected solver's own collection for its downstream readers and creates the cache nodes in that collection.
- A GUI test case with a PyroSolver network inside a Group.

**Out:**
- Collision and the plume toolsets inside groups beyond what the shared helper change gives for free.

**Edge cases:**
- Solver at the project root: behaviour unchanged.
- Solver inside nested groups: only the solver's own collection is searched.
- Undo: the cache build stays one named undo step.

## Phase 1.1: Group-aware Cache toolset

- [x] M1068.P1.T1 — Python binding for a node's containing group
  - size: M
  - files: Engine/PyNode.{h,cpp}, the Shiboken typesystem/wrapper sources for Effect (find where Effect methods are bound), Tests (a Python-binding test if one exists for Effect methods)
  - approach: add `Effect::getContainerGroup()` returning the containing Group as an Effect, or None at the project root, following how existing Effect methods returning Effect/Group are bound and owned (mind Shiboken ownership, see existing patterns).
  - verify: remote build compiles the bindings; a test (gtest or GUI script) shows a node inside a Group returns that Group and a root node returns None.
- [x] M1068.P1.T2 — Cache toolset uses the solver's own collection
  - size: M
  - files: Gui/Resources/PyPlugs/pyroToolsets.py, Tests/gui/m895_pyro_toolsets.py
  - approach: in `add_cache`, get the solver's container; list readers from that container's children (Group.getChildren / app.getChildren at root) and create the cache nodes in that collection (match how the toolset creates nodes; pass the group to createNode). Add a GUI test case building a solver network inside a Group and running Cache.
  - verify: `tools/ci/remote/build.sh fast --tests --gui "Tests/gui/m895_pyro_toolsets.py"` green, including the in-group Cache case.

**Verification gate:** remote fast gate with `--tests --gui "Tests/gui/m895_pyro_toolsets.py Tests/gui/m881_pyro_toolbar.py"` green; PR CI green.

- 2026-12-25: review r1 (1 medium, 2 low) all fixed: group-qualified cache file names, Collision builds in the solver's group. Gate 2 green; PR #832 PR CI green; merged into feature/f35-pyro as 241c6f595e.
