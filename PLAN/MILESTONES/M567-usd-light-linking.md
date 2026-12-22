# M567 - USD Light Linking

Author UsdLux light and shadow links from prim patterns, make Cycles honour them, and record which bundled delegates show them. Light and shadow linking are the `lightLink` and `shadowLink` collections of `UsdLuxLightAPI`. Phase 1 probes Storm, Cycles, MoonRay and the Utility renderer (F7; M281 - Utility Materials And Lights implemented link collections there) on one scene. Phase 2 patches the Cycles delegate fork to honour links. Phase 3 builds a `USDLightLink` node on the Solaris Light Linker's rule structure, on a plain knob panel: several rule rows and several collection rows, authored through `SceneNodeAuthoring::authorCollection()` and the collection references in prim patterns from M566 - USDCollection Node, with the prim-pattern knobs of M562 - USDEditPrim Relationship Knobs. The drag-and-drop three-column panel is M588's. Node docs state which delegates show links, from the probe table.

What the sources say, to be proven by the probe: hdMoonray reads `lightLink` and `shadowLink` on every light (`build/forks/hdMoonray/lib/hydramoonray/Light.cc` ~lines 399-430, as categories); the Cycles Hydra delegate (`.local/forks/cycles/src/hydra/`) reads none, although Cycles `Object` has `receiver_light_set`, `light_set_membership`, `blocker_shadow_set` and `shadow_set_membership` sockets (`src/scene/object.h`); Storm is unknown.

## Scope

**Solaris Light Linker controls, each In or Out:**
- Custom Qt rule-card interface (tree of lights, tree of prims, drag and drop, Alt-drag shadow rule, read-only rows for existing links, "Filter based on selection", card delete and enable checkbox): Out. M588 owns the three-column drag-and-drop panel. This node is a plain knob panel.
- Number of Collections and per-collection Prim, Name, Includes, Excludes: In, as collection rows (`collectionCount`; `collectionPrim<i>`, `collectionName<i>`, `collectionIncludes<i>`, `collectionExcludes<i>`), authored with `authorCollection()` as M566 does. The Create-a-Collection buttons are Out (UI).
- Number of Links: In, as rule rows (`ruleCount`).
- Rule Enabled: In (`enable<i>`).
- Rule Prim, the source light or a collection of lights: In as `Light` (`light<i>`), a prim pattern; a light collection is named by a collection reference (M566).
- Rule Includes and Rule Excludes: In (`includes<i>`, `excludes<i>`), prim patterns.
- Rule Type, Light Link or Shadow Link: In (`type<i>`).
- Rule Reversed: In as `Prim-Centric` (`reversed<i>`): the row's Light pattern is read as the prims, Includes and Excludes as the light patterns, and the node synthesizes light-centric links from it, since USD has no prim-centric link.
- The note that shadow linking works on Karma CPU only: replaced by the probe table in the docs.

**In:**
- Phase 1 probe: a test scene and a probe test over Storm, Cycles, MoonRay and Utility, recorded as a table in Decisions and in the node docs.
- Phase 2: the Cycles Hydra delegate fork reads `lightLink` and `shadowLink` and maps them onto Cycles light sets; the image pin bump in `tools/ci/local/Dockerfile` (user, 2026-11-24: patch Cycles here, not as a follow-up).
- `USDLightLink` with the row lists above. Rows come from `NativeKnobRepeat`, which gains Add After and Remove here (M567.P3.T1), which M575 - USD Restructure And Graft later reuses for USDGraft.
- A node warning naming the delegates the probe found not to show links.
- Docs `Engine/Nodes/Scene/docs/USDLightLink.md`, toolbar entry in the USD Lights submenu (M520), icon, tests.

**Out:**
- The drag-and-drop panel: M588.
- Storm support: only the result is recorded (user, 2026-11-24); Storm is not patched.
- Light filters, light groups and the Light Mixer: none.
- Material linking: none.
- Authoring links for a light in an unloaded payload: not seen, no payload is loaded.

**Edge cases:**
- `Light` matches no light: the row warns "no lights matched"; matched prims that are not lights are skipped with a warning naming the first.
- Empty `Includes` with a set `Excludes`: the light keeps its default root include and gains the excludes ("everything except").
- Non-empty `Includes`: `includeRoot` is turned off on that collection so only the includes are lit. This replaces the light's existing includes; the node edits, it does not append.
- Prim-centric row: it chooses which lights reach the prims and leaves every other prim's lighting alone. With `Includes` set, each matched light keeps its links but reaches the prims (removed from its excludes, added to its includes if its root include is off), and every other light on the stage gains them as excludes. Lights matched by `Excludes` gain them as excludes, which wins over `Includes`. Light-centric rows hitting one light merge in row order rather than replacing each other (a replace applies once per light and type, from its first row).
- Disabled row: contributes nothing. A collection row with a blank name or prim: contributes nothing, warns.
- A light with a link collection authored upstream: the node's first light-centric row for it replaces it; a prim-centric row edits it.
- Cycles holds 63 link combinations per scene, plus the default one; past that an object is lit by every light, with one warning.
- Delegate that does not honour links: no render error; the node warns, the link is still authored (other tools read it).

**Assumptions:**
- Unconfirmed: Storm in the bundled USD honours `lightLink` through Hydra light categories. The probe settles it; the docs say whatever it finds.
- Unconfirmed: the Cycles delegate ignores links entirely (no reads in the fork's `src/hydra/`); the pinned commit may differ from the working copy, which the probe shows.

## Phase 567.1: Probe

- [x] M567.P1.T1 — Probe scene and per-delegate render test
  - files: `Tests/Scene/USDLightLinkDelegates_Test.cpp`, `Tests/SuiteProperties.cmake` (`Tests/Scene/*_Test.cpp` is globbed)
  - approach: follow `meanLevel()` in `Tests/Scene/LightLevelsTestUtils.h` (`HydraRender::render`, `stormOrSkip`, `moonRayOrSkip`, `cyclesSettings`). Two spheres over a ground plane; compare fixed pixel rects with and without links. Measure a light link, a shadow link and one linked native instance per delegate (Storm, Cycles, MoonRay, Utility); print the table and assert that the unlinked render is lit. Set the REQUIRE_GL, REQUIRE_CYCLES and REQUIRE_MOONRAY variables on the suite.
  - verify: the gate prints a light-link, shadow-link and instance verdict for all four delegates.
  - size: L

- [x] M567.P1.T2 — Delegate constants the probe asserts
  - files: `Engine/Nodes/Scene/RenderDelegates.{h,cpp}`, `Tests/Scene/USDLightLinkDelegates_Test.cpp`, `Tests/Scene/RenderDelegates_Test.cpp`
  - approach: add `honoursLightLinks(id)` and `honoursShadowLinks(id)`, resolving `sceneDefault` first (ids: `CyclesAovs.h`, `MoonRayAovs.h`, `RenderDelegates.h`); the probe asserts them against its measurement. The PM records the measured table under Decisions.
  - verify: constants equal the measurement; an unknown id returns false for both.
  - size: M

- [x] M567.P1.T3 — Register the light-linking scene index for Cycles and MoonRay
  - files: `Engine/Nodes/Scene/Utility/UtilityRendererPlugin.cpp` (called from `LiveTextureResolver.cpp`), `Tests/Scene/USDLightLinkDelegates_Test.cpp`
  - approach: `HdsiLightLinkingSceneIndex` is what turns link collections into Hydra categories, and only "Natron Utility" has it. Register it for "Cycles" and "Moonray" with the callback overload of `RegisterSceneIndexForRenderer`, phase 0, `InsertionOrderAtEnd`.
  - verify: the probe shows MoonRay honouring both links; existing goldens unchanged.
  - size: M

## Phase 567.2: Cycles fork

- [x] M567.P2.T1 — Map light and shadow links onto Cycles light sets
  - files: `src/hydra/{light,geometry,instancer,render_delegate,session}.{h,cpp}`, `geometry.inl` in `.local/forks/cycles-m567` (branch `natron/m567-light-linking`)
  - approach: read the link tokens from the light data source and `HdCategoriesSchema` from the prim, as this delegate syncs from data sources; add `DirtyCategories` to `GetInitialDirtyBitsMask`. Collect all lights and geometry first and assign indices once before the render, not in each parallel Sync. Separate light and shadow tables, ignoring tokens no light uses. Index 0 is reserved for objects in every link in use and is the overflow fallback, and every light mask has bit 0; every other combination, "no category" included, gets 1-63. A light with no link has every bit. Set indices per instance, since Cycles has one `Object` each: follow Natron's `UtilityInstancer::computeInstanceCategories` and add the prim's and instancer's own categories. Tag changed objects, and the light manager with `LIGHT_MODIFIED`. Past 63 combinations warn with the count.
  - verify: review against the index rule; the image build of M567.P2.T2 compiles it.
  - size: L

- [x] M567.P2.T2 — Bump the Cycles pin
  - files: `tools/ci/local/deps/pins-image.json`, `Engine/Nodes/Scene/Shaders/manifest/cycles.json`, `Engine/Nodes/Scene/RenderDelegates.cpp`
  - approach: push the fork branch; set the pin's `version`, `url`, `asset` and `sha256`; `mirror.py upload cycles`; set the manifest's `source.commit`; dispatch `dev-image.yml` before the gate. Set the Cycles constants to true. If F26 - MaterialX Rendering has landed a newer pin, rebase the fork branch on it first.
  - verify: the probe shows Cycles honouring light, shadow and instance links; Cycles goldens unchanged.
  - size: M

## Phase 567.3: The node

- [x] M567.P3.T1 — Add After and Remove for repeated knob rows
  - files: `Engine/Nodes/NativeKnobRepeat.{h,cpp}`, `Tests/NativeKnobRepeat_Test.cpp`
  - approach: `NativeKnobRepeat` already has the count, typed blocks, save/load and undo. Add optional Add After and Remove buttons per block that shift the values, animation and expressions of the blocks below and change the count, in one undoable edit. Blocks past the count are deleted, not hidden. A node that does not ask for the buttons is unchanged. M575 - USD Restructure And Graft reuses it.
  - verify: inserting and removing shift an animated key and an expression; undo and a save/load round trip restore the rows; `GeoAttribCreate` and `GeoFuse` unchanged.
  - size: L

- [x] M567.P3.T2 — Rule rows and light-centric authoring
  - files: `Engine/Nodes/Scene/USDLightLink.{h,cpp}`, `Engine/Nodes/Scene/USDLightLink.reg.inc`, `Engine/Nodes/Scene/SceneNodeAuthoring.{h,cpp}`, `Tests/Scene/USDLightLink_Test.cpp`
  - approach: rule rows on `NativeKnobRepeat` (`countMaximum` 1024): `ruleCount` and per row Enable, Light, Includes, Excludes, Type, Prim-Centric (String knobs set up as prim patterns through `configure`; labels equal the readable script names). `authorCollection()` replaces membership, so merge all rows per light and type in memory, then author each collection once on `GetLightLinkCollectionAPI()` or `GetShadowLinkCollectionAPI()`, with the include-root rules from Edge cases. Warnings per Edge cases plus the delegate warning from `RenderDelegates`.
  - verify: gtest on an in-memory stage — links on two lights from two rows, empty includes keeping the root, non-empty includes dropping it, shadow type writes `shadowLink`, a light named by a collection reference (M566), a disabled row, a non-light match warns, removing a row removes its effect.
  - size: L

- [x] M567.P3.T3 — Prim-centric rows
  - files: `Engine/Nodes/Scene/USDLightLink.{h,cpp}`, `Tests/Scene/USDLightLink_Test.cpp`
  - approach: resolve the row's Light pattern as the target prims and Includes and Excludes as light patterns, then apply the prim-centric edge case per light. These rows edit a light's current links, upstream ones included, and never replace them.
  - verify: gtest — three lights: Includes naming one leaves the prim lit by it alone and every other prim's lighting unchanged; Excludes removes only the named light; an included light whose link had dropped the root still reaches the prim; two rows on one light merge; a light-centric row in a second chained node replaces the first node's link.
  - size: M

- [x] M567.P3.T4 — Collection rows
  - files: `Engine/Nodes/Scene/USDLightLink.{h,cpp}`, `Tests/Scene/USDLightLink_Test.cpp`
  - approach: `collectionCount` rows of Prim, Name, Includes, Excludes authored with `authorCollection()` (replace semantics, namespaced names allowed), composed before the rules resolve, so a rule can name a collection from the same node (`%name` or `%/Prim:name`, `docs/USDCollection.md`).
  - verify: gtest — a collection row then a rule using it by `%name`; a blank name warns and authors nothing.
  - size: M

- [x] M567.P3.T5 — Docs, toolbar entry, icon
  - files: `Engine/Nodes/Scene/docs/USDLightLink.md`, `tools/icons/src/USDLightLink.svg`, `Gui/Resources/Images/NativeNodes/USDLightLink.png`
  - approach: docs in the style of the other scene nodes: every knob, rule types, prim-centric rows, row merging, include-root behaviour, the delegate table, and that MoonRay applies the first instance's links to every instance; no reference-app names. Grouping `PLUGIN_GROUP_USD_LIGHTS`.
  - verify: the node shows in the submenu; the docs name every knob and the table matches the constants.
  - size: M

- [x] M567.P3.T6 — Params-to-knob audit
  - files: this milestone file (a checked table)
  - approach: walk the control list in Scope against the built knobs; each In control has a knob and a doc line.
  - verify: the table in the PR body maps every control.
  - size: S

## Phase 567.4: End-to-end check

- [x] M567.P4.T1 — Render check and Xvfb GUI script
  - files: `Tests/gui/usd_lightlink.py`
  - approach: build two spheres, a light and USDLightLink in the Storm viewer and in Cycles, MoonRay or Utility; add a second rule row, remove a row, edit `Excludes`, and assert the stage and that a delegate that honours links re-renders differently; assert the warning text for a delegate the constants say does not. Screenshot the panel at 1920x1080 with five rows. Pass it with `--gui Tests/gui/usd_lightlink.py`.
  - verify: the script passes under Xvfb at 1920x1080; the user OKs the screenshots.
  - size: M

**Verification gate:** release gate green per `.local/build-mode` with the bumped Cycles pin; `USDLightLinkDelegates_Test` and `USDLightLink_Test` pass and Cycles shows both link types; existing Cycles goldens are unchanged; `Tests/gui/usd_lightlink.py` passes under Xvfb at 1920x1080; the probe table in Decisions matches the docs; the user OKs the screenshots.

## Decisions

- 2026-11-24 — **Milestone, probe first (user):** Phase 1 probes which bundled delegates (Storm, Cycles, MoonRay, utility renderer) honour UsdLux `lightLink` and `shadowLink`; the node docs state which delegates show it.
- 2026-11-24 — **Rule structure is Solaris' (user):** several rule rows per node (Enabled, Light or light collection, Includes, Excludes, Type Light or Shadow, Reversed as prim-centric, synthesized into light-centric links) plus collection rows, on a plain knob panel. The three-column drag-and-drop panel is out; M588 owns it.
- 2026-11-24 — **Patch Cycles here (user):** the Cycles fork gets light and shadow linking in this milestone; Storm's result is recorded only.
- 2026-11-24 — The reusable row-list helper `KnobRowList` is built here (M567.P3.T1) rather than in M575 - USD Restructure And Graft, because light linking ships first; M575 depends on this milestone and reuses it. RFVSwitch is not migrated onto it (planner). Deps are M562 and M566.
- 2026-12-21 — **Freshness check (PM, from a consultant's review):** 9 of 10 tasks were stale and are rewritten above. `KnobRowList` is dropped: `NativeKnobRepeat` already does the rows and gains the two buttons. The Cycles pin moved from the Dockerfile to `pins-image.json` and the shader manifest, so the bump is its own task (P2.T2). Index 0 is Cycles' default set, not "all", so the mapping rule changed.
- 2026-12-21 — **Only Utility gets Hydra link categories today (inferred, the probe settles it):** Natron registers `HdsiLightLinkingSceneIndex` for it alone. P1.T3 registers it for Cycles and MoonRay. PM default, not confirmed by the user: enabling MoonRay this way is in scope, since it needs no fork change.
- 2026-12-21 — **Prim-centric meaning (PM default, not confirmed by the user):** the earlier text would have made an included light reach only the listed prims, darkening the rest of the scene. A row now chooses which lights reach the prims, and other prims are untouched.
- 2026-12-21 — P2.T1 (fork `natron/m567-light-linking`, 40fad10400): prims register links and categories during Sync, and `UpdateScene()` assigns the set indices once per commit, in light-path order, so the same scene always gives the same indices. The set sockets are on Cycles' `Object`, not its light. Past 63 combinations an object is lit by every light, with one warning. Limits to document: Cycles cannot link dome lights (background rays ignore light sets; the delegate warns), and emissive meshes light everything. The pin bump (P2.T2) was moved ahead of the first gate so one build proves both.
- 2026-12-21 — P3.T6 audit: every In control has a knob and a doc line, and the Out controls are absent. Gaps found: the docs did not mention the collection rows' buttons (added), and the Cycles combination limit had no test (being added to `USDLightLinkDelegates_Test`).
- 2026-12-21 — Renderer probe (gate 3, run 50873896326). Storm ignores light links, shadow links and links on native instances. Cycles honours light and shadow links, per instance. MoonRay honours both, but gives every native instance the first instance's links. Natron Utility honours both, per instance. The docs and constants already say so.
- 2026-12-21 — Cycles fork bug found by the combination tests: a light set whose lights are not consecutive in a light tree leaf lost some of them. Fixed in the fork (d7dbc04a2f66) by covering the whole range; the kernel samples and weighs the same range and rejects unlinked lights, so the result is right with a little more noise. Pinned in 88312b4979.
- 2026-12-21 — Gate 4 (run 50899869419, Cycles fork d7dbc04a2f66 pinned in 88312b4979): ctest 1526 of 1526; usd_lightlink.py 267 of 267 after a script fix (run on the same build), usd_toolbar_menu.py 58 of 58. All tasks done; screenshots sent to the user.
- 2026-12-21 — Review round 1 (Claude opus; Codex exited 1): 0 important, 4 nits (docs and hints), fixed in a413c51414. Gate 6 (after merging F38 with M569 and M573) green: 1529 tests (MoonRay deep flake on retry), usd_lightlink 267, usd_toolbar_menu 58.
- 2026-12-21 — (user) Screenshots approved. F38 had moved under SceneNodeAuthoring and SceneOps (M565, M563), so it was merged in and gate 7 re-runs before the merge.
- 2026-12-22 — Merged into feature/f38-scene-authoring-and-lighting as e327d55d06 (PR #753) after PR CI run 50981956972 (release runner shutdown, then link OOM, green on the third attempt).
