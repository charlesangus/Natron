# M752 - Finish App-Names Docs Sweep

Node docs, tooltips and code comments must not name other compositing or 3D applications, and parity
audits belong in reports, not in shipped docs. PR #314 (branch `chore/no-nuke-in-docs`, worktree
`/home/bosley/git/Natron/.claude/worktrees/agent-a440efa472dab802c`) already strips those names from 46
files, but it was cut from main on 2026-11-17 and is 86 commits behind; since then new pages, tooltips and
comments have brought names back, and `Engine/Nodes/Time/docs/FrameHold.md` still carries a "Port audit
(every OFX and Nuke control)" table (inbox 2026-12-03T17:30, spotted by natron-executor-5 during M435 -
Overlays Deform Through Warps). This milestone brings PR #314 up to date, finishes the sweep across
everything added since (Nuke, Houdini, Maya, Blender, Solaris and other DCC names), moves the remaining
port-audit tables out of the shipped docs, and adds a cheap CI check so new docs, tooltips and comments
cannot reintroduce them. Epic E3.

## Scope

**In:**
- Merge `origin/main` into `chore/no-nuke-in-docs` and resolve the three conflicts (`Engine/Nodes/Scene/docs/USDMerge.md`, `Engine/Nodes/Time/docs/FrameHold.md`, `Gui/ViewerGL.cpp`, per `git merge-tree` on 2026-12-04).
- Re-sweep on the merged tree: node docs (`Engine/**/docs/*.md`, `Engine/Nodes/README.md`, `Engine/**/README.md`), the top-level `README.md`, tooltips and descriptions in knob and node definitions, and code comments in `Engine/`, `Gui/`, `Global/`, `Tests/` and `tools/`.
- Remove the port-audit tables from `Engine/Nodes/Time/docs/FrameHold.md` (~37), `AppendClip.md` (~26) and `SlitScan.md` (~35), keeping the user-facing knob descriptions.
- A CI check script in `tools/ci/` run by the "Code rules" job of `.github/workflows/checks.yml`, with an allowlist for the exceptions below.

**Out:**
- Renaming functional identifiers that carry an application's name (see Exceptions in Decisions): changing them breaks plugin loading, saved preferences or the presets users pick by name.
- `docs/decisions/*.md` beyond what PR #314 already changed: internal design records, not shipped; left as is (planner to confirm, see Decisions).
- Vendored third-party code (`Gui/Resources/TabTabTab/`, `libs/`): upstream files keep their text.
- Moving the removed audit tables anywhere else in the repo: per the project rule they live in reports only; this milestone deletes them.

**Edge cases:**
- Common words that are also product names ("resolve", "fusion" as in kernel fusion, "flame", "silhouette", "maya" as a variable): the check matches only a curated list of application names, whole-word and case-sensitive where the plain word is common (e.g. `Resolve` only after `DaVinci`), so these never trip it.
- URLs in comments that name an application's domain (e.g. `wiki.blender.org` links in `Engine/AppManager.cpp`, `developer.blender.org` in `Engine/TrackerFrameAccessor.cpp`, `Global/PythonUtils.cpp`): attribution of where code or a technique came from; allowed.
- `opticalenquiry.com/nuke/...` "See also" links in node descriptions: PR #314 already removes them; the check must catch any re-added.
- Test names and test data that exercise a functional identifier (the LensDistortion "Nuke" model in `Tests/Native/NativeLensDistortion_Test.cpp`, the navigation presets in `Tests/gui/scene_viewer_navigation.py`): allowed; prose comments in tests that compare behaviour with an application are not.

**Assumptions:**
- PR #314 is still wanted as the vehicle (open, one commit, title and body describe this sweep).
- A whole-tree grep over the listed paths runs in well under a minute on the Lint runner.

## Decisions

- 2026-12-04 — Merge main into PR #314 rather than redo (planner): `git merge-tree --write-tree origin/main origin/chore/no-nuke-in-docs` reports only three conflicts, two of them in docs this sweep rewrites anyway; redoing 46 files would cost more. Commit the merge with `--no-verify` (the format hook reformats vendored files on merges).
- 2026-12-04 — Exceptions kept (planner, extending what PR #314 already kept; planner to confirm with the user): (1) OFX interop identifiers — the host-name strings and plugin paths in `Engine/OfxHost.cpp` and `Engine/Settings.cpp` (~276, ~284), the `nuke/fnOfxExtensions.h` / `fnPublicOfxExtensions.h` include paths, OFX plugin product names in compatibility messages (`Engine/AppInstance.cpp` ~1603 "Furnace"); (2) choice labels and ids users pick by name — the LensDistortion "Nuke" model (`kLensDistortionModelNuke`), the Viewer 3D Navigation presets Nuke / Maya / Blender / Houdini (`Engine/Settings.cpp` ~1418-1421) and comments inside the code that defines each preset's bindings (`Gui/ActionShortcuts.cpp`, `Gui/GuiApplicationManager10.cpp`); (3) licence and attribution notices, including links to the upstream source of ported code (libmv from Blender, Cycles' deep-sample headers in `tools/ci/local/build-cycles.sh`); (4) file-format names that share a product name.
- 2026-12-04 — Port-audit tables deleted, not moved (project rule): parity audits and knob maps go in reports only; `AppendClip.md` and `SlitScan.md` audits name only OFX but are audits all the same.

## Phase 752.1: Bring PR #314 up to date and finish the sweep

- [ ] M752.P1.T1 — Merge main into chore/no-nuke-in-docs and resolve the conflicts
  - files: worktree `/home/bosley/git/Natron/.claude/worktrees/agent-a440efa472dab802c` (branch `chore/no-nuke-in-docs`); `Engine/Nodes/Scene/docs/USDMerge.md`, `Engine/Nodes/Time/docs/FrameHold.md`, `Gui/ViewerGL.cpp`
  - approach: `git -C <worktree> fetch origin main && git -C <worktree> merge origin/main`; resolve each conflict by taking main's content and re-applying only the name removal (main's ViewerGL.cpp has moved on: keep main's code and drop the application names from the comments PR #314 touched ~422-435, ~1110). In `FrameHold.md`, keep main's new overlay section (M435) and delete the "Port audit (every OFX and Nuke control)" block (~37-49 on main). Commit with `--no-verify`. Do not push yet.
  - verify: `git -C <worktree> diff --name-only --diff-filter=U` is empty; `git -C <worktree> grep -n -E "^(<<<<<<<|=======|>>>>>>>)" -- Engine Gui` is empty; `git -C <worktree> grep -n -i -w nuke -- Engine/Nodes/Time/docs/FrameHold.md Engine/Nodes/Scene/docs/USDMerge.md` is empty.
  - size: M

- [ ] M752.P1.T2 — Re-sweep docs, tooltips and comments added since the PR was cut
  - files: on the merged branch, at least: `Engine/GeoDetail.h` (~78 "Houdini's model"), `Engine/Nodes/Geometry/GeoScatter.cpp` (~497) and `GeoScatter.h` (~81), `Engine/Nodes/Scene/AuthoredKnobSet.h` (~44 "Solaris'"), `Engine/EffectInstance.cpp` (~3648) and `Engine/NodeInputs.cpp` (~927) ("The Foundry" in a comment), `README.md` (~7 "Adobe After Effects or Blackmagic Fusion"), `Tests/LayerRegistry_Test.cpp` (~413), `Tests/Gpu/MergeOpsGolden.h` (~9), `Tests/gui/scene_viewer_select.py` (~15), `Tests/gui/scene_viewer_views.py` (~14), `Engine/Nodes/Time/docs/AppendClip.md` (~26), `Engine/Nodes/Time/docs/SlitScan.md` (~35); plus anything the grep below finds
  - approach: run `git grep -n -I -w -E "Nuke|Houdini|Maya|Blender|Katana|Solaris|SideFX|Foundry|Autodesk|After Effects|Fusion|DaVinci|Flame|Silhouette|Mocha|Higx|Gaffer|Clarisse|Cinema 4D|3ds Max" -- Engine Gui Global Tests tools README.md ':!Gui/Resources/TabTabTab' ':!docs/decisions'` (case-insensitive for Nuke/Houdini/Katana/Solaris) and rewrite each prose hit to describe the behaviour itself ("negatives pass through", "a detail of points, vertices and primitives"), skipping the exceptions in Decisions. Delete the port-audit tables in AppendClip.md and SlitScan.md, keeping their knob descriptions. Tooltips and node descriptions get the same treatment. Follow the comment-policy skill: no new commentary.
  - verify: the grep above, filtered through the exceptions allowlist written in P1.T3, prints nothing; `git grep -n -i "port audit" -- '*.md'` is empty; the branch builds (comment/tooltip-only C++ changes) and ctest `USDRenderSettings*` (which checks tooltips carry no "Nuke", `Tests/Scene/USDRenderSettings_Test.cpp` ~521) passes.
  - size: M

- [ ] M752.P1.T3 — CI check against application names in docs, tooltips and comments
  - files: `tools/ci/check_app_names.sh` (new), `tools/ci/app-names-allowlist.txt` (new), `.github/workflows/checks.yml` (`code-rules` job ~205-222 and the shellcheck steps of `lint-ci` ~169-191), `tools/ci/local/README.md` (one line listing the check)
  - approach: model on `tools/ci/check_serialization_layering.sh` / `check_kernel_fma.sh`: `set -euo pipefail`, `git grep -n -I -w -E` over the paths and names of P1.T2 (excluding vendored dirs and `docs/decisions`), drop lines matching any `path-glob<TAB>regex` entry of the allowlist (the Decisions exceptions: OFX host strings/include paths, `kLensDistortionModelNuke` and its "Nuke" label and tests, the navigation presets and their binding code, upstream-source URLs, licence text), print the remaining hits with a one-line hint ("describe the behaviour, not the application; see tools/ci/app-names-allowlist.txt for functional exceptions") and exit 1. Add a "Reject other applications' names in docs and comments" step to `code-rules` and a shellcheck step for the new script.
  - verify: `tools/ci/check_app_names.sh` exits 0 on the swept branch; adding `// as in Nuke` to any `Engine/` file or "Houdini" to any `Engine/**/docs/*.md` makes it exit 1 and print that line (check, then revert); `shellcheck tools/ci/check_app_names.sh` is clean; the Lint workflow's Code rules job is green on the PR.
  - size: M

- [ ] M752.P1.T4 — Push, refresh PR #314 and land it
  - files: PR #314 (title, body)
  - approach: push the branch; update the PR body over the REST API (`gh pr edit` is broken on this repo) to list the merge, the re-sweep, the deleted audit tables, the CI check and the exceptions; keep it draft until the final PR CI, then `gh pr ready` and watch the new run id.
  - verify: PR #314 shows the new commits; Lint (Format, Lint CI, Code rules) and PR CI are green.
  - size: S

- [ ] M752.P1.T5 — Remove the comparison tables from the Time node docs
  - files: `Engine/Nodes/Time/docs/TimeWarp.md` (~57-70), `Engine/Nodes/Time/docs/Retime.md` (~94-113)
  - approach: both pages carry a "Port audit (every OFX and Nuke control)" table and "Differences" paragraphs comparing with another application, found while M753 - Time Nodes On Geometry edited them. Delete the tables and comparison paragraphs. Keep any default or behaviour fact as a plain statement of what the node does. Then grep `Engine/Nodes/**/docs/*.md` and tooltips for other such mentions in the same sweep and fix them (P1.T2's grep covers the names; this task covers the tables).
  - verify: `git grep -n -i -E "nuke|port audit|differences from" -- Engine/Nodes/Time/docs` is empty, and the P1.T3 check passes.
  - size: S

**Verification gate:** branch builds; ctest green (including `USDRenderSettings*`); `tools/ci/check_app_names.sh` passes on the branch and fails on a planted name; PR #314's Lint and PR CI runs green; the planner confirms the exceptions list with the user before merge.
