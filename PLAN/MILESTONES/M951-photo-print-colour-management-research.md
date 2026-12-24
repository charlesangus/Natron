# M951 - Photo Print Colour Management Research

A research spike that runs after F45 - Photo Library lands. It is not an F45 member (user, 2026-12-18; `DECISIONS/2026-12-18-f45-uat-round-2.md`). The user asked for an investigation of photo-style display configs, print previews and soft proofing for photo printing workflows. ACES is screen-focused and not an ideal fit, but the result should stay OCIO-based if possible.

The deliverable is a report with a recommended design for the display config, the print preview and soft proof in the viewer, and export. The report is put to the user before any implementation milestone is planned. This milestone writes no product code.

## Scope

**In:**
- **A survey** of how other photo software handles colour management for display and print, from public documentation, manuals, release notes and (for GPL projects) source:
  - GIMP (GPL, its source may be read), darktable (GPL, source may be read), RawTherapee, digiKam, Affinity Photo, Lightroom, Capture One, Photoshop, and any other that is well documented (for example Krita or ART).
  - For each: display profile handling (system profile, monitor profile per screen), working space, soft proofing (profile choice, simulate paper and ink, black point compensation), rendering intents (perceptual, relative colorimetric, saturation, absolute) and where each applies, gamut warnings (display, colour, threshold), print sharpening (output sharpening for screen, matte or glossy paper), soft proof in export, and the printer or lab ICC workflow (export in a printer profile or convert to a lab's sRGB).
- **An OCIO 2.x expressiveness check**, using the OCIO version this fork builds:
  - A display/view transform that applies an ICC display profile through `FileTransform` on a `.icc` file, with its limits (matrix/TRC and LUT profiles, inverse direction, intent selection, black point compensation, which profile versions load).
  - The OCIO ICC builtins and the other builtin transforms.
  - Photo-oriented configs that exist publicly, and how they differ from ACES for a still-photo workflow (display-referred output, a camera-to-working-space step, no tone-mapping to a reference rendering).
  - Whether a soft proof (image to printer space, then back to the display, optionally with paper white and ink black simulation) and a gamut warning can be built as a view transform plus looks, or need a processor outside OCIO.
  - Whether a per-screen or per-printer profile can be added at run time as a display or view, or needs a config reload.
  - How a scene-to-display picture formation (OpenDRT and the other F64 - Display Rendering And Print DRTs) composes with the soft proof: DRT, then printer or lab profile, then the display, whether through the M1017 - Viewer Process Node path or OCIO views.
- **A report** with a recommended design for display config, print preview and soft proof in the viewer and export, an explicit list of what OCIO cannot express and how to cover it, a rough cost per part, and the open decisions for the user.

**Out:**
- Implementing the print preview: that is M1026 - Print Preview And Soft Proof, elaborated from this report.
- Any implementation, Preferences UI or viewer change: none. A later milestone is planned only after the user has read the report.
- Printer drivers, spooling and print dialogs: out. Only colour management and its preview.
- Profiling hardware (colorimeter and spectrophotometer support): out.
- The F45 exports' display/view transform (user decision of 2026-12-18, fixed on the F45 branch): unchanged, and the report builds on it.

**Edge cases:**
- **No public documentation for a feature in a closed-source product:** the report says so and does not guess.
- **Profiles that OCIO cannot load:** the report lists them and the fallback.
- **Licences:** GPL source may be read for the survey. The report records which sources were read; code from other applications is not copied.

**Assumptions:**
- The fork's OCIO library (find it through the root `CMakeLists.txt` and `Engine/OcioVulkanShader.cpp`) is a 2.x release with FileTransform and the builtin transforms.
- Test ICC profiles can be found among freely redistributable sets (for example the sRGB and Display P3 profiles that ship with open-source colour projects) for the OCIO experiments. No new camera raws or large fixtures are added (LFS quota).

## Phase 951.1: Survey

- [x] M951.P1.T1 — Survey of colour management in photo software
  - files: new .local/tmp/m951/survey.md (working notes, not committed)
  - approach:
    - For each application in Scope, record from public documentation (and source for GIMP, darktable, RawTherapee and digiKam) the points listed: display profile, working space, soft proof, rendering intents, black point compensation, gamut warning, print sharpening, export/lab workflow.
    - Cite the page or source file for each claim in the notes.
    - End with a comparison table and the three or four patterns the applications share.
  - verify: every listed application has every listed point filled in or marked "not documented", each with a source.
  - size: L

## Phase 951.2: OCIO check

- [x] M951.P2.T1 — What OCIO 2.x can express
  - files: new .local/tmp/m951/ocio-check/ (scratch configs and a script; the script is run with ocioconvert or the OCIO Python bindings in the dev container), notes in .local/tmp/m951/ocio.md
  - approach:
    - Build small configs and test each: a display with `FileTransform` on a matrix/TRC `.icc`, one on a LUT-based `.icc`, the inverse direction, an ICC builtin, and a chain image-space to printer-profile to display-profile for a soft proof.
    - Check intent and black point compensation control, paper-white and ink-black simulation, and a gamut warning as a look or a custom processor. Record what loads, what fails, and the exact error text.
    - Look at the public photo-oriented configs and say how a still-photo config differs from ACES.
    - Check how the viewer would add a per-screen display at run time (`Engine/ViewerInstance.cpp`'s display processor and and the OCIO config handling in `Engine/Settings.cpp`; name the real files in the notes).
  - verify: every question in the Scope check list has a recorded answer with the config or command that shows it.
  - size: L

## Phase 951.3: Report

- [x] M951.P3.T1 — Write the report and put it to the user
  - files: new .plan/PLAN/DECISIONS/<date>-photo-print-colour-management-report.md
  - approach:
    - Summarise the survey and the OCIO check. Recommend a design for: the display config, the print preview and soft proof in the viewer, and the export path (including print sharpening and lab output).
    - List what OCIO covers, what it does not, and the options for the gaps with trade-offs (pros, cons, cost) so the user can choose without asking for more.
    - List open decisions and a proposed split into implementation milestones, marked as a proposal only.
    - Send it to the user and record their reply under `## Decisions`. Do not plan implementation milestones before that reply.
  - verify: the report has a recommendation, trade-offs for each open choice, sources, and is sent to the user.
  - size: M

**Verification gate:**
- The report is read and answered by the user. The milestone is done when their decision is recorded, not before.
- No product files change in this milestone.

## Decisions

- 2026-12-18 — Research later, not blocking F45: investigate photo-style display configs, print previews and soft proofing for photo printing workflows; ACES is screen-focused and not ideal; stay OCIO-based if possible (user; `DECISIONS/2026-12-18-f45-uat-round-2.md`).
- 2026-12-18 — Not an F45 member; runs after F45 - Photo Library lands, and its report goes to the user before any implementation milestone is planned (user).
- 2026-12-23 — Member of F64 - Display Rendering And Print (user chose membership over a plain dependency). It has no code and no member PR: it is `done` when the user's reply to the report is recorded, and nothing merges into the Feature branch for it. Its survey also covers OpenDRT's place in the print chain (user; `DECISIONS/2026-12-23-open-display-transform-integration.md`).
- 2026-12-23 — **Started before F45 lands (user):** the user asked this PM to pick the milestone up while F45 - Photo Library is still at its UAT, and to be consulted during the research so they can steer it. No code is involved, so nothing depends on F45's branch.
- 2026-12-23 — **Survey and OCIO check done (PM):** notes on the networked host in `.local/tmp/m951/` (`survey-open.md`, `survey-commercial.md`, `ocio.md`). OCIO 2.5.2 loads only matrix/TRC ICC profiles, with no intent or black point control, so printer profiles need lcms2 baking a cube that OCIO applies. Labs sampled supply ICCs for proofing only, so proof and file profiles must be separate settings. The report (P3.T1) waits for the user's steering answers.
- 2026-12-23 — **Steering answers (user):**
  - Export and proofing for labs is the priority: a standardised workflow out of the box, with flexibility for power users.
  - No actual printing: preview and colour-managed export only.
  - Finish for the screen, then convert to the output profile. Shaping the picture for the paper is at most a later experiment.
  - X11 only for now. The user's monitor is calibrated, 8-bit; whether it has an ICC profile is unknown.
  - Per-output edits are separate output nodes inside one Take, not separate Takes.
  - Named recipes are good if the user can edit them and keep their own store of them.
  - No app's soft proofing to copy or avoid.
- 2026-12-23 — **Report accepted (user):** every recommendation in `DECISIONS/2026-12-23-photo-print-colour-management-report.md` section 5.
  - Library exports use the Take's own saved view, with the active viewer as an option.
  - An output's recipe beats the export preset, with an explicit override.
  - sRGB is the standard finishing width; P3 with Adobe RGB files is the wide option.
  - lcms2 becomes a direct Engine dependency.
  - Output sharpening ships after the first version, tuned on test prints from the user.
  - The implementation milestones are drafted with /cat-plan inside F64 - Display Rendering And Print, and this PM then picks up the first one.
