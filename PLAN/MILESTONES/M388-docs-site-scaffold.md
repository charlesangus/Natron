# M388 - Docs Site Scaffold

Set up the user documentation for Nucleon 1.0: an MkDocs Material project in `docs/user/`, a build script that produces both the published site and the in-app copy, a required `Docs` check on PRs, and a short getting-started section (install, a UI tour and a first comp) with screenshots captured by script. The generated node and Python references plug into the slots this milestone reserves (M389 - Node Reference Export, M390 - Python API Reference). Nothing publishes yet: that is M392 - Docs Publishing.

Context:
- **Project-wide choices** are in `DECISIONS/2026-11-10-nucleon-1-0-docs-and-site.md`: MkDocs Material, reference-only docs plus getting-started, docs versioned on the site with mike (`latest`, `1.0`, `dev`) at `https://opennucleon.github.io/docs/`, and a copy bundled into the AppImage.
- **Names.** This milestone may land before F17 - OpenNucleon Flag Day. Write the hand pages with the current names (`Natron`, `NatronRenderer`, `NatronEngine`, `.ntp`). The flag day's `tools/rename/rename.py` rewrites `docs/user/` along with everything else. URLs that are already final (`opennucleon.github.io`) are written as such.
- **The old docs** sit on the orphan `docs` branch (`git show origin/docs:Documentation/source/...`). They are 2.4-era upstream material. Use them as evidence only, never as requirements (`DECISIONS/2026-09-02-inherited-docs-are-not-requirements.md`). `guide/getstarted-*` pages are the closest prior art for getting-started.
- **Existing `docs/`** on main holds maintainer notes (`docs/cache-invalidation*`, `docs/project-format.md`) and `docs/decisions/`. The user docs live in `docs/user/` and must not pull those into the site.
- **Python in natron-dev:** `pip install --user --break-system-packages` works. CI runners use `actions/setup-python`.
- **GUI under Xvfb:** use the recipe in `build/deeprepro/run-gui.sh`, at 1920x1080. Pre-seed `checkForUpdates=false` so the first-launch dialog doesn't block. Fixtures must live under `build/`.
- **LFS:** screenshots are PNGs in `docs/user/content/img/`, stored as plain git files (not LFS), each under 300 KB (quantised with `pngquant` or saved at reduced colours if needed). No new LFS assets.

## Scope

**In:**
- `docs/user/mkdocs.yml`, `docs/user/requirements.txt` (pinned: `mkdocs-material`, `mike`, `mkdocs-awesome-pages-plugin`), and `docs/user/content/` holding the hand pages.
- Nav slots for `reference/nodes/` and `python/` that build cleanly while empty.
- `tools/docs/build.sh`, which has a site mode and an in-app mode, and takes an optional `--binary <NatronRenderer>` that M389 and M390 hook their generators into.
- A required `Docs` job in `.github/workflows/checks.yml` running a strict build of the hand pages.
- Getting-started (user, 2026-11-10): Install, UI Tour and First Comp pages.
- `tools/docs/screenshots/`, a re-runnable Xvfb capture script for the docs screenshots and for the landing page's scenes (user, 2026-11-10: scripted Xvfb captures, user approves).

**Out:**
- The generated node reference: M389 - Node Reference Export.
- The Python API and scripting reference: M390 - Python API Reference.
- Serving the docs in the app and bundling them: M391 - In-App Docs Bundle.
- Publishing, versions and the deploy key: M392 - Docs Publishing.
- Tutorials and a user guide beyond getting-started (user, 2026-11-10: reference only for 1.0).
- Re-capturing screenshots with the renamed app: M396 - Release 1.0 Cut.

**Edge cases:**
- **Empty generated sections.** Without `--binary`, `build.sh` writes a one-line placeholder `index.md` into each generated slot so `--strict` passes and the nav stays stable.
- **Maintainer docs leaking in.** `docs_dir` is `docs/user/content`, so nothing outside it is built.
- **Pages shot before the rename** show "Natron" in the title bar and splash. They are accepted for now and re-captured at M396 - Release 1.0 Cut.

**Assumptions:**
- The `Docs` check becomes required only once the user adds it to `main`'s branch protection. The PR body asks them to.

## Phase 388.1: Toolchain

- [x] M388.P1.T1 — Create the MkDocs project and the build script
  - files: `docs/user/mkdocs.yml`, `docs/user/requirements.txt`, `docs/user/content/index.md`, `docs/user/content/.pages`, `tools/docs/build.sh`, `.gitignore`
  - approach:
    - Configure Material with `site_url: https://opennucleon.github.io/docs/`, light and dark palettes, search, `navigation.indexes`, code copy, and the awesome-pages plugin for nav from `.pages` files. Leave the logo unset for now, because the art lands with F17 - OpenNucleon Flag Day.
    - The top-level nav is Getting Started, Reference → Nodes, Python, and Releases.
    - `tools/docs/build.sh [--in-app] [--binary <renderer>] --out <dir>` copies `content/` to `build/docs/src/`, fills generated slots (placeholders when there is no binary; generator hooks are left as clearly named functions M389 and M390 fill), and runs `mkdocs build --strict`.
    - `--in-app` sets `use_directory_urls: false` and disables the external-font and analytics features so the output works offline.
    - The script installs `requirements.txt` into a venv under `build/docs/venv` if `mkdocs` is missing.
    - Gitignore `build/docs/`.
  - verify: `tools/docs/build.sh --out build/docs/site` and `tools/docs/build.sh --in-app --out build/docs/inapp` both exit 0. `build/docs/inapp/index.html` opens from `file://` with styles and search working, and loads no external URL (check with `grep -r 'https://fonts' build/docs/inapp` returning nothing).
  - size: M

- [x] M388.P1.T2 — Add the required Docs check
  - files: `.github/workflows/checks.yml`
  - approach: Add a job named `Docs` (matching the readable naming in `DECISIONS/2026-11-09-ci-check-names.md`), on `ubuntu-latest` with `actions/setup-python`, running `tools/docs/build.sh --out build/docs/site`. Cache pip on `docs/user/requirements.txt`. Use the same trigger as the other check jobs. Pin actions the same way the existing jobs do.
  - verify: `actionlint` passes (the Lint CI job). On the PR, the `Docs` job runs and passes. A scratch commit with a broken internal link makes it fail; drop that commit afterwards.
  - size: M

## Phase 388.2: Getting Started

- [x] M388.P2.T1 — Build the docs screenshot harness
  - files: `tools/docs/screenshots/capture.sh`, `tools/docs/screenshots/scenes/*.py`, `tools/docs/screenshots/README.md`
  - approach:
    - `capture.sh <AppImage> <outdir>` runs each scene script under Xvfb at 1920x1080 using the `build/deeprepro/run-gui.sh` recipe, with a fresh HOME and `checkForUpdates=false` pre-seeded.
    - Each scene script builds its graph from synthetic sources (Constant, CheckerBoard, ColorWheel, Text) with no external files, arranges the panes, and saves a PNG with Qt's widget grab.
    - The scenes are: the default layout with a small graph (`ui-tour`), the first-comp steps (`first-comp-1`…`-4`), and the properties panel of one node (`properties`).
    - Mind the PySide wrapper-lifetime rules for GUI scripts.
    - Quantise the output PNGs to under 300 KB each.
  - verify: `capture.sh` against a current `fast` AppImage writes every scene PNG, each non-blank and under 300 KB. A second run produces the same set of files.
  - size: M

- [x] M388.P2.T2 — Write the Install, UI Tour and First Comp pages
  - files: `docs/user/content/getting-started/{index,install,ui-tour,first-comp}.md`, `docs/user/content/getting-started/.pages`, `docs/user/content/img/getting-started/*.png`
  - approach:
    - **Install:** the AppImage and the tarball, system requirements (Linux x86-64, glibc 2.34+, a GPU with Vulkan and OpenGL drivers), how to run each, where settings and caches live, and the `--help` of the binaries. Take the facts from `tools/release/` and `INSTALL_LINUX.md`.
    - **UI Tour:** each pane of the default layout, with the screenshot annotated in the text, not drawn on the image.
    - **First Comp:** Read → Grade → Merge over a background → Write, rendered both in the GUI and with `NatronRenderer`.
    - Agents draft the copy. It must be accurate to the current app: run every command and step it gives.
  - verify: `tools/docs/build.sh --out build/docs/site` passes `--strict`. Each command on the pages was run against the current AppImage. The rendered pages, one PNG per page from a headless browser or the built HTML, are sent to the user one file each for approval (user, 2026-11-10: agents draft, user approves).
  - size: M

- [x] M388.P2.T3 — Add the landing-page screenshot scenes
  - files: `tools/docs/screenshots/scenes/landing-*.py`, `tools/docs/screenshots/README.md`
  - approach:
    - Add five hero and feature scenes for M393 - Landing Site, built from synthetic sources and in-app primitives only, with no external or LFS assets:
      - a keying or grading comp with a busy but tidy node graph (`landing-graph`);
      - a viewer close-up of a colour-managed result (`landing-viewer`);
      - a 3D/USD scene built from in-app geometry and lights, shown in the 3D viewer with Storm (`landing-3d`);
      - a deep composite with the deep viewer readout (`landing-deep`);
      - a GPU-node graph showing GPU placement in the node UI (`landing-gpu`).
    - Capture each at 1920x1080 through `capture.sh`, under the same rules as P2.T1.
  - verify: `capture.sh` writes the five `landing-*` PNGs, each non-blank and showing its subject. They are sent to the user one file each for an early look; final approval is at M393 - Landing Site, on the renamed app.
  - size: M

- [x] M388.P2.T4 — Rewrite the UI Tour around what sets this app apart
  - files: `docs/user/content/getting-started/ui-tour.md`, `tools/docs/screenshots/scenes/*.py` (new or changed UI-tour scenes), `docs/user/content/img/getting-started/*.png`
  - approach:
    - The reader already knows a node-based compositor and a 3D/USD package. Drop the pane-by-pane basics. Cover the UI additions and the places this app does better: scout `Gui/` on main and the done milestones' names on the board for the candidates (for example colour Edit Mode and the trackball, the 3D/USD viewer and its top-bar tools, the 2D/3D viewer switch, GPU placement in the node UI, deep viewing, the photo library).
    - Never name another product in the page (no-other-products rule for docs); describe the feature on its own terms.
    - One screenshot scene per feature shown, built from synthetic sources in the harness, under the P2.T1 rules (1920x1080, under 300 KB).
    - Every step described must match the current app.
  - verify: `tools/docs/build.sh --out build/docs/site` passes `--strict`; `capture.sh` writes the new scenes non-blank; the rendered page is sent to the user for approval.
  - size: L

- [x] M388.P2.T5 — Match First Comp to its images and show colour Edit Mode on the Grade
  - files: `docs/user/content/getting-started/first-comp.md`, `tools/docs/screenshots/scenes/first-comp*.py`, `docs/user/content/img/getting-started/first-comp*.png`
  - approach:
    - The text starts the comp as the images do: read an image, or use a placeholder source when there is none to hand.
    - Adjust the Grade with colour Edit Mode (`Gui/EditModeController.cpp`) rather than typing values, and add a screenshot of Edit Mode active on the Grade with its hint block.
    - The rest of the page (Merge over a background, Write, the `NatronRenderer` command) stays, checked against the current app.
  - verify: as P2.T4; the Edit Mode steps were followed in the running app.
  - size: M

- [x] M388.P2.T6 — Second UI Tour pass: wider feature survey, clean Edit Mode shots
  - files: `docs/user/content/getting-started/ui-tour.md`, `docs/user/content/getting-started/first-comp.md`, `tools/docs/screenshots/scenes/*.py`, `docs/user/content/img/getting-started/*.png`
  - approach: A consultant surveys the fork's differentiating features (user's list: USD stage structure following the graph, Kiss mode, vertical nodes, port nodes, the Tab menu, native geometry/pyro/particles; plus whatever else the source and the done milestones show). An implementer restructures the UI Tour around the chosen set, adds scenes, and reshoots both Edit Mode scenes so the trackball sits over a plain image, not the ColorWheel.
  - verify: `capture.sh` writes every getting-started scene; `tools/docs/build.sh --out build/docs/site` passes; rendered pages sent to the user.
  - size: L

**Verification gate:**
- `tools/docs/build.sh` passes in both modes, and the `Docs` check is green on the PR.
- The in-app build loads no external URL.
- The user has approved the getting-started pages from the rendered screenshots sent one file each.

## Decisions

- 2026-11-10 — Getting-started covers Install, UI Tour and First Comp: enough to orient someone coming from Natron or a similar compositor (user).
- 2026-11-10 — A strict build of the hand pages is a required PR check; the generated reference is checked where a binary exists (user).
- 2026-11-10 — Hand pages use the current names until F17 - OpenNucleon Flag Day: the rename script rewrites `docs/user/` with the rest of the tree, so the commands stay runnable before the flag day (planner).
- 2026-11-10 — The screenshot harness lives in `tools/docs/screenshots/` and also serves M393 - Landing Site, so one script captures every public screenshot for each release (planner).
- 2026-12-16: P1 is done (339c868f88). `requirements.txt` pins mkdocs-material 9.8.2, mike 2.2.0 and awesome-pages 2.10.1. `build.sh` runs a strict build without `--quiet`, because `--quiet` hid warnings and a broken link passed. actionlint 1.7.12 is clean.
- 2026-12-16 (PM): **In-app search from `file://`.** Material's `offline` plugin injects an unpkg `iframe-worker` shim, which breaks the no-external-URL rule, so the in-app build leaves search out. Styles and navigation work from `file://`. Search works once M391 - In-App Docs Bundle serves the docs over a local server, or vendors a built shim under `extra.polyfills`. This has been filed for M391.
- 2026-12-16: Material for MkDocs prints an end-of-life notice dated 2027-05-05. The build hides the banner (`NO_MKDOCS_2_WARNING=1`); the follow-up is filed.
- 2026-12-16: P1.T2: dispatching `checks.yml` on a broken-link scratch branch made `Docs` fail ('Aborted with 1 warnings in strict mode', run 49810508238); the scratch branch is deleted. The P2.T1 harness is committed (0470b0a09b) and has not been run yet; it is waiting on the release AppImage (run 49810575382). Adding `Docs` to main's branch protection is the user's step, and the PR body asks for it.
- 2026-12-16: P2.T1 was verified locally under Xvfb against release AppImage run 49810575382. Two runs captured all six scenes, each under 300 KB. After a framing fix (8c4b2fb9e6) the whole graph is in shot. P2.T2 pages are committed (see branch head). Every CLI command was run against the AppImage, including a NatronRenderer render of the First Comp project. The pages use `.ntpz`, the current project extension; the milestone's `.ntp` was stale. GUI click steps follow the code and the screenshots. Rendered page PNGs were sent to the user for approval. The glibc 2.35 libgcc finding is filed.
- 2026-12-16: P2.T3: five landing scenes committed (a8736831c2), captured locally and sent to the user for an early look. landing-viewer looks washed out and bands under the 256-colour reduction. landing-gpu needs `NATRON_GPU=force NATRON_GPU_DEVICE=llvmpipe` on a host with no GPU; a GPU-host capture would be better for M393. PR #684 is a draft against main.
- 2026-12-22 — Toolchain kept (user): keep Material for MkDocs for 1.0, then move to Zensical once its versioning (native, or the mike fork published) and plugin support (awesome-pages) settle, before 2027-05-05. The move is M946 - Docs Toolchain Successor. Starlight and Sphinx+MyST were weighed and declined. Zensical builds the existing `mkdocs.yml`, so the pages are untouched.
- 2026-12-30 — Getting-started feedback (user): Install approved. UI Tour should cover what sets the app apart, its new UI additions and where it does better, for a reader who already knows a node compositor and a 3D package (P2.T4). First Comp text must match its images (read an image or use a placeholder) and should show off colour Edit Mode on the Grade (P2.T5). Other products stay unnamed in the docs per the standing docs rule.
- 2026-12-30 — P2.T4/T5 landed together in f258356acd (shared scene helpers and README). Captured locally under Xvfb against main nightly 52670026094; all 11 getting-started scenes pass and stay under 300 KB; strict build passes. Edit Mode's reveal and hint block are frameless top-level windows that the window grab missed; the harness now composites them. ui-tour-gpu needed a larger viewer: regions need at least 256x256 rendered pixels.
- 2026-12-30 — Second-round feedback (user): the Edit Mode trackball drawn over the ColorWheel reads as doubled; reshoot it over a plain image. UI Tour needs a deeper survey of differentiating features, including USD stage structure following the node graph automatically, Kiss mode, vertical nodes, port nodes, the improved Tab menu, and native geometry, pyro and particles (P2.T6).
- 2026-12-30 — UI Tour structure (user): the consultant's five-section plan (node graph, panels, 3D and USD, networks, geometry and simulation) is approved, with DeepSample cut and diff/merge and Live Session added as key differentiators.
- 2026-12-30 — P2.T6 landed in 8b6f15b578: all 24 getting-started scenes capture against nightly 52670026094; strict build passes. The nightly predates the propertiesBinWrapper object name, so right_pane() also matches the bin's named children. Live Session and pipe gestures are text only (a Live Session shot needs two app instances).
