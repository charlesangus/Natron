# M1031 - Output Recipes

Named, editable recipes that say what file a print or web output gets and which paper to preview. This milestone delivers the recipe model, the user's own store with its ICC files, five shipped recipes and the editor. It needs no F45 - Photo Library code, so it can be built before that lands. M1032 - Recipe Driven Exports connects recipes to Render Output nodes and exports, and M1026 - Print Preview And Soft Proof proofs through them.

Labs offer their ICC for proofing only and expect ordinary RGB files, usually sRGB or Adobe RGB. So a recipe has a *file profile* and a separate *proof profile*.

**Recipe fields:**

| Field | Level | Lab Print (sRGB) default |
|---|---|---|
| Name, Notes | Standard | |
| Size: print width x height and ppi, long edge in pixels, or full size | Standard | Print size, 300 ppi |
| File Profile | Standard | sRGB |
| Proof Profile | Standard | Empty: "Choose your paper's profile" |
| File Type, Quality | Standard | JPEG, 95 |
| Bit Depth | Advanced | 8 |
| Proof Intent, Proof Black Point Compensation | Advanced | Relative, on |
| File Intent, File Black Point Compensation | Advanced | Relative, on |
| Simulate Paper White, Simulate Ink Black | Advanced | Both on |
| Embed Profile | Advanced | On |
| Allow Proof Profile As File Profile | Advanced | Off |
| Picture: display and view | Advanced | The project's own |

**Shipped recipes:**

| Recipe | File |
|---|---|
| Web | sRGB JPEG, long edge 2048, quality 90 |
| Lab Print (sRGB) | As above |
| Lab Print (Adobe RGB) | The same with the Adobe RGB compatible profile |
| Fine Art Printer (Paper Profile) | 16-bit TIFF converted to the paper's ICC; the proof profile may be the file profile |
| Full Size Master | 16-bit TIFF in the picture's own space, no resize |

## Scope

**In:**
- Recipe model, JSON files, identity, revision and content hashes.
- The store: the user folder, a `Profiles` folder, extra shared folders, import and export.
- The recipe editor.

**Out:**
- The Render Output field, export and preset changes: M1032 - Recipe Driven Exports.
- The proof itself: M1026 - Print Preview And Soft Proof.
- Output sharpening fields: M1033 - Output Sharpening And Final Size Preview adds them.
- Shipping any lab's ICC: no redistribution terms were found, and labs revise them.
- Converting existing export presets: the fork keeps no backward compatibility.
- CMYK file profiles.

**Edge cases:**
- **Editing a shipped recipe:** makes the user's own copy ("Lab Print (sRGB) copy"). The original stays, read-only. A user recipe never hides a shipped one.
- **Missing proof profile:** the recipe stays usable for export; the proof is off with a clear message.
- **Missing file profile:** the recipe is marked unusable for export, with the profile's name. Never a silent fallback to sRGB.
- **A changed ICC under the same name:** found by hash. The user chooses the old bytes, kept in the store, or the new ones.
- **Two folders with the same recipe ID:** the user's folder wins, and the other is listed as shadowed.
- **A damaged or newer JSON file:** listed as unreadable with its reason, never overwritten or deleted.
- **A read-only or missing shared folder:** its recipes are read-only or absent; nothing fails.

**Assumptions:**
- `QStandardPaths::AppConfigLocation` is the user config folder, as F45 - Photo Library's preset file uses it.

## Phase 1031.1: Engine

- [x] M1031.P1.T1 — Recipe model and JSON
  - files: new Engine/Output/OutputRecipe.{h,cpp}, Engine/CMakeLists.txt (an `Output/*` glob); new Tests/OutputRecipe_Test.cpp
  - approach:
    - A plain struct with the fields above, an ID (UUID), a revision number, and for each profile its built-in ID or its name plus SHA-256.
    - JSON read and write with a format version. Unknown fields are kept and written back. Parsing reports each problem.
    - `resolveSize(pictureSize)` returns the output pixels: fit inside the print shape, ignoring orientation, keeping the picture's proportions. It also reports the real ppi, any upscale and the trim or border.
    - `validate()` returns the checks that need no picture.
    - The five shipped recipes are made in code, with fixed IDs.
  - verify: ctest OutputRecipe_Test: JSON round trip including unknown fields; damaged input gives problems and no crash; `resolveSize` for a 3:2 picture on 12 x 18 in at 300 ppi gives 5400 x 3600 in both orientations, and a square picture reports its border; every shipped recipe validates.
  - size: M

- [x] M1031.P1.T2 — Recipe and profile store
  - files: new Engine/Output/OutputRecipeStore.{h,cpp}, Engine/Settings.{h,cpp} (`recipeFolders`, "Recipe Folders", Color Management page), Tests/OutputRecipeStore_Test.cpp
  - approach:
    - One JSON file per recipe in `<config>/OutputRecipes/`, ICC files in `<config>/OutputRecipes/Profiles/`, plus the shared folders in order.
    - Import a profile by copying it in after `IccProfile` accepts it. Keep the user's file name; keep both files when the hash differs.
    - Load a profile by hash first, then by name, and report "changed" when only the name matches.
    - Save by writing a temporary file and renaming it. Raise the revision on each save. Refresh when the editor or a menu opens; no file watching.
    - Export and import one recipe as a single JSON file, with or without its profiles as base64.
    - All disk work runs off the UI thread; the loaded list is an immutable snapshot.
  - verify: ctest OutputRecipeStore_Test with temporary folders: duplicate, edit and delete; a shipped recipe cannot be saved over; the changed-profile and missing-profile cases; a read-only shared folder; an exported recipe imports with the same content and hashes on an empty store.
  - size: L

## Phase 1031.2: Editor

- [x] M1031.P2.T1 — Output Recipes editor
  - files: new Gui/OutputRecipeDialog.{h,cpp}, Gui/CMakeLists.txt, the main menu code beside Preferences (`Gui/Gui*.cpp`)
  - approach:
    - "Output Recipes..." opens a window with the list on the left (Shipped, Mine, Shared) and the fields on the right. Advanced fields sit in a collapsed group.
    - Profile menus offer the built-ins, the store and "Choose File...". Show each profile's description, paper white and kind, and refuse unusable ones with the reason.
    - Disable Black Point Compensation in perceptual, and Simulate Paper White forces Simulate Ink Black.
    - Note beside Proof Intent that the lab chooses its own intent, so this is an assumption.
    - Duplicate, Delete, Import and Export buttons. Exporting with a profile reminds the user that the lab owns it.
    - Fits 1920x1080 at scale 1.
  - verify: a gtest opens the dialog offscreen, edits a shipped recipe, and finds the new copy in the store with the original unchanged.
  - size: L

- [x] M1031.P2.T2 — Editor GUI script and docs
  - files: new Tests/gui/output_recipes.py; new docs/user/content/output-recipes.md; docs/design/icc-engine.md (link)
  - approach: The script duplicates a recipe, imports a synthetic ICC written by a ctest helper, sets a print size, saves, reopens and checks the values; it also covers a missing profile's message and the window size. The page explains file profile against proof profile, sizes, sharing and where the files live. Name no other application and no lab.
  - verify: Tests/gui/output_recipes.py passes under Xvfb; the page matches the labels; the doc checkers pass.
  - size: M

**Verification gate:** full ctest green, including OutputRecipe_Test and OutputRecipeStore_Test; remote GUI gate with `--gui Tests/gui/output_recipes.py`. Screenshots are collected for the F64 - Display Rendering And Print UAT.

## Decisions

- 2026-12-23 — Named recipes the user can edit and keep in their own store; no actual printing (user; M951 - Photo Print Colour Management Research).
- 2026-12-23 — The report's "Output Recipes" is split: the model, store and editor touch no F45 - Photo Library code and can start after M1028 - ICC Engine; the Render Output field, preset split and conversion do, and moved to M1032 - Recipe Driven Exports (planner).
- 2026-12-29 — All tasks implemented in 98f71da9a7 (milestone/m1031-output-recipes). The user docs page is `docs/output-recipes.md` (no `docs/user/content/` tree exists). Lab Print recipes default to 8x12 in at 300 ppi. The GUI script writes its own small ICC file because ctest helpers aren't in the AppImage gate.

- 2026-12-30 — Merged into feature/f64-display-rendering-and-print via PR #886 (beb91c34c4) after gate f64-g3 green (ctest 1876/1876, photo_library_export 48/0, output_recipes 52/0). Screenshots go to the F64 UAT.
