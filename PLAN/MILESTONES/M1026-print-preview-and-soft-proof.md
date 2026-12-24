# M1026 - Print Preview And Soft Proof

The viewer shows a picture as it should look on a chosen paper, through the same recipe the export uses, and the export checks the recipe before it writes. It implements the accepted report (`DECISIONS/2026-12-23-photo-print-colour-management-report.md`) on M1028 - ICC Engine, M1029 - Monitor Profiles and M1032 - Recipe Driven Exports.

**The chain:** finished picture (display-encoded), file profile, paper profile, monitor. The file stops after the file profile. The proof starts after the display encoding, never on scene-linear values. Skipping the file profile is wrong by up to 4.6 dE00 on photo-like samples when the lab gets sRGB.

**Facts an implementer needs:**
- One OpenColorIO processor cannot return both the picture and a gamut mask. Bake the round-trip distance into a second cube and threshold it in Natron's own shader and CPU code. That is at most 0.3% wrong, and threshold and colour change without a new bake.
- Default threshold 5 dE76. One real lab profile misses its own printable colours by more than 5 in 1% of cases, so much lower is misleading.
- **Cache collision:** never let a proof cube go through OCIO's processor cache or `getTransformProcessor`. Use only the tail entry point of M1028 - ICC Engine, which is keyed on content.
- D65 display white becomes paper white through the profiles. Do not add an adaptation. An HDR picture must not feed the proof.
- `ViewerPush` in `Engine/ViewerGpuProcess.cpp` is 80 bytes, and 128 is the guaranteed limit. LUT textures must bind below `kInputBinding` (24).
- lavapipe crashes on early returns inside inlined helpers, and on push-constant loops with variable-index array fills. Keep the overlay code free of both.

**From M1028 - ICC Engine (code 09609b366c):**
- Every new proof cube adds a `ViewerGpuProcess` pipeline that is never evicted. M1029 - Monitor Profiles bounds the pipelines that carry a display tail; check that proof cubes fall under that bound.
- OCIO's ICC `FileTransform` maps XYZ D65 to device in the forward direction.
- `getDisplayProcessor` does not refuse an HDR view that has a tail, so the proof controls must decide what an HDR view does.
- `IccTransform::distance` and the distance cube take a black point compensation option. Without it, every black deeper than the ink reads as out of gamut, so choose the gamut warning's default with that in mind.

## Scope

**In:**
- Viewer Proof menu: on/off, source, Simulate Paper White, Simulate Ink Black, Gamut Warning with colour, threshold and target.
- Badge, tinted frame and paper-coloured surround.
- Comparing picture with proof, and two outputs each with its own recipe.
- A declared colourspace for a viewer process whose output is already display-encoded.
- Pre-export checks, and a test that proof and file agree.

**Out:**
- Printing, spooling and print dialogs (user, 2026-12-23).
- Shaping the picture for a paper automatically: at most a later experiment (user). A second Render Output with its own Grade does this by hand.
- Proofing in the 3D viewport, node previews and Library thumbnails.
- Output sharpening in the proof: M1033 - Output Sharpening And Final Size Preview.

**Edge cases:**
- **Shown node is not a Render Output (Follow Input):** no guess. The proof is off and the badge asks for a source.
- **Recipe without a proof profile, or its file is missing:** the proof turns off with a message. Export still works.
- **Simulate Paper White on:** Simulate Ink Black is on too. A profile that records no paper white says that paper simulation shows nothing.
- **While a cube bakes:** the previous picture stays, the badge says "updating", 33 points show first and 65 replace them. The UI thread never waits.
- **Display Encoded process with no declared colourspace, or a data or HDR view:** the proof is refused with the reason.
- **Wipe with different proofs per side:** each side has its own processor and frame key.
- **Viewer gain:** applies before the display transform as now, so the badge is marked when gain or gamma is not neutral.
- **Playback:** the proof is one more lookup; the gamut warning runs the display transform twice and may lower the frame rate.
- **Picker and pixel info:** unchanged, scene-linear values.

**Assumptions:**
- M1017 - Viewer Process Node has landed as planned: a `processOutput` knob, and `ViewerProcess::resolve` for exports. Neither says which encoding a Display Encoded process produces.
- The proof works with any view whose encoding is known, so it does not wait for the choice of display rendering.

## Phase 1026.1: Engine

- [ ] M1026.P1.T1 — Proof state and a processor per viewer side
  - files: Engine/ViewerInstance.{h,cpp} (`knobChangesDisplay` ~1044, knobs ~1169-1190, `setupMinimalUpdateViewerParams` ~3949-4034, the frame keys ~4285 and ~5704, `getDisplayProcessor` ~8199), Tests/ViewerDisplayTransform_Test.cpp
  - approach:
    - Viewer knobs, hidden from the panel like the other viewer controls: `proof` ("Proof"), `proofSource` ("Proof Source"), `proofSide` ("Proof Side": Both, A, B), `simulatePaperWhite`, `simulateInkBlack`, `gamutWarning`, `gamutWarningColour`, `gamutWarningThreshold` (5) and `gamutWarningTarget` ("Paper" or "File"). Labels are the readable script names.
    - `getDisplayProcessor` takes the side, and combines that side's proof cube with the monitor stage in one tail.
    - Ask `IccBakeService` for cubes and keep the last finished tail until the next arrives, then redraw float textures or re-run the 8-bit viewer process. Never re-render the graph.
    - The frame keys include the warning's threshold, colour and target for 8-bit frames.
  - verify: ctest ViewerDisplayTransform_Test: proof on both sides, one side and off gives the expected keys and pixels; toggling it re-renders no upstream node; a new recipe shows the old proof until its cube arrives; two papers with cubes of equal range never swap.
  - size: L

- [ ] M1026.P1.T2 — Resolve what is proofed
  - files: new Engine/ProofSource.{h,cpp}, Engine/CMakeLists.txt, Tests/ProofSource_Test.cpp
  - approach:
    - Sources: Follow Input (default: the side's input if it is a Render Output, looking through Dots and disabled nodes), a named Render Output, or a recipe from the store.
    - Return the recipe copy, its profiles and the paper/ink/intent settings, or a reason for the badge. The viewer's paper and ink switches start from the recipe's and override them for viewing only.
    - Follow node renames and deletions through the same path M1017 - Viewer Process Node uses.
  - verify: ctest ProofSource_Test: each source on graphs with zero, one and two Render Outputs; rename, delete, disabled node and missing profile give the documented result.
  - size: M

- [ ] M1026.P1.T3 — Gamut overlay in the Vulkan and CPU viewer paths
  - files: Engine/ProjectColorManagement.{h,cpp} (`DisplayProcessor` gains an optional distance processor), Engine/ViewerGpuProcess.{h,cpp}, Engine/OcioVulkanShader.{h,cpp} (a second shader beside the first: its own uniform binding, prefix and first texture), Engine/ViewerInstance.cpp (`scaleToTexture8bits_generic`), Tests/Native/ViewerGpuProcess_Test.cpp
  - approach:
    - The distance processor is the display/view transform followed by the distance cube, run on the graded value beside the normal one.
    - Where the distance passes the threshold, replace the shown colour with the warning colour after gamma. Colour and threshold are push constants.
    - Without a warning, the kernel source and its cost are unchanged.
  - verify: ctest ViewerGpuProcess_Test: CPU and Vulkan agree on which pixels are flagged except within 1 dE of the threshold; changing the threshold compiles no new pipeline; without the warning, pixels and kernel source match the previous ones.
  - size: L

- [ ] M1026.P1.T4 — Gamut overlay and per-side processors in the GL float path
  - files: Gui/ViewerGLPrivate.{h,cpp} (`buildShaderRGB`, `activateShaderRGB` ~1195, `composeViewerFragmentShader`), Gui/ViewerGL.cpp (the precompile key ~2095), Tests/gui/print_proof.py (new)
  - approach: Keep a small set of built shaders by processor key, so a wipe with two recipes switches between two and does not rebuild per draw. Add the second OCIO function under its own prefix and texture units, with threshold and colour as uniforms. The precompile key includes the tail and the side.
  - verify: Tests/gui/print_proof.py draws the same frame with 8-bit and float viewer textures and gets the same flagged area and colours within the existing tolerance; a two-recipe wipe builds each shader once.
  - size: L

- [ ] M1026.P1.T5 — Declare a viewer process's colourspace
  - files: Engine/ViewerInstance.{h,cpp}, Engine/ViewerProcess.{h,cpp}, Engine/Photo/PhotoExport.cpp and Engine/Nodes/IO/NativeWrite.{h,cpp} (an "Already Encoded" output transform with its colourspace), docs/design/viewer-process.md, Tests/ViewerProcess_Test.cpp
  - approach: Add `processColourspace` ("Process Colourspace") to the viewer and the project default, used when Process Output is Display Encoded: the encoding the process produces, for example a P3 display. Empty means unknown. `ViewerProcess::resolve` returns it. The proof, the monitor correction and the export's profile matching all take the picture's encoding from it. An export of an undeclared encoding keeps today's behaviour with a warning.
  - verify: ctest ViewerProcess_Test: a process producing P3 values with P3 declared gives the same proof and embedded profile as the equivalent OCIO view; undeclared refuses the proof with a reason.
  - size: M

## Phase 1026.2: Viewer controls

- [ ] M1026.P2.T1 — Proof menu
  - files: Gui/ViewerTab*.cpp and Gui/ViewerTabPrivate.h (toolbar beside the display and view menus), the shortcut table, Tests/gui/print_proof.py
  - approach:
    - One Proof toggle button with a shortcut and a drop-down: source list, side, paper and ink switches, Gamut Warning with its colour (the regular colour picker), threshold and target, and "Edit Recipes...".
    - Choosing a named output connects it to the shown input as one undoable step.
    - When the recipe has no paper, offer "Choose Your Paper's Profile...", which imports it into the store and into the user's copy of the recipe.
    - The toolbar must fit at 1920x1080 scale 1.
  - verify: Tests/gui/print_proof.py: Follow Input picks up the default Take's Render Output; the shortcut toggles the proof and the drawn pixel changes while the picked value does not; choosing a synthetic paper works from the menu; `m511_viewer_toolbar_fit.py` passes.
  - size: L

- [ ] M1026.P2.T2 — Badge, frame and paper surround
  - files: Gui/ViewerGL.cpp (the clear colour ~734 and `drawOverlay` ~827), Gui/ViewerGLPrivate.{h,cpp}, Tests/gui/print_proof.py
  - approach:
    - Draw a badge over the image such as `PROOF: <paper>, relative + BPC, paper + ink`, and a tinted frame, while a proof, the gamut warning or a profile fallback is active. Messages about a missing source or profile use the badge.
    - With Simulate Paper White, the area around the image takes the simulated paper colour through the monitor stage. It returns to the normal background with the switch.
    - The badge must not cover the info row, and must stay readable on light paper.
  - verify: Tests/gui/print_proof.py: the surround pixel equals the paper white computed with lcms2; the badge text matches each state; turning the proof off restores the original pixels exactly.
  - size: M

## Phase 1026.3: Export checks and agreement

- [ ] M1026.P3.T1 — Checks before an export writes
  - files: Engine/Output/OutputRecipe.{h,cpp} (a pure `checkExport`), Engine/Photo/PhotoExport.cpp, Gui/PhotoExportDialog.cpp, Tests/OutputRecipe_Test.cpp, Tests/PhotoExport_Test.cpp
  - approach:
    - Stop, with an offer of sRGB: the file profile is the proof profile and the recipe does not allow it. A lab that ignores the profile is off by 4 to 10 dE00 on average.
    - Warn: embedding off for anything but sRGB; upscaling or less than the requested ppi, with the real ppi; the picture's shape differs from the print's, with the trim or border.
    - Note: a print recipe without a proof profile; an 8-bit file in a paper profile, suggesting 16-bit.
    - Show them in the dialog's summary, and keep them on the item in the export queue.
  - verify: ctest: one case per rule, plus a clean recipe with none; the blocked output does not stop the others.
  - size: M

- [ ] M1026.P3.T2 — Prove the proof matches the file
  - files: new Tests/ProofMatchesFile_Test.cpp, Tests/CMakeLists.txt
  - approach: Render a small synthetic picture through a graph with a Render Output. Take the viewer's proof on the CPU path without a monitor profile. Export the file, read it back, and take its values through the synthetic paper profile with lcms2 directly. Compare in Lab. Cover sRGB and P3 pictures, sRGB and Adobe RGB files, relative and perceptual, an OCIO view and a viewer process.
  - verify: ctest ProofMatchesFile_Test: every case within 1.5 dE00 max and 0.5 mean at 65 points; the same test fails when the file profile step is removed from the proof (kept as a negative case).
  - size: M

- [ ] M1026.P3.T3 — Docs
  - files: new docs/user/content/print-proofing.md; docs/design/icc-engine.md; docs/cache-invalidation/viewer-and-timeline.md
  - approach: Walk through one lab order from picture to file. Say what the proof guarantees (the same picture, file profile and size as the file) and what it cannot (the lab's intent, its machine, your lighting). Cover the paper, ink and gamut switches, and comparing two papers. Name no other application and no lab.
  - verify: the page matches the labels; the doc checkers pass.
  - size: M

**Verification gate:** full ctest green, including ViewerDisplayTransform_Test, ViewerGpuProcess_Test, ProofSource_Test, ProofMatchesFile_Test and PhotoExport_Test; remote GUI gate with `--gui "Tests/gui/print_proof.py Tests/gui/monitor_profile.py Tests/gui/viewer_process.py Tests/gui/photo_library_export.py Tests/gui/m511_viewer_toolbar_fit.py"`; the script asserts no UI stall over 100 ms while cubes bake. Screenshots and UAT are collected at F64 - Display Rendering And Print. That UAT needs the user's own lab profile; a print beside its proof is the best check, and none has been made yet.

## Decisions

- 2026-12-23 — Member of F64 - Display Rendering And Print; all ODT work waits for M1017 - Viewer Process Node and a re-evaluation (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
- 2026-12-23 — Elaborated from the accepted report (user; `DECISIONS/2026-12-23-photo-print-colour-management-report.md`). It no longer waits for the display-rendering re-evaluation, because the proof is appended after any view or process whose encoding is known. It still waits for M1017 - Viewer Process Node.
- 2026-12-23 — File conversion and large JPEG profiles moved to M1032 - Recipe Driven Exports. The export checks and the proof-to-file test stay here (planner).
- 2026-12-23 — The gamut warning runs a second processor with the distance cube, not a split of the display transform into two shader stages: simpler, no cost while it is off, and OCIO keeps ownership of each whole chain (planner).
