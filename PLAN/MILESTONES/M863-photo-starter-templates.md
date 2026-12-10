# M863 - Photo Starter Templates

Custom starter templates for photo takes: Natron projects saved in a `PhotoTemplates` folder inside the user's Natron folder (`~/.Natron/PhotoTemplates`) are offered in a "Start From" dropdown in the New Take dialog, beside the built-in take M861 - Photo Default Raw Take builds, which is always there. A default-template preference, a dropdown of the same entries replacing the free file path `photoDefaultTemplate` (`Engine/Settings.h` ~753), picks the one used wherever a take is made or rendered without asking: a double-click on a photo with no take, export of images that have no take, and Copy Develop from a photo with no take. This comes from F45 - Photo Library's first UAT (`.plan/PLAN/DECISIONS/2026-12-08-f45-uat-round-1.md`, the "custom starter templates" bullet; `.local/UAT_Feedback.md` item 6). It is a member of F45 - Photo Library and merges into `feature/f45-photo-library`; the user accepts it in F45's UAT round 2, so the gate below is automated checks only.

Deps: M861 - Photo Default Raw Take (the built-in take, `repointBakeWrites`).

## Scope

**In:**
- `photoTemplatesFolder()` (`<home>/.Natron/PhotoTemplates`, the same `~/.Natron` as `AppManager::getAllNonOFXPluginsPaths`, `Engine/AppManager.cpp` ~2406; created when missing) and `listPhotoTemplates()`: every project there that `Project::classifyOpenTarget` accepts (`.ntpz` files and bundle folders), by display name (file name without extension), sorted case-insensitively. Not recursive.
- The preference `photoDefaultTemplate` ("Photo Default Template") becomes a choice: "Built-in Take" (id `builtin`, the default) followed by the listed templates (id = file name). Entries are refreshed when Preferences opens (`PreferencesPanel::showEvent`, `Gui/PreferencesPanel.cpp` ~1306, as `refreshAiDetectedProviders` is) and whenever the list is read. `Settings::getPhotoDefaultTemplate()` keeps its signature: empty for the built-in take, else the template's absolute path.
- The New Take dialog (`PhotoLibraryPanel::Implementation::newTileTake`, `Gui/PhotoLibraryPanel.cpp` ~2247, the `QInputDialog` ~2259) becomes a small dialog: the take-name field (same text and validation as now) and a "Start From" combo of the same entries, preselected to the preference. `createTake(PhotoCatalog&, ...)` (`Engine/Photo/PhotoTakes.cpp` ~413) takes the chosen template path.
- Copy Develop on a photo with no take (`copyWrittenDevelop` ~2143, which now says "has no develop to copy") copies the default template's develop for that photo.
- Templates get their bake Writes re-pointed to the new take's file (M861's `repointBakeWrites`), so a template made from a baked take never reads or overwrites another photo's bake.

**Out:**
- A "Save as Photo Template" action or a template manager: the user saves a project into the folder with Save As.
- Templates shipped with Natron: only the built-in take is built in.
- Watching the folder for changes: it is re-read when the dialog or Preferences opens.
- Update-from-template or three-way merges of templates (the other UAT notes at `.local/UAT_Feedback.md` ~231-237 are about the general template import, not this).
- The built-in take's graph itself: M861 - Photo Default Raw Take and M862 - Stills Crop Node.

**Edge cases:**
- The preferred template file is gone: `getPhotoDefaultTemplate()` returns empty (built-in) and writes one line to the error log naming the missing file; the choice keeps the stored id so it comes back if the file returns. If the knob cannot keep an id missing from its entries, add it as a disabled "<name> (missing)" entry instead.
- A template that `repointTemplateReads` refuses (no Read, several Reads and no `{image}` placeholder, `PhotoTakes.cpp` ~305-337): New Take shows that error and creates nothing; export of a take-less image reports it on that item, as today.
- An empty or missing folder: only "Built-in Take" is listed; the folder is created so the user can find it.
- Two templates whose names differ only by extension (`a.ntpz` and a bundle folder `a`): both listed, the display name shows the extension for the clash.
- A template whose bake Write is not re-pointable (readBack off, or file not ending in `.develop.exr`): it is an ordinary Write and left alone.
- Test isolation: tests point the folder elsewhere through `HOME` (a `QTemporaryDir`), never the real `~/.Natron`.

**Assumptions:**
- "`.ntp` templates" in the inbox means Natron project files; the fork's project extension is `.ntpz` (`NATRON_PROJECT_FILE_EXT`, `Global/Macros.h` ~95), and bundle folders open the same way.
- Paste Develop itself always pastes the copied take; "the template Paste Develop uses" is read as Copy Develop of a photo without a take taking the default template (T4). If the user meant something else, T4 is dropped.
- The built-in entry is labelled "Built-in Take" (it builds the raw develop for raw files and a plain take otherwise); the decision calls it "the built-in raw take".

## Phase 863.1: Template list and preference

- [x] M863.P1.T1 — List the templates in the user's Natron folder
  - files: new `Engine/Photo/PhotoTemplates.h`, `Engine/Photo/PhotoTemplates.cpp`, new `Tests/PhotoTemplates_Test.cpp`; read `Engine/AppManager.cpp` (~2406), `Engine/Project.h` (`classifyOpenTarget` ~123)
  - approach: `std::string photoTemplatesFolder()` and `struct PhotoTemplate { std::string id, name, path; }; std::vector<PhotoTemplate> listPhotoTemplates()` per Scope, plus `kPhotoBuiltinTemplateId` ("builtin") and `std::string photoTemplatePath(const std::string& id)` (empty for built-in or a missing id). Header comments in `PhotoTakes.h`'s style. The tests set `HOME` to a temp dir for their duration and restore it.
  - verify: tests: empty/missing folder → nothing listed and the folder exists afterwards; two `.ntpz` files, a bundle folder, a `.txt` and a subfolder without `project.yaml` → three entries, sorted; `photoTemplatePath` of a listed id is absolute, of a missing id empty; zero `FAILED` lines with `--repeat-test PhotoTemplates:3`.
  - size: M

- [x] M863.P1.T2 — The default-template preference as a choice
  - files: `Engine/Settings.h` (~369 `getPhotoDefaultTemplate`, ~753 `_photoDefaultTemplate`), `Engine/Settings.cpp` (~681-686 the knob, ~4241 the getter; `populateGpuDevices` ~515 as the populate pattern), `Gui/PreferencesPanel.cpp` (`showEvent` ~1306), `Tests/PhotoTemplates_Test.cpp`
  - approach: replace the `KnobFile` with a `KnobChoice` of the same script name `photoDefaultTemplate` and label "Photo Default Template", default `builtin`; add `Settings::refreshPhotoTemplates()` populating "Built-in Take" + `listPhotoTemplates()` and call it from the Settings constructor and `PreferencesPanel::showEvent`. The getter returns `photoTemplatePath(active id)` and logs a missing file once per id (edge case). Tooltip: what the folder is, that New Take offers the same list, and what uses the default. No compatibility with the old file-path value.
  - verify: tests: default is built-in → getter empty; select a listed template → getter returns its path; delete the file → getter empty, stored id kept (or the missing entry shown, whichever the knob supports, recorded in Decisions); zero `FAILED` lines.
  - size: M

- [x] M863.P1.T3 — Takes from a template re-point the bake Write
  - files: `Engine/Photo/PhotoTakes.cpp` (`createTake` ~359, `buildTakeGraph` ~342), `Tests/PhotoTakes_Test.cpp` (`CreateTakeFromTemplateRepointsThePlaceholderRead` ~337)
  - approach: tests first: a template made by saving a raw take of image A (Read file set to `{image}`, bake Write `A.v001.develop.exr`) used for a take `bw` of image B must give B's Read and `B.bw.v001.develop.exr`; export of a take-less B through `buildTakeGraph` must not point at A's bake file. If M861's `createTake` re-pointing already covers the first, only add the `buildTakeGraph` re-point to the main take's v001 name (`bakeFileFor`) for the export path.
  - verify: the two tests pass; zero `FAILED` lines with `--repeat-test PhotoTakes:3`.
  - size: M

**Phase 863.1 gate:** `build.sh release --tests --repeat-test PhotoTemplates:3 --repeat-test PhotoTakes:3`, zero `FAILED` lines.

## Phase 863.2: New Take dropdown and the default's users

- [x] M863.P2.T1 — New Take dialog with a Start From dropdown
  - files: `Gui/PhotoLibraryPanel.cpp` (`newTileTake` ~2247, `createWrittenTake` ~2280, the double-click path ~2240), `Engine/Photo/PhotoTakes.h/.cpp` (`createTake(PhotoCatalog&, ...)` ~413)
  - approach: give the catalog `createTake` a `const std::string& templatePath` parameter (callers that make a take without asking pass `getPhotoDefaultTemplate()`). Replace the `QInputDialog` with a `QDialog` keeping object name `PhotoNewTakeDialog`: the existing label and a `QLineEdit` (object name `PhotoNewTakeName`), a `QComboBox` "Start From" (object name `PhotoNewTakeTemplate`) of "Built-in Take" + `listPhotoTemplates()`, preselected to the preference, OK/Cancel. `whenWritten` and `createWrittenTake` carry the chosen path. The double-click on a photo with no take keeps using the preference. Fits at 1920x1080.
  - verify: T3's GUI script.
  - size: M

- [x] M863.P2.T2 — Export uses the preference as it is chosen now
  - files: `Engine/Photo/PhotoExport.cpp` (~1279 `templatePath`, `loadItem` ~695), `Gui/PhotoExportDialog.cpp` (~526), `Tests/PhotoExport_Test.cpp`
  - approach: both already read `getPhotoDefaultTemplate()`; check they read it when the export starts (not cached at app start), and add a test: with a template whose graph adds a visible change (for example a Grade or a fixed Constant merge) as the default, exporting a take-less image renders through it; with Built-in, the plain take.
  - verify: the test passes; `--repeat-test PhotoExport:2` zero `FAILED` lines.
  - size: M

- [x] M863.P2.T3 — Copy Develop from a photo with no take
  - files: `Gui/PhotoLibraryPanel.cpp` (`copyWrittenDevelop` ~2143), `Engine/Photo/PhotoTakes.h/.cpp` (a new helper beside `buildTakeGraph`)
  - approach: when the source tile has no take, build the default template's graph for that photo in a scratch app (`PhotoScratchApp`, as `createTake` does) and save it as a temporary project under the app's temp folder named like a take of that image (so `PhotoDevelopPaste` finds a Read of the source image, `load` ~838), and copy that file; Paste Develop then gives each target the default develop. Remove the temporary file when the Library is closed or another develop is copied. The message says "Copied the default develop (<template name>)".
  - verify: an engine test of the helper (the saved project's Read names the image, its bake Write is re-pointed on paste per M861) and a check in T4's GUI script; zero `FAILED` lines.
  - size: M

- [x] M863.P2.T4 — GUI check of templates
  - files: new `Tests/gui/photo_library_templates.py` (follow `Tests/gui/photo_library_panel.py` and `photo_take_menu.py`; `Tests/gui/guitest.py`)
  - approach: before the catalog opens, save two templates into `<HOME>/.Natron/PhotoTemplates` (the GUI harness HOME): one adding a named marker node. Check: New Take lists "Built-in Take" and both templates, preselects the preference; choosing the marker template creates a take whose project holds the marker node and a Read of the photo; setting the preference to it, double-clicking a photo with no take creates a take with the marker; Copy Develop on a take-less photo then Paste Develop onto another gives it the marker; Preferences lists the same entries after a template is added while Natron runs. Pre-seed `checkForUpdates` off.
  - verify: `build.sh fast --gui Tests/gui/photo_library_templates.py` zero `FAIL` lines in `results.txt`.
  - size: M

**Phase 863.2 gate:** remote gate `build.sh release --tests --gui "Tests/gui/photo_library_templates.py Tests/gui/photo_library_panel.py Tests/gui/photo_take_menu.py Tests/gui/photo_library_paste_develop.py Tests/gui/photo_library_export.py"`, zero `FAILED`/`FAIL` lines.

**Verification gate:** one final remote gate `build.sh release --tests --gui` over every `Tests/gui/photo_*.py`, with PhotoTemplates, PhotoTakes and PhotoExport repeated, zero `FAILED`/`FAIL` lines counted (not PASSED); PR CI into `feature/f45-photo-library` (debug and release) green. User acceptance is F45 - Photo Library's UAT round 2.

## Decisions

- 2026-12-09 — Custom starter templates live in `PhotoTemplates` inside the user's Natron folder; New Take offers them in a dropdown; a default-template preference picks the one Paste Develop and export of images without a take use; the built-in raw take is always available (user, 2026-12-08, `.plan/PLAN/DECISIONS/2026-12-08-f45-uat-round-1.md`).
- 2026-12-09 — **A missing default template (PM, from P1.T2):**
  - The choice knob can't hold a stored id that isn't an entry. After a refresh the index can land on another template, and save and restore drop the id.
  - It also won't select a disabled entry.
  - So a default template whose file is gone stays in the list as a normal, selectable "<name> (missing)" entry. While it is chosen, the built-in take is used and the missing file is logged once.
- 2026-12-09 — **Copy Develop from a take-less photo (PM, from P2.T3):**
  - The scratch project lives in the temp folder, where `parseTakeProjectFile` can't find the image beside it.
  - So `PhotoDevelopPaste` / `pasteDevelop` gain an optional explicit source image, used when the source isn't a take beside its image. A symlink beside the temp file was rejected as fragile.
  - The template entries refresh at startup, when Preferences opens and when the New Take dialog lists them, rather than on every read. That covers every place the list is shown.
- 2026-12-10 — PR CI 48435440595 green on 185a0d6a5a (1405 tests, none failed); merged into feature/f45-photo-library as 78ffa40963 (#651).
