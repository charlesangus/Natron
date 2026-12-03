# M731 - Bezier Curve Tool

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Restore the Bezier mode hidden by M730 - Hide Bezier Mode and make Bezier curves usable: draw the control hull and handles, and add an interactive viewer tool to create and edit curves. Starts after F21 - Geometry Operators and F40 - 3D Viewer Tools are on main (it builds on F40's viewer tool bar and tool registration).

Scoping (consultant, 2026-12-03):
- Hull/handles: M420 promised hull guides but none were built. `Gui/GeoDisplay.cpp` `collectGuides` (~167–175) only draws point markers; add hull segments (anchor↔handle lines) for Bezier prims, drawn as guides.
- Tool: states create / edit / close / finish. Click adds an anchor; click-drag pulls a smooth tangent with mirrored handles; drag anchors/handles to edit (Alt breaks symmetry, Ctrl cusp), click a segment to insert, Delete removes; clicking the first anchor closes; Enter/Escape finish. Points land on a construction plane (view-facing default; ground / axis planes; depth from last point); no snap to geometry (M606 out of scope). Draw hull/handles/preview in the viewer GL overlay (like `drawTransformHandles`), write GeoCurve's Coordinates string with one undo step per gesture via `applySceneStringEdit` (`Gui/SceneTransformTarget.h`). Cubic only. Expose plane intersection from `Gui/SceneGizmo.cpp`. A testable curve-edit model class (parse/edit/serialise Coordinates, auto-smooth, insert/delete/close) with gtests; an Xvfb GUI script with screenshots for UAT.
- Risks: `SceneViewport.cpp` conflicts with F40; mirrored handles at the wrap point of closed curves; re-cooking upstream on every drag (preview in the overlay, write at release).

Restore list from M730: GeoCurve's "bezier" Type entry, un-hide Order, widen the type range check in `renderGeometry`; GeoConvert's `polylineToBezier` menu entry and direction-range check; the Bezier sections of `GeoCurve.md` / `GeoConvert.md`; the UAT section on Bezier hulls.
