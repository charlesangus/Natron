# Rename dry run

Run on 2026-12-16 against `milestone/m384-plugin-forks-rename` at e9a881cd47, which tracks `main` at 6dfffbf604 (10,471 tracked files), with the plug-in fork review fixes to the allowlist applied. The copy was a detached `git worktree` checkout outside the repository with LFS smudging off, so the path renames ran as real `git mv`s. The rules and allowlist used are the ones committed next to this file.

## Timing

| Step | Time |
|------|------|
| `rename.py --root <copy>` (contents, then 233 `git mv`s) | 50 s |
| `rename.py --root <copy> --dry-run` (planning only) | 41 s |
| `rename.py --root <copy> --check` (whole tree, zip members included) | 13 s |

One `git mv` per path costs about 10 s in total, so the moves are not batched.

A second `--dry-run` on the renamed copy reported 0 content changes and 0 path renames, so the run is idempotent on the real tree.

## Per-rule counts

4,574 files had their content rewritten and 233 paths were renamed. Rules that matched nothing are left out.

```
content rules:
        1  copyright-macro
        8  desktop-id
       13  dev-image
        1  ext-nl-define
        2  ext-nl-glob
        1  ext-nl-literal
        1  ext-nps-define
        2  ext-nps-glob
        4  ext-nps-name
        1  ext-ntc-define
        9  ext-ntc-name
        1  ext-ntpz-define
        6  ext-ntpz-glob
      412  ext-ntpz-name
        5  github-org
     3466  licence-header
       18  mime-vnd
        1  organization-domain
        1  organization-domain-sub
        1  organization-domain-toplevel
        1  organization-name
       32  repo-main
       27  repo-openfx-forks
        1  repo-openfx-natron
      108  reverse-dns
       37  settings-dir-after-slash
        5  settings-org-literal
        6  website
     6269  word-lower
    18063  word-title
    21802  word-upper
path rules:
        2  path-desktop-id
        4  path-ext-ntpz
      188  path-word-lower
       41  path-word-title
```

`www.natron.fr` appears only in licence headers, which the `licence-header` rule rewrites. So its `hold` rule found nothing outside them.

## Path renames

Listed by directory, as `old -> new` for the names that change.

- `App/`: NatronApp_main.cpp -> NucleonApp_main.cpp, NatronInfo.plist.in -> NucleonInfo.plist.in
- `Engine/Nodes/Scene/LiveTextureOiio/`: natronimageio.cpp -> nucleonimageio.cpp
- `Engine/Nodes/Scene/shaders/`: natronProject3D.glslfx -> nucleonProject3D.glslfx, natronVolume.glslfx -> nucleonVolume.glslfx
- `Gui/Resources/Applications/`: fr.natron.Natron.desktop -> io.github.opennucleon.Nucleon.desktop
- `Gui/Resources/Icons/natron -> Gui/Resources/Icons/nucleon/`: add-points.svg, buildup.svg, checkerboard.svg, clear-anim-bw.svg, clear-anim-fw.svg, clipping.svg, clone-stamp.svg, cusp-point.svg, deep-add-layers.svg, deep-add.svg, deep-adjust-bbox.svg, deep-blur.svg, deep-clamp.svg, deep-color-lookup.svg, deep-color-matrix.svg, deep-compact.svg, deep-constant.svg, deep-copy-bbox.svg, deep-crop.svg, deep-depth-blur.svg, deep-expression.svg, deep-from-image.svg, deep-gamma.svg, deep-grade.svg, deep-group-channel.svg, deep-group-color.svg, deep-group-filter.svg, deep-group-matte.svg, deep-group-merge.svg, deep-group-transform.svg, deep-group-utility.svg, deep-hue-shift.svg, deep-id-matte.svg, deep-info.svg, deep-invert.svg, deep-keymix.svg, deep-merge.svg, deep-multiply.svg, deep-noise.svg, deep-normal-matte.svg, deep-position-matte.svg, deep-posterize.svg, deep-read.svg, deep-recolor.svg, deep-reformat.svg, deep-remove-layers.svg, deep-sample.svg, deep-saturation.svg, deep-shuffle.svg, deep-slice.svg, deep-thinner.svg, deep-to-image.svg, deep-transform.svg, deep-world-position.svg, deep-write.svg, deep.svg, draw-shaded.svg, draw-unshaded.svg, draw-wireframe.svg, ellipse-handles.svg, filter.svg, gamma.svg, handle-transform.svg, hulls.svg, in-point.svg, incr-next.svg, incr-prev.svg, interp-break.svg, interp-catmull.svg, interp-constant.svg, interp-cubic.svg, interp-free.svg, interp-horizontal.svg, interp-linear.svg, interp-smooth.svg, inverted.svg, key-next.svg, key-on-move.svg, key-prev.svg, layout-anchor.svg, lighting-auto.svg, lighting-headlight.svg, lighting-scene.svg, link-cursor.svg, link-mult-cursor.svg, look-through.svg, loop.svg, marker-break.svg, marker-c.svg, marker-constant.svg, marker-curve.svg, marker-h.svg, marker-linear.svg, marker-node-root.svg, marker-r.svg, marker-z.svg, normals.svg, open-close-curve.svg, out-point.svg, particle-attract.svg, particle-axis-force.svg, particle-collide.svg, particle-drag.svg, particle-emit-image.svg, particle-emit.svg, particle-force.svg, particle-group.svg, particle-interact.svg, particle-kill.svg, particle-noise.svg, particle-render.svg, particle-solver.svg, particle-speed-limit.svg, particle-wind.svg, particle-wrangle.svg, pick-edges.svg, pick-points.svg, pick-primitives.svg, play-reverse.svg, point-markers.svg, point-numbers.svg, point-positions.svg, point-uvs.svg, pressure.svg, primitive-normals.svg, primitive-numbers.svg, purpose-default.svg, purpose-guide.svg, purpose-proxy.svg, purpose-render.svg, purpose-several.svg, rectangle-handles.svg, remove-feather.svg, remove-points.svg, render-scale.svg, renderer.svg, rfv.svg, roi.svg, select-curves.svg, select-feather.svg, select-points.svg, show-grid.svg, smooth-s.svg, snap.svg, tint-backfaces.svg, track-all-keys.svg, track-current-key.svg, track-range.svg, transform-combined.svg, transform-space.svg, usd.svg, vdb.svg, vertex-markers.svg, vertex-numbers.svg, view-orthographic.svg, view-perspective.svg
- `Gui/Resources/Images/Other/`: natron_picto_tools.svg -> nucleon_picto_tools.svg, natron_picto_viewer.svg -> nucleon_picto_viewer.svg
- `Gui/Resources/Images/`: natronIcon-README.txt -> nucleonIcon-README.txt, natronIcon.icns -> nucleonIcon.icns, natronIcon.pdf -> nucleonIcon.pdf, natronIcon.svg -> nucleonIcon.svg, natronIcon256_linux.png -> nucleonIcon256_linux.png, natronProjectIcon_linux.png -> nucleonProjectIcon_linux.png
- `Gui/Resources/Metainfo/`: fr.natron.Natron.appdata.xml -> io.github.opennucleon.Nucleon.appdata.xml
- `Gui/Resources/Mime/`: x-natron.xml -> x-nucleon.xml
- `Gui/Resources/TabTabTab/`: tabtabtab_natron.py -> tabtabtab_nucleon.py
- `Gui/`: typesystem_natronGui.xml -> typesystem_nucleonGui.xml
- `Renderer/`: NatronRenderer_main.cpp -> NucleonRenderer_main.cpp
- `Tests/OfxTestPlugins/natronTest -> Tests/OfxTestPlugins/nucleonTest/`: CMakeLists.txt, NatronTestPluginIDs.h -> NucleonTestPluginIDs.h, PluginList.cpp, PluginList.h, RoutingTestPlugins.cpp, TraitTestPlugins.cpp
- `Tests/OfxTestPlugins/natronTestMetadata -> Tests/OfxTestPlugins/nucleonTestMetadata/`: CMakeLists.txt, MetadataBridgeTestPlugins.cpp, NatronTestMetadataPluginIDs.h -> NucleonTestMetadataPluginIDs.h
- `Tests/Scene/`: NatronUtilityAovs_Test.cpp -> NucleonUtilityAovs_Test.cpp, NatronUtilityCancelStops_Test.cpp -> NucleonUtilityCancelStops_Test.cpp, NatronUtilityCancel_Test.cpp -> NucleonUtilityCancel_Test.cpp, NatronUtilityDeep_Test.cpp -> NucleonUtilityDeep_Test.cpp, NatronUtilityGolden_Test.cpp -> NucleonUtilityGolden_Test.cpp, NatronUtilityKernels_Test.cpp -> NucleonUtilityKernels_Test.cpp, NatronUtilityLights_Test.cpp -> NucleonUtilityLights_Test.cpp, NatronUtilityMaterial_Test.cpp -> NucleonUtilityMaterial_Test.cpp, NatronUtilityMotion_Test.cpp -> NucleonUtilityMotion_Test.cpp, NatronUtilityProject3D_Test.cpp -> NucleonUtilityProject3D_Test.cpp, NatronUtilityProjection_Test.cpp -> NucleonUtilityProjection_Test.cpp, NatronUtilityPurpose_Test.cpp -> NucleonUtilityPurpose_Test.cpp, NatronUtilityRaster_Test.cpp -> NucleonUtilityRaster_Test.cpp, NatronUtilityRefine_Test.cpp -> NucleonUtilityRefine_Test.cpp, NatronUtilityReflect_Test.cpp -> NucleonUtilityReflect_Test.cpp, NatronUtilitySampling_Test.cpp -> NucleonUtilitySampling_Test.cpp, NatronUtilitySubdiv_Test.cpp -> NucleonUtilitySubdiv_Test.cpp, NatronUtilityTexelTable_Test.cpp -> NucleonUtilityTexelTable_Test.cpp, NatronUtilityTracer_Test.cpp -> NucleonUtilityTracer_Test.cpp, NatronUtility_Test.cpp -> NucleonUtility_Test.cpp
- `Tests/fixtures/native-golden/NatronUtility -> Tests/fixtures/native-golden/NucleonUtility/`: reference_f1.depth.f32, reference_f1.f32, reference_f1.primId.f32, reference_f24.depth.f32, reference_f24.f32, reference_f24.primId.f32, subdiv_textured_cpu.depth.f32, subdiv_textured_cpu.f32, subdiv_textured_cpu.primId.f32, subdiv_textured_gpu.depth.f32, subdiv_textured_gpu.f32, subdiv_textured_gpu.primId.f32
- `Tests/fixtures/`: read-time-offset.ntpz -> read-time-offset.nucz
- `Tests/gui/m101_merge_presets.natronpath -> Tests/gui/m101_merge_presets.nucleonpath/`: initGui.py
- `Tests/gui/m158_init_gui.natronpath -> Tests/gui/m158_init_gui.nucleonpath/`: init.py, initGui.py
- `Tests/gui/m158_nodes_menu.natronpath -> Tests/gui/m158_nodes_menu.nucleonpath/`: M158TwoMajors1.py, M158TwoMajors2.py
- `Tests/gui/m277_graph_creation_insert.natronpath -> Tests/gui/m277_graph_creation_insert.nucleonpath/`: initGui.py
- `Tests/gui/material_builder_workflow.natronpath -> Tests/gui/material_builder_workflow.nucleonpath/`: initGui.py
- `Tests/gui/`: natron_utility_viewer.py -> nucleon_utility_viewer.py
- `Tests/python/`: test_tabtabtab_natron.py -> test_tabtabtab_nucleon.py
- `cmake/`: NatronBundleAssets.cmake -> NucleonBundleAssets.cmake, NatronGtestSuites.cmake -> NucleonGtestSuites.cmake, NatronGtestSuitesAddTests.cmake -> NucleonGtestSuitesAddTests.cmake, NatronUsd.cmake -> NucleonUsd.cmake
- `tools/bench/comps/`: cg_multipass.ntpz -> cg_multipass.nucz, defocus_retime.ntpz -> defocus_retime.nucz, keying_grade.ntpz -> keying_grade.nucz

`skills/natron-maintainer/` is not tracked on this branch, so it is not in the list.

## Leftover --check hits

`--check` on the renamed copy reports 32 hits: 20 lines that match `hold` entries and 12 zip members in the four project bundles. All are on purpose. The `hold` spans are left unchanged so that M385 - OpenNucleon Code Rename removes them by hand. The decision drops the forum and readthedocs links until replacements exist, and no rule can choose what replaces them.

| Category | Hits | Where | Action |
|----------|-----:|-------|--------|
| pixls.us forum | 6 | `.github/ISSUE_TEMPLATE/config.yml:11`, `CONTRIBUTING.md:43,80`, `Global/Macros.h:86` (`NUCLEON_FORUM_URL`), `README.md:12,29` | Hand fix (M385): drop the links. `NUCLEON_FORUM_URL` also needs its use in `Gui/Gui.cpp:894` removed. |
| readthedocs | 13 | `Engine/AppManager.cpp:2784-2785`, `Engine/AppManagerPrivate.cpp:293`, `Engine/NodeGroup.cpp:3587` (written into exported PyPlugs), `Global/Macros.h:200,202,204` (`NUCLEON_DOCUMENTATION_ONLINE`), the six bundled PyPlugs' `# See …groups.html` header line | Hand fix (M385): drop the comment lines and the `WRITE_STATIC_LINE`. Point `NUCLEON_DOCUMENTATION_ONLINE` at the new docs, or remove it. Every user (`Engine/Settings.*`, `Gui/Gui.cpp`, `Gui/DockablePanel.cpp`, `Gui/PreferencesPanel.cpp`) is already behind `#ifdef`. |
| Project bundles | 12 | `Tests/fixtures/read-time-offset.nucz` and `tools/bench/comps/{cg_multipass,defocus_retime,keying_grade}.nucz`: the `mimetype`, `manifest.yaml` and `project.yaml` members of each. They still say `application/vnd.natron.project+zip`, `format: natron-bundle`/`natron-project` and `NatronParamFormatChoice`, so the renamed loader rejects them. | Hand fix (M385): regenerate them after the code rename, with `tools/ci/regen_read_time_offset.py` and `tools/bench/comps/build_comps.py`. The tool path-renames binary files but never rewrites their content, so the smoke test (`tools/ci/smoke_test.py`) and the bench comps fail to load until this is done. |
| repology / Open Hub badges | 1 | `README.md:3`: two repology badges and the Open Hub badge, which describe upstream Natron's package pages | Hand fix (M385): remove the badges. Without the new `hold` rule the bare-word rule would have turned them into links to nonexistent `nucleon` projects. |

The dry run added these allowlist lines:
- `line`: `NatronGitHub/Natron/blob/<sha>/…` links are historical upstream links, like the issue and commit links (`Gui/ViewerGLPrivate.cpp:871`).
- `line`: `upstream Natron` names the upstream project (`Engine/Nodes/Filter/docs/EdgeDetect.md:12`).
- `hold`: the repology and Open Hub badge URLs.
- `line`: `NatronGitHub/openfx`, `openfx-gmic` and `natron-plugins` without a `github.com/` prefix (the `.gitmodules` comment), which have no fork.
- `skip`: vendored `expat-*/` sources, whose autoconf `configure` writes a temporary `conftest.nl` that the `ext-nl-literal` rule renamed in openfx-natron.
- `line`: `NatronGitHub/<repo>/issues|commit|pull/…` links to any upstream repository, since the forks do not share upstream's issue numbers.
- `line`: `NatronGitHub/Natron-Tests` (with or without the org) and `NatronGitHub/tinydir`, which have no fork.
- `hold`: `natron.inria.fr`, the old project site, which the bare-word rule turned into a nonexistent `nucleon.inria.fr`.
- `binary`: the generated ONNX models and `.dtmodel` zips in `Tests/fixtures/ai/` and the synthetic DNGs in `Tests/fixtures/raw/reference/`. They carry `Natron` only as a producer string (`tools/ai/make-test-*.py`) or a DNG Make and UniqueCameraModel tag (`tools/raw/make-reference.py`), which no code reads back. Without the entry these 24 files would be guard hits. Regenerating them after the rename removes the name, but nothing depends on it.

The four entries added for the plug-in forks (expat, upstream links, Natron-Tests and tinydir, `natron.inria.fr`) match nothing in this tree, so the counts are unchanged.

### Left alone and not reported by the guard

The guard looks only for `natron` and `fr.inria`, so these leftovers do not show in `--check`. None of them breaks a build or a test:
- **Prose extension mentions.** 46 mentions of `.ntpz`, `.ntc` and `.nps` in 27 files remain where the extension follows a space, a backtick or an opening parenthesis: comments, docstrings, docs (`docs/project-format.md`, `tools/bench/BASELINE.md`), GUI test `check()` messages in `Tests/gui/m16_open_errors.py`, the Precomp node description in `Engine/PrecompNode.cpp` and the old-format error in `Gui/NodeSettingsPanel.cpp` (which names the legacy XML `.nps` on purpose). The Scope limits the extension rules to file names, globs, macros and literals. M385 can reword the rest by hand.
- **macOS Info.plist.** `App/NucleonInfo.plist.in` keeps `<string>nps</string>`, `<string>nl</string>` and the legacy `<string>ntp</string>`. The fork is Linux-only, so the file is not used.
- **CeCILL-C licence text.** `tools/license/components/LICENSE-CeCILL-C.txt` names INRIA as the licence author. It is a licence text and must stay.

### Renamed on purpose, needing action outside the tree

`charlesangus/natron-deps` and `charlesangus/natron-models` become `charlesangus/nucleon-deps` and `charlesangus/nucleon-models` under the bare-word rule. Those repositories have to be renamed at the flag day, or these lines need a `line` allowlist entry. GitHub redirects release downloads from a renamed repository, but the mirror upload in `mirror.py` targets the repository by name. The references are:
- `natron-deps`: `cmake/FetchGlslang.cmake:12`, `cmake/FetchSlang.cmake:11`, `tools/ci/local/deps/fetch.py:30`, `tools/ci/local/deps/mirror.py:14,33` (`MIRROR_REPO` default), `tools/ci/local/deps/README.md:4,26,53`, `tools/ci/local/README.md:109`.
- `natron-models`: `Engine/Ai/data/ai_models.json:224`, `Tests/Ai/ModelRegistry_Test.cpp:104`, `tools/ai/update-manifest.py:93`, `Engine/Ai/README.md:182`.

The local cache directory `.natron-deps/` (`.gitignore`, `cmake/Fetch*.cmake`, `tools/ci/local/syntax-check.py`, `worktree-init.sh`) and `/opt/natron-deps` in the dev image become `.nucleon-deps` consistently. Existing checkouts have to re-fetch the dependencies or rename the directory by hand.

Some comments that name old upstream releases (for example "until Natron 2.3.15" and "gone in Natron 2.2") now say Nucleon. They are not worth a rule and can be reworded in review.

## Syntax-check sample

Pending: this session had no Docker, and `tools/ci/local/syntax-check.py` runs inside the natron-dev container. M385 - OpenNucleon Code Rename runs it on 20 renamed TUs.

A static check stood in for it. It used a throwaway script (not committed) over every tracked C/C++/GLSL source, CMake file, `.qrc` and `.pro` in the renamed copy:
- **Old names gone:** none of the 233 old path components appears in an `#include`/`#import`, a CMake file (source lists and `add_subdirectory` included) or a `.qrc`. 0 hits. The same check on the unrenamed tree finds 219, so it does detect them.
- **New names resolve:** 337 references contain a new name. 219 resolve to a file or directory in the renamed copy. The other 118 break down as follows:
  - 107 are `#include "ofxNucleon.h"`. That header is `libs/OpenFX/include/ofxNatron.h` in the `openfx-natron` submodule, which `rename.py` does not enter. The same applies to the `kNatronOfx*` names defined there. They only resolve once M384 - Plugin Forks Rename renames the header and symbols in `opennucleon/openfx-nucleon` and the submodule pointer moves. **M385 must bump the submodule together with the rename.**
  - 11 are not file references. They are install `DESTINATION`s (`Resources/usd/nucleonLiveTexture`, `Resources/usd/nucleonGeo`, `Plugins/OFX/Nucleon`), `OUTPUT_NAME nucleonlive.imageio`, the `add_subdirectory(... nucleon_gpu)` binary directory in three `tools/` spikes, the test name `Backends/NucleonUtilityReflect` in `Tests/SuiteProperties.cmake`, and the `HOMEPAGE_URL`.
