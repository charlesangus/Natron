# M951 - Photo Print Colour Management Research: report

**Accepted by the user on 2026-12-23: every recommendation in section 5 is a decision.**

Date: 2026-12-23. Code read at origin/main 15c739c11a and origin/feature/f45-photo-library 2802262df9 (F45 - Photo Library, not merged). Measurements are in `ocio.md`, the application surveys in `survey-open.md` and `survey-commercial.md`. Statements marked *(inference)* are judgement, not something tested or read. For a ten-minute read, take the recommendation, section 1 and section 5; the rest is reference. dE00 is a colour difference; about 1 is just visible side by side.

## Recommendation

Put an **output recipe** on each Render Output node. The recipe says what file the lab gets and which paper to preview. The viewer proofs through that recipe, and export writes through it.

- **Two profiles, not one.** The five labs surveyed offer their ICC for proofing only and expect ordinary RGB files, usually sRGB or Adobe RGB (two of the five were read only as search excerpts). So a recipe has a *file profile* and a separate *proof profile*.
- **One chain for proof and file.** Finished picture, file profile, then either the file, or paper profile and monitor.
- **OCIO keeps the picture; lcms2 handles ICC.** OCIO cannot read printer profiles. lcms2 builds a lookup cube that OCIO applies in the viewer, and converts exports directly.

This held up on five real lab profiles from WHCC, WhiteWall and FinerWorks. The viewer cube stays within 0.98 dE00 of the exact calculation with black point compensation, and 99% of samples are within 0.15.

## 1. The design

### A lab order, start to finish

1. You finish the picture in the viewer, as now.
2. On the Take's Render Output node you pick the recipe **Lab Print (sRGB)** and enter the print size, say 12 x 18 in.
3. The first time you use a paper, you choose the ICC you downloaded from the lab. Natron copies it into your profile store.
4. You press **Proof** in the viewer. The picture shows as it should look on that paper, with a badge such as `PROOF: WHCC Lustre, relative + BPC, paper + ink`.
5. You turn on **Gamut Warning** to see what the paper cannot hold, and wipe against the unproofed picture.
6. If the matte version needs more contrast, you branch the graph: a Grade, then a second Render Output with its own recipe.
7. You export. Each output is written with its own recipe, embedded profile and size. The summary lists files and warnings.

### Recipe fields

| Field | Level | Lab Print (sRGB) default |
|---|---|---|
| Name, notes | Standard | |
| Size: print width x height and ppi, or pixels | Standard | Print size, 300 ppi |
| File profile | Standard | sRGB, embedded |
| Proof profile (paper) | Standard | Empty: "Choose your paper's profile" |
| Format, quality | Standard | JPEG, 95 |
| Output sharpening: medium, strength | Standard | Off at first (see below) |
| Bit depth | Advanced | 8 |
| Proof intent, black point compensation (BPC) | Advanced | Relative, on |
| File conversion intent, BPC | Advanced | Relative, on |
| Simulate Paper White, Simulate Ink Black | Advanced | Both on |
| Embed profile | Advanced | On |
| Proof profile may be used as file profile | Advanced | Off |
| Picture: display and view | Advanced | The Take's own |

Paper, ink and proof intent affect only the preview. The lab chooses the intent it prints with, so the UI should call ours an assumption. Relative against perceptual differs by 0.9 to 2.3 dE00 on average and up to 9 on these papers. BPC did nothing in perceptual on all five profiles, so the switch should be disabled there.

### What ships

| Recipe | File |
|---|---|
| Web | sRGB JPEG, long edge 2048, quality 90. Today's "Web JPEG 2048" |
| Lab Print (sRGB) | As in the table above |
| Lab Print (Adobe RGB) | Same, Adobe RGB; only useful when the picture is wider than sRGB |
| Fine Art Printer (Paper Profile) | 16-bit TIFF converted to the paper ICC, for a printer that asks for it |
| Full Size Master | 16-bit TIFF in the picture's own space, no resize. Today's "Full TIFF 16-bit" |

Natron ships no lab ICCs: I found no redistribution terms, and labs revise them. The sRGB and Adobe RGB-compatible profiles used in testing are CC0 and can ship.

### Your own recipe store

- **Where:** one JSON file per recipe in your Natron config folder, with your ICC files in a `Profiles` folder beside it. You can add shared folders, for example on a studio drive.
- **Shipped recipes are read-only.** Editing one makes your own copy, "Lab Print (sRGB) copy", and the original stays. Today a preset saved under a built-in's name hides the built-in.
- **Duplicate and share:** Duplicate, Export and Import. An exported recipe can include its ICC, with a reminder that the lab owns it.
- **Versions:** each recipe has an ID, a revision number and the ICC's content hash. The Render Output keeps a copy of the recipe as used, so an old Take still exports the same way. If the stored recipe has changed since, the node says so and offers Update or Keep.
- **Missing proof ICC:** the proof turns off with a clear message. Export still works, because the proof profile never touches the file.
- **Missing file ICC:** export of that output stops with an error. There is no silent fallback to sRGB.
- **Changed ICC under the same name:** detected by hash; you choose which to use.

### How this changes export presets

Today's `PhotoExportPreset` mixes what the file is (type, size, colourspace, depth, quality) with where it goes (purposes, folder, name, conflicts). All presets sit in one `PhotoExportPresets.json`. I recommend a split: the recipe takes the first group, and the export preset keeps the second plus an optional "use this recipe for everything".

That reverses today's precedence. Now a preset value beats the Render Output's own setting, so one run gives every output the same type and size. With recipes, each output's own recipe should win unless you override it for that export. Following the fork's clean-break rule, old presets are not converted.

### Several outputs in one Take

This already half works. A Take can hold any number of Render Output nodes, each fed by its own branch. Export finds them all, filters by `purpose`, and gives matching names distinct suffixes. An export with no purposes listed writes every output except `thumbnail`. What is missing is per-output colour settings and any link to the viewer.

**Which output is proofed.** The viewer gets a Proof menu:

- **Follow Input** (default): if the shown input is a Render Output, use its recipe. A new Take's graph already ends in Render Output, then Viewer, so this works immediately.
- **A named output:** shows that node's image with its recipe.
- **A recipe:** tries any recipe on the current image without changing a node.

If the shown node is not a Render Output, the viewer does not guess; the badge asks you to choose. Connecting two outputs to viewer inputs 1 and 2 lets you switch between them with the keys you use now.

**Which outputs are exported.** Keep `purpose` as the group filter and add a checklist of output names in the export dialog. A preset can then mean "all `print` outputs", each with its own size and paper.

### Viewer

- **Proof** is a toggle with a shortcut. It never changes a file, and the scene-linear pixel values shown by the picker stay the same.
- **Simulate Paper White** and **Simulate Ink Black** are separate switches. With paper on, the area around the image is drawn in the simulated paper colour; against a brighter surround the paper just looks dull *(inference)*. Paper needs ink on.
- **Gamut Warning** has a colour and a threshold, default 5 dE76. Much lower is misleading: one real profile misses its own printable colours by more than 5 in 1% of cases. A second choice flags colours lost to the *file* profile.
- **Compare:** the wipe gives picture against proof, or two outputs each with its own recipe. The second needs a separate display conversion per side.
- **Indicator:** a badge over the image and a tinted frame whenever proof, gamut warning or a profile fallback is active.

### Export

**What Natron can guarantee:** the proof is calculated from the same picture, file profile, size and sharpening as the file. This matters in practice. Proofing a P3 picture directly to paper while sending an sRGB file was wrong by up to 4.6 dE00 on photo-like samples and 6.6 on uniform ones.

**What it cannot:** the lab's intent, its machine on the day, and your lighting.

**Checks before writing:**

| Situation | Response |
|---|---|
| File profile is the proof profile, and the recipe does not allow it | Stop, explain, offer sRGB. If the lab ignores the profile, error is 4 to 10 dE00 on average, up to 29 |
| Embedding off for anything but sRGB | Warn. Adobe RGB read as sRGB is off by 2.4 to 2.7 on average |
| Upscaling, or below the requested ppi | Warn, with the real ppi |
| Crop shape differs from the print shape | Warn, with the trim or border |
| Lab recipe with no proof profile | Note, not a block |
| 8-bit file in a paper profile | Suggest 16-bit |

8 bits is enough for sRGB and Adobe RGB lab files (mean rounding error 0.20 to 0.26). Export also needs a rule for *which picture* it uses; see decision 1.

### Output sharpening

It runs last, after resizing to the final pixels and before the file profile. Controls are Medium (Screen, Glossy, Matte), Strength (Off, Low, Standard, High) and, for advanced users, Viewing Distance.

No application publishes a formula. Capture One's documented idea is the clearest: viewing distance sets the radius. A reasonable start is a radius near what the eye resolves, roughly 1.7 pixels at 300 ppi from 50 cm *(inference)*. The existing Sharpen node provides the filter, but it must run on the finished picture, not on scene-linear pixels.

**Final Size** view shows the real resized, sharpened output at 100%, or at physical print size if the monitor's ppi is known. A screen can show halos and overall crispness, but not how ink spread will soften them, so strengths need test prints.

### Your monitor

Two settings need separating. *Picture* is the OCIO display and view: the look you finish. *Monitor* is the correction for your screen. Natron has no monitor correction today; you choose the OCIO display that matches your screen, and nothing reads a profile.

Monitor setting: **Automatic**, **Choose File** or **None**.

- **Automatic (X11):** read the `_ICC_PROFILE` property for the viewer's screen, watch for changes, and use colord to match several monitors.
- **Calibrated with no ICC:** this is workable. If the monitor was calibrated in its own hardware to sRGB or P3, choose None and that display; the proof is as good as the calibration. If only a tone curve was loaded, greys will be right but saturated colours uncertain, and Natron should say so.
- **No profile found:** show "No monitor profile, assuming sRGB" in the viewer's info, never stay silent.

To check yours, run `xprop -root _ICC_PROFILE | head -c 200`. A list of numbers means a profile is set; "not found" means none.

For stills, the shipped config needs a sensible photo view in sRGB and P3. That belongs to M1024 - Picture Formation OCIO Config. The proof works with any view whose encoding is known. A viewer process set to Display Encoded (M1017 - Viewer Process Node) must therefore declare its colour space, which the current plan does not include.

## 2. What OCIO covers, and the gaps

OCIO 2.5.2 handles the picture, matrix-type monitor profiles, and applying our cubes on CPU and GPU. The gaps:

| Gap | Options | For | Against | Cost | Recommend |
|---|---|---|---|---|---|
| Printer ICCs, intent, BPC, paper and ink | **lcms2 builds a cube, OCIO applies it** | Accurate; fits the present viewer; about 0.3 s for 65 points on a slow machine, a 33-point version much sooner | New direct dependency | M | **Yes** |
| | lcms2 on every pixel | Exact | 1.1 s per megapixel on the same machine; no GPU | M | Export only |
| | User prepares cube files elsewhere | No new code | Not a standard workflow | S | No |
| Gamut warning | **Second cube holding the distance; viewer draws the overlay** | Under 0.1% wrong; threshold is live | Shader and CPU work | M | **Yes** |
| | Warning colour baked into the proof | No shader work | Ragged edges; rebuilt on every change | S | No |
| | lcms2's own check | Built in | Up to 2.3% wrong on these profiles; fixed threshold | S | No |
| Adding the proof to the config | **Append it in code after the view** | User's config untouched | Cache care needed (section 3) | S | **Yes** |
| | Edited copy of the config | Appears as a normal view | View-list, saving and environment problems | M | No |
| LUT-type monitor profiles | **Bake with lcms2** | Same machinery | One bake per monitor | S | **Yes** |
| Finding the monitor profile | **X11 property, colord, manual file** | Works per monitor | Needs a real desktop to test | M | **Yes** |
| | Qt's screen colour space | No X11 code | Private; cuts profiles at 32 KB; one for all screens | S | No |
| Converting and embedding on export | **lcms2, then the existing writer** | Exact, 16-bit | JPEG writer bug (section 3) | M | **Yes** |

## 3. Risks and defects

1. **OCIO can return the wrong cube.** It caches by a text description that, for an in-memory cube, holds only its size and value range. **Current code cannot hit this.** Nothing in Engine or Gui, on main or the F45 branch, creates an in-memory cube; every transform used is a named space, view, look, CDL, builtin or file. A proof cube could trigger it as soon as we add one, in both `getDisplayProcessor` and `getTransformProcessor`. Use a private config copy with that cache off, and put a content hash in our own keys.
2. **A profile can load silently as the wrong kind.** One with both table and matrix data loads as its matrix, with errors up to 38 dE00. All five lab profiles were refused cleanly instead. OCIOFileTransform hands ICC files to OCIO, so it can probably hit this today *(inference)*. Inspect profiles before OCIO sees them.
3. **OpenImageIO corrupts large profiles in JPEG.** Profiles over about 64 KB get a damaged final segment, in 3.1.20 and 3.2.3. Small sRGB and Adobe RGB profiles, TIFF and PNG are fine. It only affects JPEGs in a paper profile. Fix it upstream or patch it, and refuse the combination until then.
4. **Exports embed no ICC today.** The writer sets only a colourspace tag, which OpenImageIO does not turn into a profile. An Adobe RGB JPEG from the F45 export would probably be read as sRGB by a lab *(inference: tested in OpenImageIO, not in Natron)*. sRGB output is safe, since labs assume sRGB. This is worth fixing before the rest.
5. **Stale results.** Replacing an ICC file at the same path leaves old results cached, and Natron's display cache survives a file reload. Key on content.
6. **Viewers may disagree.** The 2D viewer, its GPU path, the 3D viewport and the node previews obtain display conversion separately. Monitor correction must reach the first three together.
7. **Converting twice.** On a Wayland desktop the compositor may also correct. X11 only is in scope; offer None there.

## 4. Cost and proposed milestones

**Proposal only.** Sizes are rough: S is one small task, M a few, L a full milestone *(inference)*.

| Milestone | Contents | Size | Needs |
|---|---|---|---|
| New: Embed Profiles In Photo Exports | Embed sRGB and Adobe RGB, write ppi, avoid conflicting PNG tags | S | F45 - Photo Library |
| New: ICC Engine And Monitor Profiles | lcms2, profile inspection, cube building, safe caching, X11 and manual monitor profile | L | |
| New: Output Recipes | Recipe files, editor, profile store, Render Output field, preset split | L | F45 - Photo Library |
| M1026 - Print Preview And Soft Proof, viewer part | Proof menu, paper and ink, gamut warning, badge, surround, compare | L | The two above, M1017 - Viewer Process Node |
| M1026 - Print Preview And Soft Proof, export part | lcms2 conversion, checks, large JPEG profiles, proof-to-file tests | M | Output Recipes, M1027 - Exports Apply Viewer Process |
| New: Output Sharpening And Final Size Preview | Sharpening step, Final Size view, test-print tuning | M | M1026 - Print Preview And Soft Proof |

M1026 - Print Preview And Soft Proof now covers both viewer and export. I would keep it as one milestone if the engine and recipe work are split out; otherwise it is too large. The smallest useful lab workflow is everything except sharpening.

## 5. Decisions for you

**1. Which picture does a library export use?** F45 exports apply the display and view of whichever viewer is active at export time.
- *Active viewer (today):* simple, and one change restyles a whole batch. But the same Take can export differently tomorrow, so the proof promises nothing.
- *The Take's own saved viewer settings:* what you proofed is what you get. Changing a batch's look then needs an explicit override.
- **Recommend:** the Take's own, with "use the active viewer" as an export option. It still honours your decision that exports match the viewer.

**2. Does the output's recipe beat the export preset?**
- *Preset wins (today):* one place to force a batch to one format. Per-output sizes and papers cannot work.
- *Recipe wins:* one export can write web, lustre and matte files together. Forcing one format takes an extra choice.
- **Recommend:** recipe wins, with an explicit override.

**3. How wide a picture do you finish in, for prints?**
- *sRGB:* the print, web file and most screens match, and every lab takes it. It cannot reach 20 to 46% of the colours these papers can make.
- *P3:* misses only 9 to 23%. It needs a P3 monitor to judge and an Adobe RGB file to keep most of the benefit. Sent as sRGB, about 5% of photo-like pixels shift visibly.
- **Recommend:** sRGB as the standard recipe, P3 with Adobe RGB as the wide-gamut one. Revisit when the display rendering is re-evaluated after M1017 - Viewer Process Node.

**4. Add lcms2 as a direct Engine dependency?**
- *Yes:* the library behind soft proofing in the open-source photo applications surveyed, MIT licensed, already in our build image. One more library to keep current.
- *No:* no printer profiles, intents or BPC without writing our own ICC engine.
- **Recommend:** yes.

**5. When does output sharpening ship?**
- *With the first version:* complete recipes, but strengths would be guesses.
- *Afterwards, tuned on test prints:* honest defaults. Until then you use a Sharpen node, or let the lab sharpen.
- **Recommend:** afterwards, using a few test prints from you on one glossy and one matte paper.

I also need one fact: the result of the `xprop` command above.

## 6. Sources and what is untested

**Sources**
- Plan: M951 - Photo Print Colour Management Research (steering answers), M683 - Render Output Node, M684 - Versioned Photo Takes, M689 - Photo Batch Export Presets, M1017 - Viewer Process Node, M1024 - Picture Formation OCIO Config, M1026 - Print Preview And Soft Proof, M1027 - Exports Apply Viewer Process, and the decisions of 2026-12-18 and 2026-12-23.
- Code: `RenderOutput`, `RenderOutputAttach`, `PhotoExport`, `PhotoTakes`, `NativeWrite` (F45 branch); `ProjectColorManagement`, `ViewerInstance`, `ViewerGL` (main).
- Applications: manuals and source for Lightroom, Photoshop, Capture One, Affinity, Mirage, Canon PPL, Qimage, GIMP, darktable, RawTherapee, digiKam, Krita and ART. Links are in the two surveys; several vendor pages were read from archives, and Capture One's gaps rest on user posts.
- Labs: WHCC, WhiteWall, FinerWorks, plus search excerpts only for Bay Photo and Saal Digital. A small sample; fine-art printers may differ.
- Profiles tested: WHCC Deep Matte and Lustre, FinerWorks Kodak Professional, WhiteWall Fuji Crystal Archive Glossy and Hahnemuehle Photo Rag.

**Not tested**
- A real print beside its proof. This is the most important gap; one test order would close it.
- Your monitor, any real monitor profile, or colord on a live desktop.
- Real photographs: "photo-like" samples are synthetic.
- Anything inside Natron, including viewer speed with proof and gamut cubes on.
- Sharpening strengths and radius, and dither for 8-bit files and screens.
