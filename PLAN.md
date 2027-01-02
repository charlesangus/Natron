---
title: Linux-Only Qt6 Foundation Plan
status: running
ship: pr-per-milestone
publish_decisions: docs/decisions/
---

# Goal

Fork `NatronGitHub/Natron`, drop Windows/macOS and Qt5, move to C++20 with
current dependencies, and stand up CI/CD that actually gates merges — so
future core work has solid ground to build on.

# Context and constraints

- **No Higx in the repo (user, 2026-11-16):** Higx Optics is the parity reference for traced defocus (M479 - Lens Bokeh Parity Audit), but, like Nuke, it is never named in docs, tooltips, comments or committed files; audits go to the user and PR bodies only.

- **Licence: GPLv3-or-later (user, 2026-11-03).** Natron moves to GPLv3-or-later before release, so Apache-2.0 and GPLv3 code may be integrated (bundled Cycles with Blender's GPL deep files, darktable ports, etc.).

- **Mind the Git LFS quota (user, 2026-10-27):** reference images store only the compared region (≤256 px crops, half-float, zip-compressed); prefer small synthetic sources; no new camera raws without asking.

- **Six lanes, same-file rule waived (user, 2026-10-27):** bosley-native-nodes runs six parallel lanes across E13, E9, E3, E10, E15, E16, E17 plus M224, M163 and M242; lanes may overlap files and accept rebases. M64 - Tiled Rendering gates nothing. A milestone blocked on user feedback pauses and its lane takes the next one.

- **No GPU-host timing gates for placement (user, 2026-11-02):** GPU placement is weight-based (M239); the cost-seed algorithm is gone, so milestones need no per-node GPU-host timing measurements before merge. Drop such gate lines when found. Timings that are a milestone's own deliverable (a perf spike, documented node timings) are unaffected.

- **Never port display-referred nodes (user, 2026-10-30):** darktable and other ports must operate on scene-linear data; a module that only makes sense display-referred is not ported.

- **Features save rebase churn, CI and UAT time (user, 2026-11-05):** a milestone joins a Feature when that cuts rebases, waits on CI and builds, or calls on limited UAT time; it need not be unacceptable alone. A member's gate lines asking for the user (UAT AppImage, screenshots to approve, manual hardware checks) are collected once at the Feature's UAT (§9b step 5), and its automated checks still run at the member's gate. Decisions a member needs in order to continue, such as a spike's mechanism choice, still go to the user as `response`. See `DECISIONS/2026-11-05-feature-grouping.md`.

- **Fewer, fuller CI gates (user, 2026-12-24):** the 20 runner slots are the bottleneck, so consolidate work before dispatching a remote gate. Finish the known fixes, review findings and the main merge first, then gate once; do not gate each fix. Gate stacked or same-Feature members together where one build can cover them. Keep at most two remote gates in flight per PM (planner's number). Use `fast` unless the change needs `release`; request `--appimage`/`--gui` only when used, and `--from-run` for script-only fixes. Cancel superseded runs at once, and keep PRs draft until the final CI run. See M1058 - Leaner CI.

- **Fix failing GUI scripts locally, then gate (user, 2026-12-26):** when a GUI script fails in a gate, keep running and fixing it locally under Xvfb against that gate's AppImage, and start another gate only once it passes. Run it with `/home/bosley/git/Natron/.local/tmp/tools/gui-local.sh <worktree> Tests/gui/<name>.py [AppImage]` (no Docker needed; output in `<worktree>/build/gui-local/<name>/`). A fix in the script alone is then gated with `--from-run <id> --gui-ref <branch or full sha>`. A fix in the application needs a new build, so check everything else you can against the old AppImage first. Exceptions: a script that can't run locally (missing tool or GPU), and timing checks, which this slower host can fail on its own; say so in the gate note.

- **Stop Docker containers gracefully (user, 2026-10-27):** never `docker kill`, `docker rm -f` or SIGKILL a running natron-dev (or any Natron) container; `docker stop` (SIGTERM, a timeout of 30 s or more) and then `docker rm`. Killed containers left GPU/driver memory held on the host, which looked like M225's "memory not released" bug.

- **Kernel builtins need catalogue entries (user, 2026-12-20):** from M952 - Kernel Function Catalogue on, every kernel-language builtin, builtin variable and context is described in `Engine/Kernel/KernelCatalogue.json`, and ctest fails without it; a new kernel-code knob calls `setAsKernelCode(<context>)` (from M954 - Kernel Code Editor And Highlighting). See `DECISIONS/2026-12-20-kernel-catalogue-single-source.md`.

| | |
|---|---|
| **From** | Qt5.15 / C++17 |
| **To** | Qt6.8.x / C++20 |
| **OS baseline** | Rocky Linux 9 (EL9) |
| **Toolchain** | gcc 14.2 / glibc 2.34 |
| **Build system** | CMake only |
| **Milestones** | 9 (M0–M8) |

- **Why this is tractable:** the two hardest Qt6 blockers — the
  `QOpenGLWidget` viewer and a working Qt6 CMake path — are already
  merged upstream. Because this fork **drops Qt5 entirely** rather than
  supporting both, it's simpler than upstream's own plan: no
  `#if QT_VERSION` guards to write, no dual-toolkit CI matrix to maintain, no
  macOS/Windows packaging to keep in sync. This is closer to deleting a
  branch than porting one.
- The dependency baseline targets the VFX Reference Platform's **CY2027
  draft** direction rather than CY2026-final — see
  `PLAN/DECISIONS/2026-08-29-target-vfx-cy2027.md`.
- **The plan lives on the orphan `plan` branch**, checked out at `.plan/`
  (PLAN-FORMAT.md §1a). Commit code first, then the plan, per §9 — plan edits
  never ride in a code commit or a PR diff. See
  `DECISIONS/2026-08-31-migrate-plan-worktree.md`.
- Grounded in the `RB-2.6` tree (`CMakeLists.txt`, `INSTALL_LINUX.md`,
  `Global/Macros.h`, `tools/jenkins/`), the open PR queue on
  `NatronGitHub/Natron`, and the ASWF `aswf-docker` image catalog, as of
  2026-08-29. Re-check specific line numbers, PR states, and image tags
  before executing — all three will have moved.
- **Structural debts get their own E14 stub** (2026-10-25): when feature work
  exposes a refactor that would widen its diff past scope, file it as a new
  E14 - Architecture stub instead of folding it in. M31 - Architectural Cleanup,
  the old parking place, was triaged and cancelled.

- **Build mode (local vs remote).** Before building, a PM reads this host's
  `.local/build-mode` with `tools/ci/remote/build.sh --mode`. A missing file means
  **remote**, so prefer remote unless the host is powerful. Remote: build with
  `tools/ci/remote/build.sh <fast|release> [--tests]` on pushed HEAD; lanes don't
  share a container, so `--parallel` lanes are fine; run GUI checks locally under
  Xvfb against the downloaded AppImage. Local: `tools/ci/local/build.sh`, one build
  in the container at a time. Either way, batch one build per phase. UAT/GUI checks
  use the `fast` preset; performance work uses the stripped `release` AppImage,
  measured on the target host, never on a GitHub runner.
  The inner dev loop is `tools/ci/remote/build.sh fast --quick [--tests <regex>]`: it builds
  only the test targets and runs only the suites `tools/ci/local/related-tests.py` selects from
  the branch's committed test changes (build only when none are selected); about 9 min for a
  changed test file. One quick run per branch at a time; it refuses a clang-format violation
  before dispatch. Quick runs don't count against the two-remote-gates-per-PM limit and never
  replace the full `--tests` gate.

- **GUI bench rule.** Every milestone whose diff touches `Gui/NodeGraph*`, `Gui/NodeGui*`, `Gui/Edge*`, knob expressions (`Engine/Knob*`) or node naming (`Engine/NodeGroup*`) runs the GUI bench at its gate: `tools/bench/gui/run.sh --xvfb`, then `compare.py` against `tools/bench/gui/baselines/xvfb.jsonl`. It records the result in its `## Decisions`. A regression blocks the gate unless the user accepts it. Xvfb numbers only catch regressions. Budgets are judged on the user's real host. The bench lands with M117 - GUI Perf Harness And Baseline, and the rule applies from then on. See `DECISIONS/2026-10-13-gui-bench-gate-rule.md`.

- **USD nodes pick a toolbar submenu (2026-11-22):** from M520 - USD Toolbar Category And Submenus on, `PLUGIN_GROUP_3D_USD` is gone; a new USD node registers one of the `PLUGIN_GROUP_USD_*` submenus (Prims, Lights, Cameras, Materials, Composition, Edit, Render, I/O), adding a submenu only when none fits. See `DECISIONS/2026-11-22-usd-toolbar-submenus.md`.

- **MoonRay super-repo branches diverged (PM, 2026-11-26, from M496 - MoonRay Test Stability):** `charlesangus/openmoonray` `natron/v2026.29.1` carries c4edab6 (MoonRay deep-output bump, not pinned anywhere yet), while M496 pins f57c136d3e on `natron/v2026.29.1-m496` (arras orphaned-process fix, hdMoonray "Waiting for engine"). Whoever next pins c4edab6's line first merges `natron/v2026.29.1-m496` into it, with no force-push, or the arras crash fix is lost.

- **History:** the sequencing notes, shipped-milestone summaries and backlog-reordering log that used to sit here moved verbatim to `PLAN/ARCHIVE/board-context-history.md` (off the startup path).

# Board

| ID | Milestone | Status | Deps | Owner | Epic | Feature | Needs | File |
|----|-----------|--------|------|-------|------|---|---|------|
| M0 | Fork And Cut Scope | done | - |  | E1 | | | [M0-fork-cut-scope.md](PLAN/MILESTONES/M0-fork-cut-scope.md) |
| M1 | Toolchain Baseline | done | - |  | E1 | | | [M1-toolchain-baseline.md](PLAN/MILESTONES/M1-toolchain-baseline.md) |
| M2 | Qt6 Migration | done | - |  | E1 | | | [M2-qt6-migration.md](PLAN/MILESTONES/M2-qt6-migration.md) |
| M7 | Local Incremental Builds | done | - |  | E2 | | | [M7-local-incremental-builds.md](PLAN/MILESTONES/M7-local-incremental-builds.md) |
| M8 | Branching And CI/CD | done | - |  | E2 | | | [M8-branching-and-cicd.md](PLAN/MILESTONES/M8-branching-and-cicd.md) |
| M9 | ~~Drop Vendored OFX~~ | cancelled | - |  |  | | | [M9-drop-vendored-ofx.md](PLAN/MILESTONES/M9-drop-vendored-ofx.md) |
| M10 | Clean-Sheet CI/CD | done | - |  | E2 | | | [M10-cicd-clean-sheet.md](PLAN/MILESTONES/M10-cicd-clean-sheet.md) |
| M3 | Dependency Modernization | done | - |  | E1 | | | [M3-dependency-modernization.md](PLAN/MILESTONES/M3-dependency-modernization.md) |
| M4 | CI/CD Rebuild | done | - |  | E2 | | | [M4-cicd-rebuild.md](PLAN/MILESTONES/M4-cicd-rebuild.md) |
| M12 | Documentation Cruft Removal | done | - |  | E2 | | | [M12-documentation-cruft-removal.md](PLAN/MILESTONES/M12-documentation-cruft-removal.md) |
| M13 | Full OFX Plugin Set | done | - |  | E1 | | | [M13-full-ofx-plugin-set.md](PLAN/MILESTONES/M13-full-ofx-plugin-set.md) |
| M5 | Test And Correctness Baseline | done | - |  | E2 | | | [M5-test-correctness-baseline.md](PLAN/MILESTONES/M5-test-correctness-baseline.md) |
| M6 | Documentation Pass | done | - |  | E2 | | | [M6-documentation-pass.md](PLAN/MILESTONES/M6-documentation-pass.md) |
| M15 | Release Packaging | done | - |  | E2 | | | [M15-release-packaging.md](PLAN/MILESTONES/M15-release-packaging.md) |
| M11 | OFX Plugin Integration Test | done | - |  | E2 | | | [M11-ofx-plugin-integration-test.md](PLAN/MILESTONES/M11-ofx-plugin-integration-test.md) |
| M14 | Documentation Orphan Branch | done | - |  | E2 | | | [M14-documentation-tree-and-doc-ci.md](PLAN/MILESTONES/M14-documentation-tree-and-doc-ci.md) |
| M17 | Typed Edges Framework | done | - |  | E8 | | | [M17-typed-edges-native-framework.md](PLAN/MILESTONES/M17-typed-edges-native-framework.md) |
| M26 | Test Teardown Flake Fix | done | - |  | E2 | | | [M26-test-fixture-teardown-flake.md](PLAN/MILESTONES/M26-test-fixture-teardown-flake.md) |
| M18 | Deep Compositing v1 | done | M17 |  | E8 | | | [M18-deep-compositing-v1.md](PLAN/MILESTONES/M18-deep-compositing-v1.md) |
| M23 | Relocatable Release Bundles | done | - |  | E2 | | | [M23-relocatable-release-bundles.md](PLAN/MILESTONES/M23-relocatable-release-bundles.md) |
| M39 | Layers Not Planes | done | - |  | E4 | | | [M39-layers-not-planes.md](PLAN/MILESTONES/M39-layers-not-planes.md) |
| M57 | Write Layer Regressions | done | - |  | E4 | | | [M57-write-node-plane-layer-regressions.md](PLAN/MILESTONES/M57-write-node-plane-layer-regressions.md) |
| M58 | Write Multiplane Pixel Bug | done | - |  | E4 | | | [M58-write-multiplane-pixel-data-bug.md](PLAN/MILESTONES/M58-write-multiplane-pixel-data-bug.md) |
| M59 | Pre-Commit Auto-Format | done | - |  | E2 | | | [M59-pre-commit-auto-format.md](PLAN/MILESTONES/M59-pre-commit-auto-format.md) |
| M38 | Layer Channel Widget | done | - |  | E4 | | | [M38-channel-layer-ui-organization.md](PLAN/MILESTONES/M38-channel-layer-ui-organization.md) |
| M43 | Drop Premult Concept | done | - |  | E4 | | | [M43-drop-premult-concept.md](PLAN/MILESTONES/M43-drop-premult-concept.md) |
| M34 | Native Shuffle Node | done | - |  | E4 | | | [M34-new-native-shuffle-node.md](PLAN/MILESTONES/M34-new-native-shuffle-node.md) |
| M61 | Time-Varying Layers | done | - |  | E4 | | | [M61-layers-that-vary-with-time.md](PLAN/MILESTONES/M61-layers-that-vary-with-time.md) |
| M65 | RGBA Layers | done | M61 |  | E4 | | | [M65-rgba-rgb-alpha-layers.md](PLAN/MILESTONES/M65-rgba-rgb-alpha-layers.md) |
| M66 | Alpha-Only Plugin Support | done | - |  | E4 | | | [M66-plugin-alpha-only-moderate.md](PLAN/MILESTONES/M66-plugin-alpha-only-moderate.md) |
| M35 | ~~Remove Implicit Shuffle~~ | cancelled | M34 |  | E4 | | | [M35-remove-implicit-shuffle-elsewhere.md](PLAN/MILESTONES/M35-remove-implicit-shuffle-elsewhere.md) |
| M36 | ~~New Channel Affordance~~ | cancelled | - |  | E4 | | | [M36-new-channel-affordance.md](PLAN/MILESTONES/M36-new-channel-affordance.md) |
| M37 | Channel Management Nodes | done | M65 |  | E4 | | | [M37-channel-management-nodes.md](PLAN/MILESTONES/M37-channel-management-nodes.md) |
| M50 | Project OCIO Support | done | - |  | E3 | | | [M50-proper-ocio-support.md](PLAN/MILESTONES/M50-proper-ocio-support.md) |
| M60 | Deep Layers And Channels | done | M37, M50 |  | E8 | | | [M60-deep-layers-and-channels.md](PLAN/MILESTONES/M60-deep-layers-and-channels.md) |
| M62 | Render Scaling Hotspots | done | - |  | E6 | | | [M62-render-scaling-hotspots.md](PLAN/MILESTONES/M62-render-scaling-hotspots.md) |
| M63 | Task-Graph Render Scheduler | done | M62 |  | E6 | | | [M63-task-graph-render-scheduler.md](PLAN/MILESTONES/M63-task-graph-render-scheduler.md) |
| M67 | Native Core Nodes | done | - |  | E3 | | | [M67-native-core-nodes.md](PLAN/MILESTONES/M67-native-core-nodes.md) |
| M28 | Free RAM Fix | done | - |  | E6 | | | [M28-free-ram-reads-memfree.md](PLAN/MILESTONES/M28-free-ram-reads-memfree.md) |
| M30 | Automated Beta Releases | done | - |  | E2 | | | [M30-automated-beta-releases.md](PLAN/MILESTONES/M30-automated-beta-releases.md) |
| M73 | Native Core Nodes Wrap-Up | done | M67 |  | E3 | | | [M73-native-core-nodes-wrap-up.md](PLAN/MILESTONES/M73-native-core-nodes-wrap-up.md) |
| M64 | Tiled Rendering | blocked | M63 |  | E6 | | | [M64-tiled-rendering.md](PLAN/MILESTONES/M64-tiled-rendering.md) |
| M74 | Native Metadata Core | done | - |  | E3 | | | [M74-native-metadata-core.md](PLAN/MILESTONES/M74-native-metadata-core.md) |
| M75 | Native Read | done | M74 |  | E3 | | | [M75-native-read.md](PLAN/MILESTONES/M75-native-read.md) |
| M76 | Native Write | done | M75 |  | E3 | | | [M76-native-write.md](PLAN/MILESTONES/M76-native-write.md) |
| M77 | Native Metadata Nodes | done | M75 | bosley-native-nodes | E3 | | | [M77-native-metadata-nodes.md](PLAN/MILESTONES/M77-native-metadata-nodes.md) |
| M78 | Metadata In Expressions | done | M75, M77 | bosley-native-nodes | E3 | | | [M78-metadata-in-expressions.md](PLAN/MILESTONES/M78-metadata-in-expressions.md) |
| M79 | Layered Document Readers | done | M75 | bosley-executor | E3 | |  | [M79-layered-document-readers.md](PLAN/MILESTONES/M79-layered-document-readers.md) |
| M80 | Native RAW Support | done | M75, M85, M120, M137 | bosley-native-nodes | E3 | | | [M80-native-raw-support.md](PLAN/MILESTONES/M80-native-raw-support.md) |
| M159 | Kind-Agnostic Groups | done | - | bosley-native-nodes | E3 | | | [M159-kind-agnostic-groups.md](PLAN/MILESTONES/M159-kind-agnostic-groups.md) |
| M160 | Lensfun Lens Correction | done | M80, M113 | bosley-native-nodes | E3 | | | [M160-lensfun-lens-correction.md](PLAN/MILESTONES/M160-lensfun-lens-correction.md) |
| M82 | Render Cost Profiling | done | - |  | E6 | | | [M82-render-cost-profiling.md](PLAN/MILESTONES/M82-render-cost-profiling.md) |
| M83 | GPU Compute Backend Spike | done | - |  | E5 | | | [M83-gpu-compute-backend-spike.md](PLAN/MILESTONES/M83-gpu-compute-backend-spike.md) |
| M84 | GPU Placement And Residency | done | M83 |  | E5 | | | [M84-gpu-placement-and-residency.md](PLAN/MILESTONES/M84-gpu-placement-and-residency.md) |
| M101 | Clean-Sheet Merge Node | done | M84, M137, M158 |  | E3 | | | [M101-clean-sheet-merge-node.md](PLAN/MILESTONES/M101-clean-sheet-merge-node.md) |
| M111 | Native Node Identity Cleanup | done | M76, M101, M120, M184 | bosley-native-nodes | E3 | | | [M111-native-node-identity-cleanup.md](PLAN/MILESTONES/M111-native-node-identity-cleanup.md) |
| M112 | Native Node Behaviour Fixes | done | - | bosley-native-nodes | E3 | | | [M112-native-node-behaviour-fixes.md](PLAN/MILESTONES/M112-native-node-behaviour-fixes.md) |
| M81 | Raw GPU Kernels | done | M80, M85 | gpu | E5 | | | [M81-raw-gpu-kernels.md](PLAN/MILESTONES/M81-raw-gpu-kernels.md) |
| M85 | Native GPU Kernels | done | M84 | gpu | E5 | | | [M85-native-gpu-kernels.md](PLAN/MILESTONES/M85-native-gpu-kernels.md) |
| M107 | GPU Viewer Hand-off | done | M85 | gpu | E5 | | | [M107-gpu-viewer-hand-off.md](PLAN/MILESTONES/M107-gpu-viewer-hand-off.md) |
| M108 | Retire Engine GL Host Path | done | M85 | gpu | E5 | | | [M108-retire-engine-gl-host-path.md](PLAN/MILESTONES/M108-retire-engine-gl-host-path.md) |
| M86 | GL Context Cleanup | done | M85, M108 | natron-executor-6 | E5 | | | [M86-ofx-gpu-suites.md](PLAN/MILESTONES/M86-ofx-gpu-suites.md) |
| M87 | ~~Point-Op Kernel Fusion~~ | cancelled | M85, M126 | gpu | E5 | | | [M87-point-op-kernel-fusion.md](PLAN/MILESTONES/M87-point-op-kernel-fusion.md) |
| M109 | GPU Region Engine Hardening | done | M85 | gpu | E5 | | | [M109-gpu-region-engine-hardening.md](PLAN/MILESTONES/M109-gpu-region-engine-hardening.md) |
| M110 | Remaining Native GPU Ports | done | M85, M109, M126, M137 | gpu | E5 | | | [M110-remaining-native-gpu-ports.md](PLAN/MILESTONES/M110-remaining-native-gpu-ports.md) |
| M88 | FIR Gaussian Blur | done | - |  | E6 | | | [M88-fir-gaussian-blur.md](PLAN/MILESTONES/M88-fir-gaussian-blur.md) |
| M89 | Shared Worktree Ccache | done | - |  | E2 | | | [M89-shared-worktree-ccache.md](PLAN/MILESTONES/M89-shared-worktree-ccache.md) |
| M90 | Render Path Serial Overhead | done | M84 | bosley-native-nodes | E6 | | | [M90-render-path-serial-overhead.md](PLAN/MILESTONES/M90-render-path-serial-overhead.md) |
| M91 | NVIDIA GPU Validation | done | M84 | bosley-faux | E5 | | | [M91-nvidia-gpu-validation.md](PLAN/MILESTONES/M91-nvidia-gpu-validation.md) |
| M116 | GPU Region Overlay | done | M81, M85, M91, M107, M108, M109, M110 |  | E5 | | | [M116-gpu-region-overlay.md](PLAN/MILESTONES/M116-gpu-region-overlay.md) |
| M27 | Real Debug Build | done | - | | E2 | | | [M27-debug-build-defines-ndebug.md](PLAN/MILESTONES/M27-debug-build-defines-ndebug.md) |
| M22 | Missing Plugin Placeholder | done | M75 | bosley-native-nodes | E3 | | | [M22-missing-plugin-placeholder.md](PLAN/MILESTONES/M22-missing-plugin-placeholder.md) |
| M31 | ~~Architectural Cleanup~~ | cancelled | M75, M76 |  | E14 | | | [M31-architectural-cleanup.md](PLAN/MILESTONES/M31-architectural-cleanup.md) |
| M69 | Minor Cleanup | done | M44, M55 | amber-falcon | E10 | | | [M69-minor-cleanup.md](PLAN/MILESTONES/M69-minor-cleanup.md) |
| M24 | Node Graph Category Colour | done | - |  | E10 | | | [M24-node-graph-category-colour.md](PLAN/MILESTONES/M24-node-graph-category-colour.md) |
| M44 | Trackball Colour Editing | done | - |  | E10 | | | [M44-trackball-colour-editing.md](PLAN/MILESTONES/M44-trackball-colour-editing.md) |
| M55 | Node Graph Polish | done | M24 |  | E10 | | | [M55-polish-node-graph-interaction.md](PLAN/MILESTONES/M55-polish-node-graph-interaction.md) |
| M46 | Labelmaker Annotations | blocked | M56, M118 |  | E10 | | | [M46-labelmaker-annotations.md](PLAN/MILESTONES/M46-labelmaker-annotations.md) |
| M56 | Visual And Menu Polish | done | M44, M55 | amber-falcon | E10 | | | [M56-polish-visual-and-menus.md](PLAN/MILESTONES/M56-polish-visual-and-menus.md) |
| M45 | Native Tab Menu | done | M55 | amber-falcon | E10 | | | [M45-tabtabtab-native-tab-menu.md](PLAN/MILESTONES/M45-tabtabtab-native-tab-menu.md) |
| M25 | GL Init FP Guard | done | - | bosley-native-nodes | E2 | | | [M25-debug-fp-trap-gl-init.md](PLAN/MILESTONES/M25-debug-fp-trap-gl-init.md) |
| M29 | ~~Independent Repository~~ | cancelled | - |  | E2 | | | [M29-independent-repository.md](PLAN/MILESTONES/M29-independent-repository.md) |
| M958 | MoonRay Deep Fog Test Flakes | done | - | natron-executor-5 | E14 |  | | [M958-moonray-deep-fog-test-flakes.md](PLAN/MILESTONES/M958-moonray-deep-fog-test-flakes.md) |
| M68 | Headless GL EGL | todo | M20, M63, M108 |  | E2 | | | [M68-headless-gl-egl-backend.md](PLAN/MILESTONES/M68-headless-gl-egl-backend.md) |
| M19 | USD/Hydra Foundation | done | M17, M161, M107 |  | E9 | | | [M19-usd-hydra-foundation.md](PLAN/MILESTONES/M19-usd-hydra-foundation.md) |
| M20 | 3D Node Vocabulary | done | M19 | bosley-native-nodes | E9 | | | [M20-3d-node-vocabulary.md](PLAN/MILESTONES/M20-3d-node-vocabulary.md) |
| M226 | Scene Hierarchy From Topology | done | M19, M20 |  | E9 | | | [M226-scene-hierarchy-from-topology.md](PLAN/MILESTONES/M226-scene-hierarchy-from-topology.md) |
| M227 | USD Primitive Nodes | done | M226 | bosley-native-nodes | E9 | | | [M227-usd-primitive-nodes.md](PLAN/MILESTONES/M227-usd-primitive-nodes.md) |
| M228 | 3D Viewer Navigation | done | M19, M20, M226 | bosley-native-nodes | E9 | | | [M228-3d-viewer-navigation.md](PLAN/MILESTONES/M228-3d-viewer-navigation.md) |
| M229 | 3D Viewer Guides And Display | done | M228 | bosley-native-nodes | E9 | | | [M229-3d-viewer-guides-and-display.md](PLAN/MILESTONES/M229-3d-viewer-guides-and-display.md) |
| M230 | 3D Transform Widgets | done | M226, M229 | bosley-native-nodes | E9 | | | [M230-3d-transform-widgets.md](PLAN/MILESTONES/M230-3d-transform-widgets.md) |
| M231 | Scene Graph Panel | done | M229 | bosley-native-nodes | E9 | | | [M231-scene-graph-panel.md](PLAN/MILESTONES/M231-scene-graph-panel.md) |
| M232 | Scene Selection To Nodes | done | M226, M231 | bosley-native-nodes | E9 | | | [M232-scene-selection-to-nodes.md](PLAN/MILESTONES/M232-scene-selection-to-nodes.md) |
| M327 | Heavy Scene Spike | done | M231, M232 | misty-marten | E9 | | | [M327-heavy-scene-spike.md](PLAN/MILESTONES/M327-heavy-scene-spike.md) |
| M328 | Deferred Viewer Stage | done | M327 | | E9 | F4 | | [M328-deferred-viewer-stage.md](PLAN/MILESTONES/M328-deferred-viewer-stage.md) |
| M329 | Viewer Draw States | done | M327, M328 | bosley-native-nodes | E9 | F4 | | [M329-viewer-draw-states.md](PLAN/MILESTONES/M329-viewer-draw-states.md) |
| M330 | Graph Draw Policy | done | M329 | bosley-native-nodes | E9 | F4 | | [M330-graph-draw-policy.md](PLAN/MILESTONES/M330-graph-draw-policy.md) |
| M331 | Deferred Pattern Matching | done | M52, M327, M328 | bosley-native-nodes | E9 | F4 | | [M331-deferred-pattern-matching.md](PLAN/MILESTONES/M331-deferred-pattern-matching.md) |
| M332 | Scene Graph Points | done | M328 | bosley-native-nodes | E9 | F4 | | [M332-scene-graph-points.md](PLAN/MILESTONES/M332-scene-graph-points.md) |
| M333 | Prim Inspector | done | M232 | misty-marten | E9 | F4 | | [M333-prim-inspector.md](PLAN/MILESTONES/M333-prim-inspector.md) |
| M334 | Knob Prim Tools | done | M52, M232, M331 | bosley-native-nodes | E9 | F4 | | [M334-knob-prim-tools.md](PLAN/MILESTONES/M334-knob-prim-tools.md) |
| M335 | Viewer Render Draw States | done | M254, M329 | bosley-native-nodes | E9 | F4 | | [M335-viewer-render-draw-states.md](PLAN/MILESTONES/M335-viewer-render-draw-states.md) |
| M336 | Heavy Scene Acceptance | done | M329, M330, M331, M332 | | E9 | F4 | | [M336-heavy-scene-acceptance.md](PLAN/MILESTONES/M336-heavy-scene-acceptance.md) |
| M401 | 3D Viewer Breadcrumbs | done | M231, M232, M328, M332 | bosley-native-nodes | E9 | F4 | | [M401-3d-viewer-breadcrumbs.md](PLAN/MILESTONES/M401-3d-viewer-breadcrumbs.md) |
| M481 | Viewer Polygon Budgets | done | M336 |  | E9 | |  | [M481-viewer-polygon-budgets.md](PLAN/MILESTONES/M481-viewer-polygon-budgets.md) |
| M423 | USDPrune Isolate Mode | done | M381 | | E9 | | | [M423-usdprune-isolate-mode.md](PLAN/MILESTONES/M423-usdprune-isolate-mode.md) |
| M337 | Geometry Spreadsheet | done | M54, M358, M361, M333 | | E9 | F15 | | [M337-geometry-spreadsheet.md](PLAN/MILESTONES/M337-geometry-spreadsheet.md) |
| M233 | Live Node Textures | done | M19, M20 | bosley-native-nodes | E9 | | | [M233-live-node-textures.md](PLAN/MILESTONES/M233-live-node-textures.md) |
| M234 | Camera Projection Nodes | done | M227, M233 | bosley-native-nodes | E9 | | | [M234-camera-projection-nodes.md](PLAN/MILESTONES/M234-camera-projection-nodes.md) |
| M235 | USDCamera From File | done | M226 | bosley-native-nodes | E9 | | | [M235-usdcamera-from-file.md](PLAN/MILESTONES/M235-usdcamera-from-file.md) |
| M236 | Shared Materials And Assignment | done | M226 | bosley-native-nodes | E9 | | | [M236-shared-materials-and-assignment.md](PLAN/MILESTONES/M236-shared-materials-and-assignment.md) |
| M237 | CI Flake Fixes | done | - | bosley-native-nodes | E2 | | | [M237-ci-flake-fixes.md](PLAN/MILESTONES/M237-ci-flake-fixes.md) |
| M238 | EdgePush And Edge Fill Kit | done | M123 | | E3 | F39 | | [M238-edgeextend-options.md](PLAN/MILESTONES/M238-edgeextend-options.md) |
| M239 | Weight-Based GPU Placement | done | - | gpu | E5 | | | [M239-weight-based-gpu-placement.md](PLAN/MILESTONES/M239-weight-based-gpu-placement.md) |
| M240 | Float Trap And Denormal Audit | done | - | gpu | E14 | | | [M240-float-trap-and-denormal-audit.md](PLAN/MILESTONES/M240-float-trap-and-denormal-audit.md) |
| M241 | Up Axis And Units Policy | done | M226 |  | E9 | | | [M241-up-axis-policy.md](PLAN/MILESTONES/M241-up-axis-policy.md) |
| M242 | Cache Invalidation Audit | done | M178, M185 | bosley-native-nodes | E14 | | | [M242-cache-invalidation-audit.md](PLAN/MILESTONES/M242-cache-invalidation-audit.md) |
| M243 | Startup Pane Paint On NVIDIA | todo | - |  | E10 | | | [M243-startup-pane-paint-on-nvidia.md](PLAN/MILESTONES/M243-startup-pane-paint-on-nvidia.md) |
| M244 | NVIDIA Test Fixes | todo | M239 |  | E5 | | | [M244-nvidia-test-fixes.md](PLAN/MILESTONES/M244-nvidia-test-fixes.md) |
| M245 | Write Path Variables | done | - | bosley-native-nodes | E3 | | | [M245-write-path-variables.md](PLAN/MILESTONES/M245-write-path-variables.md) |
| M246 | ~~Vulkan Inference Provider~~ | cancelled | M203, M204 | | E16 | | | [M246-vulkan-inference-provider.md](PLAN/MILESTONES/M246-vulkan-inference-provider.md) |
| M247 | Project User Knobs And Root | done | M16, M373 | natron-executor-4 | E14 | |  | [M247-project-user-knobs-and-root.md](PLAN/MILESTONES/M247-project-user-knobs-and-root.md) |
| M248 | Render Delegate Selection | done | M20 |  | E9 | | | [M248-render-delegate-selection.md](PLAN/MILESTONES/M248-render-delegate-selection.md) |
| M249 | Bundle Cycles Delegate | done | M19, M248 | misty-marten | E9 | F3 | | [M249-bundle-cycles-delegate.md](PLAN/MILESTONES/M249-bundle-cycles-delegate.md) |
| M250 | Bundle MoonRay Delegate | done | M19 | misty-marten | E9 | F3 | | [M250-bundle-moonray-delegate.md](PLAN/MILESTONES/M250-bundle-moonray-delegate.md) |
| M251 | Cycles Rendering | done | M248, M249 | misty-marten | E9 | F3 | | [M251-cycles-rendering.md](PLAN/MILESTONES/M251-cycles-rendering.md) |
| M252 | MoonRay Rendering | done | M248, M250 | misty-marten | E9 | F3 | | [M252-moonray-rendering.md](PLAN/MILESTONES/M252-moonray-rendering.md) |
| M253 | Delegate Render Settings | done | M251, M252 | misty-marten | E9 | F3 | | [M253-delegate-render-settings.md](PLAN/MILESTONES/M253-delegate-render-settings.md) |
| M254 | Progressive Viewer Render | done | M248, M251 | misty-marten | E9 | F3 | | [M254-progressive-viewer-render.md](PLAN/MILESTONES/M254-progressive-viewer-render.md) |
| M255 | Delegate Output Spikes | done | M251, M252 | | E9 | | | [M255-delegate-output-spikes.md](PLAN/MILESTONES/M255-delegate-output-spikes.md) |
| M256 | Delegate AOV Selection | done | M255 | | E9 | | | [M256-delegate-aov-selection.md](PLAN/MILESTONES/M256-delegate-aov-selection.md) |
| M257 | Cycles Deep Output | done | M255, M286 | natron-executor-5 | E8 | F24 | | [M257-cycles-deep-output.md](PLAN/MILESTONES/M257-cycles-deep-output.md) |
| M460 | MoonRay True Deep Patch | done | M255 | bosley-executor | E8 | F24 | | [M460-moonray-true-deep-patch.md](PLAN/MILESTONES/M460-moonray-true-deep-patch.md) |
| M461 | MoonRay DeepFrame Over Arras | done | M255, M286 | natron-executor-5 | E8 | F24 | | [M461-moonray-deepframe-over-arras.md](PLAN/MILESTONES/M461-moonray-deepframe-over-arras.md) |
| M258 | MoonRay Deep Output | done | M255, M286, M460, M461 | natron-executor-5 | E8 | F24 | | [M258-moonray-deep-output.md](PLAN/MILESTONES/M258-moonray-deep-output.md) |
| M769 | MoonRay Volume Deep Depth Fix | done | M258 | natron-executor-5 | E8 | F24 | | [M769-moonray-volume-deep-depth-fix.md](PLAN/MILESTONES/M769-moonray-volume-deep-depth-fix.md) |
| M770 | Inference Engine Spike | done | - | natron-executor-3 | E16 |  |  | [M770-inference-engine-spike.md](PLAN/MILESTONES/M770-inference-engine-spike.md) |
| M771 | Inference Backend Interface | done | - | natron-executor-3 | E16 |  |  | [M771-inference-backend-interface.md](PLAN/MILESTONES/M771-inference-backend-interface.md) |
| M772 | ncnn Inference Backend | done | M770, M771 | natron-executor-3 | E16 | F49 |  | [M772-ncnn-inference-backend.md](PLAN/MILESTONES/M772-ncnn-inference-backend.md) |
| M773 | OpenVINO CPU Backend | done | M770, M772 | natron-executor-3 | E16 | F49 |  | [M773-openvino-cpu-backend.md](PLAN/MILESTONES/M773-openvino-cpu-backend.md) |
| M774 | Remove ONNX Runtime | done | M772, M804, M805, M806 | natron-executor-3 | E16 | F49 |  | [M774-remove-onnx-runtime.md](PLAN/MILESTONES/M774-remove-onnx-runtime.md) |
| M775 | Build Download Mirror | done | M757 | natron-executor-4 | E2 |  |  | [M775-build-download-mirror.md](PLAN/MILESTONES/M775-build-download-mirror.md) |
| M776 | Asset Cache Resilience | done | M775 | natron-executor-4 | E2 |  |  | [M776-asset-cache-resilience.md](PLAN/MILESTONES/M776-asset-cache-resilience.md) |
| M777 | Scalar Primvars And MoonRay Unwrap | done | - | natron-executor-4 | E9 |  |  | [M777-scalar-primvars-and-moonray-unwrap.md](PLAN/MILESTONES/M777-scalar-primvars-and-moonray-unwrap.md) |
| M259 | GPU Placement Under Render Contexts | done | M180, M181, M182 | bosley-native-nodes | E15 | | | [M259-gpu-placement-under-render-contexts.md](PLAN/MILESTONES/M259-gpu-placement-under-render-contexts.md) |
| M52 | USD Layer-Stack Completion | done | M226 | bosley-native-nodes | E9 | | | [M52-usd-layer-stack-completion.md](PLAN/MILESTONES/M52-usd-layer-stack-completion.md) |
| M53 | Projected Texture Painting | done | M52, M233, M311 | bosley-native-nodes | E9 | F11 | | [M53-projected-texture-painting.md](PLAN/MILESTONES/M53-projected-texture-painting.md) |
| M54 | Native Geometry Data Model | done | M52, M227 | bosley-native-nodes | E9 | F15 | | [M54-sops-style-geometry.md](PLAN/MILESTONES/M54-sops-style-geometry.md) |
| M358 | Geometry Bridges And Display | done | M54, M52 | | E9 | F15 | | [M358-geometry-bridges-and-display.md](PLAN/MILESTONES/M358-geometry-bridges-and-display.md) |
| M359 | Geometry Operators | done | M54 | | E9 | F15 | | [M359-geometry-operators.md](PLAN/MILESTONES/M359-geometry-operators.md) |
| M360 | Geometry Kernel Language | done | M54 | | E9 | F15 | | [M360-geometry-kernel-language.md](PLAN/MILESTONES/M360-geometry-kernel-language.md) |
| M361 | Geometry Point Editing | done | M358, M359, M360, M376 | | E9 | F15 | | [M361-geometry-point-editing.md](PLAN/MILESTONES/M361-geometry-point-editing.md) |
| M362 | Geometry Operators II | done | M359, M360 | bosley-executor-2 | E9 | F21 | | [M362-geometry-operators-ii.md](PLAN/MILESTONES/M362-geometry-operators-ii.md) |
| M363 | Geometry Display Extras | done | M358, M376, M607 | natron-executor-5 | E9 |  |  | [M363-geometry-display-extras.md](PLAN/MILESTONES/M363-geometry-display-extras.md) |
| M402 | Geometry Loops | done | M180, M181, M190, M359, M360 |  | E22 | F18 | | [M402-geometry-loops.md](PLAN/MILESTONES/M402-geometry-loops.md) |
| M403 | Geometry File Cache | done | M54, M359 |  | E22 | F18 | | [M403-geometry-file-cache.md](PLAN/MILESTONES/M403-geometry-file-cache.md) |
| M404 | Geometry Solver | done | M402, M403 | | E22 | F18 | | [M404-geometry-solver.md](PLAN/MILESTONES/M404-geometry-solver.md) |
| M615 | Geometry Loops UAT Round 1 | done | - | bosley-executor | E22 | F18 | | [M615-geometry-loops-uat-round-1.md](PLAN/MILESTONES/M615-geometry-loops-uat-round-1.md) |
| M405 | Particle Solver Core | done | M404, M359 | bosley-executor-2 | E22 | F19 | | [M405-particle-solver-core.md](PLAN/MILESTONES/M405-particle-solver-core.md) |
| M406 | Particle Forces And Wrangle | done | M405, M360 | natron-executor-2 | E22 | F19 | | [M406-particle-forces-and-wrangle.md](PLAN/MILESTONES/M406-particle-forces-and-wrangle.md) |
| M407 | Particle Collisions | done | M405, M418 | natron-executor-2 | E22 | F19 | | [M407-particle-collisions.md](PLAN/MILESTONES/M407-particle-collisions.md) |
| M408 | Kernel Language GPU Backend | done | M360 | | E22 | F19 | | [M408-kernel-language-gpu-backend.md](PLAN/MILESTONES/M408-kernel-language-gpu-backend.md) |
| M409 | Particle GPU Path | done | M406, M407, M408 | natron-executor-2 | E22 | F19 | | [M409-particle-gpu-path.md](PLAN/MILESTONES/M409-particle-gpu-path.md) |
| M412 | 2D Image Particles | done | M405, M406 | natron-executor-2 | E22 | F19 | | [M412-2d-image-particles.md](PLAN/MILESTONES/M412-2d-image-particles.md) |
| M410 | ~~2D Fluid Solver Core~~ | cancelled | M190 | natron-executor-6 | E22 | F20 | | [M410-2d-fluid-solver-core.md](PLAN/MILESTONES/M410-2d-fluid-solver-core.md) |
| M411 | ~~2D Fluid Fire And Controls~~ | cancelled | M410 | natron-executor-6 | E22 | F20 | | [M411-2d-fluid-fire-and-controls.md](PLAN/MILESTONES/M411-2d-fluid-fire-and-controls.md) |
| M420 | Spline Curve Primitive | done | M358, M376 | bosley-executor-2 | E9 | F21 | | [M420-spline-curve-primitive.md](PLAN/MILESTONES/M420-spline-curve-primitive.md) |
| M421 | Stroke Keyframe Indicators | done | M261, M305, M272 | | E10 | | | [M421-stroke-keyframe-indicators.md](PLAN/MILESTONES/M421-stroke-keyframe-indicators.md) |
| M424 | Python setExpression Refreshes The Viewer | done | - | bosley-native-nodes | E10 | | | [M424-python-set-expression-refreshes-viewer.md](PLAN/MILESTONES/M424-python-set-expression-refreshes-viewer.md) |
| M422 | Snap Viewer Wheel Zoom | done | - | | E10 |  F29 | | [M422-snap-viewer-wheel-zoom.md](PLAN/MILESTONES/M422-snap-viewer-wheel-zoom.md) |
| M413 | Geometry Modeling Ops | done | M359, M420 | bosley-executor-2 | E9 | F21 | | [M413-geometry-modeling-ops.md](PLAN/MILESTONES/M413-geometry-modeling-ops.md) |
| M415 | Geometry Attribute Ops | done | M359, M360, M402 | bosley-executor-2 | E9 | F21 | | [M415-geometry-attribute-ops.md](PLAN/MILESTONES/M415-geometry-attribute-ops.md) |
| M414 | Geometry Advanced Modeling | done | M359, M415 | bosley-executor-2 | E9 | F21 | | [M414-geometry-advanced-modeling.md](PLAN/MILESTONES/M414-geometry-advanced-modeling.md) |
| M416 | Geometry Deformers And Time | done | M359, M415 | bosley-executor-2 | E9 | F21 | | [M416-geometry-deformers-and-time.md](PLAN/MILESTONES/M416-geometry-deformers-and-time.md) |
| M417 | VDB Volume Primitive | done | M358 | bosley-executor | E9 | F22 | | [M417-vdb-volume-primitive.md](PLAN/MILESTONES/M417-vdb-volume-primitive.md) |
| M418 | VDB Conversion Ops | done | M417 | bosley-executor | E9 | F22 | | [M418-vdb-conversion-ops.md](PLAN/MILESTONES/M418-vdb-conversion-ops.md) |
| M419 | VDB SDF Ops And Wrangle | done | M418, M360 |  | E9 | F22 | | [M419-vdb-sdf-ops-and-wrangle.md](PLAN/MILESTONES/M419-vdb-sdf-ops-and-wrangle.md) |
| M376 | Geometry Display | done | M328, M358 | | E9 | F15 | | [M376-geometry-display.md](PLAN/MILESTONES/M376-geometry-display.md) |
| M377 | Readable CI Names | done | - | bosley-native-nodes | E2 | | | [M377-readable-ci-names.md](PLAN/MILESTONES/M377-readable-ci-names.md) |
| M378 | Scene Render Test Stability | done | - | bosley-native-nodes | E9 | | | [M378-scene-render-test-stability.md](PLAN/MILESTONES/M378-scene-render-test-stability.md) |
| M379 | GpuContext Test Segfault | done | - | bosley-native-nodes | E5 | | | [M379-gpucontext-test-segfault.md](PLAN/MILESTONES/M379-gpucontext-test-segfault.md) |
| M380 | Blocking Scheduler Aborts | done | - | bosley-native-nodes | E14 | | | [M380-blocking-scheduler-aborts.md](PLAN/MILESTONES/M380-blocking-scheduler-aborts.md) |
| M381 | Deferred Matching Coverage | done | M331 | bosley-native-nodes | E9 | F4 | | [M381-deferred-matching-coverage.md](PLAN/MILESTONES/M381-deferred-matching-coverage.md) |
| M382 | Nucleon Logo And Artwork | done | - | natron-art-design | E20 | F17 | | [M382-nucleon-logo-and-artwork.md](PLAN/MILESTONES/M382-nucleon-logo-and-artwork.md) |
| M383 | Rename Script And Guard | done | - | natron-executor-3 | E20 | F17 | | [M383-rename-script-and-guard.md](PLAN/MILESTONES/M383-rename-script-and-guard.md) |
| M384 | Plugin Forks Rename | done | M383 | natron-executor-3 | E20 | F17 | | [M384-plugin-forks-rename.md](PLAN/MILESTONES/M384-plugin-forks-rename.md) |
| M385 | OpenNucleon Code Rename | todo | M157, M383, M384 |  | E20 | F17 | | [M385-opennucleon-code-rename.md](PLAN/MILESTONES/M385-opennucleon-code-rename.md) |
| M386 | Nucleon Branding And Packaging | todo | M382, M385 |  | E20 | F17 | | [M386-nucleon-branding-and-packaging.md](PLAN/MILESTONES/M386-nucleon-branding-and-packaging.md) |
| M387 | Dev Infrastructure Rename | todo | M385 |  | E20 | F17 | | [M387-dev-infrastructure-rename.md](PLAN/MILESTONES/M387-dev-infrastructure-rename.md) |
| M388 | Docs Site Scaffold | doing | - | natron-executor-3 | E21 | | response | [M388-docs-site-scaffold.md](PLAN/MILESTONES/M388-docs-site-scaffold.md) |
| M389 | Node Reference Export | todo | M388 |  | E21 | | | [M389-node-reference-export.md](PLAN/MILESTONES/M389-node-reference-export.md) |
| M390 | Python API Reference | todo | M388 |  | E21 | | | [M390-python-api-reference.md](PLAN/MILESTONES/M390-python-api-reference.md) |
| M391 | In-App Docs Bundle | todo | M386, M389, M390 |  | E21 | | | [M391-in-app-docs-bundle.md](PLAN/MILESTONES/M391-in-app-docs-bundle.md) |
| M392 | Docs Publishing | todo | M387, M389, M390, M394 |  | E21 | | | [M392-docs-publishing.md](PLAN/MILESTONES/M392-docs-publishing.md) |
| M393 | Landing Site | todo | M382, M388 |  | E21 | | | [M393-landing-site.md](PLAN/MILESTONES/M393-landing-site.md) |
| M394 | Release Versioning | todo | M386, M387 |  | E21 | | | [M394-release-versioning.md](PLAN/MILESTONES/M394-release-versioning.md) |
| M395 | Release Notes 1.0 | todo | M388, M394 |  | E21 | | | [M395-release-notes-1-0.md](PLAN/MILESTONES/M395-release-notes-1-0.md) |
| M396 | Release 1.0 Cut | todo | M391, M392, M393, M394, M395 |  | E21 | | | [M396-release-1-0-cut.md](PLAN/MILESTONES/M396-release-1-0-cut.md) |
| M397 | Label Resize Keeps Node Top-Centre | done | - | | E10 | | | [M397-label-resize-keeps-node-top-centre.md](PLAN/MILESTONES/M397-label-resize-keeps-node-top-centre.md) |
| M398 | Cycles Offline Render After Scene Edits | done | - | bosley-native-nodes | E9 | |  | [M398-cycles-offline-render-after-scene-edits.md](PLAN/MILESTONES/M398-cycles-offline-render-after-scene-edits.md) |
| M399 | Node Creation Keys And Speed | done | M118 | bosley-native-nodes | E10 | | | [M399-node-creation-keys-and-speed.md](PLAN/MILESTONES/M399-node-creation-keys-and-speed.md) |
| M21 | Deep Tier-2 Nodes | done | M18, M60 | natron-executor-4 | E8 | F23 | | [M21-deep-tier2-and-bridges.md](PLAN/MILESTONES/M21-deep-tier2-and-bridges.md) |
| M691 | Deep Hue Matrix Lookup | done | M21 | natron-executor-4 | E8 | F23 | | [M691-deep-hue-matrix-lookup.md](PLAN/MILESTONES/M691-deep-hue-matrix-lookup.md) |
| M692 | Deep Mattes And Noise | done | M21 | natron-executor-4 | E8 | F23 | | [M692-deep-mattes-and-noise.md](PLAN/MILESTONES/M692-deep-mattes-and-noise.md) |
| M693 | Deep Channel And Merge Utilities | done | - | natron-executor-4 | E8 | F23 | | [M693-deep-channel-and-merge-utilities.md](PLAN/MILESTONES/M693-deep-channel-and-merge-utilities.md) |
| M694 | Deep World And Sample Tools | done | - | natron-executor-4 | E8 | F23 | | [M694-deep-world-and-sample-tools.md](PLAN/MILESTONES/M694-deep-world-and-sample-tools.md) |
| M695 | Deep Slice And Merge Holdout | done | M21 | natron-executor-4 | E8 | F23 | | [M695-deep-slice-and-merge-holdout.md](PLAN/MILESTONES/M695-deep-slice-and-merge-holdout.md) |
| M51 | Native Deep Filtering | done | M18, M60 | natron-executor-4 | E8 | F23 | | [M51-deep-filtering-opendcx.md](PLAN/MILESTONES/M51-deep-filtering-opendcx.md) |
| M32 | Deep Sample Node | done | M18, M60, M692 | natron-executor-4 | E8 | F23 | | [M32-deep-sample-node.md](PLAN/MILESTONES/M32-deep-sample-node.md) |
| M93 | Serialization Boundary | done | - | slate-ferret | E7 | | | [M93-serialization-boundary.md](PLAN/MILESTONES/M93-serialization-boundary.md) |
| M100 | Content Node Hashing | done | M93 | bosley-native-nodes | E7 | | | [M100-content-node-hashing.md](PLAN/MILESTONES/M100-content-node-hashing.md) |
| M16 | Project Format Redesign | done | M93 | bosley-native-nodes | E7 | | | [M16-project-file-format-redesign.md](PLAN/MILESTONES/M16-project-file-format-redesign.md) |
| M114 | Global Undo Correctness | done | M93 | bosley-native-nodes | E7 | | | [M114-global-undo-correctness.md](PLAN/MILESTONES/M114-global-undo-correctness.md) |
| M102 | Graph Edit Operations | done | M16 | bosley-native-nodes | E7 | | | [M102-graph-edit-operations.md](PLAN/MILESTONES/M102-graph-edit-operations.md) |
| M103 | Graph Diff And Merge | done | M102 |  | E12 | F33 | | [M103-graph-diff-and-merge.md](PLAN/MILESTONES/M103-graph-diff-and-merge.md) |
| M104 | Merge Resolution UI | done | M103 | | E12 | F33 | | [M104-merge-resolution-ui.md](PLAN/MILESTONES/M104-merge-resolution-ui.md) |
| M105 | Live Session Core | done | M102 | | E11 | F5 | | [M105-live-session-core.md](PLAN/MILESTONES/M105-live-session-core.md) |
| M106 | Live Session Presence And Undo | done | M105 | | E11 | F5 | | [M106-live-session-presence-and-undo.md](PLAN/MILESTONES/M106-live-session-presence-and-undo.md) |
| M70 | RFV Declaration And Storage | done | - |  | E13 | | | [M70-rfv-declaration-and-storage.md](PLAN/MILESTONES/M70-rfv-declaration-and-storage.md) |
| M71 | RFV Render Context | done | M70, M178 |  | E13 | | | [M71-rfv-render-context.md](PLAN/MILESTONES/M71-rfv-render-context.md) |
| M72 | RFV Integration And UAT | done | M71 | bosley-native-nodes | E13 | | | [M72-rfv-integration-and-uat.md](PLAN/MILESTONES/M72-rfv-integration-and-uat.md) |
| M92 | Linked Nodes | done | M24 | bosley-native-nodes | E10 | | | [M92-linked-nodes.md](PLAN/MILESTONES/M92-linked-nodes.md) |
| M95 | Knob Cleanup And Keyer Redesign | done | M69, M76, M137 | bosley-native-nodes | E3 | | | [M95-knob-cleanup-and-keyer-redesign.md](PLAN/MILESTONES/M95-knob-cleanup-and-keyer-redesign.md) |
| M96 | Weighted Curve Tangents | done | M93, M16 | bosley-native-nodes | E7 | | | [M96-weighted-curve-tangents.md](PLAN/MILESTONES/M96-weighted-curve-tangents.md) |
| M97 | ~~Value-Based Node Hashing~~ | cancelled | - |  | E7 | | | [M97-value-based-node-hashing.md](PLAN/MILESTONES/M97-value-based-node-hashing.md) |
| M94 | Delete Unused Maintainer Skill | done | - | bosley-native-nodes | E2 | | | [M94-delete-unused-maintainer-skill.md](PLAN/MILESTONES/M94-delete-unused-maintainer-skill.md) |
| M115 | Build Speed And Artifact Size | done | - | bosley-native-nodes | E2 | | | [M115-build-speed-and-artifact-size.md](PLAN/MILESTONES/M115-build-speed-and-artifact-size.md) |
| M113 | Native Warp Nodes | done | M120, M56 | bosley-native-nodes | E3 | | | [M113-native-node-rewrites-continued.md](PLAN/MILESTONES/M113-native-node-rewrites-continued.md) |
| M120 | Native Node Port Kit | done | M85, M137 | bosley-native-nodes | E3 | | | [M120-native-node-port-kit.md](PLAN/MILESTONES/M120-native-node-port-kit.md) |
| M121 | Native Routing And Mix | done | M120, M101, M137 | bosley-native-nodes | E3 | | | [M121-native-routing-and-mix.md](PLAN/MILESTONES/M121-native-routing-and-mix.md) |
| M122 | Native Colour Utilities | done | M120, M137 |  | E3 | | | [M122-native-colour-utilities.md](PLAN/MILESTONES/M122-native-colour-utilities.md) |
| M123 | Native Sharpen And Glow | done | M120 |  | E3 | | | [M123-native-sharpen-and-glow.md](PLAN/MILESTONES/M123-native-sharpen-and-glow.md) |
| M124 | Native Time Remaps | done | M120 | bosley-native-nodes | E3 | | | [M124-native-time-remaps.md](PLAN/MILESTONES/M124-native-time-remaps.md) |
| M125 | Native Multi-Frame Nodes | done | M124 | bosley-native-nodes | E3 | | | [M125-native-multi-frame-nodes.md](PLAN/MILESTONES/M125-native-multi-frame-nodes.md) |
| M126 | Runtime GPU Shaders | done | M85 | gpu | E5 | | | [M126-runtime-gpu-shaders.md](PLAN/MILESTONES/M126-runtime-gpu-shaders.md) |
| M127 | Native OCIO Nodes | done | M120, M126, M107 |  | E3 | | | [M127-native-ocio-nodes.md](PLAN/MILESTONES/M127-native-ocio-nodes.md) |
| M128 | Native Shape Generators | done | M120 | bosley-native-nodes | E3 | | | [M128-native-shape-generators.md](PLAN/MILESTONES/M128-native-shape-generators.md) |
| M129 | Clean-Sheet Noise Node | done | M120 |  | E3 | | | [M129-clean-sheet-noise-node.md](PLAN/MILESTONES/M129-clean-sheet-noise-node.md) |
| M130 | Native Edge-Preserving And Directional Filters | done | M120 | bosley-native-nodes | E3 | |  | [M130-native-edge-preserving-and-directional-filters.md](PLAN/MILESTONES/M130-native-edge-preserving-and-directional-filters.md) |
| M131 | Native Defocus Family | done | M120 |  | E3 | | | [M131-native-defocus-family.md](PLAN/MILESTONES/M131-native-defocus-family.md) |
| M132 | Native Lens Distortion | done | M113 |  | E3 | | | [M132-native-lens-distortion.md](PLAN/MILESTONES/M132-native-lens-distortion.md) |
| M133 | ZDefocus Lens Aberrations | done | M131 | bosley-native-nodes | E3 | | | [M133-zdefocus-lens-aberrations.md](PLAN/MILESTONES/M133-zdefocus-lens-aberrations.md) |
| M117 | GUI Perf Harness And Baseline | done | - | bosley-native-nodes | E10 | | | [M117-gui-perf-harness-and-baseline.md](PLAN/MILESTONES/M117-gui-perf-harness-and-baseline.md) |
| M118 | Large Graph GUI Responsiveness | done | M117, M56 |  | E10 | | | [M118-large-graph-gui-responsiveness.md](PLAN/MILESTONES/M118-large-graph-gui-responsiveness.md) |
| M119 | Trackball Panel Layout | done | M56, M69 | bosley-native-nodes | E10 | | | [M119-trackball-panel-layout.md](PLAN/MILESTONES/M119-trackball-panel-layout.md) |
| M134 | Output Picker Pixel Aspect | done | - | bosley-native-nodes | E10 | | | [M134-output-picker-pixel-aspect.md](PLAN/MILESTONES/M134-output-picker-pixel-aspect.md) |
| M135 | Flaky Test Fixes | done | - | bosley-native-nodes | E2 | | | [M135-pool-sharing-flake-fix.md](PLAN/MILESTONES/M135-pool-sharing-flake-fix.md) |
| M136 | Edge Policy Investigation | done | M167 |  | E3 | |  | [M136-edge-policy-investigation.md](PLAN/MILESTONES/M136-edge-policy-investigation.md) |
| M137 | Native Base Class Flexibility | done | - | bosley-native-nodes | E3 | | | [M137-native-base-class-flexibility.md](PLAN/MILESTONES/M137-native-base-class-flexibility.md) |
| M138 | GUI Papercuts | done | - | bosley-native-nodes | E10 | | | [M138-gui-papercuts.md](PLAN/MILESTONES/M138-gui-papercuts.md) |
| M139 | Blur In-Graph Overhead | todo | M90, M137 |  | E6 | | | [M139-blur-in-graph-overhead.md](PLAN/MILESTONES/M139-blur-in-graph-overhead.md) |
| M140 | Native Metadata Utilities | done | M77, M120 | misty-marten | E3 | | | [M140-native-metadata-utilities.md](PLAN/MILESTONES/M140-native-metadata-utilities.md) |
| M141 | Complete Local Build Environment | done | - | bosley-native-nodes | E2 | | | [M141-complete-local-build-environment.md](PLAN/MILESTONES/M141-complete-local-build-environment.md) |
| M142 | Atomic Project Save | done | - | bosley-native-nodes | E7 | | | [M142-atomic-project-save.md](PLAN/MILESTONES/M142-atomic-project-save.md) |
| M143 | Bundled Plugin Bug Fixes | done | M100 | bosley-native-nodes | E3 | | | [M143-bundled-plugin-bug-fixes.md](PLAN/MILESTONES/M143-bundled-plugin-bug-fixes.md) |
| M144 | ~~Render-Thread Metadata Refresh~~ | cancelled | M100 |  | E14 | | | [M144-render-thread-metadata-refresh.md](PLAN/MILESTONES/M144-render-thread-metadata-refresh.md) |
| M145 | OFX Fork Plugin Purge | done | M113, M121, M122, M123, M124, M125, M127, M128, M129, M130, M132, M140, M143 | natron-executor-6 | E3 | | | [M145-ofx-fork-plugin-purge.md](PLAN/MILESTONES/M145-ofx-fork-plugin-purge.md) |
| M146 | Roto Hosting For Any Node | done | M137 | bosley-native-nodes | E14 | | | [M146-roto-hosting-for-any-node.md](PLAN/MILESTONES/M146-roto-hosting-for-any-node.md) |
| M147 | SplineWarp Node Core | done | M146, M113, M120, M137 | bosley-native-nodes | E3 | | | [M147-splinewarp-node-core.md](PLAN/MILESTONES/M147-splinewarp-node-core.md) |
| M148 | SplineWarp Viewer Tools | done | M147 | bosley-native-nodes | E3 | | | [M148-splinewarp-viewer-tools.md](PLAN/MILESTONES/M148-splinewarp-viewer-tools.md) |
| M149 | SplineWarp Mesh Solver | done | M147 | bosley-native-nodes | E3 | | | [M149-splinewarp-mesh-solver.md](PLAN/MILESTONES/M149-splinewarp-mesh-solver.md) |
| M150 | SplineWarp GPU Kernel | done | M147 | bosley-native-nodes | E3 | | | [M150-splinewarp-gpu-kernel.md](PLAN/MILESTONES/M150-splinewarp-gpu-kernel.md) |
| M151 | SplineWarp Motion Blur | done | M147, M150 | bosley-native-nodes | E3 | | | [M151-splinewarp-motion-blur.md](PLAN/MILESTONES/M151-splinewarp-motion-blur.md) |
| M152 | Curve Track Links And Roto Copy | done | M148 | bosley-native-nodes | E3 | | | [M152-curve-track-links-and-roto-copy.md](PLAN/MILESTONES/M152-curve-track-links-and-roto-copy.md) |
| M153 | Distortion Concatenation | done | M147, M113, M433, M179 |  | E14 | F25 | | [M153-distortion-concatenation.md](PLAN/MILESTONES/M153-distortion-concatenation.md) |
| M154 | Fresh Buffer Page Zeroing | done | M109 | gpu | E5 | | | [M154-fresh-buffer-page-zeroing.md](PLAN/MILESTONES/M154-fresh-buffer-page-zeroing.md) |
| M155 | Per-Suite Test Processes | done | - | bosley-native-nodes | E2 | | | [M155-per-suite-test-processes.md](PLAN/MILESTONES/M155-per-suite-test-processes.md) |
| M156 | GPU Download Throughput In Comps | done | M109 | gpu | E5 | | | [M156-gpu-download-throughput-in-comps.md](PLAN/MILESTONES/M156-gpu-download-throughput-in-comps.md) |
| M157 | Relicense To GPLv3 Or Later | todo | - |  | E2 | F17 | | [M157-relicense-to-gplv3-or-later.md](PLAN/MILESTONES/M157-relicense-to-gplv3-or-later.md) |
| M158 | Node Toolbar As Menu | done | - | bosley-native-nodes | E10 | | | [M158-node-toolbar-as-menu.md](PLAN/MILESTONES/M158-node-toolbar-as-menu.md) |
| M161 | Startup Compositor Crash | done | - | bosley-native-nodes | E10 | | | [M161-startup-compositor-crash.md](PLAN/MILESTONES/M161-startup-compositor-crash.md) |
| M170 | Engine Render Races | done | - | bosley-native-nodes | E14 | | | [M170-engine-render-races.md](PLAN/MILESTONES/M170-engine-render-races.md) |
| M162 | OFX CUDA And OpenCL Suites | todo | M86 |  | E5 | | | [M162-ofx-cuda-and-opencl-suites.md](PLAN/MILESTONES/M162-ofx-cuda-and-opencl-suites.md) |
| M171 | GPU Correctness Fixes | done | - | gpu | E5 | | | [M171-gpu-correctness-fixes.md](PLAN/MILESTONES/M171-gpu-correctness-fixes.md) |
| M163 | Incremental Bezier Edits | done | - | bosley-native-nodes | E6 | | | [M163-incremental-bezier-edits.md](PLAN/MILESTONES/M163-incremental-bezier-edits.md) |
| M164 | Viewer Node Knobs | done | M16, M107 | bosley-native-nodes | E3 | | | [M164-viewer-node-knobs.md](PLAN/MILESTONES/M164-viewer-node-knobs.md) |
| M165 | Rich Viewer Overlays | done | M80 | misty-marten | E3 | | | [M165-rich-viewer-overlays.md](PLAN/MILESTONES/M165-rich-viewer-overlays.md) |
| M166 | Non-Float Plane Model | todo | - |  | E14 | | | [M166-non-float-plane-model.md](PLAN/MILESTONES/M166-non-float-plane-model.md) |
| M172 | GL Widget Context Loss | done | - | bosley-native-nodes | E10 | | | [M172-gl-widget-context-loss.md](PLAN/MILESTONES/M172-gl-widget-context-loss.md) |
| M167 | Per-Frame Node Metadata | done | M100 |  | E14 | | | [M167-per-frame-node-metadata.md](PLAN/MILESTONES/M167-per-frame-node-metadata.md) |
| M168 | NVIDIA Viewer Hand-off Validation | done | M107, M91 | bosley-faux | E5 | | | [M168-nvidia-viewer-hand-off-validation.md](PLAN/MILESTONES/M168-nvidia-viewer-hand-off-validation.md) |
| M169 | Pipelined Strip Member Timing | done | M107, M91 | bosley-faux | E5 | | | [M169-pipelined-strip-member-timing.md](PLAN/MILESTONES/M169-pipelined-strip-member-timing.md) |
| M173 | Global Mode For Value Knobs | done | M119 | bosley-native-nodes | E10 | |  | [M173-global-mode-for-value-knobs.md](PLAN/MILESTONES/M173-global-mode-for-value-knobs.md) |
| M174 | Wayland Support | blocked | - |  | E1 | | | [M174-wayland-support.md](PLAN/MILESTONES/M174-wayland-support.md) |
| M175 | Build Script Jobs And Test Legs | done | - | bosley-native-nodes | E2 | | | [M175-build-script-jobs-and-test-legs.md](PLAN/MILESTONES/M175-build-script-jobs-and-test-legs.md) |
| M176 | Splice-Vertical Regression | done | - |  | E10 | | | [M176-splice-vertical-regression.md](PLAN/MILESTONES/M176-splice-vertical-regression.md) |
| M178 | Render Context Core | done | M167 |  | E13 | | | [M178-render-context-core.md](PLAN/MILESTONES/M178-render-context-core.md) |
| M179 | Render Graph Continuation | done | M178 | | E6 | | | [M179-render-graph-continuation.md](PLAN/MILESTONES/M179-render-graph-continuation.md) |
| M180 | Loop Block Core | done | M178 | bosley-native-nodes | E15 | | | [M180-loop-block-core.md](PLAN/MILESTONES/M180-loop-block-core.md) |
| M181 | Loop Drivers And UI | done | M180, M71 | bosley-native-nodes | E15 | | | [M181-loop-drivers-and-ui.md](PLAN/MILESTONES/M181-loop-drivers-and-ui.md) |
| M182 | Loop Feedback | done | M180 | bosley-native-nodes | E15 | | | [M182-loop-feedback.md](PLAN/MILESTONES/M182-loop-feedback.md) |
| M183 | Loop Map Blend | done | M180, M179, M184 | | E15 | F14 | | [M183-loop-map-blend.md](PLAN/MILESTONES/M183-loop-map-blend.md) |
| M184 | Variable-Size Filter Kit | done | M120, M137 | gpu | E15 | | | [M184-variable-size-filter-kit.md](PLAN/MILESTONES/M184-variable-size-filter-kit.md) |
| M185 | Variable Warps | done | M113, M184 |  | E15 | | | [M185-variable-warps.md](PLAN/MILESTONES/M185-variable-warps.md) |
| M186 | Exact IDefocus | done | M131, M184 | bosley-native-nodes | E15 | | | [M186-exact-idefocus.md](PLAN/MILESTONES/M186-exact-idefocus.md) |
| M187 | Variable Sharpen And Glow | blocked | M123, M184 |  | E15 | | | [M187-variable-sharpen-and-glow.md](PLAN/MILESTONES/M187-variable-sharpen-and-glow.md) |
| M188 | Variable Median And DirBlur | blocked | M130, M184 |  | E15 | | | [M188-variable-median-and-dirblur.md](PLAN/MILESTONES/M188-variable-median-and-dirblur.md) |
| M189 | Make I-Node Action | done | M183, M184, M181 | | E15 | F14 | | [M189-make-i-node-action.md](PLAN/MILESTONES/M189-make-i-node-action.md) |
| M190 | Cross-Frame Feedback | done | M182 | bosley-native-nodes | E15 | | | [M190-cross-frame-feedback.md](PLAN/MILESTONES/M190-cross-frame-feedback.md) |
| M191 | Native VectorBlur | done | M120, M137 | bosley-native-nodes | E3 | | | [M191-native-vectorblur.md](PLAN/MILESTONES/M191-native-vectorblur.md) |
| M177 | Renders Isolated From Edits | done | M167 |  | E14 | | | [M177-renders-isolated-from-edits.md](PLAN/MILESTONES/M177-renders-isolated-from-edits.md) |
| M192 | Reliable Pipe Pick-Up | done | - |  | E10 | | | [M192-reliable-pipe-pick-up.md](PLAN/MILESTONES/M192-reliable-pipe-pick-up.md) |
| M193 | Pipe Hint Highlight Colour | done | M176 |  | E10 | | | [M193-pipe-hint-highlight-colour.md](PLAN/MILESTONES/M193-pipe-hint-highlight-colour.md) |
| M194 | Kiss Connections | done | M192, M193 | bosley-native-nodes | E10 | | | [M194-kiss-connections.md](PLAN/MILESTONES/M194-kiss-connections.md) |
| M195 | Shake And Cut Disconnect | done | M194 | bosley-native-nodes | E10 | | | [M195-shake-and-cut-disconnect.md](PLAN/MILESTONES/M195-shake-and-cut-disconnect.md) |
| M196 | Copy-Compute Contention | done | M156 | gpu | E5 | | | [M196-copy-compute-contention.md](PLAN/MILESTONES/M196-copy-compute-contention.md) |
| M197 | Python Undo Step API | done | M114 | bosley-native-nodes | E7 | | | [M197-python-undo-step-api.md](PLAN/MILESTONES/M197-python-undo-step-api.md) |
| M198 | RenderEngine On Node | todo | M177 |  | E14 | | | [M198-renderengine-on-node.md](PLAN/MILESTONES/M198-renderengine-on-node.md) |
| M199 | Remove Legacy Scheduler | done | - | | E14 | | | [M199-remove-legacy-scheduler.md](PLAN/MILESTONES/M199-remove-legacy-scheduler.md) |
| M200 | Folded Knob Shared Storage | todo | - |  | E14 | | | [M200-folded-knob-shared-storage.md](PLAN/MILESTONES/M200-folded-knob-shared-storage.md) |
| M201 | Trimap Removal | done | M199 | natron-executor-5 | E14 | | | [M201-trimap-removal.md](PLAN/MILESTONES/M201-trimap-removal.md) |
| M202 | Clean-Hash Cache Stores | done | M167 | bosley-native-nodes | E14 | | | [M202-clean-hash-cache-stores.md](PLAN/MILESTONES/M202-clean-hash-cache-stores.md) |
| M203 | ONNX Inference Backend | done | - |  | E16 | | | [M203-onnx-inference-backend.md](PLAN/MILESTONES/M203-onnx-inference-backend.md) |
| M204 | AI Model Manager | done | M203 | bosley-native-nodes | E16 | | | [M204-ai-model-manager.md](PLAN/MILESTONES/M204-ai-model-manager.md) |
| M205 | Object Mask To Roto | done | M203, M204, M146 | bosley-native-nodes | E16 | | | [M205-object-mask-to-roto.md](PLAN/MILESTONES/M205-object-mask-to-roto.md) |
| M206 | Neural Raw Denoise | done | M203, M204 | misty-marten | E16 | | | [M206-neural-raw-denoise.md](PLAN/MILESTONES/M206-neural-raw-denoise.md) |
| M207 | Neural Denoise | done | M203, M204 | bosley-native-nodes | E16 | | | [M207-neural-denoise.md](PLAN/MILESTONES/M207-neural-denoise.md) |
| M208 | Neural Upscale | done | M203, M204, M207 | bosley-native-nodes | E16 | | | [M208-neural-upscale.md](PLAN/MILESTONES/M208-neural-upscale.md) |
| M209 | Edge-Aware Filter Library | done | - | bosley-native-nodes | E17 | | | [M209-edge-aware-filter-library.md](PLAN/MILESTONES/M209-edge-aware-filter-library.md) |
| M210 | Profiled Denoise | done | M209 |  | E17 | | | [M210-profiled-denoise.md](PLAN/MILESTONES/M210-profiled-denoise.md) |
| M211 | Wavelet Retouch | done | M209, M146 | bosley-native-nodes | E17 | | | [M211-wavelet-retouch.md](PLAN/MILESTONES/M211-wavelet-retouch.md) |
| M212 | Tone Equalizer | done | M209 | bosley-native-nodes | E17 | | | [M212-tone-equalizer.md](PLAN/MILESTONES/M212-tone-equalizer.md) |
| M213 | Contrast And Texture | done | M209 |  | E17 | | | [M213-contrast-and-texture.md](PLAN/MILESTONES/M213-contrast-and-texture.md) |
| M214 | Colour Balance RGB | done | - | bosley-native-nodes | E17 | | | [M214-colour-balance-rgb.md](PLAN/MILESTONES/M214-colour-balance-rgb.md) |
| M215 | Colour Equalizer | done | M209, M214 | bosley-native-nodes | E17 | | | [M215-colour-equalizer.md](PLAN/MILESTONES/M215-colour-equalizer.md) |
| M216 | Auto-Straighten | done | - | bosley-native-nodes | E17 | | | [M216-auto-straighten.md](PLAN/MILESTONES/M216-auto-straighten.md) |
| M217 | VectorGenerator Node | done | M124 | bosley-native-nodes | E18 | F8 | | [M217-vectorgenerator-node.md](PLAN/MILESTONES/M217-vectorgenerator-node.md) |
| M218 | VectorGenerator GPU | done | M217, M124 | | E18 | F8 | | [M218-vectorgenerator-gpu.md](PLAN/MILESTONES/M218-vectorgenerator-gpu.md) |
| M219 | Curves Follow Vectors | done | M217, M146 | | E18 | F8 | | [M219-curves-follow-vectors.md](PLAN/MILESTONES/M219-curves-follow-vectors.md) |
| M220 | SplineWarp Follow Vectors | done | M219, M148 | bosley-native-nodes | E18 | F8 | | [M220-splinewarp-follow-vectors.md](PLAN/MILESTONES/M220-splinewarp-follow-vectors.md) |
| M221 | Neural Optical Flow | done | M217, M203, M204 | bosley-native-nodes | E16 | F8 | | [M221-neural-optical-flow.md](PLAN/MILESTONES/M221-neural-optical-flow.md) |
| M222 | User Control Of GPU Placement | done | M132 | natron-executor-2 | E5 | |  | [M222-user-control-of-gpu-placement.md](PLAN/MILESTONES/M222-user-control-of-gpu-placement.md) |
| M223 | Read And Write Knob Cleanup | done | M167 | bosley-native-nodes | E3 | | | [M223-read-and-write-knob-cleanup.md](PLAN/MILESTONES/M223-read-and-write-knob-cleanup.md) |
| M224 | Fluid Roto And RotoPaint Interaction | done | M146, M117 | misty-marten | E6 | | | [M224-fluid-roto-and-rotopaint-interaction.md](PLAN/MILESTONES/M224-fluid-roto-and-rotopaint-interaction.md) |
| M225 | ~~Clean Shutdown And Memory Release~~ | cancelled | - |  | E14 | | | [M225-clean-shutdown-and-memory-release.md](PLAN/MILESTONES/M225-clean-shutdown-and-memory-release.md) |
| M260 | Cache Invalidation Follow-ups | done | M242 | bosley-native-nodes | E14 | | | [M260-cache-invalidation-follow-ups.md](PLAN/MILESTONES/M260-cache-invalidation-follow-ups.md) |
| M261 | Roto Keyframes In Dope Sheet And Curve Editor | done | M163 | bosley-native-nodes | E6 | | | [M261-roto-keyframes-in-dope-sheet-and-curve-editor.md](PLAN/MILESTONES/M261-roto-keyframes-in-dope-sheet-and-curve-editor.md) |
| M268 | Edge-Aware Region Independence | done | M209, M210, M211, M212, M213, M215 | bosley-native-nodes | E17 | |  | [M268-edge-aware-region-independence.md](PLAN/MILESTONES/M268-edge-aware-region-independence.md) |
| M269 | Remote GUI Checks | done | - | bosley-native-nodes | E2 | | | [M269-remote-gui-checks.md](PLAN/MILESTONES/M269-remote-gui-checks.md) |
| M262 | Expression Benchmark For Large Graphs | done | - | | E14 | F12 | | [M262-expression-benchmark-large-graphs.md](PLAN/MILESTONES/M262-expression-benchmark-large-graphs.md) |
| M263 | Expression Interpreter Overhead | done | M262, M266 | natron-executor-5 | E14 | F12 | | [M263-expression-interpreter-overhead.md](PLAN/MILESTONES/M263-expression-interpreter-overhead.md) |
| M264 | Expression Result Cache | done | M263 | natron-executor-5 | E14 | F12 | | [M264-expression-result-cache.md](PLAN/MILESTONES/M264-expression-result-cache.md) |
| M265 | Native Expression Evaluator | blocked | M264 |  | E14 | | | [M265-native-expression-evaluator.md](PLAN/MILESTONES/M265-native-expression-evaluator.md) |
| M266 | Expression Namespace Spike | done | M262 | bosley-executor | E14 | F12 | | [M266-expression-namespace-spike.md](PLAN/MILESTONES/M266-expression-namespace-spike.md) |
| M267 | RFVSwitch Match Choice Button | done | M72 | bosley-native-nodes | E13 | | | [M267-rfvswitch-match-choice-button.md](PLAN/MILESTONES/M267-rfvswitch-match-choice-button.md) |
| M270 | Lanczos Sinc Resampling Filters | done | - | misty-marten | E3 | | | [M270-lanczos-sinc-resampling-filters.md](PLAN/MILESTONES/M270-lanczos-sinc-resampling-filters.md) |
| M271 | Persistent Message Test Failures | done | - | bosley-native-nodes | E14 | | | [M271-persistent-message-test-failures.md](PLAN/MILESTONES/M271-persistent-message-test-failures.md) |
| M272 | Script Writes To Selected Roto Shapes | done | - | bosley-native-nodes | E14 | | | [M272-script-writes-to-selected-roto-shapes.md](PLAN/MILESTONES/M272-script-writes-to-selected-roto-shapes.md) |
| M273 | RenderIsolation Exit Hang | done | - | bosley-native-nodes | E6 | | | [M273-renderisolation-exit-hang.md](PLAN/MILESTONES/M273-renderisolation-exit-hang.md) |
| M274 | SplineWarp Remaining Controls | done | M147, M148, M149, M150, M151 | bosley-native-nodes | E3 | | | [M274-splinewarp-remaining-controls.md](PLAN/MILESTONES/M274-splinewarp-remaining-controls.md) |
| M275 | Viewer Widget Editing | done | - | bosley-native-nodes | E10 | | | [M275-viewer-widget-editing.md](PLAN/MILESTONES/M275-viewer-widget-editing.md) |
| M276 | Upstream Reuse On Edits | done | M260 | misty-marten | E6 | F6 | | [M276-cache-responsiveness-audit.md](PLAN/MILESTONES/M276-cache-responsiveness-audit.md) |
| M300 | Unified Tiered Cache | done | M276 | bosley-native-nodes | E6 | F6 | | [M300-unified-tiered-cache.md](PLAN/MILESTONES/M300-unified-tiered-cache.md) |
| M301 | GPU Cache Tier | done | M300 | bosley-native-nodes | E6 | F6 | | [M301-gpu-cache-tier.md](PLAN/MILESTONES/M301-gpu-cache-tier.md) |
| M302 | Viewer Render State Cues | done | - | bosley-native-nodes | E6 | F6 | | [M302-viewer-render-state-cues.md](PLAN/MILESTONES/M302-viewer-render-state-cues.md) |
| M303 | Interactive Edit Latency | done | M301 | bosley-native-nodes | E6 | F6 | | [M303-interactive-edit-latency.md](PLAN/MILESTONES/M303-interactive-edit-latency.md) |
| M277 | Graph Creation And Insert | done | M192, M193 | bosley-native-nodes | E10 | | | [M277-graph-creation-and-insert.md](PLAN/MILESTONES/M277-graph-creation-and-insert.md) |
| M278 | Translucent Selection Highlight | done | M234 | | E9 | | | [M278-translucent-selection-highlight.md](PLAN/MILESTONES/M278-translucent-selection-highlight.md) |
| M279 | Utility Renderer Foundation | done | M248 | bosley-native-nodes | E19 | F7 | | [M279-utility-renderer-foundation.md](PLAN/MILESTONES/M279-utility-renderer-foundation.md) |
| M280 | Utility Renderer GPU Path | done | M279, M253 | bosley-native-nodes | E19 | F7 | | [M280-utility-renderer-gpu-path.md](PLAN/MILESTONES/M280-utility-renderer-gpu-path.md) |
| M281 | Utility Materials And Lights | done | M280, M233, M234 | bosley-native-nodes | E19 | F7 | | [M281-utility-materials-and-lights.md](PLAN/MILESTONES/M281-utility-materials-and-lights.md) |
| M283 | Utility Sampling And Motion Blur | done | M280, M253 | bosley-native-nodes | E19 | F7 | | [M283-utility-sampling-and-motion-blur.md](PLAN/MILESTONES/M283-utility-sampling-and-motion-blur.md) |
| M282 | Utility Reflection And Refraction | done | M281, M283 | | E19 | F7 | | [M282-utility-reflection-and-refraction.md](PLAN/MILESTONES/M282-utility-reflection-and-refraction.md) |
| M284 | Utility Renderer Subdivision | done | M280 |  | E19 | F7 | | [M284-utility-renderer-subdivision.md](PLAN/MILESTONES/M284-utility-renderer-subdivision.md) |
| M285 | Utility Renderer AOVs | done | M256, M282, M283 | natron-executor-5 | E19 | | | [M285-utility-renderer-aovs.md](PLAN/MILESTONES/M285-utility-renderer-aovs.md) |
| M286 | Utility Renderer Deep Output | done | M285 | natron-executor-5 | E19 | F24 | | [M286-utility-renderer-deep-output.md](PLAN/MILESTONES/M286-utility-renderer-deep-output.md) |
| M288 | Utility Renderer Projection Modes | done | M281, M283 | | E19 | F7 | | [M288-utility-renderer-projection-modes.md](PLAN/MILESTONES/M288-utility-renderer-projection-modes.md) |
| M290 | Native Cryptomatte Keyer | done | M285 | natron-executor-5 | E19 | | | [M290-native-cryptomatte-keyer.md](PLAN/MILESTONES/M290-native-cryptomatte-keyer.md) |
| M289 | Utility Adaptive Subdivision | done | M284 | natron-executor-5 | E19 | |  | [M289-utility-adaptive-subdivision.md](PLAN/MILESTONES/M289-utility-adaptive-subdivision.md) |
| M287 | Utility Renderer Displacement | done | M289 | natron-executor-4 | E19 | F57 | | [M287-utility-renderer-displacement.md](PLAN/MILESTONES/M287-utility-renderer-displacement.md) |
| M291 | Defocus Reference Harness | done | M131, M133 | | E24 | F13 | | [M291-defocus-reference-harness.md](PLAN/MILESTONES/M291-defocus-reference-harness.md) |
| M292 | Traced Lens Bokeh | done | M131, M133, M462, M463, M465 |  | E24 | F13 | | [M292-traced-lens-bokeh.md](PLAN/MILESTONES/M292-traced-lens-bokeh.md) |
| M293 | ZDefocus Debug Outputs | done | M131, M133 | | E3 | F13 | | [M293-zdefocus-debug-outputs.md](PLAN/MILESTONES/M293-zdefocus-debug-outputs.md) |
| M473 | Lens Camera And Focus Controls | done | M292 | | E24 | F13 | | [M473-lens-camera-and-focus-controls.md](PLAN/MILESTONES/M473-lens-camera-and-focus-controls.md) |
| M474 | Traced Lens Creative Aberrations | done | M292 | | E24 | F13 | | [M474-traced-lens-creative-aberrations.md](PLAN/MILESTONES/M474-traced-lens-creative-aberrations.md) |
| M475 | Aperture Maps And Front Filter | done | M292, M474 | | E24 | F13 | | [M475-aperture-maps-and-front-filter.md](PLAN/MILESTONES/M475-aperture-maps-and-front-filter.md) |
| M476 | Traced Anamorphic Bokeh | done | M292 | | E24 | F13 | | [M476-traced-anamorphic-bokeh.md](PLAN/MILESTONES/M476-traced-anamorphic-bokeh.md) |
| M477 | Lens Cross-Section Panel | done | M292, M473, M474, M476 | natron-executor-4 | E24 | F13 | | [M477-lens-cross-section-panel.md](PLAN/MILESTONES/M477-lens-cross-section-panel.md) |
| M478 | Cinema And Vintage Lens Prescriptions | done | M462, M463 | natron-executor-networked-1 | E24 | F13 |  | [M478-cinema-and-vintage-lens-prescriptions.md](PLAN/MILESTONES/M478-cinema-and-vintage-lens-prescriptions.md) |
| M294 | ZDefocus Engine Revisit | done | M291, M292, M293, M473, M474, M475, M476 | natron-executor-6 | E24 | F13 | | [M294-zdefocus-engine-revisit.md](PLAN/MILESTONES/M294-zdefocus-engine-revisit.md) |
| M479 | Lens Bokeh Parity Audit | done | M292, M294, M473, M474, M475, M476, M477, M478 | natron-executor-6 | E24 | F13 | | [M479-lens-bokeh-parity-audit.md](PLAN/MILESTONES/M479-lens-bokeh-parity-audit.md) |
| M295 | Native DeepDefocus | todo | M294 |  | E8 | | | [M295-native-deepdefocus.md](PLAN/MILESTONES/M295-native-deepdefocus.md) |
| M462 | Shared Optics Library | done | - | | E24 | F30 | | [M462-shared-optics-library.md](PLAN/MILESTONES/M462-shared-optics-library.md) |
| M463 | Bundled Lens Database | done | M462 | | E24 | F30 | | [M463-bundled-lens-database.md](PLAN/MILESTONES/M463-bundled-lens-database.md) |
| M465 | Aperture Model | done | - | | E24 | F30 | | [M465-aperture-model.md](PLAN/MILESTONES/M465-aperture-model.md) |
| M464 | FFT Library | done | - | | E24 | F31 | | [M464-fft-library.md](PLAN/MILESTONES/M464-fft-library.md) |
| M472 | GPU Raster Pipelines | done | - | | E5 |  | | [M472-gpu-raster-pipelines.md](PLAN/MILESTONES/M472-gpu-raster-pipelines.md) |
| M466 | LensFlare Ghost Tracing | done | M462, M463, M464, M465 | | E24 | F31 | | [M466-lensflare-ghost-tracing.md](PLAN/MILESTONES/M466-lensflare-ghost-tracing.md) |
| M467 | LensFlare GPU Ghosts | done | M466, M468, M472, M826 | natron-executor-6 | E24 | F31 | | [M467-lensflare-gpu-ghosts.md](PLAN/MILESTONES/M467-lensflare-gpu-ghosts.md) |
| M468 | LensFlare Starburst | done | M464, M465, M466 | | E24 | F31 | | [M468-lensflare-starburst.md](PLAN/MILESTONES/M468-lensflare-starburst.md) |
| M469 | LensFlare Layers And Diagram | done | M466, M468 | | E24 | F31 | | [M469-lensflare-layers-and-diagram.md](PLAN/MILESTONES/M469-lensflare-layers-and-diagram.md) |
| M470 | LensFlare From USD Lights | done | M466, M468 | | E24 | F31 | | [M470-lensflare-from-usd-lights.md](PLAN/MILESTONES/M470-lensflare-from-usd-lights.md) |
| M471 | Lens Browser Previews | done | M463, M466, M467, M468 | natron-executor-7 | E24 | F31 | | [M471-lens-browser-previews.md](PLAN/MILESTONES/M471-lens-browser-previews.md) |
| M480 | LensFlare Creative Aberrations | todo | M474, M466, M467, M468 | | E24 |  | | [M480-lensflare-creative-aberrations.md](PLAN/MILESTONES/M480-lensflare-creative-aberrations.md) |
| M296 | Raw Prepare Output Format | done | M80 | misty-marten | E3 | | | [M296-raw-prepare-output-format.md](PLAN/MILESTONES/M296-raw-prepare-output-format.md) |
| M297 | Viewer Node Knobs Follow-ups | done | M164 | | E3 | | | [M297-viewer-node-knobs-followups.md](PLAN/MILESTONES/M297-viewer-node-knobs-followups.md) |
| M298 | RenderIsolation Taskgraph Hang | done | M177 | bosley-native-nodes | E3 | | | [M298-renderisolation-taskgraph-hang.md](PLAN/MILESTONES/M298-renderisolation-taskgraph-hang.md) |
| M299 | Roto Render Performance | done | M224, M276, M300 | | E6 | | | [M299-roto-render-performance.md](PLAN/MILESTONES/M299-roto-render-performance.md) |
| M304 | Roto Points Snapping To Origin | done | M224, M261 | bosley-native-nodes | E6 | | | [M304-roto-points-snapping-to-origin.md](PLAN/MILESTONES/M304-roto-points-snapping-to-origin.md) |
| M305 | Stale Viewer Keyframe Markers | done | M275, M261 | misty-marten | E10 | F10 | | [M305-stale-viewer-keyframe-markers.md](PLAN/MILESTONES/M305-stale-viewer-keyframe-markers.md) |
| M306 | ~~Knob Row Layout~~ | cancelled | M229 | misty-marten | E10 | F10 | | [M306-knob-row-layout.md](PLAN/MILESTONES/M306-knob-row-layout.md) |
| M307 | Remove Viewer Auto-Contrast | done | M164 | misty-marten | E10 | F10 | | [M307-remove-viewer-auto-contrast.md](PLAN/MILESTONES/M307-remove-viewer-auto-contrast.md) |
| M308 | Knob Label Cleanup | done | - | natron-executor-5 | E10 | | | [M308-knob-label-cleanup.md](PLAN/MILESTONES/M308-knob-label-cleanup.md) |
| M309 | Roto Feather Falloff Banding | done | M224 | | E6 | | | [M309-roto-feather-falloff-banding.md](PLAN/MILESTONES/M309-roto-feather-falloff-banding.md) |
| M310 | Device-Switch Shader Test Fix | done | - | bosley-native-nodes | E14 | | | [M310-device-switch-shader-test-fix.md](PLAN/MILESTONES/M310-device-switch-shader-test-fix.md) |
| M311 | UDIM Live Textures | done | M233 | bosley-native-nodes | E9 | F11 | | [M311-udim-live-textures.md](PLAN/MILESTONES/M311-udim-live-textures.md) |
| M312 | USDLayerMaterial Node | done | M53 | bosley-executor | E9 | F11 | | [M312-usdlayermaterial-node.md](PLAN/MILESTONES/M312-usdlayermaterial-node.md) |
| M313 | USDBakeTextures Node | done | M53, M234 | bosley-executor | E9 | F11 | | [M313-usdbaketextures-node.md](PLAN/MILESTONES/M313-usdbaketextures-node.md) |
| M314 | Paint-Through Inputs | done | M53, M234 | natron-executor-3 | E9 | F11 | | [M314-paint-through-inputs.md](PLAN/MILESTONES/M314-paint-through-inputs.md) |
| M315 | Direct Texel Painting | done | M53, M312 | | E9 | F11 | | [M315-direct-texel-painting.md](PLAN/MILESTONES/M315-direct-texel-painting.md) |
| M316 | Delegate UV Baking | todo | M313, M251 |  | E9 | | | [M316-delegate-uv-baking.md](PLAN/MILESTONES/M316-delegate-uv-baking.md) |
| M427 | Native Geometry Texture Painting | done | M53, M358, M376, M428 | - | E9 | F11 | | [M427-native-geometry-texture-painting.md](PLAN/MILESTONES/M427-native-geometry-texture-painting.md) |
| M428 | Native UV Operators | done | M359 | bosley-executor | E9 | F11 | | [M428-native-uv-operators.md](PLAN/MILESTONES/M428-native-uv-operators.md) |
| M429 | GeoAttribPaint Node | done | M53, M359, M376 | - | E9 | F11 | | [M429-geoattribpaint-node.md](PLAN/MILESTONES/M429-geoattribpaint-node.md) |
| M430 | Viewer 2D/3D Switch | done | M53, M376 | natron-executor-3 | E9 | F11 | | [M430-viewer-2d-3d-switch.md](PLAN/MILESTONES/M430-viewer-2d-3d-switch.md) |
| M431 | Fast Panel Build | done | - | | E10 |  | | [M431-fast-panel-build.md](PLAN/MILESTONES/M431-fast-panel-build.md) |
| M317 | Traditional Keyer | done | M95 | natron-executor-3 | E3 | |  | [M317-traditional-keyer.md](PLAN/MILESTONES/M317-traditional-keyer.md) |
| M318 | LensCorrect Bounded Input Region | done | M160 | bosley-native-nodes | E3 | | | [M318-lenscorrect-bounded-input-region.md](PLAN/MILESTONES/M318-lenscorrect-bounded-input-region.md) |
| M319 | Group Node Direct Render | done | - | bosley-native-nodes | E14 | | | [M319-group-node-direct-render.md](PLAN/MILESTONES/M319-group-node-direct-render.md) |
| M320 | Write All Input Metadata | done | - | misty-marten | E3 | | | [M320-write-all-input-metadata.md](PLAN/MILESTONES/M320-write-all-input-metadata.md) |
| M321 | Render Thread Count Race | done | - | bosley-native-nodes | E2 | | | [M321-render-thread-count-race.md](PLAN/MILESTONES/M321-render-thread-count-race.md) |
| M322 | NVIDIA Exit Deadlock Fix | done | - | bosley-native-nodes | E14 | |  | [M322-nvidia-exit-deadlock-fix.md](PLAN/MILESTONES/M322-nvidia-exit-deadlock-fix.md) |
| M323 | SplineWarp Map Input | done | M274 | natron-executor-3 | E3 | | | [M323-splinewarp-map-input.md](PLAN/MILESTONES/M323-splinewarp-map-input.md) |
| M324 | SplineWarp STMap And IDistort Outputs | done | M274 | natron-executor-5 | E3 | | | [M324-splinewarp-stmap-idistort-outputs.md](PLAN/MILESTONES/M324-splinewarp-stmap-idistort-outputs.md) |
| M325 | MoonRay Fork | done | M252 | bosley-native-nodes | E9 | | | [M325-moonray-fork.md](PLAN/MILESTONES/M325-moonray-fork.md) |
| M326 | Legible Viewer Warning Banner | done | - | misty-marten | E10 | F10 | | [M326-legible-viewer-warning-banner.md](PLAN/MILESTONES/M326-legible-viewer-warning-banner.md) |
| M338 | Viewer Input Keys And Locks | done | - | misty-marten | E10 | F10 | | [M338-viewer-input-keys-and-locks.md](PLAN/MILESTONES/M338-viewer-input-keys-and-locks.md) |
| M339 | File Knob Reload Button Cleanup | done | M52 | misty-marten | E10 | F10 | | [M339-file-knob-reload-button-cleanup.md](PLAN/MILESTONES/M339-file-knob-reload-button-cleanup.md) |
| M340 | Viewer Gain Gamma On Rendered Pixels | done | M234 | bosley-native-nodes | E9 | | | [M340-viewer-gain-gamma-on-rendered-pixels.md](PLAN/MILESTONES/M340-viewer-gain-gamma-on-rendered-pixels.md) |
| M341 | Per-Placement Geometry Projection | done | M234 | bosley-native-nodes | E9 | F9 | | [M341-per-placement-geometry-projection.md](PLAN/MILESTONES/M341-per-placement-geometry-projection.md) |
| M342 | Sticky Projections On Deforming Geometry | done | M234 | bosley-native-nodes | E9 | F9 | | [M342-sticky-projections-deforming-geometry.md](PLAN/MILESTONES/M342-sticky-projections-deforming-geometry.md) |
| M343 | Live Textures In Delegates | done | M233, M251, M252, M254 | | E9 | F9 | | [M343-live-textures-in-delegates.md](PLAN/MILESTONES/M343-live-textures-in-delegates.md) |
| M344 | Camera Projection In Delegates | done | M234, M325, M343 | bosley-native-nodes | E9 | F9 | | [M344-camera-projection-in-delegates.md](PLAN/MILESTONES/M344-camera-projection-in-delegates.md) |
| M345 | VDB Rendering Fixes | done | M251, M252, M325 | bosley-executor | E9 | F1 | | [M345-vdb-rendering-fixes.md](PLAN/MILESTONES/M345-vdb-rendering-fixes.md) |
| M346 | USDVolume Node | done | M227, M345 | bosley-executor | E9 | F1 | | [M346-usdvolume-node.md](PLAN/MILESTONES/M346-usdvolume-node.md) |
| M347 | Volume Material Node | done | M236, M345, M346 | bosley-executor | E9 | F1 |  | [M347-volume-material-node.md](PLAN/MILESTONES/M347-volume-material-node.md) |
| M348 | Volume Viewer Support | done | M229, M231, M232, M253, M333, M345, M346 |  | E9 | F1 | | [M348-volume-viewer-support.md](PLAN/MILESTONES/M348-volume-viewer-support.md) |
| M349 | Shader Node Spike | done | - | | E9 | F2 | | [M349-shader-node-spike.md](PLAN/MILESTONES/M349-shader-node-spike.md) |
| M350 | Shader Manifest And Nodes | done | M349, M253 | | E9 | F2 | | [M350-shader-manifest-and-nodes.md](PLAN/MILESTONES/M350-shader-manifest-and-nodes.md) |
| M351 | Shader Graph Presentation | done | M350 |  | E9 | F2 |  | [M351-shader-graph-presentation.md](PLAN/MILESTONES/M351-shader-graph-presentation.md) |
| M621 | Shader Constant Nodes Decision | done | M351 |  | E9 | F2 | | [M621-shader-constant-nodes-decision.md](PLAN/MILESTONES/M621-shader-constant-nodes-decision.md) |
| M352 | USDMaterialBuilder Node | done | M350, M351 |  | E9 | F2 | | [M352-usdmaterialbuilder-node.md](PLAN/MILESTONES/M352-usdmaterialbuilder-node.md) |
| M353 | Cycles Native Shaders | done | M352, M343 | | E9 | F2 | | [M353-cycles-native-shaders.md](PLAN/MILESTONES/M353-cycles-native-shaders.md) |
| M354 | MoonRay Native Shaders | done | M352, M325, M343 | | E9 | F2 | | [M354-moonray-native-shaders.md](PLAN/MILESTONES/M354-moonray-native-shaders.md) |
| M355 | Shader Tweak Node | done | M343, M353, M354 | | E9 | F2 | | [M355-shader-tweak-node.md](PLAN/MILESTONES/M355-shader-tweak-node.md) |
| M356 | Automatic Preview Shader | done | M352 |  | E9 | F2 | | [M356-automatic-preview-shader.md](PLAN/MILESTONES/M356-automatic-preview-shader.md) |
| M357 | Repo Cleanup | todo | - | | E14 |  | | [M357-repo-cleanup.md](PLAN/MILESTONES/M357-repo-cleanup.md) |
| M364 | Delegate Cancel Responsiveness | done | M254 | bosley-native-nodes | E9 | F9 | | [M364-delegate-cancel-responsiveness.md](PLAN/MILESTONES/M364-delegate-cancel-responsiveness.md) |
| M365 | Delegate Display Transform | done | M254, M340 | | E9 |  |  | [M365-delegate-display-transform.md](PLAN/MILESTONES/M365-delegate-display-transform.md) |
| M368 | Native Instance Material Binding | done | M341, M342 | bosley-native-nodes | E9 | F9 | | [M368-native-instance-material-binding.md](PLAN/MILESTONES/M368-native-instance-material-binding.md) |
| M366 | Mixed Pixel Aspect Tiles | done | M300 | natron-executor-3 | E14 |  | | [M366-mixed-pixel-aspect-tiles.md](PLAN/MILESTONES/M366-mixed-pixel-aspect-tiles.md) |
| M367 | USD Camera Exposure | done | M251, M252, M254 | natron-executor-5 | E9 |  | | [M367-usd-camera-exposure.md](PLAN/MILESTONES/M367-usd-camera-exposure.md) |
| M369 | Curve Slopes Independent Of Edit Order | done | M304 | natron-executor-6 | E14 |  | | [M369-curve-slopes-independent-of-edit-order.md](PLAN/MILESTONES/M369-curve-slopes-independent-of-edit-order.md) |
| M370 | Roto Point List Render Isolation | done | M304 | | E6 |  | | [M370-roto-point-list-render-isolation.md](PLAN/MILESTONES/M370-roto-point-list-render-isolation.md) |
| M371 | Cycles Abort Test Thread Count | done | - | bosley-native-nodes | E9 |  | | [M371-cycles-abort-test-thread-count.md](PLAN/MILESTONES/M371-cycles-abort-test-thread-count.md) |
| M372 | User Knob Engine Edits | done | - | | E10 | F16 | | [M372-user-knob-engine-edits.md](PLAN/MILESTONES/M372-user-knob-engine-edits.md) |
| M373 | In-Panel Knob Editor | done | M372 | | E10 | F16 | | [M373-in-panel-knob-editor.md](PLAN/MILESTONES/M373-in-panel-knob-editor.md) |
| M374 | Remove Node Magnify On Ctrl-Scroll | done | - | | E10 |  | | [M374-remove-node-magnify-on-ctrl-scroll.md](PLAN/MILESTONES/M374-remove-node-magnify-on-ctrl-scroll.md) |
| M375 | No CPU Vulkan Auto-Select | done | - | bosley-native-nodes | E5 |  | | [M375-no-cpu-vulkan-auto-select.md](PLAN/MILESTONES/M375-no-cpu-vulkan-auto-select.md) |
| M400 | Pointer Direction Badges | done | - | | E10 |  | | [M400-pointer-direction-badges.md](PLAN/MILESTONES/M400-pointer-direction-badges.md) |
| M425 | No ONNX Runtime Telemetry | done | - | bosley-native-nodes | E16 |  | | [M425-no-onnx-runtime-telemetry.md](PLAN/MILESTONES/M425-no-onnx-runtime-telemetry.md) |
| M426 | UDIM Textures In Delegates | done | M311, M343 |  natron-executor-7 | E9 | F56 | | [M426-udim-textures-in-delegates.md](PLAN/MILESTONES/M426-udim-textures-in-delegates.md) |
| M432 | Overlays Off The Render Path | done | - | | E23 |  | | [M432-overlays-off-the-render-path.md](PLAN/MILESTONES/M432-overlays-off-the-render-path.md) |
| M433 | Overlay Point Maps | done | - | | E23 | F25 | | [M433-overlay-point-maps.md](PLAN/MILESTONES/M433-overlay-point-maps.md) |
| M434 | Interacts On The Overlay Draw List | done | - | bosley-executor | E23 | F25 | | [M434-interacts-on-the-overlay-draw-list.md](PLAN/MILESTONES/M434-interacts-on-the-overlay-draw-list.md) |
| M435 | Overlays Deform Through Warps | done | M432, M433, M434 | natron-executor-5 | E23 | F25 | | [M435-overlays-deform-through-warps.md](PLAN/MILESTONES/M435-overlays-deform-through-warps.md) |
| M436 | Overlays On Projected Geometry | done | M435 | natron-executor-5 | E23 | F25 | | [M436-overlays-on-projected-geometry.md](PLAN/MILESTONES/M436-overlays-on-projected-geometry.md) |
| M437 | CardProject25D | done | M433, M434 | natron-executor-5 | E9 | F25 | | [M437-cardproject25d.md](PLAN/MILESTONES/M437-cardproject25d.md) |
| M766 | Roto Overlay Draw Speed | done | M435 | natron-executor-5 | E23 | F25 | | [M766-roto-overlay-draw-speed.md](PLAN/MILESTONES/M766-roto-overlay-draw-speed.md) |
| M438 | Lens Distortion In The USD Scene | done | - | | E9 |  | | [M438-lens-distortion-in-the-usd-scene.md](PLAN/MILESTONES/M438-lens-distortion-in-the-usd-scene.md) |
| M439 | MaterialX Translation Spike | done | - | natron-executor-7 | E9 | F26 | | [M439-materialx-translation-spike.md](PLAN/MILESTONES/M439-materialx-translation-spike.md) |
| M440 | MaterialX Translation Core | done | M439 | natron-executor-7 | E9 | F26 | | [M440-materialx-translation-core.md](PLAN/MILESTONES/M440-materialx-translation-core.md) |
| M441 | MoonRay MaterialX Shaders Build | done | - | natron-executor-7 | E9 | F26 | | [M441-moonray-materialx-shaders-build.md](PLAN/MILESTONES/M441-moonray-materialx-shaders-build.md) |
| M442 | MoonRay MaterialX Backend | done | M440, M441 | natron-executor-7 | E9 | F26 | | [M442-moonray-materialx-backend.md](PLAN/MILESTONES/M442-moonray-materialx-backend.md) |
| M443 | Cycles MaterialX Backend | done | M440 | natron-executor-7 | E9 | F26 | | [M443-cycles-materialx-backend.md](PLAN/MILESTONES/M443-cycles-materialx-backend.md) |
| M444 | Cycles MaterialX Procedurals | done | M443 | natron-executor-7 | E9 | F26 | | [M444-cycles-materialx-procedurals.md](PLAN/MILESTONES/M444-cycles-materialx-procedurals.md) |
| M445 | USDOpenPBR Node | done | M442, M443, M447 | natron-executor-7 | E9 | F26 | | [M445-usdopenpbr-node.md](PLAN/MILESTONES/M445-usdopenpbr-node.md) |
| M446 | MaterialX Builder Nodes | done | M352, M440, M442, M443, M444 | natron-executor-7 | E9 | F26 | | [M446-materialx-builder-nodes.md](PLAN/MILESTONES/M446-materialx-builder-nodes.md) |
| M447 | USDPreviewSurface Rename | done | - | | E9 |  | | [M447-usdpreviewsurface-rename.md](PLAN/MILESTONES/M447-usdpreviewsurface-rename.md) |
| M448 | USD Layer Break | done | - | | E9 | F27 | | [M448-usd-layer-break.md](PLAN/MILESTONES/M448-usd-layer-break.md) |
| M449 | USD Layer Save Paths | done | M448 | | E9 | F27 | | [M449-usd-layer-save-paths.md](PLAN/MILESTONES/M449-usd-layer-save-paths.md) |
| M450 | USDWrite Export Preview | done | M448, M449 | - | E9 | F27 | | [M450-usdwrite-export-preview.md](PLAN/MILESTONES/M450-usdwrite-export-preview.md) |
| M451 | Viewer Stale Cue Experiments | done | M302 | | E10 | | | [M451-viewer-stale-cue-experiments.md](PLAN/MILESTONES/M451-viewer-stale-cue-experiments.md) |
| M452 | Node Error And Warning Display | done | M397 | | E10 |  F29 | | [M452-node-error-and-warning-display.md](PLAN/MILESTONES/M452-node-error-and-warning-display.md) |
| M453 | Follow Animation Layer | done | M220, M486, M487, M488, M489 | natron-executor-5 | E26 | F32 |  | [M453-follow-animation-layer.md](PLAN/MILESTONES/M453-follow-animation-layer.md) |
| M454 | Roto Insert Point Drag | done | - | | E10 |  F29 | | [M454-roto-insert-point-drag.md](PLAN/MILESTONES/M454-roto-insert-point-drag.md) |
| M455 | Keyframe Markers For Visible Pages | done | M421 | | E10 |  F29 | | [M455-keyframe-markers-for-visible-pages.md](PLAN/MILESTONES/M455-keyframe-markers-for-visible-pages.md) |
| M456 | File Dialog Toolbar And Split | done | - | | E10 |  F29 | | [M456-file-dialog-toolbar-and-split.md](PLAN/MILESTONES/M456-file-dialog-toolbar-and-split.md) |
| M457 | ColorWarp Space Spike | done | - | | E3 | F28 | | [M457-colorwarp-space-spike.md](PLAN/MILESTONES/M457-colorwarp-space-spike.md) |
| M458 | ColorWarp Node | done | M457 | | E3 | F28 | | [M458-colorwarp-node.md](PLAN/MILESTONES/M458-colorwarp-node.md) |
| M459 | ColorWarp 3D View | done | M458 | bosley-executor | E3 | F28 | | [M459-colorwarp-3d-view.md](PLAN/MILESTONES/M459-colorwarp-3d-view.md) |
| M482 | Geometry VOP Node | done | M351, M360 | natron-executor-2 | E25 | | | [M482-geometry-vop-node.md](PLAN/MILESTONES/M482-geometry-vop-node.md) |
| M483 | Particle Kernel Graph Node | done | M482, M406 | natron-executor-5 | E25 | | | [M483-particle-kernel-graph-node.md](PLAN/MILESTONES/M483-particle-kernel-graph-node.md) |
| M484 | Image Kernel Binding And Wrangle | done | M360, M408 | natron-executor-5 | E25 | | | [M484-image-kernel-binding-and-wrangle.md](PLAN/MILESTONES/M484-image-kernel-binding-and-wrangle.md) |
| M485 | Image VOP Node | todo | M482, M484 |  | E25 | | | [M485-image-vop-node.md](PLAN/MILESTONES/M485-image-vop-node.md) |
| M486 | Curve Network Core | done | M351 | natron-executor-5 | E26 | F32 | | [M486-channel-network-core.md](PLAN/MILESTONES/M486-channel-network-core.md) |
| M487 | Curve Export And curveNet() | done | M486 | natron-executor-5 | E26 | F32 |  | [M487-channel-export-and-chop.md](PLAN/MILESTONES/M487-channel-export-and-chop.md) |
| M488 | Curve Operators And Curve VOP | done | M486, M482 | natron-executor-5 | E26 | F32 | | [M488-channel-operators-and-channel-vop.md](PLAN/MILESTONES/M488-channel-operators-and-channel-vop.md) |
| M489 | Curve Sources From Shapes, Tracks And Cameras | done | M486, M487 | natron-executor-5 | E26 | F32 | | [M489-channel-sources-shapes-tracks-cameras.md](PLAN/MILESTONES/M489-channel-sources-shapes-tracks-cameras.md) |
| M490 | Curve Sources From Images | done | M486, M487 | natron-executor-5 | E26 | F32 | | [M490-channel-sources-images-and-audio.md](PLAN/MILESTONES/M490-channel-sources-images-and-audio.md) |
| M491 | Extra Input Picker | done | - | natron-executor-5 | E10 | |  | [M491-extra-input-picker.md](PLAN/MILESTONES/M491-extra-input-picker.md) |
| M492 | Image-Driven Warp Providers | doing | M153, M179 | natron-executor-5 | E14 | |  | [M492-image-driven-warp-providers.md](PLAN/MILESTONES/M492-image-driven-warp-providers.md) |
| M493 | Shared Ccache Remote Storage | done | - | | E2 | | | [M493-shared-ccache-remote-storage.md](PLAN/MILESTONES/M493-shared-ccache-remote-storage.md) |
| M549 | Faster Gate Packaging | done | - | | E2 | | | [M549-faster-gate-packaging.md](PLAN/MILESTONES/M549-faster-gate-packaging.md) |
| M550 | Classic Graph Shift-Drop Creation | done | M351 | natron-executor-3 | E9 |  |  | [M550-classic-graph-shift-drop-creation.md](PLAN/MILESTONES/M550-classic-graph-shift-drop-creation.md) |
| M551 | Second Background App Groups | done | - | natron-executor-3 | E2 | | | [M551-second-background-app-groups.md](PLAN/MILESTONES/M551-second-background-app-groups.md) |
| M553 | Storm Project3D Test Flake | done | - | | E2 | | | [M553-storm-project3d-test-flake.md](PLAN/MILESTONES/M553-storm-project3d-test-flake.md) |
| M552 | Shared Remote Run Watcher | done | - | | E2 | | | [M552-shared-remote-run-watcher.md](PLAN/MILESTONES/M552-shared-remote-run-watcher.md) |
| M494 | Delegate Subdivision | done | - | | E9 | | | [M494-delegate-subdivision.md](PLAN/MILESTONES/M494-delegate-subdivision.md) |
| M495 | KeyMix GPU Edge Read Fix | done | - | | E14 | | | [M495-keymix-gpu-edge-read-fix.md](PLAN/MILESTONES/M495-keymix-gpu-edge-read-fix.md) |
| M496 | MoonRay Test Stability | done | - | | E9 | | | [M496-moonray-test-stability.md](PLAN/MILESTONES/M496-moonray-test-stability.md) |
| M504 | GIL Lock Order Fix | done | M336 | | E14 |  | | [M504-gil-lock-order-fix.md](PLAN/MILESTONES/M504-gil-lock-order-fix.md) |
| M505 | Deleted Knob Listener Dependencies | done | M372 | | E14 | F16 | | [M505-deleted-knob-listener-dependencies.md](PLAN/MILESTONES/M505-deleted-knob-listener-dependencies.md) |
| M614 | User Knob Editor UAT Round 2 | done | - | bosley-executor | E10 | F16 | | [M614-user-knob-editor-uat-round-2.md](PLAN/MILESTONES/M614-user-knob-editor-uat-round-2.md) |
| M506 | Deep Expression Chain Crash | done | M262 | natron-executor-4 | E14 |  | | [M506-deep-expression-chain-crash.md](PLAN/MILESTONES/M506-deep-expression-chain-crash.md) |
| M507 | Lock-Free Knob Holder Lifetime | done | - | natron-executor-4 | E14 |  | | [M507-lock-free-knob-holder-lifetime.md](PLAN/MILESTONES/M507-lock-free-knob-holder-lifetime.md) |
| M508 | Incremental Roto Dope Sheet Rows | done | - | natron-executor-4 | E6 |  | | [M508-incremental-roto-dope-sheet-rows.md](PLAN/MILESTONES/M508-incremental-roto-dope-sheet-rows.md) |
| M509 | Cancel-Aware GPU Fence Wait | done | - | | E5 |  | | [M509-cancel-aware-gpu-fence-wait.md](PLAN/MILESTONES/M509-cancel-aware-gpu-fence-wait.md) |
| M510 | MoonRay Warning Text | done | - | | E9 |  | | [M510-moonray-warning-text.md](PLAN/MILESTONES/M510-moonray-warning-text.md) |
| M511 | Viewer Toolbar Fits 1920x1080 | done | - | | E10 |  | | [M511-viewer-toolbar-fits-1920x1080.md](PLAN/MILESTONES/M511-viewer-toolbar-fits-1920x1080.md) |
| M512 | Python importTemplate Binding | done | M103 | | E12 | F33 | | [M512-python-importtemplate-binding.md](PLAN/MILESTONES/M512-python-importtemplate-binding.md) |
| M513 | MoonRay OIDN Denoiser | done | - | natron-executor-5 | E9 |  | | [M513-moonray-oidn-denoiser.md](PLAN/MILESTONES/M513-moonray-oidn-denoiser.md) |
| M497 | Lens Schema And Camera Authoring | done | M132 | natron-executor-4 | E9 | F34 | | [M497-lens-schema-and-camera-authoring.md](PLAN/MILESTONES/M497-lens-schema-and-camera-authoring.md) |
| M498 | LensDistortion From Scene | done | M497 | natron-executor-4 | E9 | F34 | | [M498-lensdistortion-from-scene.md](PLAN/MILESTONES/M498-lensdistortion-from-scene.md) |
| M499 | Scene Lens In Projection Nodes | done | M497, M437 | natron-executor-4 | E9 | F34 | | [M499-scene-lens-in-projection-nodes.md](PLAN/MILESTONES/M499-scene-lens-in-projection-nodes.md) |
| M500 | USDProject3D Lens Maps | done | M497 | natron-executor-4 | E9 | F34 | | [M500-usdproject3d-lens-maps.md](PLAN/MILESTONES/M500-usdproject3d-lens-maps.md) |
| M501 | Lens Maps In The Scene | done | M497, M499, M500, M433 | natron-executor-4 | E9 | F34 | | [M501-lens-maps-in-the-scene.md](PLAN/MILESTONES/M501-lens-maps-in-the-scene.md) |
| M514 | Utility Raster Mode | done | M283, M472 |  | E19 |  | | [M514-utility-raster-mode.md](PLAN/MILESTONES/M514-utility-raster-mode.md) |
| M515 | Storm Oversample And Motion Blur | done | - | natron-executor-6 | E9 |  | | [M515-storm-oversample-and-motion-blur.md](PLAN/MILESTONES/M515-storm-oversample-and-motion-blur.md) |
| M516 | Port Groups And Folding | done | M351 |  | E9 | F2 | | [M516-port-groups-and-folding.md](PLAN/MILESTONES/M516-port-groups-and-folding.md) |
| M517 | Storm Translucent Prim Ids | done | - | | E9 |  |  | [M517-storm-translucent-prim-ids.md](PLAN/MILESTONES/M517-storm-translucent-prim-ids.md) |
| M518 | Save Prompt Key Shortcuts | done | - | | E10 | F36 | | [M518-save-prompt-key-shortcuts.md](PLAN/MILESTONES/M518-save-prompt-key-shortcuts.md) |
| M519 | Raw And Loop Toolbar Icons | done | - | | E10 | F36 | | [M519-raw-and-loop-toolbar-icons.md](PLAN/MILESTONES/M519-raw-and-loop-toolbar-icons.md) |
| M520 | USD Toolbar Category And Submenus | done | - | | E10 | F36 | | [M520-usd-toolbar-category-and-submenus.md](PLAN/MILESTONES/M520-usd-toolbar-category-and-submenus.md) |
| M521 | Easier Pipe Grabbing | done | - |  | E10 | F36 | | [M521-easier-pipe-grabbing.md](PLAN/MILESTONES/M521-easier-pipe-grabbing.md) |
| M522 | Geometry Toolbar Category | done | - | | E10 | F15 | | [M522-geometry-toolbar-category.md](PLAN/MILESTONES/M522-geometry-toolbar-category.md) |
| M523 | USDSetAttribute Type From Stage | done | - | | E9 |  | | [M523-usdsetattribute-type-from-stage.md](PLAN/MILESTONES/M523-usdsetattribute-type-from-stage.md) |
| M524 | Vertical Node Style | done | M351, M522 | natron-executor-4 | E10 |  |  | [M524-vertical-node-style.md](PLAN/MILESTONES/M524-vertical-node-style.md) |
| M540 | Sparse Tile Field Core | done | M417 | natron-executor-7 | E22 | F35 | | [M540-sparse-tile-field-core.md](PLAN/MILESTONES/M540-sparse-tile-field-core.md) |
| M541 | Pyro Advection And Pressure | done | M540 | natron-executor-7 | E22 | F35 | | [M541-pyro-advection-and-pressure.md](PLAN/MILESTONES/M541-pyro-advection-and-pressure.md) |
| M542 | PyroSolver Node And Sourcing | done | M541, M404 | natron-executor-7 | E22 | F35 | | [M542-pyrosolver-node-and-sourcing.md](PLAN/MILESTONES/M542-pyrosolver-node-and-sourcing.md) |
| M543 | Pyro Fields And Combustion | done | M542 | natron-executor-7 | E22 | F35 | | [M543-pyro-fields-and-combustion.md](PLAN/MILESTONES/M543-pyro-fields-and-combustion.md) |
| M544 | Pyro Shaping Forces | done | M543 | natron-executor-7 | E22 | F35 | | [M544-pyro-shaping-forces.md](PLAN/MILESTONES/M544-pyro-shaping-forces.md) |
| M545 | Pyro Collisions | done | M543, M418 | natron-executor-7 | E22 | F35 | | [M545-pyro-collisions.md](PLAN/MILESTONES/M545-pyro-collisions.md) |
| M546 | PyroSource And Rasterize | done | M417, M359 | natron-executor-7 | E22 | F35 | | [M546-pyrosource-and-rasterize.md](PLAN/MILESTONES/M546-pyrosource-and-rasterize.md) |
| M547 | Pyro Look And Post-Process | done | M543, M347 | natron-executor-7 | E22 | F35 | | [M547-pyro-look-and-post-process.md](PLAN/MILESTONES/M547-pyro-look-and-post-process.md) |
| M548 | Pyro Quick Setups And Checkpoints | done | M544, M545, M546, M547 | natron-executor-7 | E22 | F35 | | [M548-pyro-quick-setups-and-checkpoints.md](PLAN/MILESTONES/M548-pyro-quick-setups-and-checkpoints.md) |
| M881 | Pyro Toolbar Group | done | - | natron-executor-8 | E22 | F35 | | [M881-pyro-toolbar-group.md](PLAN/MILESTONES/M881-pyro-toolbar-group.md) |
| M882 | Pyro Microsolver Interface | done | M881 | natron-executor-8 | E22 | F35 | | [M882-pyro-microsolver-interface.md](PLAN/MILESTONES/M882-pyro-microsolver-interface.md) |
| M883 | Pyro Field Pass Split | done | M882 | natron-executor-8 | E22 | F35 | | [M883-pyro-field-pass-split.md](PLAN/MILESTONES/M883-pyro-field-pass-split.md) |
| M884 | PyroSolver Core With Forces Input | done | M882, M883 | natron-executor-8 | E22 | F35 | | [M884-pyrosolver-core-with-forces-input.md](PLAN/MILESTONES/M884-pyrosolver-core-with-forces-input.md) |
| M885 | Pyro Force Microsolvers | done | M884 | natron-executor-8 | E22 | F35 | | [M885-pyro-force-microsolvers.md](PLAN/MILESTONES/M885-pyro-force-microsolvers.md) |
| M886 | Pyro Dissipate And Diffuse Microsolvers | done | M884 | natron-executor-8 | E22 | F35 | | [M886-pyro-dissipate-and-diffuse-microsolvers.md](PLAN/MILESTONES/M886-pyro-dissipate-and-diffuse-microsolvers.md) |
| M887 | Pyro Shaping Microsolvers | done | M884 | natron-executor-8 | E22 | F35 | | [M887-pyro-shaping-microsolvers.md](PLAN/MILESTONES/M887-pyro-shaping-microsolvers.md) |
| M888 | Volume Blur And Sharpen | done | - | natron-executor-8 | E22 | F35 | | [M888-volume-blur-and-sharpen.md](PLAN/MILESTONES/M888-volume-blur-and-sharpen.md) |
| M889 | Pyro Sharpen And Speed Limit Microsolvers | done | M884, M888 | natron-executor-8 | E22 | F35 | | [M889-pyro-sharpen-and-speed-limit-microsolvers.md](PLAN/MILESTONES/M889-pyro-sharpen-and-speed-limit-microsolvers.md) |
| M890 | Pyro Field Wrangle | done | M884 | natron-executor-8 | E22 | F35 | | [M890-pyro-field-wrangle.md](PLAN/MILESTONES/M890-pyro-field-wrangle.md) |
| M891 | Volume Visualize | done | - | natron-executor-8 | E22 | F35 | | [M891-volume-visualize.md](PLAN/MILESTONES/M891-volume-visualize.md) |
| M892 | Volume Activate, Vector And Precision Ops | done | M884 | natron-executor-8 | E22 | F35 | | [M892-volume-activate-vector-and-precision-ops.md](PLAN/MILESTONES/M892-volume-activate-vector-and-precision-ops.md) |
| M893 | Volume Look In USDVolumeMaterial | done | M884, M897 | natron-executor-8 | E22 | F35 | | [M893-volume-look-in-usdvolumematerial.md](PLAN/MILESTONES/M893-volume-look-in-usdvolumematerial.md) |
| M894 | Pyro Checkpoint Feedback | done | M884 | natron-executor-8 | E22 | F35 | | [M894-pyro-checkpoint-feedback.md](PLAN/MILESTONES/M894-pyro-checkpoint-feedback.md) |
| M895 | Pyro Toolsets | done | M881, M885, M886, M887, M889, M893 | natron-executor-8 | E22 | F35 | | [M895-pyro-toolsets.md](PLAN/MILESTONES/M895-pyro-toolsets.md) |
| M896 | Pyro Redesign Audit, Proof And UAT | done | M885, M886, M887, M889, M890, M891, M892, M893, M894, M895, M897, M1070, M1071, M1072, M1073, M1074, M1075 | natron-executor-8 | E22 | F35 | | [M896-pyro-redesign-audit-proof-and-uat.md](PLAN/MILESTONES/M896-pyro-redesign-audit-proof-and-uat.md) |
| M897 | MoonRay In-Memory VDB Maps | done | - | natron-executor-8 | E22 | F35 | | [M897-moonray-in-memory-vdb-maps.md](PLAN/MILESTONES/M897-moonray-in-memory-vdb-maps.md) |
| M554 | Scene Camera For Delegate Renders | done | M345 | | E9 | F1 | | [M554-scene-camera-for-delegate-renders.md](PLAN/MILESTONES/M554-scene-camera-for-delegate-renders.md) |
| M555 | Dissolve GPU Smaller-Input Mismatch | done | M495 | | E14 |  | | [M555-dissolve-gpu-smaller-input-mismatch.md](PLAN/MILESTONES/M555-dissolve-gpu-smaller-input-mismatch.md) |
| M556 | Scene Graph Bulk Commands | done | - | | E9 | F37 | | [M556-scene-graph-bulk-commands.md](PLAN/MILESTONES/M556-scene-graph-bulk-commands.md) |
| M557 | Scene Graph Purpose Column | done | - | | E9 | F37 | | [M557-scene-graph-purpose-column.md](PLAN/MILESTONES/M557-scene-graph-purpose-column.md) |
| M558 | Scene Graph Expand Commands | done | M556 | bosley-executor | E9 | F37 | | [M558-scene-graph-expand-commands.md](PLAN/MILESTONES/M558-scene-graph-expand-commands.md) |
| M559 | Native Geometry UAT Round 1 | done | - | | E9 | F15 | | [M559-native-geometry-uat-round-1.md](PLAN/MILESTONES/M559-native-geometry-uat-round-1.md) |
| M560 | USDMerge Opinion Order | done | - | bosley-executor | E9 | |  | [M560-usdmerge-opinion-order.md](PLAN/MILESTONES/M560-usdmerge-opinion-order.md) |
| M561 | Live Session Personal Viewers | done | M106 | natron-executor-3 | E11 | F5 | | [M561-live-session-personal-viewers.md](PLAN/MILESTONES/M561-live-session-personal-viewers.md) |
| M562 | USDEditPrim Relationship Knobs | done | - | natron-executor-6 | E27 | F38 | | [M562-usdeditprim-relationship-knobs.md](PLAN/MILESTONES/M562-usdeditprim-relationship-knobs.md) |
| M563 | USDSetAttribute Tweak Modes | done | M777 | natron-executor-1 | E27 | F38 | | [M563-usdsetattribute-tweak-modes.md](PLAN/MILESTONES/M563-usdsetattribute-tweak-modes.md) |
| M564 | USDConfigurePrim Node | done | M449 | natron-executor-1 | E27 | F38 | | [M564-usdconfigureprim-node.md](PLAN/MILESTONES/M564-usdconfigureprim-node.md) |
| M565 | USDConfigureLayer Node | done | M449 | natron-executor-3 | E27 | F38 | | [M565-usdconfigurelayer-node.md](PLAN/MILESTONES/M565-usdconfigurelayer-node.md) |
| M566 | USDCollection Node | done | M562 | natron-executor-6 | E27 | F38 | | [M566-usdcollection-node.md](PLAN/MILESTONES/M566-usdcollection-node.md) |
| M567 | USD Light Linking | done | M562, M566 | natron-executor-5 | E27 | F38 | | [M567-usd-light-linking.md](PLAN/MILESTONES/M567-usd-light-linking.md) |
| M568 | USD Render Geometry Settings | done | M494 | natron-executor-7 | E27 | F26 | | [M568-usd-render-geometry-settings.md](PLAN/MILESTONES/M568-usd-render-geometry-settings.md) |
| M569 | USDInline Node | done | - | natron-executor-1 | E27 | F38 | | [M569-usdinline-node.md](PLAN/MILESTONES/M569-usdinline-node.md) |
| M570 | Scene Query Expression API | done | - | natron-executor-6 | E27 | F38 | | [M570-scene-query-expression-api.md](PLAN/MILESTONES/M570-scene-query-expression-api.md) |
| M571 | Prim Inspector Value Sources | done | - | natron-executor-6 | E27 | F38 | | [M571-prim-inspector-value-sources.md](PLAN/MILESTONES/M571-prim-inspector-value-sources.md) |
| M572 | Render Region | done | - | natron-executor-6 | E27 | F38 | | [M572-render-region.md](PLAN/MILESTONES/M572-render-region.md) |
| M573 | USDLightMixer Node | done | M520 | natron-executor-1 | E27 | F38 | | [M573-usdlightmixer-node.md](PLAN/MILESTONES/M573-usdlightmixer-node.md) |
| M574 | Render Catalogue | done | M104 | natron-executor-1 | E27 | F38 | | [M574-render-catalogue.md](PLAN/MILESTONES/M574-render-catalogue.md) |
| M575 | USD Restructure And Graft | done | M520, M567 | natron-executor-6 | E27 | F38 | | [M575-usd-restructure-and-graft.md](PLAN/MILESTONES/M575-usd-restructure-and-graft.md) |
| M576 | Point Instance Extract And Prune | done | M520 | natron-executor-5 | E27 | F50 | | [M576-point-instance-extract-and-prune.md](PLAN/MILESTONES/M576-point-instance-extract-and-prune.md) |
| M577 | USDConstraint Node | done | M520 | natron-executor-6 | E27 | F38 | | [M577-usdconstraint-node.md](PLAN/MILESTONES/M577-usdconstraint-node.md) |
| M578 | Scene Diff Inspector And Writer | done | M571, M520 | natron-executor-3 | E27 | F38 | | [M578-scene-diff-inspector-and-writer.md](PLAN/MILESTONES/M578-scene-diff-inspector-and-writer.md) |
| M579 | USD Value Clip Sequences | done | - | natron-executor-6 | E27 | F38 | | [M579-usd-value-clip-sequences.md](PLAN/MILESTONES/M579-usd-value-clip-sequences.md) |
| M580 | Scene Load Masks | done | M520 | natron-executor-1 | E27 | F38 | | [M580-scene-load-masks.md](PLAN/MILESTONES/M580-scene-load-masks.md) |
| M581 | Edit Scope Design | done | - | natron-executor-3 | E27 | F38 | | [M581-edit-scope-design.md](PLAN/MILESTONES/M581-edit-scope-design.md) |
| M582 | Look Layers | done | M448, M449, M450 | natron-executor-2 | E27 | F43 | | [M582-look-layers.md](PLAN/MILESTONES/M582-look-layers.md) |
| M583 | Wedge And Task Dispatch | todo | M551 |  | E27 | | | [M583-wedge-and-task-dispatch.md](PLAN/MILESTONES/M583-wedge-and-task-dispatch.md) |
| M584 | Layout Instance Painting | todo | M576, M783, M784, M786, M792 |  | E30 | F50 | | [M584-layout-instance-painting.md](PLAN/MILESTONES/M584-layout-instance-painting.md) |
| M585 | USD Asset Gallery | done | M586 | natron-executor-2 | E27 | F43 | | [M585-usd-asset-gallery.md](PLAN/MILESTONES/M585-usd-asset-gallery.md) |
| M586 | USD Component Builder | done | M582, M448, M449 | natron-executor-2 | E27 | F43 | | [M586-usd-component-builder.md](PLAN/MILESTONES/M586-usd-component-builder.md) |
| M587 | Physics Drop Layout | todo | M404, M418, M520 |  | E27 | | | [M587-physics-drop-layout.md](PLAN/MILESTONES/M587-physics-drop-layout.md) |
| M588 | Light Linker Drag And Drop Panel | todo | M567 |  | E27 | | | [M588-light-linker-drag-and-drop-panel.md](PLAN/MILESTONES/M588-light-linker-drag-and-drop-panel.md) |
| M589 | Scene Graph Restructure Commands | todo | M575 |  | E27 | | | [M589-scene-graph-restructure-commands.md](PLAN/MILESTONES/M589-scene-graph-restructure-commands.md) |
| M590 | Non-Modal Notifications | done | - | natron-executor-1 | E10 | | | [M590-non-modal-notifications.md](PLAN/MILESTONES/M590-non-modal-notifications.md) |
| M591 | Native EdgeClamp | done | M238 | | E3 | F39 | | [M591-native-edgeclamp.md](PLAN/MILESTONES/M591-native-edgeclamp.md) |
| M592 | Native EdgeSmear | done | M238 | | E3 | F39 | | [M592-native-edgesmear.md](PLAN/MILESTONES/M592-native-edgesmear.md) |
| M593 | Native EdgePushVector | done | M238 | | E3 | F39 | | [M593-native-edgepushvector.md](PLAN/MILESTONES/M593-native-edgepushvector.md) |
| M594 | Native EdgeDistort | done | M238 | | E3 | F39 | | [M594-native-edgedistort.md](PLAN/MILESTONES/M594-native-edgedistort.md) |
| M595 | Native EdgeDetail | done | M238 | | E3 | F39 | | [M595-native-edgedetail.md](PLAN/MILESTONES/M595-native-edgedetail.md) |
| M596 | Remove Old User Knob Dialogs | done | M247 | natron-executor-2 | E10 | F51 | | [M596-remove-old-user-knob-dialogs.md](PLAN/MILESTONES/M596-remove-old-user-knob-dialogs.md) |
| M597 | ~~Curve Editor Expanded Knob Rows~~ | cancelled | - | natron-executor-2 | E10 | | | [M597-curve-editor-expanded-knob-rows.md](PLAN/MILESTONES/M597-curve-editor-expanded-knob-rows.md) |
| M598 | Progressive Render GIL Flake | done | - | | E14 | | | [M598-progressive-render-gil-flake.md](PLAN/MILESTONES/M598-progressive-render-gil-flake.md) |
| M599 | Runner Efficiency | done | - | bosley-executor | E2 | | | [M599-runner-efficiency.md](PLAN/MILESTONES/M599-runner-efficiency.md) |
| M600 | Native Geometry UAT Round 2 | done | - | bosley-executor | E9 | F15 | | [M600-native-geometry-uat-round-2.md](PLAN/MILESTONES/M600-native-geometry-uat-round-2.md) |
| M616 | Packed Instances In Viewer Cycles | done | M600 | bosley-executor | E9 | |  | [M616-packed-instances-in-viewer-cycles.md](PLAN/MILESTONES/M616-packed-instances-in-viewer-cycles.md) |
| M617 | Native Geometry Viewer Architecture Spike | done | - | | E9 | | | [M617-native-geometry-viewer-architecture-spike.md](PLAN/MILESTONES/M617-native-geometry-viewer-architecture-spike.md) |
| M618 | ~~Native Geometry Viewer Flash Measurement~~ | cancelled | M617 |  | E9 | | | [M618-native-geometry-viewer-flash-measurement.md](PLAN/MILESTONES/M618-native-geometry-viewer-flash-measurement.md) |
| M619 | ~~Native Geometry Viewer Flash Fixes~~ | cancelled | M618 |  | E9 | | | [M619-native-geometry-viewer-flash-fixes.md](PLAN/MILESTONES/M619-native-geometry-viewer-flash-fixes.md) |
| M620 | ~~Native Geometry Points Scene Index Prototype~~ | cancelled | M619 |  | E9 | | | [M620-native-geometry-points-scene-index-prototype.md](PLAN/MILESTONES/M620-native-geometry-points-scene-index-prototype.md) |
| M622 | Native Geometry Scene Index Core | done | M600 | bosley-executor | E9 | F41 | | [M622-native-geometry-scene-index-core.md](PLAN/MILESTONES/M622-native-geometry-scene-index-core.md) |
| M623 | Native Geometry Scene Index Instancing | done | M622 | natron-executor-4 | E9 | F41 | | [M623-native-geometry-scene-index-instancing.md](PLAN/MILESTONES/M623-native-geometry-scene-index-instancing.md) |
| M624 | Native Geometry Viewer Cutover | done | M622, M623 | natron-executor-4 | E9 | F41 | | [M624-native-geometry-viewer-cutover.md](PLAN/MILESTONES/M624-native-geometry-viewer-cutover.md) |
| M625 | Native Geometry Viewer Stage Readers | done | M622 | natron-executor-4 | E9 | F41 | | [M625-native-geometry-viewer-stage-readers.md](PLAN/MILESTONES/M625-native-geometry-viewer-stage-readers.md) |
| M626 | Native Geometry Viewer Bench And Checks | done | M624, M625 | natron-executor-4 | E9 | F41 | | [M626-native-geometry-viewer-bench-and-checks.md](PLAN/MILESTONES/M626-native-geometry-viewer-bench-and-checks.md) |
| M627 | Native Geometry Viewer Cook Fixes | done | M600 | | E9 | | | [M627-native-geometry-viewer-cook-fixes.md](PLAN/MILESTONES/M627-native-geometry-viewer-cook-fixes.md) |
| M601 | Every Render A Scheduler Task | todo | M199 |  | E14 | | | [M601-every-render-a-scheduler-task.md](PLAN/MILESTONES/M601-every-render-a-scheduler-task.md) |
| M602 | 3D Viewer Toolbars | done | M376, M361 | bosley-executor | E28 | F40 | | [M602-3d-viewer-toolbars.md](PLAN/MILESTONES/M602-3d-viewer-toolbars.md) |
| M603 | Combined Transform Handle | done | M602 | bosley-executor | E28 | F40 | | [M603-combined-transform-handle.md](PLAN/MILESTONES/M603-combined-transform-handle.md) |
| M604 | GeoTransform Viewer Handles | done | M603 |  | E28 | F40 | | [M604-geotransform-viewer-handles.md](PLAN/MILESTONES/M604-geotransform-viewer-handles.md) |
| M605 | GeoEdit Component Transforms | done | M603 |  | E28 | F40 | | [M605-geoedit-component-transforms.md](PLAN/MILESTONES/M605-geoedit-component-transforms.md) |
| M606 | Viewer Snapping | done | M603 |  | E28 | F40 | | [M606-viewer-snapping.md](PLAN/MILESTONES/M606-viewer-snapping.md) |
| M607 | Geometry Marker Controls | done | M602 |  | E28 | F40 | | [M607-geometry-marker-controls.md](PLAN/MILESTONES/M607-geometry-marker-controls.md) |
| M608 | Geometry Group Picker | done | M602, M359 |  | E28 | F40 | | [M608-geometry-group-picker.md](PLAN/MILESTONES/M608-geometry-group-picker.md) |
| M609 | GeoToUSD Path And Placement | done | M358 | bosley-executor | E9 | F42 | | [M609-geotousd-path-and-placement.md](PLAN/MILESTONES/M609-geotousd-path-and-placement.md) |
| M610 | GeoToUSD Attribute And Material Controls | done | M609 | natron-executor-4 | E9 | F42 | | [M610-geotousd-attribute-and-material-controls.md](PLAN/MILESTONES/M610-geotousd-attribute-and-material-controls.md) |
| M611 | USDToGeo Source Controls | done | M358 | bosley-executor | E9 | F42 | | [M611-usdtogeo-source-controls.md](PLAN/MILESTONES/M611-usdtogeo-source-controls.md) |
| M612 | USDGeoModify Node | done | M609, M610, M611, M159 | natron-executor-4 | E9 | F42 | | [M612-usdgeomodify-node.md](PLAN/MILESTONES/M612-usdgeomodify-node.md) |
| M613 | Geometry Node Handles Rollout | todo | M604 |  | E28 |  | | [M613-geometry-node-handles-rollout.md](PLAN/MILESTONES/M613-geometry-node-handles-rollout.md) |
| M628 | Texture Budget For Small Devices | done | - | natron-executor-2 | E9 |  | | [M628-texture-budget-for-small-devices.md](PLAN/MILESTONES/M628-texture-budget-for-small-devices.md) |
| M629 | ~~Stable USDRead Placeholder Digest~~ | cancelled | - | bosley-executor-2 | E9 |  | | [M629-stable-usdread-placeholder-digest.md](PLAN/MILESTONES/M629-stable-usdread-placeholder-digest.md) |
| M630 | Headlight Toggle Relighting | done | - | natron-executor-2 | E9 |  | | [M630-headlight-toggle-relighting.md](PLAN/MILESTONES/M630-headlight-toggle-relighting.md) |
| M631 | Main GUI Check Failures | done | - | natron-executor-3 | E2 |  | | [M631-main-gui-check-failures.md](PLAN/MILESTONES/M631-main-gui-check-failures.md) |
| M632 | Linear Input Data Refresh | done | M299 | natron-executor-3 | E6 |  | | [M632-linear-input-data-refresh.md](PLAN/MILESTONES/M632-linear-input-data-refresh.md) |
| M633 | Shared Geometry Group Selection | done | - | natron-executor-2 | E9 |  | | [M633-shared-geometry-group-selection.md](PLAN/MILESTONES/M633-shared-geometry-group-selection.md) |
| M634 | VDB Grids In Geometry Cache | done | M417 |  | E22 | F22 | | [M634-vdb-grids-in-geometry-cache.md](PLAN/MILESTONES/M634-vdb-grids-in-geometry-cache.md) |
| M635 | Layered Flatten Clipping And Groups | done | M79 | natron-executor-5 | E3 |  | | [M635-layered-flatten-clipping-and-groups.md](PLAN/MILESTONES/M635-layered-flatten-clipping-and-groups.md) |
| M636 | For-Each Loop Thread Scaling | done | - | natron-executor-2 | E22 |  | | [M636-for-each-loop-thread-scaling.md](PLAN/MILESTONES/M636-for-each-loop-thread-scaling.md) |
| M637 | User Knob Property Persistence | done | - | natron-executor-7 | E10 |  | | [M637-user-knob-property-persistence.md](PLAN/MILESTONES/M637-user-knob-property-persistence.md) |
| M638 | Self-Dimension Expression Listeners | done | - | bosley-executor-2 | E14 |  | | [M638-self-dimension-expression-listeners.md](PLAN/MILESTONES/M638-self-dimension-expression-listeners.md) |
| M639 | Ctest Load Flakes | done | - | | E2 |  | | [M639-ctest-load-flakes.md](PLAN/MILESTONES/M639-ctest-load-flakes.md) |
| M696 | Cycles Engine Construction Race | done | - | bosley-executor-2 | E14 | | | [M696-cycles-engine-construction-race.md](PLAN/MILESTONES/M696-cycles-engine-construction-race.md) |
| M697 | Render Test Determinism | done | - | bosley-executor-2 | E2 | | | [M697-render-test-determinism.md](PLAN/MILESTONES/M697-render-test-determinism.md) |
| M698 | Writer Abort Atomicity | done | M697 | bosley-executor-2 | E14 | | | [M698-writer-abort-atomicity.md](PLAN/MILESTONES/M698-writer-abort-atomicity.md) |
| M699 | Non-Blocking Viewport Engine Build | done | M696 | bosley-executor-2 | E14 | | | [M699-non-blocking-viewport-engine-build.md](PLAN/MILESTONES/M699-non-blocking-viewport-engine-build.md) |
| M700 | CI Test Determinism II | done | M697 | bosley-executor-2 | E14 | | | [M700-ci-test-determinism-ii.md](PLAN/MILESTONES/M700-ci-test-determinism-ii.md) |
| M701 | Multi-Dimension Expression Listeners | done | M638 | bosley-executor-2 | E14 | | | [M701-multi-dimension-expression-listeners.md](PLAN/MILESTONES/M701-multi-dimension-expression-listeners.md) |
| M702 | Utility Renderer Stop Latency | done | M697 | bosley-executor-2 | E14 | | | [M702-utility-renderer-stop-latency.md](PLAN/MILESTONES/M702-utility-renderer-stop-latency.md) |
| M703 | Writer Cancel Before Start | done | M698 | bosley-executor-2 | E14 | | | [M703-writer-cancel-before-start.md](PLAN/MILESTONES/M703-writer-cancel-before-start.md) |
| M704 | Stale Python Node Handles | done | - | bosley-executor-2 | E14 | | | [M704-python-stale-node-handles.md](PLAN/MILESTONES/M704-python-stale-node-handles.md) |
| M705 | Packed-Detail Reference Validation | done | M634 | bosley-executor-2 | E22 | | | [M705-packed-detail-reference-validation.md](PLAN/MILESTONES/M705-packed-detail-reference-validation.md) |
| M706 | Volume Motion Blur Test Determinism | done | - | bosley-executor-2 | E14 | | | [M706-volume-motion-blur-test-determinism.md](PLAN/MILESTONES/M706-volume-motion-blur-test-determinism.md) |
| M707 | Floated Viewer Overlay Capture | done | - | bosley-executor-2 | E10 | | | [M707-floated-viewer-overlay-capture.md](PLAN/MILESTONES/M707-floated-viewer-overlay-capture.md) |
| M708 | Viewer Renders Without UI Context | done | - | bosley-executor-2 | E14 | | | [M708-viewer-renders-without-ui-context.md](PLAN/MILESTONES/M708-viewer-renders-without-ui-context.md) |
| M709 | Non-Blocking Unthreaded Viewer Close | done | M699 | bosley-executor-2 | E14 | | | [M709-non-blocking-unthreaded-viewer-close.md](PLAN/MILESTONES/M709-non-blocking-unthreaded-viewer-close.md) |
| M710 | Stale Cue Clears The HUD | done | - | bosley-executor-2 | E10 | | | [M710-stale-cue-clears-the-hud.md](PLAN/MILESTONES/M710-stale-cue-clears-the-hud.md) |
| M711 | MoonRay Progressive Test Timing | done | - | bosley-executor-2 | E14 | | | [M711-moonray-progressive-test-timing.md](PLAN/MILESTONES/M711-moonray-progressive-test-timing.md) |
| M640 | USDToGeo Primvar Promotion | done | M611 | natron-executor-4 | E9 | F42 | | [M640-usdtogeo-primvar-promotion.md](PLAN/MILESTONES/M640-usdtogeo-primvar-promotion.md) |
| M728 | Component USD Round Trip | done | M640 | natron-executor-4 | E9 | F42 | | [M728-component-usd-round-trip.md](PLAN/MILESTONES/M728-component-usd-round-trip.md) |
| M729 | MoonRay Render Hang Fails Fast | done | - | | E14 | F2 | | [M729-moonray-render-hang-fails-fast.md](PLAN/MILESTONES/M729-moonray-render-hang-fails-fast.md) |
| M641 | Quiet Info Messages | done | M418 | natron-executor-3 | E14 |  | | [M641-quiet-info-messages.md](PLAN/MILESTONES/M641-quiet-info-messages.md) |
| M642 | Pause At Loop Wrap | done | - | natron-executor-3 | E10 |  | | [M642-pause-at-loop-wrap.md](PLAN/MILESTONES/M642-pause-at-loop-wrap.md) |
| M643 | AdjustBBox Zero Pixels Fix | done | - | natron-executor-4 | E3 |  | | [M643-adjustbbox-zero-pixels-fix.md](PLAN/MILESTONES/M643-adjustbbox-zero-pixels-fix.md) |
| M644 | MoonRay Subdivision Holes | todo | M554 |  | E9 | F55 | | [M644-moonray-subdivision-holes.md](PLAN/MILESTONES/M644-moonray-subdivision-holes.md) |
| M645 | Aurora Delegate Evaluation | todo | M1052 |  | E34 |  | | [M645-aurora-delegate-evaluation.md](PLAN/MILESTONES/M645-aurora-delegate-evaluation.md) |
| M646 | Template Node And Versioning | done | M103, M104 | | E12 | F33 | | [M646-template-node-and-versioning.md](PLAN/MILESTONES/M646-template-node-and-versioning.md) |
| M647 | Template Compare Layout | done | M104 | | E12 | F33 | | [M647-template-compare-layout.md](PLAN/MILESTONES/M647-template-compare-layout.md) |
| M648 | Cycles Live Volume Refresh | done | M554 | | E9 | F1 | | [M648-cycles-live-volume-refresh.md](PLAN/MILESTONES/M648-cycles-live-volume-refresh.md) |
| M649 | On-Graph Merge Resolution | done | M104, M647 | | E12 | F33 | | [M649-on-graph-merge-resolution.md](PLAN/MILESTONES/M649-on-graph-merge-resolution.md) |
| M650 | Delegate Preview Surface Refraction | done | - |  | E9 | |  | [M650-delegate-preview-surface-refraction.md](PLAN/MILESTONES/M650-delegate-preview-surface-refraction.md) |
| M651 | MoonRay Live Volume Refresh | done | M648 | | E9 | F1 | | [M651-moonray-live-volume-refresh.md](PLAN/MILESTONES/M651-moonray-live-volume-refresh.md) |
| M652 | Cycles Shutter Dirtying Without Emulation | done | M648 | | E9 | F1 | | [M652-cycles-shutter-dirtying-without-emulation.md](PLAN/MILESTONES/M652-cycles-shutter-dirtying-without-emulation.md) |
| M653 | Pipe Label Placement | done | M521 | natron-executor-2 | E10 | F51 |  | [M653-pipe-label-placement.md](PLAN/MILESTONES/M653-pipe-label-placement.md) |
| M654 | Centred Node Icons | done | - | | E10 | F44 | | [M654-centred-node-icons.md](PLAN/MILESTONES/M654-centred-node-icons.md) |
| M655 | Geometry Submenus And Node Icons | done | M520 | | E10 | F44 | | [M655-geometry-submenus-and-node-icons.md](PLAN/MILESTONES/M655-geometry-submenus-and-node-icons.md) |
| M656 | Toolbar Context Modes | done | M655 | | E10 | F44 | | [M656-toolbar-context-modes.md](PLAN/MILESTONES/M656-toolbar-context-modes.md) |
| M657 | Node Graph Creation Flow | done | - | | E10 | F44 | | [M657-node-graph-creation-flow.md](PLAN/MILESTONES/M657-node-graph-creation-flow.md) |
| M658 | Double-Click Panel Fallback | done | - | | E10 | F44 | | [M658-double-click-panel-fallback.md](PLAN/MILESTONES/M658-double-click-panel-fallback.md) |
| M659 | Look-Through Navigation Handoff | done | - | | E28 | F44 | | [M659-look-through-navigation-handoff.md](PLAN/MILESTONES/M659-look-through-navigation-handoff.md) |
| M660 | Scene Graph Unfold One Level | done | - | | E9 | F44 | | [M660-scene-graph-unfold-one-level.md](PLAN/MILESTONES/M660-scene-graph-unfold-one-level.md) |
| M661 | Forced Geometry Draw States | done | M481 | | E9 | F44 | | [M661-forced-geometry-draw-states.md](PLAN/MILESTONES/M661-forced-geometry-draw-states.md) |
| M662 | Type-Aware Input Wiring | done | - | | E10 | F44 | | [M662-type-aware-input-wiring.md](PLAN/MILESTONES/M662-type-aware-input-wiring.md) |
| M663 | Roto Still Frame And Edit Speed | done | M299 | natron-executor-3 | E6 | F61 | | [M663-roto-still-frame-and-edit-speed.md](PLAN/MILESTONES/M663-roto-still-frame-and-edit-speed.md) |
| M664 | Delegate Light Unit Parity | done | M365 | natron-executor-2 | E9 |  | | [M664-delegate-light-unit-parity.md](PLAN/MILESTONES/M664-delegate-light-unit-parity.md) |
| M778 | USDLight Full Schema | done | - | natron-executor-5 | E27 | F38 | | [M778-usdlight-full-schema.md](PLAN/MILESTONES/M778-usdlight-full-schema.md) |
| M779 | USD Light Filters | done | M778 | natron-executor-6 | E27 | F38 | | [M779-usd-light-filters.md](PLAN/MILESTONES/M779-usd-light-filters.md) |
| M780 | Delegate Light Feature Parity | done | M664, M778 | natron-executor-1 | E9 | F38 | | [M780-delegate-light-feature-parity.md](PLAN/MILESTONES/M780-delegate-light-feature-parity.md) |
| M781 | Light Group Authoring | done | M778 | natron-executor-6 | E27 | F38 | | [M781-light-group-authoring.md](PLAN/MILESTONES/M781-light-group-authoring.md) |
| M782 | Geometry Light Node | done | M778, M781 | natron-executor-1 | E27 | F38 | | [M782-geometry-light-node.md](PLAN/MILESTONES/M782-geometry-light-node.md) |
| M665 | Python Destroy Auto-Reconnect | done | - | bosley-executor-2 | E14 |  | | [M665-python-destroy-auto-reconnect.md](PLAN/MILESTONES/M665-python-destroy-auto-reconnect.md) |
| M666 | Viewer UI Context Teardown Race | done | - | natron-executor-4 | E14 |  | | [M666-viewer-ui-context-teardown-race.md](PLAN/MILESTONES/M666-viewer-ui-context-teardown-race.md) |
| M667 | Stable Cycles Thread Count | done | - | bosley-executor-2 | E6 |  | | [M667-stable-cycles-thread-count.md](PLAN/MILESTONES/M667-stable-cycles-thread-count.md) |
| M668 | Cycles Empty Volume Race | done | M652 | natron-executor-7 | E9 |  | | [M668-cycles-empty-volume-race.md](PLAN/MILESTONES/M668-cycles-empty-volume-race.md) |
| M669 | Layered Read Breakout | todo | M79 |  | E3 | F62 | | [M669-layered-read-breakout.md](PLAN/MILESTONES/M669-layered-read-breakout.md) |
| M671 | MikkTSpace Normal Map Decoding | done | M313 | natron-executor-4 | E19 | F57 | | [M671-mikktspace-normal-map-decoding.md](PLAN/MILESTONES/M671-mikktspace-normal-map-decoding.md) |
| M672 | Null-Safe Knob Keyframe Setter | done | - | bosley-executor-2 | E14 |  | | [M672-null-safe-knob-keyframe-setter.md](PLAN/MILESTONES/M672-null-safe-knob-keyframe-setter.md) |
| M670 | Content-Fit Render Bounds | todo | M572 |  | E9 |  | | [M670-content-fit-render-bounds.md](PLAN/MILESTONES/M670-content-fit-render-bounds.md) |
| M673 | Connected IOR In Delegates | done | M650 | natron-executor-7 | E9 | F56 | | [M673-connected-ior-in-delegates.md](PLAN/MILESTONES/M673-connected-ior-in-delegates.md) |
| M674 | ContentBasedFill Node | todo | M238 |  | E3 |  | | [M674-contentbasedfill-node.md](PLAN/MILESTONES/M674-contentbasedfill-node.md) |
| M675 | Connector Goldens Follow-up | done | M351 |  | E9 | F2 | | [M675-connector-goldens-follow-up.md](PLAN/MILESTONES/M675-connector-goldens-follow-up.md) |
| M676 | USDBakeTextures Binding Follow-ups | done | M313 | natron-executor-3 | E9 | F11 | | [M676-usdbaketextures-binding-follow-ups.md](PLAN/MILESTONES/M676-usdbaketextures-binding-follow-ups.md) |
| M677 | Utility CPU Shade Profiling | done | M650 | natron-executor-4 | E19 | F57 | | [M677-utility-cpu-shade-profiling.md](PLAN/MILESTONES/M677-utility-cpu-shade-profiling.md) |
| M678 | MoonRay Hang And SceneWorker Threads | done | - | natron-executor-6 | E9 |  | | [M678-moonray-hang-and-sceneworker-threads.md](PLAN/MILESTONES/M678-moonray-hang-and-sceneworker-threads.md) |
| M679 | Viewer Budget Orbit Performance | done | M481 | natron-executor-3 | E9 | F60 | | [M679-viewer-budget-orbit-performance.md](PLAN/MILESTONES/M679-viewer-budget-orbit-performance.md) |
| M680 | CopyToPoints 2.0 Parity | done | - | bosley-executor-2 | E9 | F21 | | [M680-copytopoints-2-0-parity.md](PLAN/MILESTONES/M680-copytopoints-2-0-parity.md) |
| M726 | Polymorphic FrameHold And TimeOffset | done | M416 | bosley-executor-2 | E9 | F21 | | [M726-polymorphic-frame-hold-and-time-offset.md](PLAN/MILESTONES/M726-polymorphic-frame-hold-and-time-offset.md) |
| M727 | Geometry Node Panel Layout | done | M726 | bosley-executor-2 | E9 | F21 | | [M727-geometry-node-panel-layout.md](PLAN/MILESTONES/M727-geometry-node-panel-layout.md) |
| M730 | Hide Bezier Mode | done | M420 | bosley-executor-2 | E9 | F21 | | [M730-hide-bezier-mode.md](PLAN/MILESTONES/M730-hide-bezier-mode.md) |
| M731 | Bezier Curve Tool | todo | M730, M602, M603, M604, M605, M606, M607, M608 | | E9 | | | [M731-bezier-curve-tool.md](PLAN/MILESTONES/M731-bezier-curve-tool.md) |
| M746 | Renderer Selection Test Race | done | M724 | bosley-executor-2 | E9 | | | [M746-renderer-selection-test-race.md](PLAN/MILESTONES/M746-renderer-selection-test-race.md) |
| M747 | Provisional AOV Layer Test Race | done | M285 | bosley-executor-2 | E9 | | | [M747-provisional-aov-layer-test-race.md](PLAN/MILESTONES/M747-provisional-aov-layer-test-race.md) |
| M681 | Photo Metadata Via Exiv2 | done | - | natron-executor-7 | E29 | F45 | | [M681-photo-metadata-via-exiv2.md](PLAN/MILESTONES/M681-photo-metadata-via-exiv2.md) |
| M682 | Photo Catalog Core | done | M681 | natron-executor-7 | E29 | F45 | | [M682-photo-catalog-core.md](PLAN/MILESTONES/M682-photo-catalog-core.md) |
| M683 | Render Output Node | done | - | natron-executor-7 | E29 | F45 | | [M683-render-output-node.md](PLAN/MILESTONES/M683-render-output-node.md) |
| M684 | Versioned Photo Takes | done | M682, M683 | natron-executor-7 | E29 | F45 | | [M684-versioned-photo-takes.md](PLAN/MILESTONES/M684-versioned-photo-takes.md) |
| M685 | Library Panel Grid And Culling | done | M682 | natron-executor-7 | E29 | F45 | | [M685-library-panel-grid-and-culling.md](PLAN/MILESTONES/M685-library-panel-grid-and-culling.md) |
| M686 | Library Thumbnails And Loupe | done | M684, M685 | natron-executor-7 | E29 | F45 | | [M686-library-thumbnails-and-loupe.md](PLAN/MILESTONES/M686-library-thumbnails-and-loupe.md) |
| M687 | Library Filters And Collections | done | M685 | natron-executor-7 | E29 | F45 | | [M687-library-filters-and-collections.md](PLAN/MILESTONES/M687-library-filters-and-collections.md) |
| M688 | Keyword And Metadata Editor | done | M685 | natron-executor-7 | E29 | F45 | | [M688-keyword-and-metadata-editor.md](PLAN/MILESTONES/M688-keyword-and-metadata-editor.md) |
| M689 | Photo Batch Export Presets | done | M683, M684, M685 | natron-executor-7 | E29 | F45 | | [M689-photo-batch-export-presets.md](PLAN/MILESTONES/M689-photo-batch-export-presets.md) |
| M690 | Paste Develop Graph | done | M684, M685, M686 | natron-executor-7 | E29 | F45 | | [M690-paste-develop-graph.md](PLAN/MILESTONES/M690-paste-develop-graph.md) |
| M712 | Scheduler Idle Abort Hand-Back | done | - | bosley-executor-2 | E14 |  | | [M712-scheduler-idle-abort-hand-back.md](PLAN/MILESTONES/M712-scheduler-idle-abort-hand-back.md) |
| M713 | Kernel Dict Attributes | done | M362 | natron-executor-2 | E9 |  | | [M713-kernel-dict-attributes.md](PLAN/MILESTONES/M713-kernel-dict-attributes.md) |
| M714 | Packed Bezier USD Export | done | M413 | natron-executor-6 | E9 |  | | [M714-packed-bezier-usd-export.md](PLAN/MILESTONES/M714-packed-bezier-usd-export.md) |
| M715 | Utility Raster Motion Blur | done | M514 | natron-executor-1 | E19 |  |  | [M715-utility-raster-motion-blur.md](PLAN/MILESTONES/M715-utility-raster-motion-blur.md) |
| M716 | Shader Parameter Node | done | M621, M352 | | E9 | F2 | | [M716-shader-parameter-node.md](PLAN/MILESTONES/M716-shader-parameter-node.md) |
| M717 | Personal Viewer Placement Collision | done | M561 | natron-executor-6 | E11 |  | | [M717-personal-viewer-placement-collision.md](PLAN/MILESTONES/M717-personal-viewer-placement-collision.md) |
| M718 | Paint Catch-Up Reliability | done | M314 | - | E9 | F11 | | [M718-paint-catch-up-reliability.md](PLAN/MILESTONES/M718-paint-catch-up-reliability.md) |
| M719 | ~~GeoModify Handle GUI Script~~ | cancelled | M604, M612 | natron-executor-6 | E9 |  | | [M719-geomodify-handle-gui-script.md](PLAN/MILESTONES/M719-geomodify-handle-gui-script.md) |
| M720 | Level-Set Isosurface Display | done | M417, M634 | natron-executor-5 | E9 |  | | [M720-level-set-isosurface-display.md](PLAN/MILESTONES/M720-level-set-isosurface-display.md) |
| M721 | Remote Build Attach And Timeout | done | - | bosley-executor-2 | E2 |  | | [M721-remote-build-attach-and-timeout.md](PLAN/MILESTONES/M721-remote-build-attach-and-timeout.md) |
| M725 | MoonRay Progressive Frame Count | done | M711 | bosley-executor-2 | E14 | | | [M725-moonray-progressive-frame-count.md](PLAN/MILESTONES/M725-moonray-progressive-frame-count.md) |
| M722 | Edges Draw Over Selection Halo | done | - | bosley-executor-2 | E10 | F44 | | [M722-edges-draw-over-selection-halo.md](PLAN/MILESTONES/M722-edges-draw-over-selection-halo.md) |
| M723 | Viewer Pipe Insert Allowed | done | M277 | bosley-executor-2 | E10 | F44 | | [M723-viewer-pipe-insert-allowed.md](PLAN/MILESTONES/M723-viewer-pipe-insert-allowed.md) |
| M724 | USDRender Settings Summary Race | done | - | - | E14 |  | | [M724-usdrender-settings-summary-race.md](PLAN/MILESTONES/M724-usdrender-settings-summary-race.md) |
| M732 | Tab Menu Shows Generators | done | - | bosley-executor-2 | E10 | F44 | | [M732-tab-menu-shows-generators.md](PLAN/MILESTONES/M732-tab-menu-shows-generators.md) |
| M733 | Pointer-Routed Shortcuts | done | - | bosley-executor-2 | E10 | F44 | | [M733-pointer-routed-shortcuts.md](PLAN/MILESTONES/M733-pointer-routed-shortcuts.md) |
| M734 | Viewer Camera Controls | done | M602 | natron-executor-2 | E28 |  | | [M734-viewer-camera-controls.md](PLAN/MILESTONES/M734-viewer-camera-controls.md) |
| M735 | UV View Display | done | M734, M428, M430 | natron-executor-1 | E28 | F46 | | [M735-uv-view-display.md](PLAN/MILESTONES/M735-uv-view-display.md) |
| M736 | GeoUVEdit Select And Transform | done | M735, M605 | natron-executor-1 | E28 | F46 | | [M736-geouvedit-select-and-transform.md](PLAN/MILESTONES/M736-geouvedit-select-and-transform.md) |
| M737 | UV Pins And Interactive Flatten | done | M736 | natron-executor-1 | E28 | F46 | | [M737-uv-pins-and-interactive-flatten.md](PLAN/MILESTONES/M737-uv-pins-and-interactive-flatten.md) |
| M738 | UV Align Straighten And Snap | done | M736, M606 | natron-executor-1 | E28 | F46 |  | [M738-uv-align-straighten-and-snap.md](PLAN/MILESTONES/M738-uv-align-straighten-and-snap.md) |
| M739 | Look-Through Plate Background | done | M734 | natron-executor-1 | E28 | F47 | | [M739-look-through-plate-background.md](PLAN/MILESTONES/M739-look-through-plate-background.md) |
| M740 | GeoPin Object Solve | done | M739, M605, M726 | natron-executor-1 | E28 | F47 | | [M740-geopin-object-solve.md](PLAN/MILESTONES/M740-geopin-object-solve.md) |
| M741 | GeoPin Camera Solve And Export | done | M740 | natron-executor-1 | E28 | F47 | | [M741-geopin-camera-solve-and-export.md](PLAN/MILESTONES/M741-geopin-camera-solve-and-export.md) |
| M742 | GeoScatter Houdini Parity | done | M727, M430 | natron-executor-1 | E9 | F48 | | [M742-geoscatter-houdini-parity.md](PLAN/MILESTONES/M742-geoscatter-houdini-parity.md) |
| M743 | GeoScatter Volumes | done | M742, M634 | natron-executor-1 | E9 | F48 | | [M743-geoscatter-volumes.md](PLAN/MILESTONES/M743-geoscatter-volumes.md) |
| M744 | AttribInterpolate And PointsFromVolume | doing | M742, M743 | natron-executor-1 | E9 | F48 | | [M744-attribinterpolate-and-pointsfromvolume.md](PLAN/MILESTONES/M744-attribinterpolate-and-pointsfromvolume.md) |
| M745 | GeoScatterAlign | done | M742 | natron-executor-1 | E9 | F48 | | [M745-geoscatteralign.md](PLAN/MILESTONES/M745-geoscatteralign.md) |
| M748 | USDRender Progressive Viewer | done | - | natron-executor-1 | E9 |  |  | [M748-usdrender-progressive-viewer.md](PLAN/MILESTONES/M748-usdrender-progressive-viewer.md) |
| M749 | USDRender Settings Freshness | done | - | natron-executor-6 | E9 |  | | [M749-usdrender-settings-freshness.md](PLAN/MILESTONES/M749-usdrender-settings-freshness.md) |
| M750 | USDRender Settings Without A Camera | done | - | natron-executor-6 | E9 |  | | [M750-usdrender-settings-without-a-camera.md](PLAN/MILESTONES/M750-usdrender-settings-without-a-camera.md) |
| M751 | Traced Lens Off-Axis And Virtual Focus | done | M473, M476 | natron-executor-6 | E24 | F13 |  | [M751-traced-lens-off-axis-and-virtual-focus.md](PLAN/MILESTONES/M751-traced-lens-off-axis-and-virtual-focus.md) |
| M752 | Finish App-Names Docs Sweep | todo | - |  | E3 |  | | [M752-finish-app-names-docs-sweep.md](PLAN/MILESTONES/M752-finish-app-names-docs-sweep.md) |
| M753 | Time Nodes On Geometry | done | M726 | natron-executor-4 | E9 |  |  | [M753-time-nodes-on-geometry.md](PLAN/MILESTONES/M753-time-nodes-on-geometry.md) |
| M754 | Time Nodes On USD Scenes | todo | M726, M753 |  | E9 |  | | [M754-time-nodes-on-usd-scenes.md](PLAN/MILESTONES/M754-time-nodes-on-usd-scenes.md) |
| M755 | MoonRay Image-Driven Refinement | done | M725 | natron-executor-2 | E9 |  |  | [M755-hdmoonray-image-counter.md](PLAN/MILESTONES/M755-hdmoonray-image-counter.md) |
| M756 | EdgePush GPU Edge Mask | done | M238 | | E3 | F39 | | [M756-edgepush-gpu-edge-mask.md](PLAN/MILESTONES/M756-edgepush-gpu-edge-mask.md) |
| M757 | ONNX Runtime Live Source | done | - | natron-executor-3 | E2 |  | | [M757-onnx-runtime-live-source.md](PLAN/MILESTONES/M757-onnx-runtime-live-source.md) |
| M758 | Skip-Latest Abort-Everything Fix | done | M712 | natron-executor-1 | E14 |  | | [M758-skip-latest-abort-everything-fix.md](PLAN/MILESTONES/M758-skip-latest-abort-everything-fix.md) |
| M759 | RawDemosaic Zoomed-Out Mask Note | todo | - |  | E17 |  | | [M759-rawdemosaic-zoomed-out-mask-note.md](PLAN/MILESTONES/M759-rawdemosaic-zoomed-out-mask-note.md) |
| M760 | Utility Renderer Volumes | doing | - | natron-executor-4 | E19 | F57 | response | [M760-utility-renderer-volumes.md](PLAN/MILESTONES/M760-utility-renderer-volumes.md) |
| M761 | USDWrite String Texture Export | todo | M355 |  | E9 |  | | [M761-usdwrite-string-texture-export.md](PLAN/MILESTONES/M761-usdwrite-string-texture-export.md) |
| M762 | Storm Volume Stripes | cancelled | - |  | E9 | F56 | | [M762-storm-volume-stripes.md](PLAN/MILESTONES/M762-storm-volume-stripes.md) |
| M763 | MoonRay Shading Errors Reach Warning | todo | M729 |  | E14 | F55 | | [M763-moonray-shading-errors-reach-warning.md](PLAN/MILESTONES/M763-moonray-shading-errors-reach-warning.md) |
| M764 | Gate Timing Flakes | done | - | natron-executor-1 | E14 |  | | [M764-gate-timing-flakes.md](PLAN/MILESTONES/M764-gate-timing-flakes.md) |
| M765 | Warp Chain Abort Latency | done | - | natron-executor-1 | E14 |  | | [M765-warp-chain-abort-latency.md](PLAN/MILESTONES/M765-warp-chain-abort-latency.md) |
| M767 | Tablet Ctrl+Press Clone Source | done | M718 | - | E9 | F11 | | [M767-tablet-ctrl-press-clone-source.md](PLAN/MILESTONES/M767-tablet-ctrl-press-clone-source.md) |
| M819 | Texture Painting UAT Round 1 | done | - | natron-executor-3 | E9 | F11 | | [M819-texture-painting-uat-round-1.md](PLAN/MILESTONES/M819-texture-painting-uat-round-1.md) |
| M768 | Debug Tests Link Memory | done | - | | E2 |  | | [M768-debug-tests-link-memory.md](PLAN/MILESTONES/M768-debug-tests-link-memory.md) |
| M783 | Scene Ray Cast | done | - | natron-executor-7 | E30 |  | | [M783-scene-ray-cast.md](PLAN/MILESTONES/M783-scene-ray-cast.md) |
| M784 | Viewer Instance Picking | done | M576 | natron-executor-5 | E30 | F50 | | [M784-viewer-instance-picking.md](PLAN/MILESTONES/M784-viewer-instance-picking.md) |
| M785 | Viewer Surface Snapping | done | - | natron-executor-5 | E30 | F50 | | [M785-viewer-surface-snapping.md](PLAN/MILESTONES/M785-viewer-surface-snapping.md) |
| M786 | Drop To Surface | done | M783, M576, M788 | natron-executor-5 | E30 | F50 | | [M786-drop-to-surface.md](PLAN/MILESTONES/M786-drop-to-surface.md) |
| M787 | Align And Distribute | done | M784, M788 | natron-executor-5 | E30 | F50 | | [M787-align-and-distribute.md](PLAN/MILESTONES/M787-align-and-distribute.md) |
| M788 | Modify Point Instances | done | M576, M784 | natron-executor-5 | E30 | F50 | | [M788-modify-point-instances.md](PLAN/MILESTONES/M788-modify-point-instances.md) |
| M789 | Paint Instances Brush Set | todo | M584, M788 |  | E30 | F50 | | [M789-paint-instances-brush-set.md](PLAN/MILESTONES/M789-paint-instances-brush-set.md) |
| M790 | Assign Prototypes | done | M576, M784 | natron-executor-5 | E30 | F50 | | [M790-assign-prototypes.md](PLAN/MILESTONES/M790-assign-prototypes.md) |
| M791 | Retime Instances | done | M576 | natron-executor-5 | E30 | F50 | | [M791-retime-instances.md](PLAN/MILESTONES/M791-retime-instances.md) |
| M792 | Instance Overlap Removal | done | M783 | natron-executor-5 | E30 | F50 | | [M792-instance-overlap-removal.md](PLAN/MILESTONES/M792-instance-overlap-removal.md) |
| M793 | USD Scatter Instances | doing | M745, M783, M792, M1115 | natron-executor-1 | E30 | F48 | | [M793-usd-scatter-instances.md](PLAN/MILESTONES/M793-usd-scatter-instances.md) |
| M794 | Attribute From Map | done | - | natron-executor-1 | E30 | F48 | | [M794-attribute-from-map.md](PLAN/MILESTONES/M794-attribute-from-map.md) |
| M1113 | Geometry Mask Nodes | done | - | natron-executor-1 | E9 | F48 |  | [M1113-geometry-mask-nodes.md](PLAN/MILESTONES/M1113-geometry-mask-nodes.md) |
| M1114 | Point Prune Cluster And Transform | done | - | natron-executor-1 | E9 | F48 |  | [M1114-point-prune-cluster-and-transform.md](PLAN/MILESTONES/M1114-point-prune-cluster-and-transform.md) |
| M1115 | Frustum Culling | done | - | natron-executor-1 | E9 | F48 |  | [M1115-frustum-culling.md](PLAN/MILESTONES/M1115-frustum-culling.md) |
| M1116 | GeoPaintSurface | done | M742, M1113, M1114, M1115 | natron-executor-1 | E9 | F48 | | [M1116-geopaintsurface.md](PLAN/MILESTONES/M1116-geopaintsurface.md) |
| M795 | Instance Primvars In Delegates | todo | - |  | E30 |  | | [M795-instance-primvars-in-delegates.md](PLAN/MILESTONES/M795-instance-primvars-in-delegates.md) |
| M796 | USDConstraint Point On Surface | doing | M577, M783 | natron-executor-5 | E30 | F50 | | [M796-usdconstraint-point-on-surface.md](PLAN/MILESTONES/M796-usdconstraint-point-on-surface.md) |
| M797 | Cycles Preview Surface Displacement | todo | - |  | E30 |  | | [M797-cycles-preview-surface-displacement.md](PLAN/MILESTONES/M797-cycles-preview-surface-displacement.md) |
| M798 | Forest Scale Viewer Benchmark | blocked | M679 | natron-executor-3 | E30 | F60 | | [M798-forest-scale-viewer-benchmark.md](PLAN/MILESTONES/M798-forest-scale-viewer-benchmark.md) |
| M799 | 3D Viewer Camera Gates | todo | - |  | E30 |  | | [M799-3d-viewer-camera-gates.md](PLAN/MILESTONES/M799-3d-viewer-camera-gates.md) |
| M800 | Shader Network File Knobs | todo | M352 |  | E9 |  |  | [M800-shader-network-file-knobs.md](PLAN/MILESTONES/M800-shader-network-file-knobs.md) |
| M801 | Shader Network OCIO Colour Knobs | todo | M352 |  | E9 |  |  | [M801-shader-network-ocio-colour-knobs.md](PLAN/MILESTONES/M801-shader-network-ocio-colour-knobs.md) |
| M802 | Native Geometry Viewer Volumes | done | M625 | natron-executor-4 | E9 | F41 |  | [M802-native-geometry-viewer-volumes.md](PLAN/MILESTONES/M802-native-geometry-viewer-volumes.md) |
| M803 | Native Geometry Hover Bounds | done | M624 | natron-executor-4 | E9 | F41 |  | [M803-native-geometry-hover-bounds.md](PLAN/MILESTONES/M803-native-geometry-hover-bounds.md) |
| M804 | ncnn Segmentation Re-exports | done | M770, M772 | natron-executor-3 | E16 | F49 |  | [M804-ncnn-segmentation-re-exports.md](PLAN/MILESTONES/M804-ncnn-segmentation-re-exports.md) |
| M805 | ncnn Upscale Denoise Re-exports | done | M770, M772, M804, M773 | natron-executor-3 | E16 | F49 |  | [M805-ncnn-upscale-denoise-re-exports.md](PLAN/MILESTONES/M805-ncnn-upscale-denoise-re-exports.md) |
| M806 | ncnn Flow Model Re-export | done | M770, M772, M804, M805, M773 | natron-executor-3 | E16 | F49 |  | [M806-ncnn-flow-model-re-export.md](PLAN/MILESTONES/M806-ncnn-flow-model-re-export.md) |
| M807 | Cycles Cancel Without Blocking Teardown | done | M748 | natron-executor-6 | E14 |  |  | [M807-cycles-cancel-without-blocking-teardown.md](PLAN/MILESTONES/M807-cycles-cancel-without-blocking-teardown.md) |
| M808 | Deleted Driver Invalidates Expressions | done | M507 | | E14 |  |  | [M808-deleted-driver-invalidates-expressions.md](PLAN/MILESTONES/M808-deleted-driver-invalidates-expressions.md) |
| M809 | Produced Planes Keep Channels | done | M469 | natron-executor-3 | E14 | F58 |  | [M809-produced-planes-keep-channels.md](PLAN/MILESTONES/M809-produced-planes-keep-channels.md) |
| M810 | MoonRay Startup Stall Bound | done | - | natron-executor-8 | E14 | F55 |  | [M810-moonray-startup-stall-bound.md](PLAN/MILESTONES/M810-moonray-startup-stall-bound.md) |
| M811 | Cycles Volume Shutter Test Race | done | - | natron-executor-4 | E14 |  |  | [M811-cycles-volume-shutter-test-race.md](PLAN/MILESTONES/M811-cycles-volume-shutter-test-race.md) |
| M812 | Roto Shape Insert Engine Cost | done | M508, M766 | natron-executor-3 | E6 | F61 |  | [M812-roto-shape-insert-engine-cost.md](PLAN/MILESTONES/M812-roto-shape-insert-engine-cost.md) |
| M813 | LensFlare Multi-Planar Render | done | M469 | natron-executor-6 | E24 | F31 |  | [M813-lensflare-multi-planar-render.md](PLAN/MILESTONES/M813-lensflare-multi-planar-render.md) |
| M814 | Overlay Jobs Before Renders | done | M766 | natron-executor-5 | E23 | F25 |  | [M814-overlay-jobs-before-renders.md](PLAN/MILESTONES/M814-overlay-jobs-before-renders.md) |
| M815 | Roto Selection Run Cache | done | M766 | natron-executor-5 | E23 | F25 |  | [M815-roto-selection-run-cache.md](PLAN/MILESTONES/M815-roto-selection-run-cache.md) |
| M816 | Overlay Press Waits For Pen Map | done | M435 | natron-executor-5 | E23 | F25 |  | [M816-overlay-press-waits-for-pen-map.md](PLAN/MILESTONES/M816-overlay-press-waits-for-pen-map.md) |
| M817 | PopCollide 2D Mode Collisions | done | M407, M412 | natron-executor-2 | E22 | F19 |  | [M817-popcollide-2d-mode-collisions.md](PLAN/MILESTONES/M817-popcollide-2d-mode-collisions.md) |
| M820 | Particles UAT Round 1 | done | M817 | natron-executor-2 | E22 | F19 |  | [M820-particles-uat-round-1.md](PLAN/MILESTONES/M820-particles-uat-round-1.md) |
| M821 | Particle GPU Transfer And Births | done | M820 | natron-executor-2 | E22 | F19 |  | [M821-particle-gpu-transfer-and-births.md](PLAN/MILESTONES/M821-particle-gpu-transfer-and-births.md) |
| M818 | Warp Chain Abort Test Flake | done | M765 | natron-executor-4 | E14 |  |  | [M818-warp-chain-abort-test-flake.md](PLAN/MILESTONES/M818-warp-chain-abort-test-flake.md) |
| M822 | Viewer Renders After USD Reload | done | - | natron-executor-6 | E9 |  |  | [M822-viewer-renders-after-usd-reload.md](PLAN/MILESTONES/M822-viewer-renders-after-usd-reload.md) |
| M823 | Viewer Presents Once Per Frame | todo | M626 |  | E9 | F60 |  | [M823-viewer-presents-once-per-frame.md](PLAN/MILESTONES/M823-viewer-presents-once-per-frame.md) |
| M824 | Selection Halo Follows Placed Nodes | done | - | natron-executor-1 | E10 |  |  | [M824-selection-halo-follows-placed-nodes.md](PLAN/MILESTONES/M824-selection-halo-follows-placed-nodes.md) |
| M825 | Icons For Remaining Native Nodes | done | M655 | natron-executor-2 | E10 | F51 |  | [M825-icons-for-remaining-native-nodes.md](PLAN/MILESTONES/M825-icons-for-remaining-native-nodes.md) |
| M826 | Raster In The Region Recorder | done | M472 | natron-executor-6 | E5 |  |  | [M826-raster-in-the-region-recorder.md](PLAN/MILESTONES/M826-raster-in-the-region-recorder.md) |
| M827 | Edge Fill Follow-ups | todo | M595, M756 |  | E3 |  |  | [M827-edge-fill-follow-ups.md](PLAN/MILESTONES/M827-edge-fill-follow-ups.md) |
| M828 | Lone Roto Bench Stalls | doing | M766 | natron-executor-3 | E23 | F61 |  | [M828-lone-roto-bench-stalls.md](PLAN/MILESTONES/M828-lone-roto-bench-stalls.md) |
| M829 | Overlay Curve Density Under Zoom | done | M766 | natron-executor-3 | E23 | F61 |  | [M829-overlay-curve-density-under-zoom.md](PLAN/MILESTONES/M829-overlay-curve-density-under-zoom.md) |
| M830 | CardProject25D Follow-ups | done | M437 | natron-executor-5 | E23 | F25 |  | [M830-cardproject25d-follow-ups.md](PLAN/MILESTONES/M830-cardproject25d-follow-ups.md) |
| M831 | GPU Pipeline Warm-up | todo | - |  | E5 |  |  | [M831-gpu-pipeline-warm-up.md](PLAN/MILESTONES/M831-gpu-pipeline-warm-up.md) |
| M833 | Scene Layer Key Stale Hashes | done | - | natron-executor-3 | E14 | F58 |  | [M833-scene-layer-key-stale-hashes.md](PLAN/MILESTONES/M833-scene-layer-key-stale-hashes.md) |
| M834 | Background Render Of Grouped Writes | done | - | natron-executor-6 | E14 |  |  | [M834-background-render-of-grouped-writes.md](PLAN/MILESTONES/M834-background-render-of-grouped-writes.md) |
| M835 | Gate Flakes And Weak Checks | done | - | natron-executor-3 | E14 |  |  | [M835-gate-flakes-and-weak-checks.md](PLAN/MILESTONES/M835-gate-flakes-and-weak-checks.md) |
| M836 | GUI Watchdog Native Stacks | done | - | natron-executor-6 | E2 |  |  | [M836-gui-watchdog-native-stacks.md](PLAN/MILESTONES/M836-gui-watchdog-native-stacks.md) |
| M837 | 3D View Live Texture Alpha | todo | M819 |  | E9 |  |  | [M837-3d-view-live-texture-alpha.md](PLAN/MILESTONES/M837-3d-view-live-texture-alpha.md) |
| M838 | Scene Index Option Compare | todo | M626 |  | E9 | F60 |  | [M838-scene-index-option-compare.md](PLAN/MILESTONES/M838-scene-index-option-compare.md) |
| M839 | View-Only Layer Entries | todo | M586 |  | E27 |  |  | [M839-view-only-layer-entries.md](PLAN/MILESTONES/M839-view-only-layer-entries.md) |
| M840 | Lens Focus Groups And Breathing | todo | M478 |  | E24 |  |  | [M840-lens-focus-groups-and-breathing.md](PLAN/MILESTONES/M840-lens-focus-groups-and-breathing.md) |
| M841 | Pyro Timeline Cache Display | done | M542 | natron-executor-7 | E22 | F35 |  | [M841-pyro-timeline-cache-display.md](PLAN/MILESTONES/M841-pyro-timeline-cache-display.md) |
| M842 | GPU Dab Rasteriser | done | M819 | natron-executor-3 | E9 | F11 |  | [M842-gpu-dab-rasteriser.md](PLAN/MILESTONES/M842-gpu-dab-rasteriser.md) |
| M843 | Paint Into Storm UDIM Texture | done | M842 | natron-executor-3 | E9 | F11 |  | [M843-paint-into-storm-udim-texture.md](PLAN/MILESTONES/M843-paint-into-storm-udim-texture.md) |
| M844 | Async Paint Undo And Sync | done | M843 | natron-executor-3 | E9 | F11 |  | [M844-async-paint-undo-and-sync.md](PLAN/MILESTONES/M844-async-paint-undo-and-sync.md) |
| M845 | GPU Clone And Smear Brushes | done | M842 | natron-executor-3 | E9 | F11 |  | [M845-gpu-clone-and-smear-brushes.md](PLAN/MILESTONES/M845-gpu-clone-and-smear-brushes.md) |
| M878 | Scene Index Material Bindings | done | M845 | natron-executor-3 | E9 | F11 |  | [M878-scene-index-material-bindings.md](PLAN/MILESTONES/M878-scene-index-material-bindings.md) |
| M846 | USDRender Refine Stale Owner Fix | done | - | natron-executor-6 | E14 |  |  | [M846-usdrender-refine-stale-owner-fix.md](PLAN/MILESTONES/M846-usdrender-refine-stale-owner-fix.md) |
| M847 | Particles UAT Round 2 | done | M821 | natron-executor-2 | E22 | F19 |  | [M847-particles-uat-round-2.md](PLAN/MILESTONES/M847-particles-uat-round-2.md) |
| M848 | Particle Volume Advection | todo | M821, M543 |  | E22 |  |  | [M848-particle-volume-advection.md](PLAN/MILESTONES/M848-particle-volume-advection.md) |
| M849 | Photo Edition Build Split | blocked | - |  | E29 |  |  | [M849-photo-edition-build-split.md](PLAN/MILESTONES/M849-photo-edition-build-split.md) |
| M850 | Look Targets And Name Matching | done | M586 | natron-executor-2 | E27 | F43 |  | [M850-look-targets-and-name-matching.md](PLAN/MILESTONES/M850-look-targets-and-name-matching.md) |
| M851 | Gate Ctest Sharding | done | - | natron-executor-2 | E2 |  |  | [M851-gate-ctest-sharding.md](PLAN/MILESTONES/M851-gate-ctest-sharding.md) |
| M852 | Utility Renderer Points | done | - | natron-executor-2 | E19 |  | | [M852-utility-renderer-points.md](PLAN/MILESTONES/M852-utility-renderer-points.md) |
| M853 | Camera Shutter And Render Settings Override | done | - | natron-executor-2 | E9 |  |  | [M853-camera-shutter-and-render-settings-override.md](PLAN/MILESTONES/M853-camera-shutter-and-render-settings-override.md) |
| M854 | Component Material Across Geo Variants | done | M850 | natron-executor-2 | E27 | F43 |  | [M854-component-material-across-geo-variants.md](PLAN/MILESTONES/M854-component-material-across-geo-variants.md) |
| M855 | Velocity Motion Blur In Cycles | done | - | natron-executor-2 | E9 |  |  | [M855-velocity-motion-blur-in-cycles.md](PLAN/MILESTONES/M855-velocity-motion-blur-in-cycles.md) |
| M856 | MoonRay Volume Compression Knob | done | - | natron-executor-5 | E8 |  |  | [M856-moonray-volume-compression-knob.md](PLAN/MILESTONES/M856-moonray-volume-compression-knob.md) |
| M857 | MoonRay Deep Abort Timing Flake | done | - | natron-executor-6 | E8 |  |  | [M857-moonray-deep-abort-timing-flake.md](PLAN/MILESTONES/M857-moonray-deep-abort-timing-flake.md) |
| M876 | Surface Overlay Handle Depth | todo | - | | E23 |  |  | [M876-surface-overlay-handle-depth.md](PLAN/MILESTONES/M876-surface-overlay-handle-depth.md) |
| M858 | Scene Camera Menu Helper | todo | M470 | | E24 |  | | [M858-scene-camera-menu-helper.md](PLAN/MILESTONES/M858-scene-camera-menu-helper.md) |
| M859 | MaterialX Translation Cost | done | M442 | natron-executor-7 | E9 | F26 | | [M859-materialx-translation-cost.md](PLAN/MILESTONES/M859-materialx-translation-cost.md) |
| M860 | Geometry Drag Transform Preview | done | - | natron-executor-2 | E9 | F59 | | [M860-geometry-drag-transform-preview.md](PLAN/MILESTONES/M860-geometry-drag-transform-preview.md) |
| M861 | Photo Default Raw Take | done | - | natron-executor-7 | E29 | F45 | | [M861-photo-default-raw-take.md](PLAN/MILESTONES/M861-photo-default-raw-take.md) |
| M862 | Stills Crop Node | done | M861 | natron-executor-7 | E29 | F45 | | [M862-stills-crop-node.md](PLAN/MILESTONES/M862-stills-crop-node.md) |
| M863 | Photo Starter Templates | done | M861 | natron-executor-7 | E29 | F45 | | [M863-photo-starter-templates.md](PLAN/MILESTONES/M863-photo-starter-templates.md) |
| M864 | USDEditTransform Handles After Rename | done | - | natron-executor-2 | E9 | F59 | | [M864-usdedittransform-handles-after-rename.md](PLAN/MILESTONES/M864-usdedittransform-handles-after-rename.md) |
| M865 | ncnn Vulkan Optical Flow | todo | M772, M773, M774, M804, M805, M806 | | E16 |  | | [M865-ncnn-vulkan-optical-flow.md](PLAN/MILESTONES/M865-ncnn-vulkan-optical-flow.md) |
| M866 | Project User Pages In Graph Ops | done | M247 | natron-executor-3 | E14 |  | | [M866-project-user-pages-in-graph-ops.md](PLAN/MILESTONES/M866-project-user-pages-in-graph-ops.md) |
| M867 | GeoScatter Pscale Cache | done | - | natron-executor-6 | E9 |  | | [M867-geoscatter-pscale-cache.md](PLAN/MILESTONES/M867-geoscatter-pscale-cache.md) |
| M868 | Scene Sync Lock Narrowing | done | - | natron-executor-6 | E9 |  | | [M868-scene-sync-lock-narrowing.md](PLAN/MILESTONES/M868-scene-sync-lock-narrowing.md) |
| M869 | Node Graph Hover Click And Viewer Keys | done | - | natron-executor-2 | E10 | F51 | | [M869-node-graph-hover-click-and-viewer-keys.md](PLAN/MILESTONES/M869-node-graph-hover-click-and-viewer-keys.md) |
| M870 | Point Normals Icon | done | - | natron-executor-2 | E28 | F51 | | [M870-point-normals-icon.md](PLAN/MILESTONES/M870-point-normals-icon.md) |
| M871 | Panels Shrink To Their Pane | done | - | natron-executor-2 | E10 | F51 | | [M871-panels-shrink-to-their-pane.md](PLAN/MILESTONES/M871-panels-shrink-to-their-pane.md) |
| M872 | User Knob Sliders And Folding | done | - | natron-executor-2 | E10 | F51 |  | [M872-user-knob-sliders-and-folding.md](PLAN/MILESTONES/M872-user-knob-sliders-and-folding.md) |
| M873 | Solver Re-Solve On Node Delete | done | - | natron-executor-6 | E22 | F52 | | [M873-solver-re-solve-on-node-delete.md](PLAN/MILESTONES/M873-solver-re-solve-on-node-delete.md) |
| M874 | GeoAttribDelete Node | done | - | natron-executor-6 | E9 | F52 | | [M874-geoattribdelete-node.md](PLAN/MILESTONES/M874-geoattribdelete-node.md) |
| M875 | Groups As Attributes | done | - | natron-executor-6 | E9 | F52 | | [M875-groups-as-attributes.md](PLAN/MILESTONES/M875-groups-as-attributes.md) |
| M877 | Ctest Flake Retry | done | - | natron-executor-7 | E2 |  | | [M877-ctest-flake-retry.md](PLAN/MILESTONES/M877-ctest-flake-retry.md) |
| M879 | Texture Painting UAT Round 2 | done | - | natron-executor-3 | E9 | F11 | | [M879-texture-painting-uat-round-2.md](PLAN/MILESTONES/M879-texture-painting-uat-round-2.md) |
| M880 | ncnn Inference Switch UAT Round 1 | done | - | natron-executor-3 | E16 | F49 |  | [M880-ncnn-inference-switch-uat-round-1.md](PLAN/MILESTONES/M880-ncnn-inference-switch-uat-round-1.md) |
| M905 | Object Select Viewer Source | todo | - |  | E16 |  |  | [M905-object-select-viewer-source.md](PLAN/MILESTONES/M905-object-select-viewer-source.md) |
| M898 | USDRead Metrics Warning Modes | todo | - |  | E9 |  |  | [M898-usdread-metrics-warning-modes.md](PLAN/MILESTONES/M898-usdread-metrics-warning-modes.md) |
| M899 | Collapsible Viewer Warning Banner | done | - | natron-executor-2 | E10 | F51 | | [M899-collapsible-viewer-warning-banner.md](PLAN/MILESTONES/M899-collapsible-viewer-warning-banner.md) |
| M900 | Anchor And Link Nodes | done | - | natron-executor-2 | E31 | F53 |  | [M900-anchor-and-link-nodes.md](PLAN/MILESTONES/M900-anchor-and-link-nodes.md) |
| M901 | Anchor-Aware Copy And Paste | done | M900 | natron-executor-2 | E31 | F53 |  | [M901-anchor-aware-copy-and-paste.md](PLAN/MILESTONES/M901-anchor-aware-copy-and-paste.md) |
| M902 | Anchor Navigation And History | done | M900 | natron-executor-2 | E31 | F53 |  | [M902-anchor-navigation-and-history.md](PLAN/MILESTONES/M902-anchor-navigation-and-history.md) |
| M903 | Anchors Panel | todo | M902 |  | E31 |  |  | [M903-anchors-panel.md](PLAN/MILESTONES/M903-anchors-panel.md) |
| M904 | Inputs From Anchors | todo | M900 |  | E31 |  |  | [M904-inputs-from-anchors.md](PLAN/MILESTONES/M904-inputs-from-anchors.md) |
| M906 | Gate Flakes Round 2 | done | - | natron-executor-4 | E14 |  |  | [M906-gate-flakes-round-2.md](PLAN/MILESTONES/M906-gate-flakes-round-2.md) |
| M907 | Main GUI Script Failures | done | - | natron-executor-4 | E14 |  |  | [M907-main-gui-script-failures.md](PLAN/MILESTONES/M907-main-gui-script-failures.md) |
| M908 | MoonRay First Pass Blocks Cancel | done | M678 | natron-executor-4 | E8 |  |  | [M908-moonray-first-pass-blocks-cancel.md](PLAN/MILESTONES/M908-moonray-first-pass-blocks-cancel.md) |
| M909 | Lavapipe Progressive Utility GPU Free | todo | - |  | E14 |  |  | [M909-lavapipe-progressive-utility-gpu-free.md](PLAN/MILESTONES/M909-lavapipe-progressive-utility-gpu-free.md) |
| M910 | Input RoI Pixel Aspect | done | M366 | natron-executor-3 | E14 | F58 |  | [M910-input-roi-pixel-aspect.md](PLAN/MILESTONES/M910-input-roi-pixel-aspect.md) |
| M911 | No-Render-Scale Cache Reuse | done | M366 | natron-executor-3 | E14 | F58 |  | [M911-no-render-scale-cache-reuse.md](PLAN/MILESTONES/M911-no-render-scale-cache-reuse.md) |
| M912 | Natron Utility Black Frame | done | - | natron-executor-4 | E19 | F57 |  | [M912-natron-utility-black-frame.md](PLAN/MILESTONES/M912-natron-utility-black-frame.md) |
| M913 | Override Shutter With Active Render Settings | done | M750 |  natron-executor-7 | E9 | F56 |  | [M913-override-shutter-with-active-render-settings.md](PLAN/MILESTONES/M913-override-shutter-with-active-render-settings.md) |
| M914 | Cycles Coloured Points Heap Corruption | done | M852 |  natron-executor-7 | E9 | F56 |  | [M914-cycles-coloured-points-heap-corruption.md](PLAN/MILESTONES/M914-cycles-coloured-points-heap-corruption.md) |
| M915 | Unpublished On-The-Fly Planes | done | M201 | natron-executor-3 | E14 | F58 |  | [M915-unpublished-on-the-fly-planes.md](PLAN/MILESTONES/M915-unpublished-on-the-fly-planes.md) |
| M916 | Tests Link Runner OOM | done | M768 | natron-executor-4 | E2 |  |  | [M916-tests-link-runner-oom.md](PLAN/MILESTONES/M916-tests-link-runner-oom.md) |
| M917 | NodeGroup Input Order Survives Load | done | M482 | natron-executor-6 | E14 |  |  | [M917-nodegroup-input-order-survives-load.md](PLAN/MILESTONES/M917-nodegroup-input-order-survives-load.md) |
| M918 | Island Load Below Stall | todo | - |  | E9 | F60 |  | [M918-island-load-below-stall.md](PLAN/MILESTONES/M918-island-load-below-stall.md) |
| M919 | Zero-Net Gizmo Drag Inserts Nothing | done | M879 | natron-executor-2 | E9 | F59 |  | [M919-zero-net-gizmo-drag-inserts-nothing.md](PLAN/MILESTONES/M919-zero-net-gizmo-drag-inserts-nothing.md) |
| M920 | GeoSolverEnd Commit Race | doing | M841 | natron-executor-6 | E22 |  |  | [M920-geosolverend-commit-race.md](PLAN/MILESTONES/M920-geosolverend-commit-race.md) |
| M921 | Empty Prim Pattern Warning | done | M664 | natron-executor-6 | E9 |  |  | [M921-empty-prim-pattern-warning.md](PLAN/MILESTONES/M921-empty-prim-pattern-warning.md) |
| M922 | NetworkBuilder Panels Open On Controls | done | M482 | natron-executor-2 | E10 | F51 |  | [M922-networkbuilder-panels-open-on-controls.md](PLAN/MILESTONES/M922-networkbuilder-panels-open-on-controls.md) |
| M923 | Pyro Ground Plane And Collider Fixes | done | M545 | natron-executor-8 | E22 | F35 |  | [M923-pyro-ground-plane-and-collider-fixes.md](PLAN/MILESTONES/M923-pyro-ground-plane-and-collider-fixes.md) |
| M924 | Dicing Camera Motion Samples | done | - | natron-executor-4 | E19 | F57 |  | [M924-dicing-camera-motion-samples.md](PLAN/MILESTONES/M924-dicing-camera-motion-samples.md) |
| M925 | UDIM Files In Every Delegate | done | M426 | natron-executor-7 | E9 | F56 |  | [M925-udim-files-in-every-delegate.md](PLAN/MILESTONES/M925-udim-files-in-every-delegate.md) |
| M926 | Geometry Display Review Follow-ups | todo | - |  | E9 |  |  | [M926-geometry-display-review-follow-ups.md](PLAN/MILESTONES/M926-geometry-display-review-follow-ups.md) |
| M927 | Asynchronous Viewer Hover Picks | done | - | natron-executor-2 | E9 | F59 |  | [M927-asynchronous-viewer-hover-picks.md](PLAN/MILESTONES/M927-asynchronous-viewer-hover-picks.md) |
| M928 | ~~Pyro Guides After Undo~~ | cancelled | - |  | E22 |  |  | [M928-pyro-guides-after-undo.md](PLAN/MILESTONES/M928-pyro-guides-after-undo.md) |
| M929 | ~~Pyro Volume Material Shadows~~ | cancelled | M893 | natron-executor-8 | E22 | F35 |  | [M929-pyro-volume-material-shadows.md](PLAN/MILESTONES/M929-pyro-volume-material-shadows.md) |
| M930 | Viewer Purpose Defaults | done | - | natron-executor-2 | E9 | F59 |  | [M930-viewer-purpose-defaults.md](PLAN/MILESTONES/M930-viewer-purpose-defaults.md) |
| M931 | GPU Tracer Points Memory Budget | done | - | natron-executor-4 | E19 | F57 |  | [M931-gpu-tracer-points-memory-budget.md](PLAN/MILESTONES/M931-gpu-tracer-points-memory-budget.md) |
| M932 | Pyro Quick Setups Graph Entry | done | - | natron-executor-8 | E22 | F35 |  | [M932-pyro-quick-setups-graph-entry.md](PLAN/MILESTONES/M932-pyro-quick-setups-graph-entry.md) |
| M933 | Live Paint Latency Targets | todo | - |  | E9 |  |  | [M933-live-paint-latency-targets.md](PLAN/MILESTONES/M933-live-paint-latency-targets.md) |
| M934 | LensFlare GPU Depth Visibility | todo | M467 |  | E3 |  |  | [M934-lensflare-gpu-depth-visibility.md](PLAN/MILESTONES/M934-lensflare-gpu-depth-visibility.md) |
| M935 | Island Ray Cast Timing Bench | todo | - |  | E9 | F60 |  | [M935-island-ray-cast-timing-bench.md](PLAN/MILESTONES/M935-island-ray-cast-timing-bench.md) |
| M936 | 3D View Shows Only Current-Camera Frames | todo | - |  | E9 |  | response | [M936-3d-view-shows-only-current-camera-frames.md](PLAN/MILESTONES/M936-3d-view-shows-only-current-camera-frames.md) |
| M937 | Texture Paint Sharpen Button | done | - | natron-executor-2 | E9 | F59 |  | [M937-texture-paint-sharpen-button.md](PLAN/MILESTONES/M937-texture-paint-sharpen-button.md) |
| M938 | Paint Preview Follows Upstream Rewiring | done | - | natron-executor-2 | E9 | F59 |  | [M938-paint-preview-follows-upstream-rewiring.md](PLAN/MILESTONES/M938-paint-preview-follows-upstream-rewiring.md) |
| M939 | Cubic Curve Slopes Independent Of Edit Order | done | M369 | natron-executor-6 | E14 |  |  | [M939-cubic-curve-slopes-independent-of-edit-order.md](PLAN/MILESTONES/M939-cubic-curve-slopes-independent-of-edit-order.md) |
| M940 | Read Stamps In Downstream Cache Keys | done | - | natron-executor-3 | E14 | F58 |  | [M940-read-stamps-in-downstream-cache-keys.md](PLAN/MILESTONES/M940-read-stamps-in-downstream-cache-keys.md) |
| M941 | Geometry Labels Only When Shown | done | M868 | natron-executor-2 | E9 | F59 |  | [M941-geometry-labels-only-when-shown.md](PLAN/MILESTONES/M941-geometry-labels-only-when-shown.md) |
| M942 | Knob YAML Rejects Unknown Keys | todo | - |  | E14 |  |  | [M942-knob-yaml-rejects-unknown-keys.md](PLAN/MILESTONES/M942-knob-yaml-rejects-unknown-keys.md) |
| M943 | Reserved Project Knob Names | done | - | natron-executor-6 | E14 |  |  | [M943-reserved-project-knob-names.md](PLAN/MILESTONES/M943-reserved-project-knob-names.md) |
| M944 | Polyhedral Keyer | todo | M317 |  | E3 | F63 |  | [M944-polyhedral-keyer.md](PLAN/MILESTONES/M944-polyhedral-keyer.md) |
| M945 | Consistent No-Material Fallback | done | - | natron-executor-7 | E9 | F56 |  | [M945-consistent-no-material-fallback.md](PLAN/MILESTONES/M945-consistent-no-material-fallback.md) |
| M946 | Docs Toolchain Successor | todo | - |  | E21 |  |  | [M946-docs-toolchain-successor.md](PLAN/MILESTONES/M946-docs-toolchain-successor.md) |
| M947 | Optional Libgcc Glibc Floor | todo | - |  | E21 |  |  | [M947-optional-libgcc-glibc-floor.md](PLAN/MILESTONES/M947-optional-libgcc-glibc-floor.md) |
| M948 | Renderer Material Settings Node | done | - | natron-executor-7 | E9 | F26 |  | [M948-renderer-material-settings-node.md](PLAN/MILESTONES/M948-renderer-material-settings-node.md) |
| M949 | Keyer Node Icons | done | M317 | natron-executor-2 | E3 | F51 |  | [M949-keyer-node-icons.md](PLAN/MILESTONES/M949-keyer-node-icons.md) |
| M950 | Background Take Thumbnails | done | - | natron-executor-7 | E29 | F45 |  | [M950-background-take-thumbnails.md](PLAN/MILESTONES/M950-background-take-thumbnails.md) |
| M951 | Photo Print Colour Management Research | done | M950 | natron-executor-networked-1 | E29 | F64 |  | [M951-photo-print-colour-management-research.md](PLAN/MILESTONES/M951-photo-print-colour-management-research.md) |
| M959 | RenderScheduler Concurrent Test Latch | done | - | natron-executor-4 | E14 |  |  | [M959-renderscheduler-concurrent-test-latch.md](PLAN/MILESTONES/M959-renderscheduler-concurrent-test-latch.md) |
| M960 | Volume Filter Memory And GPU Path | done | - | natron-executor-8 | E22 | F35 |  | [M960-volume-filter-memory-and-gpu-path.md](PLAN/MILESTONES/M960-volume-filter-memory-and-gpu-path.md) |
| M961 | LensFlare Ghosts For Small-Pupil Lenses | done | - | natron-executor-6 | E24 | F31 |  | [M961-lensflare-ghosts-for-small-pupil-lenses.md](PLAN/MILESTONES/M961-lensflare-ghosts-for-small-pupil-lenses.md) |
| M962 | Fast Ctest Leg Within Its Step Cap | done | - | natron-executor-4 | E2 |  |  | [M962-fast-ctest-leg-within-its-step-cap.md](PLAN/MILESTONES/M962-fast-ctest-leg-within-its-step-cap.md) |
| M963 | Photo Thumbnail Renderer Surfaces Child Errors | done | - | natron-executor-7 | E29 | F45 |  | [M963-photo-thumbnail-renderer-surfaces-child-errors.md](PLAN/MILESTONES/M963-photo-thumbnail-renderer-surfaces-child-errors.md) |
| M964 | Scene Graph Honours Hidden Metadata | todo | M564 |  | E27 |  |  | [M964-scene-graph-honours-hidden-metadata.md](PLAN/MILESTONES/M964-scene-graph-honours-hidden-metadata.md) |
| M965 | Cancellable Scene Stage Borrowing | done | - | natron-executor-4 | E9 | F34 |  | [M965-cancellable-scene-stage-borrowing.md](PLAN/MILESTONES/M965-cancellable-scene-stage-borrowing.md) |
| M966 | Graph VDB Map Export Follow-ups | todo | M897 |  | E22 |  |  | [M966-graph-vdb-map-export-follow-ups.md](PLAN/MILESTONES/M966-graph-vdb-map-export-follow-ups.md) |
| M967 | Project Path Change Invalidates Anchored Nodes | todo | M569 |  | E27 |  |  | [M967-project-path-change-invalidates-anchored-nodes.md](PLAN/MILESTONES/M967-project-path-change-invalidates-anchored-nodes.md) |
| M968 | hdMoonray Releases Dropped Volume Maps | todo | M897 |  | E22 |  |  | [M968-hdmoonray-releases-dropped-volume-maps.md](PLAN/MILESTONES/M968-hdmoonray-releases-dropped-volume-maps.md) |
| M969 | LensDistortion Scene Mode Overlay And Chain Tests | done | - | natron-executor-4 | E9 | F34 |  | [M969-lensdistortion-scene-mode-overlay-and-chain-tests.md](PLAN/MILESTONES/M969-lensdistortion-scene-mode-overlay-and-chain-tests.md) |
| M970 | Pyro Side-Input GPU Buffer Eviction | todo | M882 |  | E22 |  |  | [M970-pyro-side-input-gpu-buffer-eviction.md](PLAN/MILESTONES/M970-pyro-side-input-gpu-buffer-eviction.md) |
| M971 | Renderer Switch Mid-Render Leaves Viewer Stuck | done | - | natron-executor-7 | E9 | F56 |  | [M971-renderer-switch-mid-render-leaves-viewer-stuck.md](PLAN/MILESTONES/M971-renderer-switch-mid-render-leaves-viewer-stuck.md) |
| M972 | Denoised MoonRay Grain And Cycles Dark Arc | doing | M513 | natron-executor-8 | E9 | F55 |  | [M972-denoised-moonray-grain-and-cycles-dark-arc.md](PLAN/MILESTONES/M972-denoised-moonray-grain-and-cycles-dark-arc.md) |
| M973 | Vertical Node Style GUI Bench | todo | M524 |  | E10 |  |  | [M973-vertical-node-style-gui-bench.md](PLAN/MILESTONES/M973-vertical-node-style-gui-bench.md) |
| M952 | Kernel Function Catalogue | done | - | natron-executor-2 | E32 |  |  | [M952-kernel-function-catalogue.md](PLAN/MILESTONES/M952-kernel-function-catalogue.md) |
| M953 | Kernel Language Reference | todo | M952 |  | E32 |  |  | [M953-kernel-language-reference.md](PLAN/MILESTONES/M953-kernel-language-reference.md) |
| M954 | Kernel Code Editor And Highlighting | done | M952 | natron-executor-2 | E32 | F54 |  | [M954-kernel-code-editor-and-highlighting.md](PLAN/MILESTONES/M954-kernel-code-editor-and-highlighting.md) |
| M955 | Kernel Autocompletion | done | M954 | natron-executor-2 | E32 | F54 |  | [M955-kernel-autocompletion.md](PLAN/MILESTONES/M955-kernel-autocompletion.md) |
| M956 | Kernel Signature Help And Hover Docs | done | M955 | natron-executor-2 | E32 | F54 |  | [M956-kernel-signature-help-and-hover-docs.md](PLAN/MILESTONES/M956-kernel-signature-help-and-hover-docs.md) |
| M957 | Sub-Graphs Open Framed | todo | - |  | E32 |  |  | [M957-sub-graphs-open-framed.md](PLAN/MILESTONES/M957-sub-graphs-open-framed.md) |
| M974 | Wrangle Shared Group Selection | todo | M483, M633 |  |  |  |  | [M974-wrangle-shared-group-selection.md](PLAN/MILESTONES/M974-wrangle-shared-group-selection.md) |
| M975 | Render Settings Camera Re-Render | done | M781 | natron-executor-7 |  | F56 |  | [M975-render-settings-camera-re-render.md](PLAN/MILESTONES/M975-render-settings-camera-re-render.md) |
| M976 | Keyer Infinite And NaN Pixels | todo | - |  |  | F63 |  | [M976-keyer-infinite-and-nan-pixels.md](PLAN/MILESTONES/M976-keyer-infinite-and-nan-pixels.md) |
| M977 | Stage Variable Paths In USDReference | todo | M565 |  |  |  |  | [M977-stage-variable-paths-in-usdreference.md](PLAN/MILESTONES/M977-stage-variable-paths-in-usdreference.md) |
| M978 | Prim Patterns Drop Text After A Newline | todo | - |  |  |  |  | [M978-prim-patterns-drop-text-after-a-newline.md](PLAN/MILESTONES/M978-prim-patterns-drop-text-after-a-newline.md) |
| M980 | Cancel Loads In Inspector Compare Mode | todo | M578 |  |  |  |  | [M980-cancel-loads-in-inspector-compare-mode.md](PLAN/MILESTONES/M980-cancel-loads-in-inspector-compare-mode.md) |
| M981 | ~~Icons For CardProject25D And Cryptomatte~~ | cancelled | M879 | natron-executor-2 |  | F51 |  | [M981-icons-for-cardproject25d-and-cryptomatte.md](PLAN/MILESTONES/M981-icons-for-cardproject25d-and-cryptomatte.md) |
| M979 | GeoSolverEnd Reports A Cache-Served Frame As Kept | todo | - |  |  |  |  | [M979-geosolverend-cache-served-frame-kept.md](PLAN/MILESTONES/M979-geosolverend-cache-served-frame-kept.md) |
| M982 | Three-Way Merge Of Project User Pages | todo | M103 |  |  |  |  | [M982-three-way-merge-project-user-pages.md](PLAN/MILESTONES/M982-three-way-merge-project-user-pages.md) |
| M983 | Viewer Float Slowdown | todo | M879 |  |  |  |  | [M983-viewer-float-slowdown.md](PLAN/MILESTONES/M983-viewer-float-slowdown.md) |
| M984 | Paint Sources In Every Material Node | todo | M53, M311 |  |  |  |  | [M984-paint-sources-in-every-material-node.md](PLAN/MILESTONES/M984-paint-sources-in-every-material-node.md) |
| M985 | Shared Pyro Control Remap Helpers | todo | M885, M886, M887, M889 |  |  |  |  | [M985-shared-pyro-control-remap-helpers.md](PLAN/MILESTONES/M985-shared-pyro-control-remap-helpers.md) |
| M986 | Natron Utility Camera Exposure | todo | M367 |  | E19 | F57 |  | [M986-natron-utility-camera-exposure.md](PLAN/MILESTONES/M986-natron-utility-camera-exposure.md) |
| M987 | Knob Dependency Fixes | done | - | natron-executor-6 | E14 |  |  | [M987-knob-dependency-fixes.md](PLAN/MILESTONES/M987-knob-dependency-fixes.md) |
| M988 | Deep Merge Keeps Largest Object ID | done | - | natron-executor-6 | E8 |  |  | [M988-deep-merge-keeps-largest-object-id.md](PLAN/MILESTONES/M988-deep-merge-keeps-largest-object-id.md) |
| M989 | Component Thumbnail Camera Exposure | todo | M367 |  | E9 |  |  | [M989-component-thumbnail-camera-exposure.md](PLAN/MILESTONES/M989-component-thumbnail-camera-exposure.md) |
| M990 | Expression Hash Diamond Memoisation | done | - | natron-executor-3 | E6 | F58 |  | [M990-expression-hash-diamond-memoisation.md](PLAN/MILESTONES/M990-expression-hash-diamond-memoisation.md) |
| M991 | GeoWrangle Clears Stale Errors | todo | - |  | E25 |  |  | [M991-geowrangle-clears-stale-errors.md](PLAN/MILESTONES/M991-geowrangle-clears-stale-errors.md) |
| M992 | USDAssignMaterial Collection Mode | todo | M567 |  | E27 |  |  | [M992-usdassignmaterial-collection-mode.md](PLAN/MILESTONES/M992-usdassignmaterial-collection-mode.md) |
| M993 | USDPrune Keeps Reference Sources | todo | M576 |  | E27 |  |  | [M993-usdprune-keeps-reference-sources.md](PLAN/MILESTONES/M993-usdprune-keeps-reference-sources.md) |
| M994 | MoonRay Deep Matches Beauty Behind Fog | todo | M958 |  | E8 | F55 |  | [M994-moonray-deep-matches-beauty-behind-fog.md](PLAN/MILESTONES/M994-moonray-deep-matches-beauty-behind-fog.md) |
| M995 | Indirect Clamp Off By Default | done | - | natron-executor-7 | E9 | F56 |  | [M995-indirect-clamp-off-by-default.md](PLAN/MILESTONES/M995-indirect-clamp-off-by-default.md) |
| M996 | Storm Non-Finite Pixels | done | - | natron-executor-7 | E9 | F56 |  | [M996-storm-non-finite-pixels.md](PLAN/MILESTONES/M996-storm-non-finite-pixels.md) |
| M997 | Persistent Message And Layer Plan Fixes | done | - | natron-executor-2 | E14 |  |  | [M997-persistent-message-and-layer-plan-fixes.md](PLAN/MILESTONES/M997-persistent-message-and-layer-plan-fixes.md) |
| M998 | Warp Coordinates Stay On The GPU | todo | M492 |  | E5 |  |  | [M998-warp-coordinates-stay-on-the-gpu.md](PLAN/MILESTONES/M998-warp-coordinates-stay-on-the-gpu.md) |
| M999 | USDRender First Render Format | done | - | natron-executor-7 | E9 | F56 |  | [M999-usdrender-first-render-format.md](PLAN/MILESTONES/M999-usdrender-first-render-format.md) |
| M1000 | Utility Staging Readback Invalidate | done | - | natron-executor-4 | E19 | F57 |  | [M1000-utility-staging-readback-invalidate.md](PLAN/MILESTONES/M1000-utility-staging-readback-invalidate.md) |
| M1001 | GUI Script Preset Naming | todo | - |  | E2 |  |  | [M1001-gui-script-preset-naming.md](PLAN/MILESTONES/M1001-gui-script-preset-naming.md) |
| M1002 | Payload Loads Keep Viewer Editor Layers | todo | - |  | E28 |  |  | [M1002-payload-loads-keep-viewer-editor-layers.md](PLAN/MILESTONES/M1002-payload-loads-keep-viewer-editor-layers.md) |
| M1003 | Krita Flatten References | todo | - |  | E3 | F62 |  | [M1003-krita-flatten-references.md](PLAN/MILESTONES/M1003-krita-flatten-references.md) |
| M1004 | Curve Node Export Tile Flag | todo | M487 |  | E26 |  |  | [M1004-curve-node-export-tile-flag.md](PLAN/MILESTONES/M1004-curve-node-export-tile-flag.md) |
| M1005 | Curve Audio File Source | todo | M487, M490, M1108, M1109 |  | E26 |  |  | [M1005-curve-audio-file-source.md](PLAN/MILESTONES/M1005-curve-audio-file-source.md) |
| M1006 | Photoshop Layered Flatten Fixture | todo | - |  | E3 | F62 |  | [M1006-photoshop-layered-flatten-fixture.md](PLAN/MILESTONES/M1006-photoshop-layered-flatten-fixture.md) |
| M1007 | GeoKernelGraph Refreshes Uncooked | todo | M488 |  | E25 |  |  | [M1007-geokernelgraph-refreshes-uncooked.md](PLAN/MILESTONES/M1007-geokernelgraph-refreshes-uncooked.md) |
| M1008 | Scene Render Errors Reach evaluateScene | done | - | natron-executor-4 | E9 |  |  | [M1008-scene-render-errors-reach-evaluatescene.md](PLAN/MILESTONES/M1008-scene-render-errors-reach-evaluatescene.md) |
| M1009 | Viewer Render Survives Input Deletion | done | - | natron-executor-6 | E14 |  |  | [M1009-viewer-render-survives-input-deletion.md](PLAN/MILESTONES/M1009-viewer-render-survives-input-deletion.md) |
| M1010 | Scene Projection Lens Check Samples | done | - | natron-executor-4 | E9 | F34 |  | [M1010-scene-projection-lens-check-samples.md](PLAN/MILESTONES/M1010-scene-projection-lens-check-samples.md) |
| M1011 | SDF Viewer Display Fixes | done | - | natron-executor-2 | E9 |  |  | [M1011-sdf-viewer-display-fixes.md](PLAN/MILESTONES/M1011-sdf-viewer-display-fixes.md) |
| M1012 | USD Light Link Script Row Waits | done | - | natron-executor-6 | E27 | F38 |  | [M1012-usd-light-link-script-row-waits.md](PLAN/MILESTONES/M1012-usd-light-link-script-row-waits.md) |
| M1013 | MoonRay Emission From A Second VDB File | todo | M893 |  |  | F55 |  | [M1013-moonray-emission-from-a-second-vdb-file.md](PLAN/MILESTONES/M1013-moonray-emission-from-a-second-vdb-file.md) |
| M1014 | Blackbody Colour In The Working Space | done | M893 | natron-executor-7 |  | F56 |  | [M1014-blackbody-colour-in-the-working-space.md](PLAN/MILESTONES/M1014-blackbody-colour-in-the-working-space.md) |
| M1015 | Gate Flakes Round 3 | done | - | natron-executor-4 | E14 |  |  | [M1015-gate-flakes-round-3.md](PLAN/MILESTONES/M1015-gate-flakes-round-3.md) |
| M1016 | Viewer Snapping Coverage And Instance Vertices | todo | M785 |  | E30 | F50 |  | [M1016-viewer-snapping-coverage-and-instance-vertices.md](PLAN/MILESTONES/M1016-viewer-snapping-coverage-and-instance-vertices.md) |
| M1017 | Viewer Process Node | done | - | natron-executor-1 | E33 |  |  | [M1017-viewer-process-node.md](PLAN/MILESTONES/M1017-viewer-process-node.md) |
| M1018 | Camera Colour Library And Converters | done | M1017 | natron-executor-1 | E33 | F64 |  | [M1018-camera-colour-library-and-converters.md](PLAN/MILESTONES/M1018-camera-colour-library-and-converters.md) |
| M1019 | Native OpenDRT Node | doing | M1018 | natron-executor-1 | E33 | F64 |  | [M1019-native-opendrt-node.md](PLAN/MILESTONES/M1019-native-opendrt-node.md) |
| M1020 | Tesseract And Chromagnon Nodes | todo | M1018 |  | E33 | F64 |  | [M1020-tesseract-and-chromagnon-nodes.md](PLAN/MILESTONES/M1020-tesseract-and-chromagnon-nodes.md) |
| M1021 | Look Transform Tone Nodes | todo | M1018 |  | E33 | F64 |  | [M1021-look-transform-tone-nodes.md](PLAN/MILESTONES/M1021-look-transform-tone-nodes.md) |
| M1022 | Look Transform Chroma Nodes | todo | M1018 |  | E33 | F64 |  | [M1022-look-transform-chroma-nodes.md](PLAN/MILESTONES/M1022-look-transform-chroma-nodes.md) |
| M1023 | Look Transform N6 Nodes | todo | M1018 |  | E33 | F64 |  | [M1023-look-transform-n6-nodes.md](PLAN/MILESTONES/M1023-look-transform-n6-nodes.md) |
| M1024 | Picture Formation OCIO Config | todo | M1019, M1020 |  | E33 | F64 |  | [M1024-picture-formation-ocio-config.md](PLAN/MILESTONES/M1024-picture-formation-ocio-config.md) |
| M1025 | Bake Node Look As OCIO View | todo | M1024 |  | E33 | F64 |  | [M1025-bake-node-look-as-ocio-view.md](PLAN/MILESTONES/M1025-bake-node-look-as-ocio-view.md) |
| M1026 | Print Preview And Soft Proof | todo | M951, M1017, M1027, M1029, M1032 |  | E33 | F64 |  | [M1026-print-preview-and-soft-proof.md](PLAN/MILESTONES/M1026-print-preview-and-soft-proof.md) |
| M1027 | Exports Apply Viewer Process | todo | M1017, M950 |  | E33 |  |  | [M1027-exports-apply-viewer-process.md](PLAN/MILESTONES/M1027-exports-apply-viewer-process.md) |
| M1028 | ICC Engine | done | M951 | natron-executor-networked-1 | E33 | F64 |  | [M1028-icc-engine.md](PLAN/MILESTONES/M1028-icc-engine.md) |
| M1029 | Monitor Profiles | done | M1028 | natron-executor-1 | E33 | F64 |  | [M1029-monitor-profiles.md](PLAN/MILESTONES/M1029-monitor-profiles.md) |
| M1030 | Embed Profiles In Photo Exports | done | M1028, M689 | natron-executor-1 | E29 | F64 |  | [M1030-embed-profiles-in-photo-exports.md](PLAN/MILESTONES/M1030-embed-profiles-in-photo-exports.md) |
| M1031 | Output Recipes | done | M1028 | natron-executor-1 | E33 | F64 |  | [M1031-output-recipes.md](PLAN/MILESTONES/M1031-output-recipes.md) |
| M1032 | Recipe Driven Exports | todo | M684, M689, M1030, M1031 |  | E29 | F64 |  | [M1032-recipe-driven-exports.md](PLAN/MILESTONES/M1032-recipe-driven-exports.md) |
| M1033 | Output Sharpening And Final Size Preview | todo | M1026 |  | E33 | F64 |  | [M1033-output-sharpening-and-final-size-preview.md](PLAN/MILESTONES/M1033-output-sharpening-and-final-size-preview.md) |
| M1034 | Edit Mode Rename | done | - | natron-executor-3 | E10 | F65 |  | [M1034-edit-mode-rename.md](PLAN/MILESTONES/M1034-edit-mode-rename.md) |
| M1035 | Edit Mode Readout And Ruler | done | M1034 | natron-executor-3 | E10 | F65 |  | [M1035-edit-mode-readout-and-ruler.md](PLAN/MILESTONES/M1035-edit-mode-readout-and-ruler.md) |
| M1036 | Knob Label Gestures | done | M1034 | natron-executor-3 | E10 | F65 |  | [M1036-knob-label-gestures.md](PLAN/MILESTONES/M1036-knob-label-gestures.md) |
| M1037 | Edit Mode Pie Menu | done | M1034 | natron-executor-3 | E10 | F65 |  | [M1037-edit-mode-pie-menu.md](PLAN/MILESTONES/M1037-edit-mode-pie-menu.md) |
| M1038 | Storm Light Filters | todo | M1051 |  | E27 |  |  | [M1038-storm-light-filters.md](PLAN/MILESTONES/M1038-storm-light-filters.md) |
| M1039 | Cycles Light Filters | todo | M1051 |  | E27 |  |  | [M1039-cycles-light-filters.md](PLAN/MILESTONES/M1039-cycles-light-filters.md) |
| M1040 | Nucleon Utility Light Filters | todo | M1051 |  | E27 |  |  | [M1040-nucleon-utility-light-filters.md](PLAN/MILESTONES/M1040-nucleon-utility-light-filters.md) |
| M1041 | USD Light Filter Follow-Ups | todo | M779 |  | E27 |  |  | [M1041-usd-light-filter-follow-ups.md](PLAN/MILESTONES/M1041-usd-light-filter-follow-ups.md) |
| M1042 | Renderer Integration Registry | todo | - |  | E34 | F66 |  | [M1042-renderer-integration-registry.md](PLAN/MILESTONES/M1042-renderer-integration-registry.md) |
| M1043 | Test Renderer | todo | M1042 |  | E34 | F66 |  | [M1043-test-renderer.md](PLAN/MILESTONES/M1043-test-renderer.md) |
| M1044 | Render Loop Integrations | todo | M908, M1042, M1043 |  | E34 | F66 |  | [M1044-render-loop-integrations.md](PLAN/MILESTONES/M1044-render-loop-integrations.md) |
| M1045 | Viewer Renderer Traits | todo | M1044 |  | E34 | F66 |  | [M1045-viewer-renderer-traits.md](PLAN/MILESTONES/M1045-viewer-renderer-traits.md) |
| M1046 | Renderer Data Files | todo | M1044 |  | E34 | F66 |  | [M1046-renderer-data-files.md](PLAN/MILESTONES/M1046-renderer-data-files.md) |
| M1047 | Shader Nodes From Data | todo | M1046 |  | E34 | F66 |  | [M1047-shader-nodes-from-data.md](PLAN/MILESTONES/M1047-shader-nodes-from-data.md) |
| M1048 | MaterialX Projection And Volumes | todo | M1046, M1050 |  | E34 | F66 |  | [M1048-materialx-projection-and-volumes.md](PLAN/MILESTONES/M1048-materialx-projection-and-volumes.md) |
| M1049 | Search Path Colour File Gaps | todo | M1028 |  |  |  |  | [M1049-search-path-colour-file-gaps.md](PLAN/MILESTONES/M1049-search-path-colour-file-gaps.md) |
| M1050 | Node Shading Through Integrations | todo | M1042, M1043 |  | E34 | F66 |  | [M1050-node-shading-through-integrations.md](PLAN/MILESTONES/M1050-node-shading-through-integrations.md) |
| M1051 | Lights Through Integrations | todo | M1046, M1050, M567, M778, M779, M781, M782 |  | E34 | F66 |  | [M1051-lights-through-integrations.md](PLAN/MILESTONES/M1051-lights-through-integrations.md) |
| M1052 | Renderer Capabilities And Conformance | todo | M1045, M1047, M1048, M1050, M1051 |  | E34 | F66 |  | [M1052-renderer-capabilities-and-conformance.md](PLAN/MILESTONES/M1052-renderer-capabilities-and-conformance.md) |
| M1053 | Release Split-DWARF Symbol Bundle | todo | M916 |  |  |  |  | [M1053-release-split-dwarf-symbol-bundle.md](PLAN/MILESTONES/M1053-release-split-dwarf-symbol-bundle.md) |
| M1054 | MoonRay Immediate Abort | todo | M908 |  |  |  |  | [M1054-moonray-immediate-abort.md](PLAN/MILESTONES/M1054-moonray-immediate-abort.md) |
| M1055 | Asynchronous Plate Upload | todo | M739 |  |  |  | | [M1055-asynchronous-plate-upload.md](PLAN/MILESTONES/M1055-asynchronous-plate-upload.md) |
| M1056 | Scene Viewer Warning Banner | todo | M899 |  |  |  |  | [M1056-scene-viewer-warning-banner.md](PLAN/MILESTONES/M1056-scene-viewer-warning-banner.md) |
| M1057 | Faster Anamorphic Lens Tables | done | M478 | natron-executor-networked-1 | E24 | F13 |  | [M1057-anamorphic-chief-ray-search-on-the-gpu.md](PLAN/MILESTONES/M1057-anamorphic-chief-ray-search-on-the-gpu.md) |
| M1058 | Leaner CI | done | - | natron-planner | E2 |  |  | [M1058-leaner-ci.md](PLAN/MILESTONES/M1058-leaner-ci.md) |
| M1059 | SplineWarp Warp Page Fits | todo | M324 |  |  |  |  | [M1059-splinewarp-warp-page-fits.md](PLAN/MILESTONES/M1059-splinewarp-warp-page-fits.md) |
| M1060 | ncnn And OpenVINO Mirror Checksums | todo | M772, M773 |  |  |  |  | [M1060-ncnn-openvino-mirror-checksums.md](PLAN/MILESTONES/M1060-ncnn-openvino-mirror-checksums.md) |
| M1061 | Lens Maps In Mesh Texture Bake | todo | M500, M501 |  |  |  |  | [M1061-lens-maps-in-mesh-texture-bake.md](PLAN/MILESTONES/M1061-lens-maps-in-mesh-texture-bake.md) |
| M1062 | ImageWrangle Code Editor | todo | M952, M954 |  |  |  |  | [M1062-imagewrangle-code-editor.md](PLAN/MILESTONES/M1062-imagewrangle-code-editor.md) |
| M1063 | Pipe Hint Colour Check After Drag Preview | todo | - |  |  |  |  | [M1063-pipe-hint-colour-check-after-drag-preview.md](PLAN/MILESTONES/M1063-pipe-hint-colour-check-after-drag-preview.md) |
| M1064 | Sub-Pixel Traced Lens Kernel Placement | todo | M294 |  | E24 |  |  | [M1064-sub-pixel-traced-lens-kernel-placement.md](PLAN/MILESTONES/M1064-sub-pixel-traced-lens-kernel-placement.md) |
| M1065 | Persistent Messages On Cached Results | todo | M737 |  |  |  |  | [M1065-persistent-messages-on-cached-results.md](PLAN/MILESTONES/M1065-persistent-messages-on-cached-results.md) |
| M1066 | Scene Lens Consumer Helpers | todo | M498, M499, M500, M501 |  |  |  |  | [M1066-scene-lens-consumer-helpers.md](PLAN/MILESTONES/M1066-scene-lens-consumer-helpers.md) |
| M1067 | Kernel Node Naming And Creation Fixes | done | - | natron-executor-6 | E9 |  |  | [M1067-kernel-node-naming-and-creation-fixes.md](PLAN/MILESTONES/M1067-kernel-node-naming-and-creation-fixes.md) |
| M1068 | Pyro Cache Toolset Inside Groups | done | M895 | natron-executor-8 | E22 | F35 |  | [M1068-pyro-cache-toolset-inside-groups.md](PLAN/MILESTONES/M1068-pyro-cache-toolset-inside-groups.md) |
| M1069 | Shared GPU Runtime Acquisition | todo | M960 |  | E5 |  |  | [M1069-shared-gpu-runtime-acquisition.md](PLAN/MILESTONES/M1069-shared-gpu-runtime-acquisition.md) |
| M1070 | Pyro Combustion Control Fields | done | - | natron-executor-8 | E22 | F35 |  | [M1070-pyro-combustion-control-fields.md](PLAN/MILESTONES/M1070-pyro-combustion-control-fields.md) |
| M1071 | Pyro Wind And Field Force Controls | done | M1072 | natron-executor-8 | E22 | F35 |  | [M1071-pyro-wind-and-field-force-controls.md](PLAN/MILESTONES/M1071-pyro-wind-and-field-force-controls.md) |
| M1072 | Pyro Dissipate Modes And Goals | done | - | natron-executor-8 | E22 | F35 |  | [M1072-pyro-dissipate-modes-and-goals.md](PLAN/MILESTONES/M1072-pyro-dissipate-modes-and-goals.md) |
| M1073 | Pyro Disturb, Turbulence And Shred Controls | done | - | natron-executor-8 | E22 | F35 |  | [M1073-pyro-disturb-turbulence-and-shred-controls.md](PLAN/MILESTONES/M1073-pyro-disturb-turbulence-and-shred-controls.md) |
| M1074 | Volume Range Analysis And Visualize Divisions | done | - | natron-executor-8 | E22 | F35 |  | [M1074-volume-range-analysis-and-visualize-divisions.md](PLAN/MILESTONES/M1074-volume-range-analysis-and-visualize-divisions.md) |
| M1075 | Pyro Stencil Fields And Filter Visualization | done | M1071 | natron-executor-8 | E22 | F35 |  | [M1075-pyro-stencil-fields-and-filter-visualization.md](PLAN/MILESTONES/M1075-pyro-stencil-fields-and-filter-visualization.md) |
| M1076 | Anchor UAT Round 1 Fixes | done | - | natron-executor-2 | E31 | F53 |  | [M1076-anchor-uat-round-1-fixes.md](PLAN/MILESTONES/M1076-anchor-uat-round-1-fixes.md) |
| M1077 | Node Shape System | done | M1076 | natron-executor-2 | E31 | F53 |  | [M1077-node-shape-system.md](PLAN/MILESTONES/M1077-node-shape-system.md) |
| M1078 | TexturePaint Incremental Compose | todo | M736 |  |  |  |  | [M1078-texturepaint-incremental-compose.md](PLAN/MILESTONES/M1078-texturepaint-incremental-compose.md) |
| M1079 | Shader Groups | done | - | natron-executor-7 | E9 | F67 |  | [M1079-shader-groups.md](PLAN/MILESTONES/M1079-shader-groups.md) |
| M1080 | USDEditMaterial Node | done | M1079 | natron-executor-7 | E9 | F67 |  | [M1080-usdeditmaterial-node.md](PLAN/MILESTONES/M1080-usdeditmaterial-node.md) |
| M1081 | Edit Native Shader Materials | todo | M1080 |  | E9 |  |  | [M1081-edit-native-shader-materials.md](PLAN/MILESTONES/M1081-edit-native-shader-materials.md) |
| M1082 | Cycles Height To Normal | done | - | natron-executor-5 | E9 | F71 |  | [M1082-cycles-height-to-normal.md](PLAN/MILESTONES/M1082-cycles-height-to-normal.md) |
| M1083 | Replace An Assigned Material | done | - | natron-executor-7 | E9 | F67 |  | [M1083-replace-an-assigned-material.md](PLAN/MILESTONES/M1083-replace-an-assigned-material.md) |
| M1084 | Material Node Viewing | done | M1079 | natron-executor-7 | E9 | F67 |  | [M1084-material-node-viewing.md](PLAN/MILESTONES/M1084-material-node-viewing.md) |
| M1085 | Bake Shader Outputs | todo | M1084 |  | E9 |  |  | [M1085-bake-shader-outputs.md](PLAN/MILESTONES/M1085-bake-shader-outputs.md) |
| M1096 | Gate Flakes Round 4 | done | M1015 | natron-executor-4 | E14 |  |  | [M1096-gate-flakes-round-4.md](PLAN/MILESTONES/M1096-gate-flakes-round-4.md) |
| M1086 | Fresh File Stamps For New Readers | done | - | natron-executor-3 | E14 | F58 |  | [M1086-fresh-file-stamps-for-new-readers.md](PLAN/MILESTONES/M1086-fresh-file-stamps-for-new-readers.md) |
| M1088 | StillsCrop Overlay On Served Files | todo | - |  | E29 |  |  | [M1088-stillscrop-overlay-on-served-files.md](PLAN/MILESTONES/M1088-stillscrop-overlay-on-served-files.md) |
| M1087 | Raw Grade | todo | - |  | E29 |  |  | [M1087-raw-grade.md](PLAN/MILESTONES/M1087-raw-grade.md) |
| M1089 | Per-Layer Geometry Edit Counts | todo | - |  | E9 | F60 |  | [M1089-per-layer-geometry-edit-counts.md](PLAN/MILESTONES/M1089-per-layer-geometry-edit-counts.md) |
| M1090 | Solver Draft Render Check | todo | - |  | E22 |  |  | [M1090-solver-draft-render-check.md](PLAN/MILESTONES/M1090-solver-draft-render-check.md) |
| M1091 | Cycles Instance Display Colours | done | - | natron-executor-7 | E9 | F56 |  | [M1091-cycles-instance-display-colours.md](PLAN/MILESTONES/M1091-cycles-instance-display-colours.md) |
| M1092 | Storm Untextured Dome Light | done | - | natron-executor-7 | E9 | F56 |  | [M1092-storm-untextured-dome-light.md](PLAN/MILESTONES/M1092-storm-untextured-dome-light.md) |
| M1093 | Flush Queued Knobs Before Python Renders | doing | - | natron-executor-6 | E14 |  |  | [M1093-flush-queued-knobs-before-python-renders.md](PLAN/MILESTONES/M1093-flush-queued-knobs-before-python-renders.md) |
| M1094 | Export Prefix Follows Renames | done | M487 | natron-executor-5 | E26 | F32 | | [M1094-export-prefix-follows-renames.md](PLAN/MILESTONES/M1094-export-prefix-follows-renames.md) |
| M1095 | Defocus Traced FFT Gather | todo | M294 |  | E24 |  |  | [M1095-defocus-traced-fft-gather.md](PLAN/MILESTONES/M1095-defocus-traced-fft-gather.md) |
| M1097 | Lookdev Utility Map Bakes | todo | - |  | E9 |  |  | [M1097-lookdev-utility-map-bakes.md](PLAN/MILESTONES/M1097-lookdev-utility-map-bakes.md) |
| M1098 | USDMeshMaps Live Node | todo | M1097 |  | E9 |  |  | [M1098-usdmeshmaps-live-node.md](PLAN/MILESTONES/M1098-usdmeshmaps-live-node.md) |
| M1099 | High To Low Map Baking | todo | M1098 |  | E9 |  |  | [M1099-high-to-low-map-baking.md](PLAN/MILESTONES/M1099-high-to-low-map-baking.md) |
| M1100 | Correct Four Lens Files | done | M1057 | natron-executor-networked-1 | E24 | F13 |  | [M1100-correct-four-lens-files.md](PLAN/MILESTONES/M1100-correct-four-lens-files.md) |
| M1101 | Tighter Traced Lens Halo Limits | todo | M294, M1057 |  |  |  |  | [M1101-tighter-traced-lens-halo-limits.md](PLAN/MILESTONES/M1101-tighter-traced-lens-halo-limits.md) |
| M1102 | UV Edit Mesh Off The GUI Thread | todo | M736, M737 |  |  |  |  | [M1102-uv-edit-mesh-off-gui-thread.md](PLAN/MILESTONES/M1102-uv-edit-mesh-off-gui-thread.md) |
| M1103 | Geometry Viewer Crash Fixes | done | - | natron-executor-3 | E9 | F68 |  | [M1103-geometry-viewer-crash-fixes.md](PLAN/MILESTONES/M1103-geometry-viewer-crash-fixes.md) |
| M1104 | USDToGeo Mixed Interpolation | done | - | natron-executor-3 | E9 | F68 |  | [M1104-usdtogeo-mixed-interpolation.md](PLAN/MILESTONES/M1104-usdtogeo-mixed-interpolation.md) |
| M1105 | Layered Export Keeps Geometry | done | - | natron-executor-3 | E9 | F68 |  | [M1105-layered-export-keeps-geometry.md](PLAN/MILESTONES/M1105-layered-export-keeps-geometry.md) |
| M1106 | Removed Attributes Stay Removed | done | M1104 | natron-executor-3 | E9 | F68 |  | [M1106-removed-attributes-stay-removed.md](PLAN/MILESTONES/M1106-removed-attributes-stay-removed.md) |
| M1107 | GeoMerge Mixed Attribute Classes | done | M1104 | natron-executor-3 | E9 | F68 |  | [M1107-geomerge-mixed-attribute-classes.md](PLAN/MILESTONES/M1107-geomerge-mixed-attribute-classes.md) |
| M1108 | FFmpeg In The Build | todo | - |  | E3 |  |  | [M1108-ffmpeg-in-the-build.md](PLAN/MILESTONES/M1108-ffmpeg-in-the-build.md) |
| M1109 | Movie Files In Read | todo | M1108 |  | E3 |  |  | [M1109-movie-files-in-read.md](PLAN/MILESTONES/M1109-movie-files-in-read.md) |
| M1110 | GPU Movie Decode | todo | M1109 |  | E3 |  |  | [M1110-gpu-movie-decode.md](PLAN/MILESTONES/M1110-gpu-movie-decode.md) |
| M1111 | m404 Seek GUI Stall | done | M1015 | natron-executor-4 |  |  |  | [M1111-m404-seek-gui-stall.md](PLAN/MILESTONES/M1111-m404-seek-gui-stall.md) |
| M1112 | Spherical Projection Convert | todo | M780 |  |  |  |  | [M1112-spherical-projection-convert.md](PLAN/MILESTONES/M1112-spherical-projection-convert.md) |
| M1117 | Geometry Cache Keeps Node Warnings | todo | M1103 |  |  |  |  | [M1117-geometry-cache-keeps-node-warnings.md](PLAN/MILESTONES/M1117-geometry-cache-keeps-node-warnings.md) |
| M1118 | Animated Geometry In Components And Empty Frames | todo | M1105 |  |  |  |  | [M1118-animated-geometry-in-components.md](PLAN/MILESTONES/M1118-animated-geometry-in-components.md) |
| M1119 | MoonRay Mesh Light Geometry Release | done | - |  |  |  |  | [M1119-moonray-mesh-light-geometry-release.md](PLAN/MILESTONES/M1119-moonray-mesh-light-geometry-release.md) |
| M1120 | Time-Varying Removed Attribute Blocks | todo | M1106 |  |  |  |  | [M1120-time-varying-removed-attribute-blocks.md](PLAN/MILESTONES/M1120-time-varying-removed-attribute-blocks.md) |
| M1121 | Deleted Attributes Across Merged Reads | todo | M1106, M1107 |  |  |  |  | [M1121-deleted-attributes-across-merged-reads.md](PLAN/MILESTONES/M1121-deleted-attributes-across-merged-reads.md) |
| M1122 | Asset Cache Restore | done | - | natron-executor-4 | E2 |  |  | [M1122-asset-cache-restore.md](PLAN/MILESTONES/M1122-asset-cache-restore.md) |
| M1123 | Analytic Logo Mark Bounds | todo | M382 |  |  |  |  | [M1123-analytic-logo-mark-bounds.md](PLAN/MILESTONES/M1123-analytic-logo-mark-bounds.md) |
| M1124 | Edit Mode Folded Knob Stepping | todo | M1035, M1036, M1037 |  |  |  |  | [M1124-edit-mode-folded-knob-stepping.md](PLAN/MILESTONES/M1124-edit-mode-folded-knob-stepping.md) |
| M1125 | Storm MaterialX Default Texcoords | todo | M1084 |  |  |  |  | [M1125-storm-materialx-default-texcoords.md](PLAN/MILESTONES/M1125-storm-materialx-default-texcoords.md) |
| M1126 | Python Display Minimum On Native Knobs | todo | - |  |  |  |  | [M1126-python-display-minimum-on-native-knobs.md](PLAN/MILESTONES/M1126-python-display-minimum-on-native-knobs.md) |
| M1127 | Release Ccache Hit Rate | done | - | natron-art-design |  |  |  | [M1127-release-ccache-hit-rate.md](PLAN/MILESTONES/M1127-release-ccache-hit-rate.md) |
| M1128 | Keep Added Shaders On Material Reload | todo | M1080 |  |  |  |  | [M1128-keep-added-shaders-on-material-reload.md](PLAN/MILESTONES/M1128-keep-added-shaders-on-material-reload.md) |
| M1129 | Edit Mode UAT Round 1 Fixes | done | M1037 | natron-executor-3 | E10 | F65 |  | [M1129-edit-mode-uat-round-1-fixes.md](PLAN/MILESTONES/M1129-edit-mode-uat-round-1-fixes.md) |
| M1130 | Stills Thumbnail Job Load And Lifetime | done | - | natron-executor-7 |  |  |  | [M1130-stills-thumbnail-job-load-and-lifetime.md](PLAN/MILESTONES/M1130-stills-thumbnail-job-load-and-lifetime.md) |
| M1131 | ~~Cache Prune Without Ccache Entries~~ | cancelled | - |  |  |  |  | [M1131-cache-prune-without-ccache-entries.md](PLAN/MILESTONES/M1131-cache-prune-without-ccache-entries.md) |
| M1132 | Animated Texture Paths In Materials | todo | M1084 |  |  |  |  | [M1132-animated-texture-paths-in-materials.md](PLAN/MILESTONES/M1132-animated-texture-paths-in-materials.md) |
| M1134 | Faster Stills Thumbnails | done | M1130 | natron-executor-3 |  |  |  | [M1134-faster-stills-thumbnails.md](PLAN/MILESTONES/M1134-faster-stills-thumbnails.md) |
| M1133 | Anchor UAT Round 2 Fixes | done | - | natron-executor-2 | E31 | F53 |  | [M1133-anchor-uat-round-2-fixes.md](PLAN/MILESTONES/M1133-anchor-uat-round-2-fixes.md) |
| M1135 | Vector Node Icon Drawing | done | - | natron-executor-3 | E10 | F69 |  | [M1135-vector-node-icon-drawing.md](PLAN/MILESTONES/M1135-vector-node-icon-drawing.md) |
| M1136 | Icon Accent Style | done | M1135 | natron-executor-3 | E10 | F69 |  | [M1136-icon-accent-style.md](PLAN/MILESTONES/M1136-icon-accent-style.md) |
| M1137 | Image Node Icons Redrawn | doing | M1136 | natron-executor-3 | E10 | F69 |  | [M1137-image-node-icons-redrawn.md](PLAN/MILESTONES/M1137-image-node-icons-redrawn.md) |
| M1138 | USD And Built-In Icons Redrawn | todo | M1137, M825, M896 |  | E10 | F69 |  | [M1138-usd-and-built-in-icons-redrawn.md](PLAN/MILESTONES/M1138-usd-and-built-in-icons-redrawn.md) |
| M1139 | Lookdev Stage Toolset | todo | - |  | E22 | F70 |  | [M1139-lookdev-stage-toolset.md](PLAN/MILESTONES/M1139-lookdev-stage-toolset.md) |
| M1140 | High-Res Pyro Toolset Base | todo | M1139, M896 |  | E22 | F70 |  | [M1140-high-res-pyro-toolset-base.md](PLAN/MILESTONES/M1140-high-res-pyro-toolset-base.md) |
| M1141 | Chimney Smoke Toolset | todo | M1140 |  | E22 | F70 |  | [M1141-chimney-smoke-toolset.md](PLAN/MILESTONES/M1141-chimney-smoke-toolset.md) |
| M1142 | Campfire Toolset | todo | M1140 |  | E22 | F70 |  | [M1142-campfire-toolset.md](PLAN/MILESTONES/M1142-campfire-toolset.md) |
| M1143 | Gasoline Explosion Toolset | todo | M1140 |  | E22 | F70 |  | [M1143-gasoline-explosion-toolset.md](PLAN/MILESTONES/M1143-gasoline-explosion-toolset.md) |
| M1144 | Coloured Dust Burst Toolset | todo | M1140, M1148 |  | E22 | F70 |  | [M1144-coloured-dust-burst-toolset.md](PLAN/MILESTONES/M1144-coloured-dust-burst-toolset.md) |
| M1145 | Interface Icons As SVG | todo | M1136 |  | E10 | F69 |  | [M1145-interface-icons-as-svg.md](PLAN/MILESTONES/M1145-interface-icons-as-svg.md) |
| M1146 | MoonRay MaterialX Golden Recording | todo | - |  | E14 |  |  | [M1146-moonray-materialx-golden-recording.md](PLAN/MILESTONES/M1146-moonray-materialx-golden-recording.md) |
| M1147 | Traced ZDefocus Slower On GPU | todo | M294, M1057 |  | E24 |  |  | [M1147-traced-zdefocus-slower-on-gpu.md](PLAN/MILESTONES/M1147-traced-zdefocus-slower-on-gpu.md) |
| M1148 | Volume Scatter Colour Field | todo | M896 |  | E22 | F70 |  | [M1148-volume-scatter-colour-field.md](PLAN/MILESTONES/M1148-volume-scatter-colour-field.md) |
| M1149 | Node Label Font Size In Points | todo | M1133 | | | |  | [M1149-node-label-font-size-in-points.md](PLAN/MILESTONES/M1149-node-label-font-size-in-points.md) |
| M1150 | Cinema And Anamorphic Lenses On Main | done | - | natron-executor-6 | E24 | |  | [M1150-cinema-and-anamorphic-lenses-on-main.md](PLAN/MILESTONES/M1150-cinema-and-anamorphic-lenses-on-main.md) |
| M1151 | LensFlare Biconic Surfaces | done | M1150 | natron-executor-6 | E24 | F31 |  | [M1151-lensflare-biconic-surfaces.md](PLAN/MILESTONES/M1151-lensflare-biconic-surfaces.md) |
| M1152 | LensFlare Depth Layer Detection | done | - | natron-executor-6 | E24 | F31 |  | [M1152-lensflare-depth-layer-detection.md](PLAN/MILESTONES/M1152-lensflare-depth-layer-detection.md) |
| M1153 | Shader View Placeholder Parity | todo | M1080, M1084 |  |  |  |  | [M1153-shader-view-placeholder-parity.md](PLAN/MILESTONES/M1153-shader-view-placeholder-parity.md) |
| M1154 | Shared Material Builder Base | todo | M1080 |  |  |  |  | [M1154-shared-material-builder-base.md](PLAN/MILESTONES/M1154-shared-material-builder-base.md) |
| M1155 | USDDiff Node | todo | M578 |  |  |  |  | [M1155-usddiff-node.md](PLAN/MILESTONES/M1155-usddiff-node.md) |
| M1156 | Patent Lens Corrections | todo | - |  | E24 |  |  | [M1156-three-patent-lenses-out-of-focus.md](PLAN/MILESTONES/M1156-three-patent-lenses-out-of-focus.md) |
| M1157 | Stale GUI Script Expectations | todo | - |  | E14 |  |  | [M1157-stale-gui-script-expectations.md](PLAN/MILESTONES/M1157-stale-gui-script-expectations.md) |
| M1158 | Serialised Tracker Solves | todo | M489 |  | E14 |  |  | [M1158-serialised-tracker-solves.md](PLAN/MILESTONES/M1158-serialised-tracker-solves.md) |
| M1159 | Curve Kernel Rename | done | M488, M1067 | natron-executor-5 | E26 | F32 | | [M1159-curve-kernel-rename.md](PLAN/MILESTONES/M1159-curve-kernel-rename.md) |
| M1160 | Curve Cook Test Flakes | done | M489, M490 | natron-executor-5 | E26 | F32 | | [M1160-curve-cook-test-flakes.md](PLAN/MILESTONES/M1160-curve-cook-test-flakes.md) |
| M1161 | Zero Shutter Warning | todo | - |  | E9 |  |  | [M1161-zero-shutter-warning.md](PLAN/MILESTONES/M1161-zero-shutter-warning.md) |
| M1162 | GPU Map Range Recording | todo | M294 |  | E5 |  |  | [M1162-gpu-map-range-recording.md](PLAN/MILESTONES/M1162-gpu-map-range-recording.md) |
| M1163 | Node Transforms In Viewer | done | - | natron-executor-2 | E9 | F59 |  | [M1163-node-transforms-in-viewer.md](PLAN/MILESTONES/M1163-node-transforms-in-viewer.md) |
| M1164 | Double-Click Edit Targets | done | M1163 | natron-executor-2 | E9 | F59 |  | [M1164-double-click-edit-targets.md](PLAN/MILESTONES/M1164-double-click-edit-targets.md) |
| M1165 | Expose Remaining MoonRay Settings | todo | - |  |  |  |  | [M1165-expose-remaining-moonray-settings.md](PLAN/MILESTONES/M1165-expose-remaining-moonray-settings.md) |
| M1166 | Material Graph Names And Layout | done | - | natron-executor-7 | E9 | F67 |  | [M1166-material-graph-names-and-layout.md](PLAN/MILESTONES/M1166-material-graph-names-and-layout.md) |
| M1167 | Material Viewer Light Rotation And Shader Ball | done | - | natron-executor-7 | E9 | F67 |  | [M1167-material-viewer-light-rotation-and-shader-ball.md](PLAN/MILESTONES/M1167-material-viewer-light-rotation-and-shader-ball.md) |
| M1169 | Node Load Failure Crash | done | - | natron-executor-6 |  |  |  | [M1169-node-load-failure-crash.md](PLAN/MILESTONES/M1169-node-load-failure-crash.md) |
| M1170 | Set Overlay Key Memo And Cycle Key | todo | M940 |  |  |  |  | [M1170-set-overlay-key-memo-and-cycle-key.md](PLAN/MILESTONES/M1170-set-overlay-key-memo-and-cycle-key.md) |
| M1171 | Reset Keeps Other Projects' Stamps | todo | M1086 |  |  |  |  | [M1171-reset-keeps-other-projects-stamps.md](PLAN/MILESTONES/M1171-reset-keeps-other-projects-stamps.md) |
| M1172 | GUI Scripts Read Time-Sampled Geometry | done | - | natron-executor-4 |  |  |  | [M1172-gui-scripts-read-time-sampled-geometry.md](PLAN/MILESTONES/M1172-gui-scripts-read-time-sampled-geometry.md) |
| M1168 | Gate Flakes Round 5 | done | - | natron-executor-4 |  |  |  | [M1168-gate-flakes-round-5.md](PLAN/MILESTONES/M1168-gate-flakes-round-5.md) |
| M1173 | MoonRay Closure Shaders | done | - | natron-executor-5 | E9 | F71 |  | [M1173-moonray-closure-shaders.md](PLAN/MILESTONES/M1173-moonray-closure-shaders.md) |
| M1174 | MoonRay Closure Translation | done | M1173 | natron-executor-5 | E9 | F71 |  | [M1174-moonray-closure-translation.md](PLAN/MILESTONES/M1174-moonray-closure-translation.md) |
| M1175 | MoonRay Height To Normal | done | - | natron-executor-5 | E9 | F71 |  | [M1175-moonray-height-to-normal.md](PLAN/MILESTONES/M1175-moonray-height-to-normal.md) |
| M1176 | Superseded Cooks Keep Failures | todo | M1160 |  | E26 |  |  | [M1176-superseded-cooks-keep-failures.md](PLAN/MILESTONES/M1176-superseded-cooks-keep-failures.md) |
| M1177 | Served Volume Refresh Race | todo | M941 |  |  |  |  | [M1177-served-volume-refresh-race.md](PLAN/MILESTONES/M1177-served-volume-refresh-race.md) |
| M1178 | Projection Sample Keys Wait For Knob Writes | todo | M833 |  |  |  |  | [M1178-projection-sample-keys-wait-for-knob-writes.md](PLAN/MILESTONES/M1178-projection-sample-keys-wait-for-knob-writes.md) |
| M1179 | Ctest Longest-First Order | done | - | natron-executor-8 | E2 |  |  | [M1179-ctest-longest-first-order.md](PLAN/MILESTONES/M1179-ctest-longest-first-order.md) |
| M1180 | Heavy Ctest Tier | done | - | natron-executor-8 | E2 |  |  | [M1180-heavy-ctest-tier.md](PLAN/MILESTONES/M1180-heavy-ctest-tier.md) |
| M1181 | Debug Test Time Budget | done | M1180 | natron-executor-8 | E2 |  |  | [M1181-debug-test-time-budget.md](PLAN/MILESTONES/M1181-debug-test-time-budget.md) |
| M1182 | Dev Loop Remote Tier | done | - | natron-executor-8 | E2 |  |  | [M1182-dev-loop-remote-tier.md](PLAN/MILESTONES/M1182-dev-loop-remote-tier.md) |
| M1183 | Release Ctest Summary Arguments | todo | M1180 |  |  |  |  | [M1183-release-ctest-summary-arguments.md](PLAN/MILESTONES/M1183-release-ctest-summary-arguments.md) |
| M1184 | Pinned Clang-Format In Dev Image | done | - | natron-executor-1 | E2 |  |  | [M1184-pinned-clang-format-in-dev-image.md](PLAN/MILESTONES/M1184-pinned-clang-format-in-dev-image.md) |
| M1185 | Restore Dropped Cache Stress Tests | todo | M1151 |  |  |  |  | [M1185-restore-dropped-cache-stress-tests.md](PLAN/MILESTONES/M1185-restore-dropped-cache-stress-tests.md) |
| M1186 | Follow Layer Rename And Refresh | todo | M453 |  |  |  |  | [M1186-follow-layer-rename-and-refresh.md](PLAN/MILESTONES/M1186-follow-layer-rename-and-refresh.md) |
| M1187 | Viewer Process Picker Without Re-Render | todo | M1017 |  |  |  |  | [M1187-viewer-process-picker-without-re-render.md](PLAN/MILESTONES/M1187-viewer-process-picker-without-re-render.md) |
| M1188 | Open Layer Scan Reset Crash | done | - | natron-executor-4 |  |  |  | [M1188-open-layer-scan-reset-crash.md](PLAN/MILESTONES/M1188-open-layer-scan-reset-crash.md) |
| M1189 | Anamorphic LensFlare Starburst | todo | M1151 |  |  |  |  | [M1189-anamorphic-lensflare-starburst.md](PLAN/MILESTONES/M1189-anamorphic-lensflare-starburst.md) |
| M1190 | MoonRay Missing Dome Texture | todo | M1092 |  |  |  |  | [M1190-moonray-missing-dome-texture.md](PLAN/MILESTONES/M1190-moonray-missing-dome-texture.md) |
| M1191 | Gate Flakes Round 6 | done | - | natron-executor-4 | E14 |  |  | [M1191-gate-flakes-round-6.md](PLAN/MILESTONES/M1191-gate-flakes-round-6.md) |
| M1192 | Clang-Format Pin Single Source | done | - | natron-executor-1 | E2 |  |  | [M1192-clang-format-pin-single-source.md](PLAN/MILESTONES/M1192-clang-format-pin-single-source.md) |
| M1193 | Baker Unnormalized Tangent Frame | todo | M671 |  |  |  |  | [M1193-baker-unnormalized-tangent-frame.md](PLAN/MILESTONES/M1193-baker-unnormalized-tangent-frame.md) |
| M1195 | Reset Scan Waits On Loading Layer | todo | M1188 |  |  |  |  | [M1195-reset-scan-waits-on-loading-layer.md](PLAN/MILESTONES/M1195-reset-scan-waits-on-loading-layer.md) |
| M1196 | Python Input Reads Match Connect Checks | todo | M663 |  |  |  |  | [M1196-python-input-reads-match-connect-checks.md](PLAN/MILESTONES/M1196-python-input-reads-match-connect-checks.md) |
| M1197 | Thumbnail Cancel Under Load | done | M1134 | natron-executor-4 |  |  |  | [M1197-thumbnail-cancel-under-load.md](PLAN/MILESTONES/M1197-thumbnail-cancel-under-load.md) |
| M1201 | Parallel EXR Write For Renders | todo | M663 |  |  |  |  | [M1201-parallel-exr-write-for-renders.md](PLAN/MILESTONES/M1201-parallel-exr-write-for-renders.md) |
| M1202 | Stack Analyzer Skips Blocked Threads | todo | - |  |  |  |  | [M1202-stack-analyzer-skips-blocked-threads.md](PLAN/MILESTONES/M1202-stack-analyzer-skips-blocked-threads.md) |
| M1203 | Shader Ball Geometry Settings UI Hang | todo | M972 |  |  |  |  | [M1203-shader-ball-geometry-settings-ui-hang.md](PLAN/MILESTONES/M1203-shader-ball-geometry-settings-ui-hang.md) |
| M1194 | Fog Box In Cycles And MoonRay | todo | M760 |  | E9 |  |  | [M1194-fog-box-in-cycles-and-moonray.md](PLAN/MILESTONES/M1194-fog-box-in-cycles-and-moonray.md) |
| M1198 | GeoMaskByGeometry Fast Winding Number | todo | M1113 |  |  |  |  | [M1198-geomaskbygeometry-fast-winding-number.md](PLAN/MILESTONES/M1198-geomaskbygeometry-fast-winding-number.md) |
| M1199 | GeoPrototypes Per-Row Group Pickers | todo | M1114 |  |  |  |  | [M1199-geoprototypes-per-row-group-pickers.md](PLAN/MILESTONES/M1199-geoprototypes-per-row-group-pickers.md) |
| M1200 | GeoAttribFromMap Camera Path Gtest | todo | M794 |  |  |  |  | [M1200-geoattribfrommap-camera-path-gtest.md](PLAN/MILESTONES/M1200-geoattribfrommap-camera-path-gtest.md) |
| M1204 | Cycles Holds Geometry Edits | done | - | natron-executor-1 |  |  |  | [M1204-cycles-holds-geometry-edits.md](PLAN/MILESTONES/M1204-cycles-holds-geometry-edits.md) |
| M1205 | Anamorphic Front-Group Focus | done | M476 | natron-executor-6 | E24 | F13 |  | [M1205-anamorphic-front-group-focus.md](PLAN/MILESTONES/M1205-anamorphic-front-group-focus.md) |
| M1206 | MoonRay Instance Memory | todo | M810, M1173 |  |  |  |  | [M1206-moonray-instance-memory.md](PLAN/MILESTONES/M1206-moonray-instance-memory.md) |
| M1207 | Lazy Texture Channel Range Scan | todo | M287 |  |  |  |  | [M1207-lazy-texture-channel-range-scan.md](PLAN/MILESTONES/M1207-lazy-texture-channel-range-scan.md) |
| M1208 | GPU Tracer Mesh Buffers Memory Budget | todo | M931 |  |  |  |  | [M1208-gpu-tracer-mesh-buffers-memory-budget.md](PLAN/MILESTONES/M1208-gpu-tracer-mesh-buffers-memory-budget.md) |
| M1209 | Storm Draws Only The Budget | todo | M679 |  |  |  |  | [M1209-storm-draws-only-the-budget.md](PLAN/MILESTONES/M1209-storm-draws-only-the-budget.md) |
| M1210 | MoonRay Render Memory Stat | todo | M810, M1173 |  |  |  |  | [M1210-moonray-render-memory-stat.md](PLAN/MILESTONES/M1210-moonray-render-memory-stat.md) |
| M1211 | MoonRay Test Flakes | todo |  |  |  |  |  | [M1211-moonray-test-flakes.md](PLAN/MILESTONES/M1211-moonray-test-flakes.md) |
| M1212 | Roto Paint Tree Nodes In Deactivated Layers | todo | - |  |  |  |  | [M1212-roto-paint-tree-nodes-in-deactivated-layers.md](PLAN/MILESTONES/M1212-roto-paint-tree-nodes-in-deactivated-layers.md) |
| M1213 | Cost-Aware Abort Checks In Kernel Loops | todo | M1197 |  |  |  |  | [M1213-cost-aware-abort-checks-in-kernel-loops.md](PLAN/MILESTONES/M1213-cost-aware-abort-checks-in-kernel-loops.md) |
| M1214 | Render Settings Missing Camera Warning | todo | - |  |  |  |  | [M1214-render-settings-missing-camera-warning.md](PLAN/MILESTONES/M1214-render-settings-missing-camera-warning.md) |
| M1215 | Live Texture Warning Race | done | - | natron-executor-4 |  |  |  | [M1215-live-texture-warning-race.md](PLAN/MILESTONES/M1215-live-texture-warning-race.md) |
| M1216 | Release Build Runner OOM | doing | - | natron-executor-4 |  |  |  | [M1216-release-build-runner-oom.md](PLAN/MILESTONES/M1216-release-build-runner-oom.md) |
| M1217 | Roto Undo And Linked Knob Refresh Tests | todo | - |  |  |  |  | [M1217-roto-undo-and-linked-knob-refresh-tests.md](PLAN/MILESTONES/M1217-roto-undo-and-linked-knob-refresh-tests.md) |
| M1218 | Shader View Cancel And Readout | todo | - |  |  |  |  | [M1218-shader-view-cancel-and-readout.md](PLAN/MILESTONES/M1218-shader-view-cancel-and-readout.md) |
| M1219 | MoonRay MaterialX UDIM Shader Fix | todo | - |  |  |  |  | [M1219-moonray-materialx-udim-shader-fix.md](PLAN/MILESTONES/M1219-moonray-materialx-udim-shader-fix.md) |
| M1220 | Storm MaterialX Live UDIM Textures | todo | - |  |  |  |  | [M1220-storm-materialx-live-udim-textures.md](PLAN/MILESTONES/M1220-storm-materialx-live-udim-textures.md) |
| M1221 | Concave Faces Display Correctly | todo | - |  |  |  |  | [M1221-concave-faces-display-correctly.md](PLAN/MILESTONES/M1221-concave-faces-display-correctly.md) |
| M1222 | USDScatterInstances Remove Overlaps | todo | M792, M793 |  |  |  |  | [M1222-usdscatterinstances-remove-overlaps.md](PLAN/MILESTONES/M1222-usdscatterinstances-remove-overlaps.md) |
| M1223 | Lint On Pushes To Main | doing | - | natron-executor-1 | E2 |  |  | [M1223-lint-on-pushes-to-main.md](PLAN/MILESTONES/M1223-lint-on-pushes-to-main.md) |
| M1224 | Viewer Process Edits Repaint | doing | - | natron-executor-1 |  |  |  | [M1224-viewer-process-edits-repaint.md](PLAN/MILESTONES/M1224-viewer-process-edits-repaint.md) |
| M1225 | Viewer Survives Oversized Storm Draws | doing | - | natron-executor-3 | E30 | F60 |  | [M1225-viewer-survives-oversized-storm-draws.md](PLAN/MILESTONES/M1225-viewer-survives-oversized-storm-draws.md) |
| M1226 | Budget Counts Shown Purposes | doing | - | natron-executor-3 | E30 | F60 |  | [M1226-budget-counts-shown-purposes.md](PLAN/MILESTONES/M1226-budget-counts-shown-purposes.md) |
| M1227 | BBox Mode Sheds Loaded Geometry | todo | - |  | E30 | F60 |  | [M1227-bbox-mode-sheds-loaded-geometry.md](PLAN/MILESTONES/M1227-bbox-mode-sheds-loaded-geometry.md) |
| M1228 | Fast Draw Mode Switch On Heavy Stages | todo | - |  | E30 | F60 |  | [M1228-fast-draw-mode-switch-on-heavy-stages.md](PLAN/MILESTONES/M1228-fast-draw-mode-switch-on-heavy-stages.md) |
| M1229 | Main Thread Never Waits On Storm GL | todo | - |  | E30 | F60 |  | [M1229-main-thread-never-waits-on-storm-gl.md](PLAN/MILESTONES/M1229-main-thread-never-waits-on-storm-gl.md) |
| M1230 | Trustworthy Viewer Profile Counters | todo | - |  | E30 | F60 |  | [M1230-trustworthy-viewer-profile-counters.md](PLAN/MILESTONES/M1230-trustworthy-viewer-profile-counters.md) |
| M1231 | PyroSolver Spill Writes Outside Commit Lock | todo | M920 |  |  |  |  | [M1231-pyrosolver-spill-writes-outside-commit-lock.md](PLAN/MILESTONES/M1231-pyrosolver-spill-writes-outside-commit-lock.md) |
| M1232 | Render Output Edge Mode Black | todo | - |  |  |  |  | [M1232-render-output-edge-mode-black.md](PLAN/MILESTONES/M1232-render-output-edge-mode-black.md) |
| M1233 | Core Profile GL Refusal Works | todo | - |  |  |  |  | [M1233-core-profile-gl-refusal-works.md](PLAN/MILESTONES/M1233-core-profile-gl-refusal-works.md) |
| M1234 | Budget Camera-Move Check Tolerates Slow Frames | todo | - |  |  |  |  | [M1234-budget-camera-move-check-tolerates-slow-frames.md](PLAN/MILESTONES/M1234-budget-camera-move-check-tolerates-slow-frames.md) |

# Epics

| ID | Name | Goal |
|----|------|------|
| E1 | Qt6 Foundation | Land the Linux-only Qt6.8 / C++20 toolchain and dependency baseline. |
| E2 | Build, CI And Release | Make builds fast and CI gating, and ship relocatable releases. |
| E3 | Native Nodes And I/O | Replace OFX-hosted core nodes and I/O with native, metadata-aware ones. |
| E4 | Layers And Channels | Model image data as layers and channels rather than planes. |
| E5 | GPU Compute | Run native node kernels on the GPU with managed placement and residency. |
| E6 | Render Performance | Remove render hotspots and scale the scheduler across cores and memory. |
| E7 | Project Format | Redesign the project file and the serialization, hashing and undo beneath it. |
| E8 | Deep Compositing | Support deep images end to end, from typed edges to filtering. |
| E9 | USD And 3D | Bring USD/Hydra-based 3D scenes and geometry into the node graph. |
| E10 | UI Polish | Polish node graph interaction, menus and visuals. |
| E11 | Live Collaboration | Let several artists edit one graph in a live session. |
| E12 | Graph Diff And Merge | Diff and merge node graphs, with a UI to resolve conflicts. |
| E13 | RFV | Add Reverse-flow Variable feature - arbitrary data that travels up the graph, like frame context. |
| E14 | Architecture | Solidify architecture, considering correctness, performance, robustness, etc. |
| E15 | Loops And I-Nodes | Let a Map drive any effect per pixel, through exact native I-nodes and a Houdini-style loop block over any subgraph. |
| E16 | AI Tools | Bring darktable's AI tools in as scene-linear-safe nodes and a Roto object-select tool, run on ncnn with an on-demand model manager. |
| E17 | darktable Image Tools | Port darktable's scene-referred image modules as native nodes on a shared edge-aware filter library. |
| E18 | Motion Vectors | Generate dense motion vectors natively and move Roto, paint and SplineWarp curves along them. |
| E19 | Utility Renderer | Ship Nucleon Utility, a GPU-native ray-traced Hydra utility renderer with CPU fallback, AOVs, motion blur, subdivision and deep output. |
| E20 | OpenNucleon Rebrand | Rename the project OpenNucleon and the app Nucleon throughout, with new logo, splash and icons. |
| E21 | Nucleon 1.0 Release | Ship Nucleon 1.0 with a public landing site, versioned online and bundled reference docs, release notes and an honest versioning and beta channel. |
| E22 | Simulation And Solvers | Loop, solve and simulate native geometry and images: For-Each and Solver blocks, a POP-style particle system, and 2D fluids. |
| E23 | Overlay Flow | Show node overlays wherever their image goes: off the render path, deformed through warps, and on projected or textured geometry. |
| E24 | Lens Optics | Trace real lens prescriptions for physically based bokeh and lens flares from one shared optics library, lens database and aperture model. |
| E25 | Kernel Networks | Build kernel code as node graphs: geometry, particle and image VOPs on the generic port-network core, plus an image wrangle. |
| E26 | Curve Networks | Drive animation from curve networks: cooked curve graphs exported onto knobs and shapes, with sources and animation layers. |
| E27 | Scene Authoring And Lighting | Close the feature-gap survey: prim, collection and light-link authoring, render attributes and regions, light mixing, render catalogue, restructure and instance edits, and scene inspection. |
| E28 | 3D Viewer Tools | Edit scenes and native geometry directly in the 3D viewer: tool, display and top toolbars, transform handles, snapping, marker controls and group pickers. |
| E29 | Photo Library | Use the app as a photo library and raw developer: a catalog with culling, keywords and collections, XMP sidecars, versioned per-image edit projects and batch export. |
| E30 | Environment Set Dressing | Close the Clarisse set-dressing gaps: hands-on instance painting, picking and surface placement, one-node scattering, instance editing and retiming, overlap removal and image-driven attributes. |
| E31 | Anchors And Links | Organise and navigate big graphs with native named anchors, hidden-edge links and local links, a picker and back/forward history. |
| E32 | Kernel Authoring Tools | Make writing kernel code pleasant: a full language reference, a code editor with highlighting, completion and signature help, and sub-graphs that open framed. |
| E33 | Picture Formation And Print | Form display pictures and print previews from scene-linear data: viewer processes, display rendering transforms and looks, camera colour converters and soft proofing. |
| E34 | Renderer Integrations | Give every renderer one integration object, so a new Hydra renderer works by default, improves with a data file and never needs its name checked in shared code. |

# Features

| ID | Name | Status | Owner | Needs | Branch | Goal |
|----|------|--------|-------|-------|--------|------|
| F1 | VDB Volumes | landed |  |  | feature/f1-vdb-volumes | Bring a VDB into the scene, shade it with one material across Storm, Cycles and MoonRay, and inspect it in the viewer. |
| F2 | Native Shader Networks | landed | natron-executor-1 | | feature/f2-native-shader-networks | Build, tweak and render each renderer's native shading networks from one builder node, with full or nearly full coverage of Cycles and MoonRay. |
| F3 | Cycles And MoonRay Delegates | landed | misty-marten |  | feature/f3-cycles-and-moonray-delegates | Bundle Cycles and MoonRay and render through them in USDRender and the viewer, with full render settings, tested on one AppImage. |
| F4 | Heavy Scene Viewer | landed |  |  | feature/f4-heavy-scene-viewer | Open and inspect production-sized USD scenes without blocking, with deferred loading, draw states and full prim inspection. |
| F5 | Live Sessions V1 | landed | natron-executor-3 | | feature/f5-live-sessions-v1 | Let several artists edit one graph live, with presence, per-user undo and viewer following. |
| F6 | Unified Tiered Cache | landed | bosley-executor | | feature/f6-unified-tiered-cache | Reuse unchanged upstream work across RAM, disk and VRAM so a downstream edit reaches the viewer within budget, and show truthfully what is rendering. |
| F7 | Natron Utility Core | landed | bosley-executor |  | feature/f7-natron-utility-core | A usable Nucleon Utility renderer on CPU and GPU, with materials, lights, sampling, reflection, subdivision and projection modes. Ships only after F9 - Delegate Projection lands, for M364 - Delegate Cancel Responsiveness. |
| F8 | Motion Vectors | landed | | | feature/f8-motion-vectors | Generate dense motion vectors classically, on the GPU and with a neural model, and move Roto and SplineWarp curves along them. |
| F9 | Delegate Projection | landed | bosley-native-nodes |  | feature/f9-delegate-projection | Live textures and camera projection in Cycles and MoonRay, with per-placement and deforming-geometry projection. |
| F10 | Viewer Polish | landed | bosley-native-nodes |  | feature/f10-viewer-polish | Ship a batch of small viewer and properties-panel fixes on one build and one UAT. |
| F11 | Texture Painting | landed | natron-executor-3 | | ship/f11-texture-painting | Paint directly on meshes in the 3D view with UDIM textures, layering over existing materials, baking and paint-through inputs, including painting native geometry with its own UV operators, attribute painting, and a Viewer 2D/3D switch. |
| F12 | Expression Speed | landed | natron-executor-5 |  | feature/f12-expression-speed | Benchmark Python knob expressions and make them cheap on large graphs, through a lighter interpreter path and a result cache. |
| F13 | ZDefocus Rework | shipping | natron-executor-6 |  | feature/f13-zdefocus-rework | Measure ZDefocus against ground truth, add traced lenses and debug outputs, match or exceed Higx Optics' traced bokeh, and revisit its engine from the results. |
| F14 | Map Blend I-Nodes | landed | bosley-executor |  | feature/f14-map-blend-i-nodes | Turn any subgraph into a Map-driven I-node through LoopEnd's Map blend and one Make I-Node action. |
| F15 | Native Geometry | landed | bosley-executor |  | feature/f15-native-geometry | A SOP-style native geometry context: a Houdini-like detail, bridges to USD, operators, Python and VEX-like wrangles, point editing and a geometry spreadsheet. |
| F16 | User Knob Editor | landed | bosley-executor |  | feature/f16-user-knob-editor | Create and manage user knobs in place on the properties panel, with type changes, undo, button scripts, drag-in links and copy/paste. |
| F17 | OpenNucleon Flag Day | open | natron-executor-3 |  | feature/f17-opennucleon-flag-day | Rename Natron to OpenNucleon/Nucleon throughout, code included, with new art and the GPLv3 relicence, landed in one switchover at a quiet time the user chooses. |
| F18 | Geometry Loops And Solver | landed | bosley-executor |  | feature/f18-geometry-loops-and-solver | Loop and solve native geometry: For-Each blocks on render contexts, a native geometry file cache, and a Solver SOP with a sim cache. |
| F19 | Particles | landed | natron-executor-2 |  | feature/f19-particles | A POP-style particle system on native geometry, with sources, forces, interaction, collisions, a GPU path and 2D image particles. Waits for F22 - Native VDB to land, for collisions. |
| F20 | ~~2D Fluids~~ | cancelled | natron-executor-6 | | feature/f20-2d-fluids | Grid smoke and fire simulated in image space from image sources and motion vectors, with a shading node. |
| F21 | Geometry Operators | landed | bosley-executor-2 | | feature/f21-geometry-operators | Houdini SOP operator batches: modeling, advanced modeling, attribute, deformer and time ops, PolyExtrude/Boolean/Fuse, and a Bezier curve primitive. |
| F22 | Native VDB | landed |  |  | feature/f22-native-vdb | An OpenVDB volume primitive in native geometry, bridged to USD, with conversion, SDF ops and a volume wrangle. |
| F23 | Deep Nodes | landed | natron-executor-4 |  | feature/f23-deep-nodes | Native deep filtering, transform, inspection and tier-2 nodes on the existing deep transport: OpenDCX DeepBlur and DeepTransform, DeepSample and a chosen DeepC-style set. |
| F24 | Deep Rendering | landed |  |  | feature/f24-deep-rendering | Render true deep images in process from Nucleon Utility, Cycles and MoonRay through one host-side deep render buffer, with DeepCompact. |
| F25 | Overlay Flow | landed | natron-executor-5 | | feature/f25-overlay-flow | Overlays deform through every warp and onto projected geometry, with CardProject25D's 2.5D projection carrying them through. |
| F26 | MaterialX Rendering | landed | natron-executor-7 | | feature/f26-materialx-rendering | Render MaterialX materials in Cycles and MoonRay through native translation, with .mtlx input and a USDOpenPBR lookdev node. |
| F27 | USD Layer Authoring | landed | - |  | feature/f27-usd-layer-authoring | Control which USD layers an export writes: layer breaks for delta-only files, named and nested layer files from one USDWrite, and a live preview of what will be written. |
| F28 | Colour Warp | landed | |  | feature/f28-colour-warp | A ColorWarp node: pick colours in the viewer and push them through colour space like warp pins, with a 3D colour-space view. |
| F29 | UI Polish Batch | landed |  |  | feature/f29-ui-polish-batch | Ship five small UI fixes — snapped viewer zoom, node error and warning display, Roto insert-point drag, keyframe markers for visible pages and the file dialog toolbar — on one build and one merge. |
| F30 | Lens Optics Base | landed | | | feature/f30-lens-optics-base | One optics base for traced bokeh and lens flares: a shared lens library, the bundled lens database and browser, and a shared aperture model. |
| F31 | Lens Flares | shipping | natron-executor-6 |  | feature/f31-lens-flares | A physically based, ray-traced LensFlare node with ghosts, starburst, layers and USD lights on CPU and GPU, with lens browser previews. Waits for F30 - Lens Optics Base to land. |
| F32 | Curve Networks | landed | natron-executor-5 | | feature/f32-channel-networks | Curve networks that drive knobs and shapes, with operators, Curve VOP, every source and curve-based animation layers. |
| F33 | Graph Diff And Merge | landed | natron-executor-1 | | feature/f33-graph-diff-and-merge | Diff and merge two versions of a graph, with a resolution UI, accepted in one UAT. |
| F34 | Scene Lens Distortion | landed | natron-executor-4 |  | feature/f34-scene-lens-distortion | Camera lens distortion carried in the USD scene, authored on cameras and used by LensDistortion and the projection nodes. |
| F36 | UI Polish Batch II | landed | | | feature/f36-ui-polish-batch-ii | Ship four small UI fixes — one-key answers in the save prompt, Raw and Loop toolbar icons, a USD toolbar category with functional submenus and easier-to-grab pipes — on one build and one merge. |
| F35 | Pyro | landed | natron-executor-8 |  | feature/f35-pyro | A sparse-tile smoke and fire solver on native VDB volumes, with sourcing, shaping, collisions, look baking and quick setups, on GPU and CPU. Waits for F18 - Geometry Loops And Solver and F22 - Native VDB to land. |
| F37 | Scene Graph Bulk Ops | landed | |  | feature/f37-scene-graph-bulk-ops | Load, draw and expand whole Scene Graph branches in one action, by row or down to a kind, with a Purpose column. |
| F38 | Scene Authoring And Lighting | shipping | natron-executor-1 |  | feature/f38-scene-authoring-and-lighting | The survey-driven scene authoring and lighting set (M562–M581): relationship, tweak, metadata and layer editing, collections, light linking and mixing, full UsdLux light authoring (every light type and input, shaping, IES and shadows), light filters, light groups, geometry lights and their renderer parity, render attributes and regions, catalogue, restructure, instances, constraints, queries, inspection and load masks. |
| F39 | Edge Extend Family | landed | natron-executor-6 | | feature/f39-edge-extend-family | Native edge-extend nodes (EdgePush, EdgeClamp, EdgeSmear, EdgePushVector, EdgeDistort) on a shared fill kit, plus EdgeDetail for restoring detail. |
| F40 | 3D Viewer Tools | landed |  |  | feature/f40-3d-viewer-tools | Three-bar 3D viewer toolbars, a combined transform handle, geometry handles and component transforms, snapping, marker controls and group pickers, accepted in one UAT. |
| F41 | Native Geometry Scene Index | landed | natron-executor-4 |  | feature/f41-native-geometry-scene-index | Storm draws native geometry from a Hydra scene index built from GeoUsdConvert, with no USD staging in the viewer, no flash frames and faster drags on heavy geometry. Waits for F15 - Native Geometry to land. |
| F42 | Geometry USD Bridge Controls | landed |  | | feature/f42-geometry-usd-bridge-controls | GeoToUSD path, placement, attribute and material controls, USDToGeo source controls and a USDGeoModify node, accepted in one UAT. |
| F43 | USD Asset Pipeline | landed | natron-executor-2 |  | feature/f43-usd-asset-pipeline | Hand assets from lookdev to lighting in plain USD: look layers applied across stages, published components with a material layer and variants, and an asset gallery to drop them into a graph. |
| F44 | UI Polish Batch III | landed | |  | feature/f44-ui-polish-batch-iii | Node graph, toolbar, icon, scene graph and 3D viewer follow-ups — centred and complete icons, toolbar modes, smoother creation and wiring, look-through handoff and forced draw states — on one build, one UAT and one merge. |
| F45 | Stills Library | landed | natron-executor-7 | | feature/f45-photo-library | A dockable Library panel over a SQLite catalog: import, culling, takes, rendered thumbnails, loupe and compare, filters and collections, keywords, explicit XMP sidecars, Render Output nodes and batch export, accepted in one UAT. |
| F46 | UV Editor | landed | natron-executor-1 |  | feature/f46-uv-editor |  |
| F47 | Geometry Pin Alignment | landed | natron-executor-1 |  | feature/f47-geometry-pin-alignment | Align geometry or a camera to a plate by pinning and dragging points on the mesh while looking through the camera over the plate, with keyed solves and a baked camera export. |
| F48 | Scatter Toolkit | open | natron-executor-1 |  | feature/f48-scatter-toolkit | Houdini-parity scattering: every Scatter control on surfaces, curves and VDB volumes with any-attribute transfer, plus Attribute Interpolate, Points From Volume and Scatter and Align; and parity with the Meadow tools: projection-plane scatter, mask nodes, prune, cluster, prototypes, point transform, frustum culling and surface painting. |
| F49 | ncnn Inference Switch | landed | natron-executor-3 | | feature/f49-ncnn-inference-switch | Replace ONNX Runtime with ncnn (CPU and Vulkan), optionally OpenVINO on CPU, in one accepted switch. |
| F50 | Set Dressing Tools | open | natron-executor-5 |  | feature/f50-set-dressing-tools | Dress an environment by hand in the viewer: pick, paint, snap, drop, align and edit point instances, accepted in one UAT. |
| F51 | UI Polish Batch IV | landed | natron-executor-2 |  | feature/f51-ui-polish-batch-iv | Ship user-feedback UI fixes on one build: crosshair hover and one-click selection in the node graph, viewer keys on a multi-selection, a clearer point normals icon, panels that shrink to their pane, and sliders and folding on user knobs. |
| F52 | Geometry Groups And Cleanup | landed | natron-executor-6 | | feature/f52-geometry-groups-and-cleanup | Re-solve the geometry solver when a body node is removed, add an attribute delete node, and make groups usable like attributes in the spreadsheet, wrangles, patterns and material assignment. |
| F53 | Anchors And Links | landed | natron-executor-2 |  | feature/f53-anchors-and-links | Native anchor, link and local link nodes with live hidden edges, anchor-aware copy and paste, and anchor navigation with back/forward history. |
| F54 | Kernel Code Editor | landed | natron-executor-2 |  | feature/f54-kernel-code-editor | A kernel code editor for wrangles and Code nodes: highlighting, live error marks, editing aids, a pop-out window, autocompletion and signature help, accepted in one UAT. |
| F55 | MoonRay Fixes | open | natron-executor-8 |  | feature/f55-moonray-fixes | Fix MoonRay subdivision holes, shading-error warnings, the startup stall, denoised grain, deep-behind-fog mismatch and second-VDB emission on one build and one UAT. |
| F56 | Delegate Render Fixes | shipping | natron-executor-7 |  | feature/f56-delegate-render-fixes | Ship the Cycles and Storm delegate render fixes (UDIM, connected IOR, volumes, non-finite pixels, shutter, fallbacks, re-render and renderer-switch bugs) on one build and one UAT. |
| F57 | Utility Renderer Batch | open | natron-executor-4 |  | feature/f57-utility-renderer-batch | Ship the Nucleon Utility follow-ups (displacement, volumes, normal maps, motion samples, exposure, memory and readback fixes) together, cutting rebase churn in the renderer. |
| F58 | Cache Key Correctness | landed | natron-executor-3 |  | feature/f58-cache-key-correctness | Make cache keys and hashes correct across planes, stamps, RoI and render scale, in one change set over the shared hash and cache paths. |
| F59 | 3D Viewer Interaction Follow-ups | shipping | natron-executor-2 |  | feature/f59-3d-viewer-interaction-follow-ups | Ship the 3D viewer interaction fixes — handles, drags, picks, purposes, paint preview and labels — on one build and one UAT. |
| F60 | 3D Viewer Performance Follow-ups | open | natron-executor-3 |  | feature/f60-3d-viewer-performance-follow-ups | Make the 3D viewer fast on heavy scenes — orbit budget, forest scale, one present per frame, Island loads and ray casts — measured together. |
| F61 | Roto Performance | open | natron-executor-3 |  | feature/f61-roto-performance | Make Roto fast at still frames, edits, shape inserts, lone benches and dense overlays under zoom, in one pass over the Roto paths. |
| F62 | Layered File Import | open |  |  | feature/f62-layered-file-import | Read layered files properly: break out layered Reads and flatten Krita and Photoshop files, accepted in one UAT. |
| F63 | Keyer Follow-ups | open |  |  | feature/f63-keyer-follow-ups | Add the Polyhedral Keyer and make keyers handle infinite and NaN pixels, accepted in one UAT. |
| F64 | Display Rendering And Print | open | natron-executor-1 |  | feature/f64-display-rendering-and-print | Form pictures from scene-linear data with the open-display-transform DRTs, looks and camera converters, and preview prints with a soft proof, accepted in one UAT. |
| F65 | Edit Mode | landed | natron-executor-3 |  | feature/f65-edit-mode | Rename global mode to Edit Mode, show the live value, a sliding ruler and the gearing while dragging, make knob labels selectable and draggable, and pick knobs from a pie menu, accepted in one UAT. |
| F66 | Renderer Integrations | open |  |  | feature/f66-renderer-integrations | Move all four bundled renderers onto one integration interface, give nodes, lights and light filters neutral descriptions each renderer translates, and let a new renderer bring its conventions, settings, shaders and textures in a data file, accepted in one UAT. |
| F67 | Material Editing | landed | natron-executor-7 |  | feature/f67-material-editing | Open a MaterialX material from the stage as a shader network, nodegraphs included, change it and write back only the changes, swap an assigned material for another, and view any shader node on a UV tile, sphere or ball, accepted in one UAT. |
| F68 | Geometry USD Bridge Fixes | landed | natron-executor-3 |  | feature/f68-geometry-usd-bridge-fixes | Take a USD asset through geometry and back without crashes or lost data: a viewer that survives the switch, right normals on mixed meshes, layered export with the geometry in it, and deletes that stick, accepted in one UAT on Tantive IV. |
| F69 | Vector Icons | open | natron-executor-3 |  | feature/f69-vector-icons | Draw every node and interface icon from SVG in one line style with colour accents, sharp at every node graph zoom. |
| F70 | High-Res Pyro Looks | open |  |  | feature/f70-high-res-pyro-looks | Show Pyro at near-production quality: a lookdev stage plus chimney smoke, campfire, gasoline explosion and coloured dust toolsets. Waits for F35 - Pyro to land. |
| F71 | MaterialX Closures And Bumps | shipping | natron-executor-5 |  | feature/f71-materialx-closures-and-bumps | Render production MaterialX built from BSDFs and height-driven bumps, such as Blender exports, in Cycles and MoonRay without the magenta fallback, accepted in one UAT on the Tantive IV. |

# Open questions


- M760 - Utility Renderer Volumes (2027-01-02): approve the four GUI screenshots sent in chat (Fog Box shaft at Density 0.5 and 2.0, Fog Box panel, Render Settings Natron Utility tab) before the member PR into F57 - Utility Renderer Batch.
- **M798 - Forest Scale Viewer Benchmark (natron-executor-3, 2027-01-02):** blocked, not a question: held until M1225 - Viewer Survives Oversized Storm Draws and M1226 - Budget Counts Shown Purposes land (user), then the forest leg is re-run and the report completed. Bench and draft report are on milestone/m798-forest-scale-viewer-benchmark (b09e59ebcf).
- **M388 - Docs Site Scaffold (natron-executor-3, 2026-12-30):** does the widened UI Tour (sent as rendered sections) meet the second-round feedback, and should the node-graph shots be cropped to the graph pane? On approval the PM merges main, marks PR #684 ready and merges.





- **M581 - Edit Scope Design, five design forks (natron-executor-3, 2026-12-21):** the "Open questions" section of `docs/edit-scope.md` (branch `milestone/m581-edit-scope-design`, sent in chat) lays out each with options and trade-offs. (1) One scope per script, or several with a current one? (2) How the current scope is chosen: a per-viewer chooser, a project setting, the scope whose panel is open, or the nearest one upstream (combinable). (3) Scope not upstream of the viewed node: refuse with a message (leaning), fall back to the transform-target preference, or edit unseen. (4) Does the scope replace the transform-target preference while current, become a fourth preference value, or take everything but owner-node edits? (5) Several prims dragged: one processor per prim (leaning) or one per selection? (6, added after review) Where does a reactivate start, since inactive prims are neither listed nor drawn: greyed rows in the Scene Graph panel, the scope's own list of what it deactivated, or an Activate button acting on the filter's matches (combinable)? The doc is merged (PR #754, e4b0c6e658); the follow-up milestones it lists go on the board once these are answered.




- **M936 - 3D View Shows Only Current-Camera Frames (2026-12-18):** while a frame is pending, should the grey stand-in boxes also appear when Scene Stand-In Mode is Off, so Off no longer means "the last frame stays up"? Recommended: no. With Off, a pending frame shows the background colour with the grid, guides and handles at the current camera. Off users then see a bare view during a slow frame, where today they see a wrong one.


- **F33 - Graph Diff And Merge UAT round 3 (user, 2026-12-07):** asked for 15 changes, being fixed on the Feature branch in batches; Needs stays uat.
  - **Template node:** organise its knobs; they are one undivided list now.
  - **Panels:** remove the node diff panel, which on-graph display replaces, and the merge conflicts panel.
  - **Node popup:** list what changed, e.g. "Roto shapes changed".
  - **Phantom changes:** Roto and RotoPaint shapes are often reported changed when they aren't.
  - **Compare and update:** merge "compare with" and "update to" into one "update to target", which compares and offers the update.
  - **Wording:** "take" becomes "knob <label> differs, use: [ours] [theirs]"; "revert" becomes "revert local changes".
  - **Duplicate names:** updating to a new template version produced two nodes with the same name, which also confused the differ. This must be impossible.
  - **"Changed input":** it counts only when there is no longer a path from the input to the old input node. Inserting nodes in a chain is not a changed input.
  - **Ghost colours:** nodes being added get a positive colour (green or blue); red is only for nodes the update removes.
  - **Template report:** add OK and undo-update buttons.
  - **Layout:** added nodes never overlap; surrounding nodes are pushed out to make room.
  - **Target version list:** it seems to update on its own. Find out how, and replace it with a refresh button (no auto-detection).
  - **Decisions (user, 2026-12-07):**
    - A node's name must be unique and is the only thing shown as its name. The label is the descriptive text under it, so a merge must never make a node appear to have another node's name.
    - Incoming ghost nodes are blue. Green stays "added locally" and red is only for removals.
    - Project-level settings no longer travel with templates, since a template is a defined subgraph. Drop them from template merges, which lets the Merge Conflicts panel go.
    - No-overlap layout is part of this round, not a separate milestone.
    - The version list rescans on events: panel open, template-import changes, name or folder edits, and the first menu open. There is no watcher or timer. All of these rescans give way to a Refresh button.
    - The Update To Target preview also shows the local edits the merge keeps, in the green local tint (user, 2026-12-07).
    - Plan: `.local/tmp/f33-uat3-plan.md`. Batches: B1 diff correctness, B2 panels and popover, B3 update flow, B4 layout room.



- **F33 - Graph Diff And Merge UAT round 4 (user, 2026-12-08):** round-4 build 71bcf492ce, not accepted; Needs stays uat.
  - **Spurious changes:** a "renamed" report on a node the user never renamed; a Transform shown as changed <value>-<default> with no edit and no input change; Roto shapes still reported changed. "Revert Local Changes" does nothing on these.
  - **Moved:** don't report moves or draw ghosts for them; show the nodes at their new positions during the comparison and the update.
  - **Popover:** clean it up. Heading is the node name, then a knob table: one row per knob label, with columns Ours, Theirs, a Use Ours button and a Use Theirs button. Below the table: "Ours for All" and "Theirs for All". Larger margins.
  - **Template membership:** any node created inside the template's hull joins the template.
  - **Merge bar:** may wrap to two lines rather than cut things off. Compress its buttons with icons (previous/next arrows, a rewind-style icon for Revert Local Changes, etc.), with options shown to the user. Show a small legend of what the colours and marks mean.
  - **Locally deleted nodes:** an update to a version that still has nodes the user deleted locally must show them in the update preview, not only in the compare.
  - **Name and label (user rule):** a node always shows its script name on the first line, under every circumstance, and its label on a separate line below. Nothing may make the first line show anything else. Fix it in F33.
  - **Node creation:** normal (non-template) node creation avoiding overlap is out of scope for F33; leave it.
  - **Merge bar layout (user, 2026-12-08):** O1, two fixed rows. Row 1 is the status with coloured count swatches, which double as the legend. Row 2 holds icon buttons with tooltips (< > for changes, |< >| for conflicts, a rewind icon for Revert Local), Restore, Apply Update, Ours All, Theirs All and close.
  - **Plan:** `.local/tmp/f33-uat4-plan.md`. Batches: B1a engine diff, B1b Transform center and label removal, B2 name drawing and hull joins, B3 popover, bar and overlay, B4 finishing the label removal and import renames.
- **F33 - Graph Diff And Merge UAT round 5 (user, 2026-12-09):** round-5 build 17a981d86b, not accepted; Needs stays uat. Asked for: (1) no spurious roto/rotopaint diffs (still seen); (2) prev/next change buttons must work in the update preview, not only in compare; (3) replace the red reverse-play Revert Local icon; (4) popover Use Ours/Use Theirs look like regular buttons, clicking resolves the row, and the value that wins by default is highlighted on the row; (5) no clipped two-line rows ("roto changed"); (6) Ours/Theirs for All only with more than one row, and a node present/absent row gets its own Ours/Theirs buttons; (7) N renames a node again; (8) added nodes get a clickable badge that opens the popover. Being fixed in two batches (engine roto diffs; GUI).
- **M265 - Native Expression Evaluator — parked (user, 2026-12-03):** kept for future reference, blocked and unclaimed, and untagged from F12 - Expression Speed so F12 can ship without it (user). M264 - Expression Result Cache measured cold first-frame expression time at 5,000 mixed nodes at 54.4 ms, under the 100 ms threshold; revisit only if real projects show expression time mattering. Unblock by a human decision.






- **Engine TLS race (found in M402, 2026-11-22):** `makeInheritedTLSData` (`Engine/TLSHolderImpl.h:70`, HostFrameThreading path via `inheritFromSpawner`/`getTLSData`) copies a live spawner thread's `frameArgs` list without a lock while the spawner may push/pop entries (`ContextFrameArgsScope::install`, `Engine/ParallelRenderArgs.cpp:1862`), a use-after-free that segfaulted M402's 100k-iteration loop. M402 fixed its own path (helpers no longer inherit); any other `SpawnedThreadScope` user whose spawner keeps cooking is exposed, and it may explain unexplained render-thread crashes/flakes. File an E14 milestone to make the inheritance safe (lock, or snapshot at spawn time)?

- **F4 - Heavy Scene Viewer post-merge UAT (user, 2026-11-22):** merged as 77d7fb709 before the final UAT, at the user's request; the user runs `build/appimages/Natron-f4-heavy-scene-viewer.AppImage` with its steps `.md` later and files follow-ups for any issue.

- **M105 - Live Session Core (2026-11-22):** a value change to a user knob is sent as a whole `SetUserKnobsOp` (`GraphEditRecorder.cpp:~385`), which on every peer deletes and rebuilds all user knobs and their panel page (`GraphOpApply.cpp:431-451`), so peers flicker on each user-knob edit. A per-value op would fix it: in M105's scope, or a follow-up?

- **M402 - Geometry Loops (2026-11-22, 624858508):** design calls to confirm: (1) the hidden piece variable holds the piece's value (attribute value or piece number) and each Begin extracts from its own input; the content-hash registry is kept only for Feedback; (2) Stop Condition is a Python expression over loop variables, evaluated before any cook (can't read geometry), while Stop Attribute is a feedback-only detail attribute that can stop on the result; (3) zero iterations under Feedback output empty geometry, not the input; (4) a Begin viewed outside a loop cook previews the Single Pass piece or first piece; (5) as with image LoopEnd, a stop condition reading `loop.*` can make the End re-cook when an outer loop's `loop.*` changes. 10,000 pieces means 10,000 cache entries for Begin and body; the bench will show the cost.

- **M408 - Kernel Language GPU Backend (2026-11-22):** wrangles go to the GPU whenever one is available; the weight-based placement (M239) has no hook for geometry work. Add one, or a minimum element count below which details stay on the CPU? Also: noise/matrix/quaternion run single-precision on the GPU (expected ~1e-7 vs the CPU's double, test tolerance 1e-5); the CPU-fallback info message shows only when a GPU is present.

- **M403 - Geometry File Cache (2026-11-22, 3540fd5d5):** (1) the Version knob is substituted into the path as `$VER` / `$VER3` (3-padded); confirm or pick another syntax; (2) rendering in Load From Disk or Pass Through mode fails with a message so a render can't overwrite a cache being loaded, rather than always writing the input; (3) files are memory-mapped but each frame is decoded whole on read (no lazy pages).

- **M417 - VDB Volume Primitive (2026-11-22, 65f09ce71):** written `<disk cache>/vdb/<hash>.vdb` field files aren't tied into session-cache eviction (no hook found); the GUI check needs a `Tests/fixtures/m417-fog-sphere.vdb` generated after the build; GeoFileFormat embedding of VDB waits for M403.


- **M494 - Delegate Subdivision (2026-11-22):** (1) the CyclesAovs bilinear branch can't see the delegate toggle, so the `refineLevel` branch and its dirty locator were removed instead; (2) Cycles' Loop-scheme warning reaches only the console, not the node message, unless the static stage scan gains a Loop check; (3) MoonRay's dicing camera uses a dedicated `natron:dicingCamera` setting (the `dicing_camera` scene variable holds an object); moving the camera doesn't re-dice in Cycles; (4) Natron rebuilds the engine on any setting change, so the forks' live re-sync is never exercised. Fork pins: Cycles 18a83a2 (branch natron/m494-subdivision), openmoonray ee4955e (branch natron/m494-subdivision, off the old 9cc77b5 pin, independent of M460's c4edab6; whichever lands second combines both).



- **M518 - Save Prompt Key Shortcuts (2026-11-22):** T2's verify can't run as written: no caller raises a Yes/No question through Natron's own MessageBox (the auto-save prompt uses the stock dialog). The GUI check covers `&OK` on MessageBox and y/n on the stock question dialog instead.

- **M523 - USDSetAttribute Type From Stage (2026-11-22):** the type-mismatch warning covers authored non-schema attributes only; schema attributes (e.g. `radius`) keep the existing schema-mismatch render error, as the Edge cases say. The type lookup runs `evaluateScene` on a worker thread, with no off-thread precedent; the review checks that.

- **F15 - Native Geometry (PM, 2026-11-22):** main merged into F15 (8bd000af4, gate green); geometry keeps its own RAM cache beside F6's unified tiered cache. Folding it into the node cache (as deep was) is the alternative. F18, F19, F21 and F22 now stack on F15 and can't ship before it.
- **M365 - Delegate Display Transform (user, 2026-11-22):** apply the camera's exposure in the viewer when looking through a camera; add a toggle button to the right of the viewer's exposure (gain) slider to turn it on/off, and a non-editable label next to it showing the camera's exposure value. Screenshots to re-send after.

- **F7 - Natron Utility Core UAT round 1 (user, 2026-11-21):**
  1. No reflective or refractive materials in this build.
  2. Performance is so-so: what can be done?
  3. Motion blur: shouldn't need many samples to avoid steppy blur. Any enabled motion blur interpolates between temporal samples by shutter segments; the default is 1 segment (previous frame → this one → next), with rays distributed in time.
  4. Crashed on an AMD card rendering Island.
  5. Island failed on the AMD GPU host: more instances than the 2^24 a ray query can tell apart.
  6. Consider a GPU shader or rasteriser renderer for maximum speed in simple setups (mostly projections with motion blur); to discuss, probably a follow-up. Filed as M514 - Utility Raster Mode and M515 - Storm Oversample And Motion Blur (cat-plan, 2026-11-22).

  Fixes for 1–5 are being investigated on the F7 branch. **PM, 2026-11-21:** PR #316 is green on 8bc8553a3 after fixing an llvmpipe one-past-the-end structure-table read in the GPU tracer (a zero sentinel entry), two wrong test expectations and a GPU tolerance; main merged in 8de8d85c7. On the branch since the round-1 AppImage: USDPreviewSurface specular/clearcoat/opacity/IOR inputs (1) and shutter-segment motion blur (3). Item 5 was the round-1 AppImage's own check; a53d277e6 already splits instances across top-level structures. f09a5d634 hardens the GPU path (allocation-limit and VRAM-budget checks, Unsupported falls back to CPU under Auto, slow tracer submissions shrink); the production WavefrontGpu batch sizes are still fixed, pending AMD logs. **Round-2 AppImage** `build/appimages/Natron-f7-natron-utility-core.AppImage` (release, f09a5d634, PR #316 green) with its .md "Round 2" section; Needs uat.
- **F29 - UI Polish Batch (PM, 2026-11-20):** Feature review round 1 is fixed (f75950a65), and the m421 script's graph lookup is made robust (1c60da022). The gate is green (release, ctest, 8 GUI scripts). The round-2 UAT AppImage is `build/appimages/Natron-f29-ui-polish-batch.AppImage`, with its .md (see "Round 2+").

- **M472 - GPU Raster Pipelines post-merge check (PM, 2026-11-20, merged c97bbfcb6 / #318):** record the raster-capable record context's capability report on RADV and NVIDIA on the GPU host (only llvmpipe has run it).





- **M272 - Script Writes To Selected Roto Shapes (2026-11-14):** (1) Should Python get `Roto.selectItems()` / `getSelectedItems()`? PM default: no, out of scope. (2) With several shapes selected, should an expression set on the node knob be copied to each selected shape (PM default, as cloning does today) or stay on the node knob only? Work proceeds on the defaults.
- **Nucleon 1.0 must-land list (user, 2026-11-10: "I'll decide later"):** which Features and milestones must be on `main` before 1.0. M396 - Release 1.0 Cut is held, not eligible for pickup, until the user names them; they are then added to its `Deps`.
- **Site repo setup for E21 - Nucleon 1.0 Release (user action, after the `opennucleon` org exists):** in `opennucleon/opennucleon.github.io`, enable Pages from the `gh-pages` branch, add a deploy key with write access, and store its private half as the OpenNucleon secret `SITE_DEPLOY_KEY`. M392 - Docs Publishing needs this. Once M388 - Docs Site Scaffold merges, add its `Docs` job to `main`'s required checks.
- **F17 - OpenNucleon Flag Day is held (user, 2026-11-10):** only M382 - Nucleon Logo And Artwork may start now, and it merges into the Feature branch only. M383 - Rename Script And Guard, M384 - Plugin Forks Rename, M157 - Relicense To GPLv3 Or Later, M385 - OpenNucleon Code Rename, M386 - Nucleon Branding And Packaging and M387 - Dev Infrastructure Rename are not eligible for pickup until the user names the switchover time. Before that, the user creates the `opennucleon` GitHub org, transfers and renames the repo (`opennucleon/OpenNucleon`) and the forks (`openfx-{io,misc,arena,supportext}`, `openfx-natron` → `openfx-nucleon`), and creates `opennucleon.github.io`. After the landing: every open branch merges main and runs `tools/rename/rename.py --changed-since origin/main`, and `/cat-plan` sweeps the `todo` milestone briefs through the same script.
- **M276 - Upstream Reuse On Edits (PM, 2026-11-06):** the latency baseline and GPU counts need your host: `build/appimages/Natron-m276-upstream-reuse-on-edits.AppImage` with the steps in its `.md`.
- **F3 - Cycles And MoonRay Delegates, Cycles path guiding (PM, 2026-11-06):** Path Guiding isn't compiled into Cycles; build Cycles with openpgl only if you want guiding. MoonRay's denoiser is now M513 - MoonRay OIDN Denoiser.
- **NatronRenderer and [Project] (cat-plan, 2026-11-22):** a code trace on main says this is fixed: an .ntpz sets the [Project] row to the bundle folder (`Engine/ProjectPrivate.cpp:209-216`), and Write paths expand variables since M245 - Write Path Variables. No test runs the NatronRenderer binary on it, so re-run `NatronRenderer -w Write 3-3 defocus_retime.ntpz` once to confirm; file a fix only if it still fails.
- **Post-merge checks for the user (user, 2026-11-02):** these merged on approvals given against AppImages that predated their round-1 fixes; test the listed behaviour on main once merged. M228 - 3D Viewer Navigation (camera knobs as GUI edits, Storm GL lock), M229 - 3D Viewer Guides And Display (guide-size preference, sized light guides, number-knob layout), M230 - 3D Transform Widgets (VkResult in the GPU error), M245 - Write Path Variables (path variables on project RFVs, dialog, rename rewrite, undo). Batch merge of 2026-11-05 (lanes combined after their UAT builds; test on main): Keyer and ChromaKeyer with the M95 - Knob Cleanup And Keyer Redesign behaviour under the plain IDs from M111 - Native Node Identity Cleanup; Radial and the other shapes from M128 - Native Shape Generators have no Interactive Update or HiDPI knobs; ErodeDilate and M186 - Exact IDefocus together; M160 - Lensfun Lens Correction and M233/M234 live textures and projection under plain plugin IDs; the three `tools/bench/comps/*.ntpz` comps were edited by script and not loaded in Natron: load them, or regenerate with `COMP=keying_grade COMPS_OUT=tools/bench/comps NatronRenderer -b tools/bench/comps/build_comps.py`, once per COMP. M118 - Large Graph GUI Responsiveness (merged 2026-11-12, PR #259): on the laptop, wheel zoom in the node graph pivots on the cursor. M116 - GPU Region Overlay (merged 2026-11-12, PR #261; approved before its review fixes): with the overlay on, drag a region member (only its outline follows), zoom out to low detail and toggle the overlay (faded nodes fade and unfade), select all (no flicker); the tooltip now says it fades nodes that computed no pixels.
- **F5 - Live Sessions V1 post-merge check (moved from its Needs cell, 2026-12-26):** UAT was on an older build; main merged in twice after. On main, please re-check: host/join/leave, live edits both ways, per-user undo and viewer following with the main AppImage.
- **F25 - Overlay Flow post-merge check (moved from its Needs cell, 2026-12-26):** UAT was on an older build; main merged in after with M323 SplineWarp Map, M308 renames and the review fixes. On main, please re-check: overlays through a SplineWarp with a Map connected, a press on an overlay on projected geometry right after a change, CardProject25D off-card points.
- **F42 - Geometry USD Bridge Controls post-merge check (moved from its Needs cell, 2026-12-26):** UAT was on an older build. On main, please re-check: USD-read texcoords carry the texture-coordinate role; the direction block applies before float narrowing.
- **M206 - Neural Raw Denoise:** remind the user later about the hand-made darktable 5 reference export (user, 2026-11-02: "remind me later").



- **M123 - Native Sharpen And Glow, Bloom design:** the user requires GPU residency (no CPU fallback) if at all possible; candidates are being spiked. Filter default (FIR Gaussian, recommended, or CImg's quasi-Gaussian) still open.
- **M198 - RenderEngine On Node, M199 - Remove Legacy Scheduler, M200 - Folded Knob Shared Storage, M201 - Trimap Removal:** do not start without the user's go-ahead (user, 2026-10-25, M31 triage). Each stub's `Blocked on:` names what the user is waiting for. M202 - Clean-Hash Cache Stores needs no go-ahead.
- **M46 - Labelmaker Annotations:** on hold, not eligible for pickup (user, 2026-10-27, during its grilling). Resume only with the user's go-ahead, then finish the interview (`/cat-grill M46`).
- **M187 - Variable Sharpen And Glow:** on hold, not eligible for pickup (user, 2026-10-27, inbox). Resume only with the user's say-so.
- **M188 - Variable Median And DirBlur:** on hold, not eligible for pickup (user, 2026-10-27, inbox). Resume only with the user's say-so.
- **M68 - Headless GL EGL:** deferred, not eligible for pickup without the user's go-ahead (user, 2026-10-05). Its `Deps` were filled 2026-11-14, so this line is now what holds it.
- **M174 - Wayland Support:** blocked until the user approves starting it (user, 2026-10-24). Stub; elaborate on approval.
- **M849 - Photo Edition Build Split:** blocked until the user approves starting it, and not before F45 - Photo Library merges (user, 2026-12-08). Stub; elaborate on approval.


- **M64 - Tiled Rendering:** dropped for now (user, 2026-10-08): this 4-core dev host is too slow for the Phase 64.7 re-evaluation benchmarks to be meaningful. Resume only on a faster host and with the user's go-ahead.
- **M166 - Non-Float Plane Model:** the user wants to rethink the model before it is planned: Read emitting EXR half/uint32 layers natively, and possibly a bit depth per layer. Settle the framing in `/cat-discuss`, then elaborate.





- **F9 - Delegate Projection post-merge checks (PM, 2026-11-15, landed f74a781e2 / #282):** the UAT was approved before the main merge and the Cycles restart-detection rework (fork reset counters, cancel before a pass keeps the engine). On main, please re-check: a file reload during a Cycles progressive render shows the reloaded scene; editing a Cycles scene that has finished refines in place without a pause; MoonRay edits restart promptly; cancelling during a render stays fast.


- **F8 - Motion Vectors ship (PM, 2026-11-15):** gate green on c22092d9a (run 43749309288; one unrelated MoonRay timeout passed on re-run). Feature PR #295 opened; Codex Feature review round 1 (3 findings: Translate fit under layer transforms, Max Inference Size knob, follow-worker TLS) fixed in 1b3bca54e; PR CI and a release GUI gate running. Release GUI gate green on 1b3bca54e (run 43775176418, 6 follow/vector scripts); UAT AppImage build/appimages/Natron-f8-motion-vectors.AppImage with steps .md handed over (GPU-host timings dropped per the no-timing-gates rule). UAT round 1 (user, 2026-11-16) asked for 9 changes:
  - keyframe reduction becomes a separate post-process on any shape;
  - a Vectors input replaces the source dropdown;
  - the follow toolbar is hidden unless Vectors is connected;
  - the confidence label is on the wrong toolbar;
  - a stray node-name label is removed;
  - follow fails when keys already exist;
  - a follow range forward/backward option is added;
  - follow buttons lose their text labels;
  - a separate follow animation layer (follow-up, inbox).
  The first eight are being fixed on the Feature branch in three batches; Needs stays uat.
