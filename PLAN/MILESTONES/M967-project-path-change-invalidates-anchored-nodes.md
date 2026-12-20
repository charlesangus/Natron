# M967 - Project Path Change Invalidates Anchored Nodes

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised by natron-executor-1, 2026-12-19 (refs M569 - USDInline Node). Nodes that anchor relative paths to the project directory (USDInline's text, and every `SceneNodeAuthoring::getAnchoredFilePath` caller) are not invalidated when the project path changes, on Save As or on the first save of an unsaved project. The viewer keeps resolving against the old directory until something else changes.

Acceptance sketch:
- An engine-wide project-path-changed notification invalidates the nodes whose cache key includes the anchor directory.
- A test: a Save As to another directory re-resolves a relative sublayer.
