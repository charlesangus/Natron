# M849 - Photo Edition Build Split

> Stub. Elaborate into phases and tasks before starting (PLAN-FORMAT.md §5).

Move the photo library (F45 - Photo Library and the rest of E29 - Photo Library) out of core Natron into an optional module behind a CMake switch. One source tree then ships two products: **Natron**, the compositor, built without the module, and a **photo edition** built with it.

Blocked on: the user's approval to start (user, 2026-12-08), and F45 - Photo Library landing on main. Don't elaborate or pick up without the go-ahead.

## Why (user, 2026-12-08)

The project has two goals: (1) a true open-source competitor to the leading commercial node-based compositor, and (2) an extremely powerful photo editor with all the control a node-based interface gives. Core serves goal 1; the photo edition serves goal 2. A studio adopting Natron for compositing has no need for a built-in Lightroom-style photo library, so core should stay focused. The motivation is keeping core focused, not licensing or shipping the photo code separately.

## Boundary (proposed, confirm at elaboration)

Split by layer, not by audience:

- **Core: everything that runs in the node graph.** Image nodes, including the E17 - darktable Image Tools ports and E16 - AI Tools; raw reading (rawspeed); lensfun; the Render Output node (`Engine/Nodes/IO/RenderOutput*`), which is a general node. These help compositors too, and they are what gives the photo editor its node-based control. At most, photo-oriented nodes get their own menu category.
- **Photo edition: the workflow layer around the graph.** Catalog (SQLite), import, culling, versioned takes and Version Up / Save As Take, XMP sidecars and metadata (exiv2), keywords and collections, the Library panel, loupe and compare, batch export presets, Paste Develop, the photo default-template setting, the `--photo-thumbnail-worker` mode.

## F45's footprint (measured 2026-12-07 on `feature/f45-photo-library`)

About 34k added lines across 106 files. About 31k of them are self-contained: `Engine/Photo/*`, `Gui/Photo*` and their tests (`Tests/Photo*_Test.cpp`, `Tests/gui/photo_*.py`). Third-party additions: exiv2 (built by `fetch-assets.sh`) and system SQLite, both linked into `NatronEngine`, which also gained a `Qt::Gui` dependency.

The places it reaches into core, about 1–2k lines:

- **Engine:** `AppInstance` (current take, weak catalog pointer, `rebindsAppVariable`); `AppManager` + `CLArgs` (thumbnail worker mode); `Project` (`noReplace` atomic saves, `saveNewProject`, `AutoSaveSuppressor`, `setSerializationFilter`); `Settings` (default take template); `ProcessHandler` (`processFailedToStart`, started pid); `NodeInputs`, `NodeGroupSerialization`.
- **Gui:** `Gui`, `Gui20`/`Gui40`, `GuiPrivate` (panel, take actions, take name in the window title); `TabWidget` (move Library here); `ViewerTab` (`setWipeControls`); `ActionShortcuts`; `GuiAppInstance`; `GuiApplicationManager10`.

The general-purpose hooks (no-replace saves, auto-save suppression, the serialization filter, process start failures, setting the wipe without an undo entry, `rebindsAppVariable`) stay in core as the API the module uses.

## Approach (option A, recommended)

1. Move `Engine/Photo/*` and `Gui/Photo*` into their own module directory (e.g. `Modules/Photo/`), built as its own static library only when `NATRON_WITH_PHOTO=ON`. exiv2 and SQLite are found and linked only then; check whether core still needs `Qt::Gui` in `NatronEngine`.
2. Replace F45's direct changes to core with small registration points that any module can use: a panel factory (named panels in layouts, a "move here" menu), an action/menu/shortcut registry, a command-line mode registry, per-app extension data (instead of photo fields on `AppInstance`), a window-title hook, and Settings page or knob registration.
3. Tests: module tests build and run only when the switch is on. A CI leg builds and tests with it off, so core can't start depending on photo code.
4. Packaging: `package.sh` / stage-bundle produces two AppImages (names to decide), and the release workflows publish both.

The registration points also serve goal 1: a studio's asset browser or pipeline panel could plug in the same way.

## Alternatives considered

| Option | What it takes | Trade-off |
|---|---|---|
| **A. Build-time optional module, two editions** (recommended) | The approach above. | About a milestone or two. Core is lean when off; no ABI to maintain; both editions come from one tree and one CI. Not installable into a stock Natron, which studios don't need anyway. |
| **B. Native add-on (.so) loaded at runtime** | Everything in A, plus building `NatronEngine`/`NatronGui` as shared libraries (today both are `STATIC`, linked into `Natron.bin`, symbols not exported) or `-rdynamic` with exports; a dlopen loader with a versioned entry point; bundling changes. | A real separate install, but it's tied to the exact Natron build (compiler, Qt, headers; there's no stable C++ ABI), so it needs rebuilding for every release, and an extension ABI to maintain permanently. Several milestones. Can be added later on top of A. |
| **C. Python/PySide add-on** | Rewrite on `PyPanel` / `registerPythonPanel` / `addMenuCommand`, Python's sqlite3 and an exiv2 binding; expose the core hooks to Python. | Truly separate with no ABI dependence, but it's a rewrite of ~34k lines. The grid, thumbnails and loupe would be slower, and the gtest coverage would be lost. |
| **D. Separate companion app** | A standalone Qt app sharing the catalog code that runs Natron for edits and thumbnails (the thumbnail worker is already a subprocess). | Cleanest separation, but the docked panel, the loupe and compare driving the main Viewer, and Paste Develop are in-process by design (2026-11-30 photo-library design decision). This would reverse those user decisions. |

## Timing

Start after F45 - Photo Library passes UAT and merges, not before. Extracting first would force F45 to be rebuilt and go through UAT again. The extraction is mostly moving code, so its gate is the photo GUI scripts with the module on, the full suite with it off, and a short UAT on each AppImage.

## Acceptance sketch

- `NATRON_WITH_PHOTO=OFF` builds, passes ctest and the GUI scripts, and the binary contains no photo code and links no exiv2 or SQLite.
- `NATRON_WITH_PHOTO=ON` behaves exactly as F45 shipped; all photo gtests and GUI scripts pass.
- No core source file includes a module header; the module reaches core only through the registration points and the general hooks.
- Both AppImages are produced by the release workflow.

## Open questions for elaboration

- Product name and AppImage naming for the photo edition.
- Whether photo-oriented nodes get a separate menu category in core.
- Whether future E29 work defaults to the module (likely yes, under this boundary).

## Decisions

- 2026-12-08 — **Created at the user's request (user):** follow-up to F45 - Photo Library; blocked on the user's approval. Motivation: keep core focused on compositing; photo editing ships as a separate edition.
