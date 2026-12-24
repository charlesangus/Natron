# M1033 - Output Sharpening And Final Size Preview

Recipes gain output sharpening for screen, glossy or matte paper, and the viewer gains a Final Size view of the real resized, sharpened output. It ships after the first version of the print workflow, because honest strengths need test prints from the user (user, 2026-12-23). It builds on M1026 - Print Preview And Soft Proof.

**Facts an implementer needs:**
- Sharpening runs last: after resizing to the final pixels, on the finished display-encoded picture, before the file profile. It must not run on scene-linear pixels.
- Viewing distance sets the radius, near what the eye resolves (one arc minute): `radius = distance x tan(1/60 degree) x ppi`, about 1.7 pixels at 300 ppi from 50 cm. This is a starting point, not a measured result.
- A screen shows halos and overall crispness, but not how ink spread softens them.

## Scope

**In:**
- Recipe fields: Sharpening Medium (Screen, Glossy, Matte), Sharpening Strength (Off, Low, Standard, High) and, as an advanced field, Viewing Distance.
- The sharpening stage in exports.
- The Final Size view.
- A test chart and strengths tuned on the user's prints.

**Out:**
- Creative sharpening: the Sharpen node does that in the graph.
- A new node in the node menu, or sharpening in any other render.
- Simulating ink spread in the preview.
- Reading printer or paper data beyond the ICC.

**Edge cases:**
- **Full-size or scene-referred outputs:** no sharpening unless the recipe asks; EXR never.
- **Upscaled output:** sharpened at the final size, with the existing upscale warning.
- **Picture edges and crops:** the filter's border comes from repeating edge pixels, so no dark rim appears.
- **Values pushed outside 0-1:** clamped before the file profile, as in the proof.
- **Final Size of a picture larger than the viewer:** only the visible region, plus the filter's border, is rendered.
- **Monitor's ppi unknown or wrong:** Print Size is disabled with the reason, and the user can enter the ppi. 100% always works.

**Assumptions:**
- `QScreen::physicalDotsPerInch` is often wrong, so the user's entry overrides it.
- The Sharpen node's core (`Engine/Nodes/Filter/Sharpen.*`) can be called from another effect. Check first.

## Phase 1033.1: Sharpening

- [ ] M1033.P1.T1 — Output sharpening filter
  - files: new Engine/Output/OutputSharpen.{h,cpp}, a hidden effect for it under Engine/Nodes/Filter/, its Slang kernel if Sharpen's cannot be reused; new Tests/OutputSharpen_Test.cpp
  - approach: Unsharp masking of luminance on display-encoded values, from medium, strength, distance and ppi. Keep the medium and strength numbers in one table with provisional values, marked as provisional in the design note. Reuse Sharpen's CPU and GPU core. Off is an exact pass-through.
  - verify: ctest OutputSharpen_Test: the radius follows the formula; Off is bit-exact; flat areas and hue do not change; overshoot stays under the table's limit; CPU and GPU agree within the usual tolerance; a tiled render equals a whole one.
  - size: L

- [ ] M1033.P1.T2 — Recipe fields and export chain
  - files: Engine/Output/OutputRecipe.{h,cpp}, Gui/OutputRecipeDialog.cpp, Engine/Photo/RenderOutputAttach.{h,cpp}, Tests/OutputRecipe_Test.cpp, Tests/RenderOutput_Test.cpp
  - approach:
    - Add the three fields to the model, the editor and the JSON. All shipped recipes stay Off in this task.
    - With sharpening on, the attached chain becomes Reformat, display transform or viewer process, sharpening, then a Write set to "Already Encoded" with the picture's colourspace. Off keeps today's chain.
    - Build the chain in one function that the Final Size view can also call.
  - verify: ctest: an export with sharpening Off equals the previous one byte for byte in pixels; with it on, the file equals the filter applied to the unsharpened 16-bit export within rounding; the embedded profile is unchanged.
  - size: M

## Phase 1033.2: Final Size view

- [ ] M1033.P2.T1 — Show the real output in the viewer
  - files: Engine/ViewerInstance.{h,cpp}, Gui/ViewerTab*.cpp, Gui/ViewerGL.cpp, Engine/Settings.{h,cpp} (`monitorPixelsPerInch`, "Monitor Pixels Per Inch"), new Tests/gui/final_size_view.py
  - approach:
    - A Final Size choice in the Proof menu: Off, 100% (one output pixel per device pixel) or Print Size (physical size, from the monitor's ppi).
    - Build the export's chain in a private group and render it as the viewer's root, the way M1017 - Viewer Process Node renders a process. Then apply the proof and monitor stages as usual.
    - It is an explicit mode with its own badge text, since the picture shown is resized. Leaving it restores the previous zoom and pan.
    - It follows the proof source. Edits upstream re-render through the normal cache and abort paths.
  - verify: Tests/gui/final_size_view.py: at 100% the drawn pixels equal the exported file's within display rounding; Print Size scales a 10 cm feature correctly for a given ppi; leaving restores the view; dragging an upstream slider stays responsive.
  - size: L

## Phase 1033.3: Test prints and defaults

- [ ] M1033.P3.T1 — Test chart and prints
  - files: new tools/print/ script that builds the chart as a project from generated patterns; docs/user/content/output-recipes.md
  - approach: One 8 x 10 in sheet per paper with the same patches at each strength: fine texture, edges, hair-like lines, skin-like tones and smooth gradients, all generated or from the user's own photo. Export it through the normal recipe path. Ask the user to print one glossy and one matte sheet, and to say which patch looks right at which distance. Set the milestone's `response` flag while waiting.
  - verify: the chart exports at the exact size and ppi with each patch labelled; the user has the files and instructions.
  - size: M

- [ ] M1033.P3.T2 — Set the strengths and defaults
  - files: Engine/Output/OutputSharpen.cpp (the table), Engine/Output/OutputRecipe.cpp (shipped recipes), Tests/OutputSharpen_Test.cpp, docs/design/icc-engine.md, docs/user/content/output-recipes.md
  - approach: Set the table from the user's answers, and turn Standard on in the shipped print recipes if they agree. Raise the shipped recipes' revision, so nodes holding the old copy offer Update. Record the prints, papers and answers in this file's Decisions.
  - verify: ctest passes with the new table; the user confirms the chosen patch per paper.
  - size: M

**Verification gate:** full ctest green, including OutputSharpen_Test, OutputRecipe_Test and RenderOutput_Test; remote GUI gate with `--gui "Tests/gui/final_size_view.py Tests/gui/print_proof.py Tests/gui/output_recipes.py"`; the user's answers about the test prints are recorded. Screenshots and UAT are collected at F64 - Display Rendering And Print.

## Decisions

- 2026-12-23 — Ships after the first version, tuned on the user's test prints on one glossy and one matte paper (user; `DECISIONS/2026-12-23-photo-print-colour-management-report.md`).
