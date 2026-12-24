# M874 - GeoAttribDelete Node

There is no node to delete geometry attributes (user, 2026-12-09); today only `GeoAttribPromote`'s `deleteOriginal` and Python can remove one. Add `GeoAttribDelete`, a native geometry node that removes point, vertex, primitive and detail attributes by name pattern, with every control of the reference Attribute Delete operator.

## Scope

**In:**
- `GeoAttribDelete` in `Geometry/Modify`, with: `pointAttributes`, `vertexAttributes`, `primitiveAttributes`, `detailAttributes` (pattern strings, empty by default), `deleteNonSelected` (bool, default off: keep only the matching attributes and delete the rest), and a second input with `prependReference` (bool, default off: when on, the reference input's attribute names of each class are added to that class's pattern before the typed ones). Labels follow the script names (`Point Attributes`, `Delete Non Selected`, `Prepend Reference`, ...).
- Docs, icon, registration, tests.

**Out:**
- Deleting groups: a separate concern from attributes; M875 - Groups As Attributes makes groups visible as attributes but keeps their own storage.
- The reference operator's "update local variables" control: the app has no local variables, so it has no counterpart (recorded in Decisions).

**Edge cases:**
- `P` is never deleted, even when a pattern or `deleteNonSelected` would remove it; the node posts an info message once when a pattern named it explicitly.
- Patterns use `geoNameMatchesPattern` (wildcards, `^` exclusion), the same matcher as `GeoToUSD`'s subset patterns.
- No input: the node outputs nothing, as the other `GeoAttrib*` nodes do.
- A pattern that matches nothing is not an error.

## Phase 874.1: The node

- [x] M874.P1.T1 — Add `GeoAttribDelete` with every control (5d653fdc29; gate 51500717240)
  - files: new `Engine/Nodes/Geometry/GeoAttribDelete.h`, `.cpp`, `.reg.inc`, `docs/GeoAttribDelete.md`; `Engine/CMakeLists.txt` (docs list ~248-249); models: `Engine/Nodes/Geometry/GeoAttribCreate.h`/`.cpp` (`kNodeSpec` ~155-169, `.grouping = PLUGIN_GROUP_GEOMETRY_MODIFY`), `GeoAttribPromote.cpp` (`deleteOriginal` ~426-433), `Engine/Nodes/Geometry/GeoAttribOpsCommon.h`; API `GeoDetailBuilder::removeAttribute(GeoAttribClassEnum, std::string_view)` (`Engine/GeoDetail.h:388`), `geoNameMatchesPattern` (`Engine/Geo/GeoOpUtils.h`)
  - approach: mirror `GeoAttribCreate`'s structure, knob style and hashing. Per class, list the input's attribute names, build the pattern (reference names first when `prependReference` is on), select the matches, and remove the matches (or, with `deleteNonSelected`, the non-matches) through `removeAttribute`, never `P`. The second input is optional and only read when `prependReference` is on. The doc page describes every control in the house doc style, with no mention of other applications.
  - verify: the node builds, appears under Geometry > Modify and its doc page renders in the help viewer (`Tests/` doc registration test, found with `git grep -l 'docs/GeoAttribCreate.md' Tests/`, passes).
  - size: M

- [x] M874.P1.T2 — Icon for `GeoAttribDelete` (5d653fdc29; menu + panel screenshots approved by the user)
  - files: new `tools/icons/src/GeoAttribDelete.svg` (model `tools/icons/src/GeoAttribCreate.svg`), `tools/icons/render_node_icons.py`, `tools/icons/recentre_icons.py`, new `Gui/Resources/Images/NativeNodes/GeoAttribDelete.png`, the qrc that lists `GeoAttribCreate.png`
  - approach: draw the icon in the `GeoAttribCreate.svg` style with a minus or strike mark in place of its create mark, then render and centre it with the two scripts exactly as the other geometry icons were produced, and list the PNG beside `GeoAttribCreate.png`.
  - verify: the PNG renders at the node-icon size with the scripts and shows in the node menu (Xvfb screenshot of the Geometry > Modify menu shared with the user).
  - size: M

## Phase 874.2: Tests

- [x] M874.P2.T1 — Test every control of `GeoAttribDelete` (5d653fdc29, 489a619cce; gate 51500717240 23/23)
  - files: new `Tests/GeoAttribDelete_Test.cpp` (model `Tests/GeoAttribCreate_Test.cpp`), `Tests/CMakeLists.txt`
  - approach: build a detail with point `P`, `Cd`, `N`, `id`, vertex `uv`, primitive `name`, `material`, detail `frame`; check per class that a plain name, a wildcard and a `^` exclusion delete exactly the matching attributes; that `deleteNonSelected` keeps only the matches; that `P` survives `*` and `deleteNonSelected` with an empty pattern; that `prependReference` with a reference input carrying `Cd` and `rest` deletes `Cd` (and ignores `rest`, absent from the main input); that the element counts and the remaining attributes' values are unchanged; and that the render hash changes when any control changes. Mind the bundled gtest (no `GTEST_SKIP`, `INSTANTIATE_TEST_CASE_P` only).
  - verify: `GeoAttribDelete*` green on release and debug.
  - size: M

**Verification gate:** `GeoAttribDelete*` and `GeoAttrib*` green on both presets; the menu screenshot approved by the user; PR CI green.

## Decisions
- 2026-12-24 (user): the Geometry > Modify menu and GeoAttribDelete panel screenshots are approved.
