# M861 - Photo Default Raw Take

A new take of a camera raw file opens a complete develop rather than a bare Read: the default Develop RAW chain, the two denoise choices behind a Switch that starts at "none", then a NativeWrite with Read Back that bakes the development to `<image>.<take>.v001.develop.exr` beside the image when the user renders it, then the RenderOutput and the Viewer. The take's project is frames 1-1 at RawPrepare's cropped format. Until the bake file exists (and while its stored hash matches the graph), Read Back passes the live develop through; export and thumbnails never render the bake Write. This comes from F45 - Photo Library's first UAT (`.plan/PLAN/DECISIONS/2026-12-08-f45-uat-round-1.md`, the "default raw take" bullet; `.local/UAT_Feedback.md` items 3 and 4). It is a member of F45 - Photo Library and merges into `feature/f45-photo-library`; the user accepts it in F45's UAT round 2, so the gate below is automated checks only.

Deps: none beyond the F45 branch as it is (code ref `origin/feature/f45-photo-library`).

## Scope

**In:**
- `buildDefaultGraph` (`Engine/Photo/PhotoTakes.cpp` ~286), for a camera raw image (`RawExtensions::isRawPath`): Read → RawPrepare → RawTemperature → RawHighlights → RawDemosaic, then a Switch `denoise` whose input 0 is RawDemosaic ("none", the default), input 1 a DenoiseProfiled fed by RawDemosaic, input 2 a RawNeuralDenoise fed by RawHighlights; then RawInputColor → RawColorCalibration → the bake Write → RenderOutput → Viewer. The nodes get positions, so the take opens laid out.
- The bake Write: a NativeWrite writing an EXR (half float, lossless compression, written in the working space so a read back matches the live develop) with `readBack` (`kNatronWriteParamReadBack`) on and its file named after the take file: `<take file without .ntpz>.develop.exr`, so `<image>.v001.develop.exr` for the main take and `<image>.<take>.v001.develop.exr` for a named one.
- The NativeWrite's Render button stays enabled while Read Back is on, so rendering the Write is the bake. A render clears Read Back only for its own duration (`readBackActive()` is already false during a sequential render, `NativeWrite.cpp` ~1413).
- Re-pointing the bake Write wherever a take file is written under a new name: `createTake` (named takes), `versionUpTake`, `saveAsTake` and Paste Develop (each target's version).
- The take's project: frame range 1-1 with Lock Range on, and project format = RawPrepare's output format (the cropped sensor, M296 - Raw Prepare Output Format). A non-raw image's take gets frames 1-1 at its Read's format; its graph stays Read → RenderOutput → Viewer.
- Checks that export (`PhotoExportJob`, `attachOutputs` + `startWritersRendering`) and thumbnails (`PhotoThumbnailWorker`) never write the bake file, and that Paste Develop works with the bake Write present.

**Out:**
- The stills Crop node and its place in the take: M862 - Stills Crop Node.
- The New Take template dropdown and the default-template preference: M863 - Photo Starter Templates.
- The loupe and Library previews: they already build the headless chain (`Gui/PhotoLoupe.cpp` ~408) and stay as they are.
- A separate "Bake Develop" menu action; the Write's own Render button is the bake button.
- Preference-driven chain choices (`isDevelopRawNeuralDemosaic`, `isDevelopRawDenoiseEnabled`): the take always builds both denoise branches and starts at "none"; the interactive Develop RAW chain and the loupe keep following the preferences.
- Copying a baked file forward on Version Up (each version bakes its own).

**Edge cases:**
- RawNeuralDenoise cannot be created (AI disabled, plug-in unavailable): the take is still created, with the Switch's input 2 left unconnected and a line in the error log; selecting 2 then shows the Switch's usual missing-input result.
- A raw file with no Bayer mosaic (X-Trans, linear DNG): the neural branch is built anyway; it only shows its persistent error if the user selects it.
- The bake file exists but was written from another graph (hash mismatch, `NativeWrite::readBackFrame` ~1430): the live develop passes through; no error.
- The scratch app creating the Read must not also trigger the interactive Develop RAW chain (`RawDevelop::onReadCreated`, `NativeRead.cpp` ~325): it is not an interactive creation there, and a test asserts exactly one RawPrepare.
- Export of a take-less raw image builds this graph through `buildTakeGraph` (`PhotoExport.cpp` `loadItem` ~695): it renders the live develop because no bake file exists for the main take's v001 unless the user made one, in which case the hash gate decides.
- A template project (`templatePath` non-empty) is used as it is; only its bake Writes (see T1's rule) are re-pointed.

**Assumptions:**
- One Switch with three inputs stands for "Switches": none / profiled / neural. RawNeuralDenoise replaces the demosaic (it takes the prepared Bayer data, `RawNeuralDenoise.h` ~59), so it branches from RawHighlights rather than after RawDemosaic. If the user wants two Switches (one per denoise), only T3's wiring changes.
- Rendering a Write with Read Back on is safe since read back is hash-gated (`NativeWriteReadBack_Test` `AFileWrittenWithReadBackOnHoldsTheOutputContentHash` ~474 already does it from code); the Render button was disabled only because the pre-hash WriteNode did so (M76 - Native Write P2 brief). Enabling it changes `TheRenderButtonIsDisabledWhileReadBackIsOn` (~536).
- A bake Write is recognised as a NativeWrite with `readBack` on whose file ends in `.develop.exr`; no extra node marker.
- Version Up and Save As Take point the bake Write at the new version's file, so a new version shows the live develop until it is baked (the decision names `v001`, read as "the take file's version").
- The bake EXR is half float with ZIP compression; full float is not needed for a develop cache.

## Phase 861.1: Bake file naming and the raw take graph

- [ ] M861.P1.T1 — Bake file name and bake-Write helpers
  - files: `Engine/Photo/PhotoTakes.h`, `Engine/Photo/PhotoTakes.cpp` (beside `TakeName::format()`, the anonymous namespace ~284), `Tests/PhotoTakes_Test.cpp`
  - approach: add `std::string bakeFileFor(const TakeName&)` (`format()` with `.ntpz` replaced by `.develop.exr`), a constant `kPhotoBakeSuffix` (".develop.exr"), `bool isBakeWrite(const NodePtr&)` (plugin `PLUGINID_NATRON_WRITE`, `kNatronWriteParamReadBack` true, file knob value ending in the suffix), and `void repointBakeWrites(const ProjectPtr&, const TakeName&)` setting every bake Write's file (`getNodes_recursive`) to `bakeFileFor(take)`. Document them in the header in the file's style.
  - verify: new `PhotoTakesName.BakeFileFollowsTheTakeFile` (main take, named take, version 1000, dotted image name) and a `TakeFixture` test building a project with one bake Write and one ordinary EXR Write, checking only the bake Write is re-pointed; `--repeat-test PhotoTakes:3` zero `FAILED` lines.
  - size: M

- [ ] M861.P1.T2 — Let the headless Develop RAW chain ignore the preferences
  - files: `Engine/Nodes/Raw/RawDevelop.h` (`buildHeadlessChain` ~120), `Engine/Nodes/Raw/RawDevelop.cpp` (`demosaicPluginID` ~120, `chainSteps` ~155, `buildHeadlessChain` ~301), `Tests/Native/RawDevelop_Test.cpp`
  - approach: add a `bool followPreferences = true` parameter (or a small options struct) to `buildHeadlessChain`; with it false, `chainSteps` returns RawPrepare, RawTemperature, RawHighlights, RawDemosaic, RawInputColor, RawColorCalibration regardless of `isDevelopRawNeuralDemosaic`/`isDevelopRawDenoiseEnabled`, and writes nothing to the error log. The loupe and `buildChain` keep the current behaviour (default true).
  - verify: a RawDevelop test with both preferences on builds the six plain nodes when `followPreferences` is false (RawDemosaic, no DenoiseProfiled) and the preference-driven chain when true; existing `RawDevelop*` tests unchanged; zero `FAILED` lines.
  - size: M

- [ ] M861.P1.T3 — Build the raw take graph in `buildDefaultGraph`
  - files: `Engine/Photo/PhotoTakes.cpp` (`buildDefaultGraph` ~286, `buildTakeGraph` ~342), `Engine/Nodes/Merge/Switch.h` (`kSwitchParamWhich`), `Engine/Nodes/IO/NativeWrite.h` (`kNatronWriteParamReadBack`, `kNatronWriteParamBitDepth`, `kNatronWriteParamCompression`, `kNatronWriteParamColorspace`), `Engine/Nodes/Raw/RawDevelop.h` (`layoutChain`), `Tests/PhotoTakes_Test.cpp`
  - approach: when `RawExtensions::isRawPath(imagePath)`, after `createReader` call `RawDevelop::buildHeadlessChain(read, false /*outOfProject*/, false /*followPreferences*/)`, then create (silent, no undo, as `createChainNode` in `RawDevelop.cpp` ~90 does) a DenoiseProfiled fed by the demosaic, a RawNeuralDenoise fed by the highlights (tolerate failure per the edge case), a Switch named `denoise` with inputs 0/1/2 as in Scope and `which` 0, reconnect RawInputColor's input to the Switch, then a NativeWrite named `developBake` (half float, ZIP, colourspace the working space, `readBack` on, file `bakeFileFor` of the main take version 1) fed by RawColorCalibration, then the RenderOutput and Viewer. Give every node a position: the chain in a column under the Read (`layoutChain` with each node's `getSize`, or a fixed node size when headless reports zero), the two denoise branches beside the demosaic. Non-raw images keep Read → RenderOutput → Viewer. Script names `denoise` and `developBake` are fixed constants in the file.
  - verify: `TakeFixture` test on a copy of `Tests/fixtures/raw/canon-eos-5d-mark-iii.cr2` (`Tests/Native/RawFixtures.h`) in a temp dir: after `createTake` and `loadProject`, exactly one of each develop node, the input wiring above, `which` = 0, the Write's readBack on and file `<image>.v001.develop.exr`, RenderOutput's input the Write, one Viewer, and every node at a distinct position; the existing PNG test `CreateTakeWithoutTemplateBuildsReadRenderOutputViewer` still passes.
  - size: L

- [ ] M861.P1.T4 — Take project settings: frames 1-1, prepared format
  - files: `Engine/Photo/PhotoTakes.cpp` (`buildDefaultGraph` / `createTake` ~359), `Engine/Project.h` (`setOrAddProjectFormat` ~421; knobs `frameRange` and `lockRange`, `Engine/Project.cpp` ~2116-2131), `Engine/Nodes/Metadata/EffectMetadata.h` (`getEffectOutputMetadata` ~42), `Tests/PhotoTakes_Test.cpp`
  - approach: once the graph is built, set the project's `frameRange` to 1,1 and `lockRange` on (so a later Read does not widen it), and set the project format from `getEffectOutputMetadata(prepare effect, 1, ViewIdx(0)).getOutputFormat()` with its pixel aspect ratio for a raw image, or from the Read's metadata otherwise. Do it in `buildDefaultGraph` only (templates keep their own settings). A missing format (metadata failed) leaves the project format as it was and logs why.
  - verify: the raw take test reads the project's format equal to RawPrepare's output format (not the Read's full-sensor one) and frame range 1-1 locked; the PNG test reads 8x8 and 1-1; zero `FAILED` lines.
  - size: M

**Phase 861.1 gate:** `tools/ci/remote/build.sh release --tests` with `--repeat-test PhotoTakes:3` and `--repeat-test RawDevelop:3`, zero `FAILED` lines.

## Phase 861.2: The bake, renamed takes and isolation

- [ ] M861.P2.T1 — Keep the Write's Render button enabled under Read Back
  - files: `Engine/Nodes/IO/NativeWrite.cpp` (`refreshReadBackState` ~1572, the `button->setAllDimensionsEnabled(!on)` at ~1586), `Engine/Nodes/IO/docs/NativeWrite.md` (the Read back paragraph ~88-110), `Tests/Native/NativeWriteReadBack_Test.cpp` (`TheRenderButtonIsDisabledWhileReadBackIsOn` ~536)
  - approach: leave the Render button enabled whatever `readBack` is; keep Reload's state as it is. Update the doc sentence "The Render button is disabled and Reload enabled while it is on" to say rendering with read back on writes the file (read back is off for the render's own duration) and the output then shows it. Rename and invert the test (`TheRenderButtonStaysEnabledWhileReadBackIsOn`), and add a test that a render started from code with readBack on writes the file and the next `readBackFrame` finds it (extend `AFileWrittenWithReadBackOnHoldsTheOutputContentHash` if it already covers the write).
  - verify: `--repeat-test NativeWriteReadBack:3` zero `FAILED` lines.
  - size: M

- [ ] M861.P2.T2 — Re-point the bake Write on new take names
  - files: `Engine/Photo/PhotoTakes.cpp` (`createTake` ~359 after `buildTakeGraph` ~393, `versionUpTake` ~628, `saveAsTake` ~651, `writeTake`), `Tests/PhotoTakes_Test.cpp` (`OpenVersionUpAndSaveAsTake` ~369)
  - approach: call `repointBakeWrites(project, name)` before each save under a new name: in `createTake` (so a named take or a template gets its own bake file), and in `versionUpTake` and `saveAsTake` for the version being written. `saveTake` (same name) leaves it alone. The open project's knob change marks it modified like any edit; it is saved by the same call.
  - verify: a raw take created as `bw` has `<image>.bw.v001.develop.exr`; after Version Up the open project and the v002 file name `<image>.bw.v002.develop.exr`; Save As Take `warm` names `<image>.warm.v001.develop.exr`; zero `FAILED` lines.
  - size: M

- [ ] M861.P2.T3 — Paste Develop re-points each target's bake Write
  - files: `Engine/Photo/PhotoTakes.cpp` (`PhotoDevelopPaste::Implementation::load` ~838, `write` ~902, `step` ~982; the absolute-path rewrite `followsProjectFolder` ~760), `Tests/PhotoTakes_Test.cpp` (`PasteFixture` ~700-1120)
  - approach: when writing a target's version, after the source Reads are re-pointed and before the save, re-point the bake Writes to `bakeFileFor(version.take)` (they are excluded from the "every other file keeps naming the same file" rule, which the header comment of `PhotoDevelopPaste` must then say). Undo Paste deletes only take files, never bake files.
  - verify: a new `PasteFixture` test pastes a raw-style source take with a bake Write onto two targets; each written version's bake Write names its own `<target>.v00N.develop.exr`, the source's is unchanged, and `RelativeFilesKeepTheirFileInATargetElsewhere` still passes; zero `FAILED` lines.
  - size: M

- [ ] M861.P2.T4 — Export and thumbnails never bake; a bake is read back
  - files: `Tests/PhotoExport_Test.cpp`, `Tests/PhotoThumbnailRenderer_Test.cpp`, `Tests/PhotoTakes_Test.cpp`; read-only `Engine/Photo/PhotoExport.cpp` (`launch` ~1151), `Engine/Photo/PhotoThumbnailWorker.cpp` (~200-230), `Engine/Photo/RenderOutputAttach.h`
  - approach: tests only, unless one fails. (1) Export a raw take (and a take-less raw image through `buildTakeGraph`) with a small long-edge resize: the exported file exists and no `*.develop.exr` appears beside the image. (2) Render its thumbnail: no `*.develop.exr` appears. (3) In a `TakeFixture`, render the bake Write of a raw take from code (`startWritersRendering` on `developBake`, frame 1): the file exists with `natron:outputHash`; reloading the take, `NativeWrite::readBackFrame` finds it; setting `denoise.which` to 1 makes it pass the live develop; back to 0 finds it again. Use a cropped raw region or the smallest raw fixture if the full frame makes the test slow (> 20 s). If (1) or (2) writes the bake file, fix the cause in `attachOutputs` / the export job so only attached writers render, and record it in Decisions.
  - verify: the three tests pass; `--repeat-test PhotoExport:2`, `PhotoThumbnailRenderer:2`, `PhotoTakes:2` zero `FAILED` lines.
  - size: M

- [ ] M861.P2.T5 — GUI check of a new raw take
  - files: new `Tests/gui/photo_raw_take.py` (follow `Tests/gui/photo_take_menu.py` and `photo_library_paste_develop.py` for catalog setup and the Library panel menu, `Tests/gui/guitest.py`)
  - approach: import a temp folder holding a copy of the CR2 fixture, double-click its tile (creates and opens the main take, `PhotoLibraryPanel.cpp` ~2240), then check through Python: the node set and wiring of T3, `denoise.which` 0, `developBake` readBack on and file name, project frame range 1-1 and format equal to RawPrepare's output format; the Write's Render button is enabled; Copy Develop / Paste Develop onto a second raw copy writes a take whose bake file names that image. Count FAIL lines.
  - verify: `build.sh fast --gui Tests/gui/photo_raw_take.py` with zero `FAIL` lines in `results.txt`; the other `Tests/gui/photo_*.py` scripts stay green in the same gate.
  - size: M

**Phase 861.2 gate:** one remote gate `build.sh release --tests --gui "Tests/gui/photo_raw_take.py Tests/gui/photo_take_menu.py Tests/gui/photo_library_paste_develop.py Tests/gui/photo_library_export.py Tests/gui/photo_library_panel.py"`, zero `FAILED`/`FAIL` lines.

**Verification gate:** both phase gates green on one final remote gate (`build.sh release --tests --gui` over every `Tests/gui/photo_*.py`), zero `FAILED`/`FAIL` lines counted (not PASSED); PR CI into `feature/f45-photo-library` (debug and release) green. User acceptance is F45 - Photo Library's UAT round 2, not this gate.

## Decisions

- 2026-12-09 — Default raw take shape (user, 2026-12-08, `.plan/PLAN/DECISIONS/2026-12-08-f45-uat-round-1.md`): default RawDevelop chain, denoise behind Switches starting at "none" with profiled and neural branches, then a NativeWrite with Read Back baking to `<image>.<take>.v001.develop.exr`; manual bake only; Read Back passes the live develop until the file exists; export and thumbnails never trigger it; project frames 1-1 at RawPrepare's cropped format.
