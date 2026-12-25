# M1068 - Pyro Cache Toolset Inside Groups

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Follow-up from M895 - Pyro Toolsets' review (PR #826, finding 4, deferred), filed 2026-12-25 by natron-executor-8.

`add_cache` in `Gui/Resources/PyPlugs/pyroToolsets.py` collects readers from `app.getChildren()`, the project root only. When the selected PyroSolver sits inside a Group, its downstream readers are missed and the cache may be created in a different collection from the solver. Python cannot ask which group a node belongs to, so this needs a binding (e.g. a node's parent collection) and the toolset switched to it.

Acceptance sketch:
- Running the Cache toolset on a PyroSolver inside a Group finds that group's readers and creates the cache nodes in the same group.
- The GUI test covers the in-group case.
