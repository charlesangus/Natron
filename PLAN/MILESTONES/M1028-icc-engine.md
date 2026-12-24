# M1028 - ICC Engine

The colour engine under monitor profiles, print proofs and lab exports. OpenColorIO keeps forming the picture; lcms2 becomes a direct Engine dependency (user, 2026-12-23) and handles ICC. It inspects profiles, builds transforms with intent and black point compensation (BPC), converts pixels directly for export, and bakes lookup cubes that OpenColorIO applies in the viewer. This milestone has no user interface and needs no F45 - Photo Library code. M1029 - Monitor Profiles, M1030 - Embed Profiles In Photo Exports, M1031 - Output Recipes and M1026 - Print Preview And Soft Proof build on it.

Design source: `DECISIONS/2026-12-23-photo-print-colour-management-report.md`.

**Facts an implementer needs** (measured with OCIO 2.5.2 and lcms2 2.19):
- OCIO's `FileTransform` loads only matrix/TRC RGB profiles (max dE00 0.014 against lcms2), with a fixed relative intent and no BPC. It refuses RGB printer LUT, CMYK, grey, Lab, devicelink and named-colour profiles.
- **Silent matrix loading:** a profile with both LUT (`A2B*`/`B2A*`) and matrix/TRC tags loads in OCIO as its matrix, without a warning, up to 38 dE00 wrong.
- **Cache collision:** OCIO's per-config processor cache is keyed on the transform's printed text. For an in-memory `Lut3DTransform` that is only its size and per-channel min/max, so two different cubes can return the same processor. `setProcessorCacheFlags(PROCESSOR_CACHE_OFF)` on a private config copy avoids it. The finished processor's `getCacheID()` does tell the cubes apart. `ProjectColorManagement::getTransformProcessor` has the same collision in Natron's own key. No current code creates an in-memory cube.
- **Stale files:** replacing an ICC file at the same path keeps the old result, even in a newly loaded config, and `reloadFile()` does not clear `_displayCache`. Key on content, never on path.
- A 65-point tetrahedral cube on five real lab profiles is within 0.98 dE00 of lcms2 (p99 0.15) with relative + BPC; 33 points within 1.7 (p99 0.37). Trilinear is worse on greys. The cube's input must be display-encoded, not linear.
- One thread of an Intel N100 samples a 33-point cube in about 40 ms and a 65-point one in about 300 ms.
- lcms2's own `cmsFLAGS_GAMUTCHECK` is up to 7.5% wrong with a fixed threshold. A cube holding the round-trip distance is at most 0.3% wrong and allows a live threshold.
- BPC changes nothing in perceptual on the five lab profiles.

## Scope

**In:**
- lcms2 linked into NatronEngine and shipped in the bundle.
- Profile inspection, built-in RGB profiles, content hashes.
- Direct transforms, proof chains, cubes for the picture and the out-of-gamut distance, and background baking.
- A display-processor entry point that appends a monitor or proof stage safely.
- OCIOFileTransform refuses the profiles OCIO would misread.

**Out:**
- Finding the monitor's profile, and any viewer wiring: M1029 - Monitor Profiles.
- Proof controls and the gamut overlay: M1026 - Print Preview And Soft Proof.
- Writing or embedding profiles in files: M1030 - Embed Profiles In Photo Exports and M1032 - Recipe Driven Exports.
- Applying LUT profiles in the OCIOFileTransform node: it reports an error.
- Device calibration curves (`vcgt`): the desktop loads them.

**Edge cases:**
- **Hybrid profile (LUT and matrix tags):** always handled by lcms2, never given to OCIO.
- **Damaged, empty or truncated file:** an error naming the file; no crash and no fallback profile.
- **CMYK profile:** allowed as a proof profile. Refused as a file or monitor profile.
- **Profile without a black or with a D50 white:** paper simulation shows no change; `IccProfile` reports it so a UI can say so.
- **Values outside 0-1 before a file or proof profile:** clamped. lcms2's float formats do not clip matrix profiles, so the code must.
- **A bake superseded before it ends:** it is cancelled, and its result is dropped.

**Assumptions:**
- The dev image has lcms2 2.19 in `/usr/local` (`include/lcms2.h`, `lib/liblcms2.so.2`) with no `lcms2.pc` and no CMake config (checked in image 3d7f460af603eae2).
- An OFX plug-in bundle carries its own `liblcms2.so.2` (2.16, `ARENA_LIBRARIES` in `tools/ci/local/fetch-assets.sh`). Both have one soname, so the Engine's copy may serve the plug-in too. The smoke test shows whether it still loads.

## Phase 1028.1: Profiles and transforms

- [x] M1028.P1.T1 — Link lcms2 and add synthetic test profiles
  - files: new cmake/FindLCMS2.cmake; Engine/CMakeLists.txt; Tests/CMakeLists.txt; new Tests/IccTestProfiles.{h,cpp}, Tests/IccTestProfiles_Test.cpp; tools/release/stage-bundle.sh only if the library closure misses it
  - approach:
    - Find lcms2 with `find_path`/`find_library` (at least 2.16) and an imported target `LCMS2::LCMS2`. Do not edit the image or `fetch-assets.sh`.
    - `IccTestProfiles` builds profile bytes in memory with lcms2: a matrix monitor RGB profile, an RGB printer LUT profile (`A2B0`/`B2A0`, `A2B1`/`B2A1` from `cmsStageAllocCLutFloat` over an analytic device model with paper white near Lab 95,0,4 and black L* near 17), a hybrid of both kinds whose matrix disagrees with its LUT, a CMYK output profile and a grey profile.
    - No lab ICC and no binary fixture enters the repo.
  - verify: ctest IccTestProfiles_Test opens every generated profile with lcms2 and finds the intended tags; the built NatronEngine links `liblcms2.so.2`; `tools/release/check-relocatable.sh` and the OFX smoke test pass on the packaged bundle at the gate.
  - size: M

- [x] M1028.P1.T2 — IccProfile: load, classify and hash
  - files: new Engine/Icc/IccProfile.{h,cpp}, Engine/Resources/Icc/ (three CC0 `.icc` files plus their licence, 736 bytes or less each), Engine/CMakeLists.txt (an `Icc/*` glob beside `Ai/*`, and the embedded data); new Tests/IccProfile_Test.cpp
  - approach:
    - An immutable object from a file or bytes: the bytes, their SHA-256 (`QCryptographicHash`), description, version, class, colour space, connection space, which intents have tables, paper white and black as Lab.
    - `kind()`: matrix only, LUT only, hybrid, or unsupported with a reason. Read the tags with lcms2, never through OCIO.
    - `builtin()`: sRGB, an Adobe RGB (1998) compatible profile, and Display P3, from the CC0 Compact ICC Profiles set (`sRGB-v2-magic`, `AdobeCompat-v2`, `DisplayP3-v2-magic`; https://github.com/saucecontrol/Compact-ICC-Profiles). Embed the bytes in the library so Tests and the background renderer need no resource path.
    - Use an lcms2 context per object with its own error handler, so messages reach the caller and nothing is global.
  - verify: ctest IccProfile_Test: each synthetic profile gets the right kind; the hash follows content and not path; the built-ins' primaries and curves match their standards; truncated and empty files give an error.
  - size: M

- [x] M1028.P1.T3 — IccTransform: direct conversion and proof chains
  - files: new Engine/Icc/IccTransform.{h,cpp}, Tests/IccTransform_Test.cpp
  - approach:
    - Float RGB rows in, float rows out, thread safe (`cmsFLAGS_NOCACHE`, one shared transform), with intent and BPC per step.
    - `toFile`: picture encoding to the file profile. `proof`: picture encoding, file profile, paper profile, then back to an RGB container.
    - Clamp to 0-1 at the file profile's device values, by running the chain as two transforms there. Export uses the same first transform, so proof and file share one calculation.
    - The proof's last step decides paper and ink. Paper and ink: absolute, BPC off. Ink only: relative, BPC off. Neither: relative with BPC, which needs `cmsCreateExtendedTransform`, because `cmsCreateProofingTransform` cannot turn BPC on there. Paper without ink is not offered.
    - `distance`: dE76 between the picture's colour and its relative round trip through the target profile.
    - Ignore BPC in perceptual, and expose that so a UI can disable the switch.
  - verify: ctest IccTransform_Test with the synthetic printer profile: the four paper/ink cases give the expected white and black L*; the proof with neither simulation equals a plain lcms2 reference within 0.01 dE00; a P3 red outside sRGB is clamped at an sRGB file profile; eight threads give the same bytes as one.
  - size: L

## Phase 1028.2: Cubes and OpenColorIO

- [x] M1028.P2.T1 — Bake cubes from a transform
  - files: new Engine/Icc/IccCube.{h,cpp}, Tests/IccCube_Test.cpp
  - approach:
    - Sample an `IccTransform` on a 33 or 65-point grid into an `OCIO::Lut3DTransform` with `INTERP_TETRAHEDRAL`.
    - Two contents: the proofed or monitor colour, and the distance scaled into 0-1 with the scale recorded.
    - Input encoding: the picture's own when it matches a built-in profile, else Rec.2020 primaries with gamma 2.4. Proof cubes always output Rec.2020 gamma 2.4, so one cube serves every monitor.
    - Each cube carries a key: SHA-256 over the profiles' hashes, intents, BPC, paper/ink, input encoding, grid size and a format version.
    - Sample in parallel slices and check a cancel flag between slices.
  - verify: ctest IccCube_Test against direct `IccTransform` on uniform and grey samples: 65 points within 2.0 dE00 max and 0.5 p99; the distance cube misclassifies under 1% at threshold 5; two cubes with equal size and ranges but different content have different keys; cancel returns without a cube.
  - size: M

- [x] M1028.P2.T2 — Background bake service
  - files: new Engine/Icc/IccBakeService.{h,cpp}, Tests/IccBakeService_Test.cpp
  - approach:
    - `request(description, callback)` returns at once. It bakes 33 points, calls back, then 65 points and calls back again. Callbacks name the key they belong to.
    - A bounded in-memory cache of finished cubes by key, with one bake per key however many callers wait.
    - A new request from the same client cancels its unfinished one.
    - Run on the existing worker pool, never on the calling thread. Shut down cleanly with the application.
  - verify: ctest IccBakeService_Test: the request call returns before the bake ends; 33 arrives before 65; a superseded request never calls back; two clients of one key cause one bake; destroying the service during a bake does not hang.
  - size: M

- [x] M1028.P2.T3 — Display processors with an appended stage
  - files: Engine/ProjectColorManagement.{h,cpp} (`getDisplayProcessor` ~670, `reloadFile` ~897, `_displayCache`), Tests/ProjectColorManagement_Test.cpp
  - approach:
    - Add an overload of `getDisplayProcessor` taking an immutable `DisplayTail` (optional proof cube, optional monitor stage, and one content key). Without a tail, behaviour and results stay bit-exact.
    - With a tail, build one `GroupTransform`: the ordinary display/view pipeline, then the view's own colour space (`Config::getDisplayViewColorSpaceName`) converted through CIE XYZ D65 to the tail's input encoding, then the proof cube, then the monitor stage.
    - Build it on a private editable copy of the config with `PROCESSOR_CACHE_OFF`. Never pass an in-memory cube through `getTransformProcessor`; assert it in a test and document it on that function.
    - Put the tail's content key in the `_displayCache` key, and bound the entries that have a tail with a small least-recently-used list. `reloadFile()` also drops `_displayCache` entries.
    - A view whose colour space is data, unknown, or has no path to CIE XYZ returns an error the caller can show, plus the plain processor.
    - `eightBitLutAllowed` stays on for a tail only if the 8-bit result stays within one code value of the exact one in the test. Otherwise apply the tail exactly after the approximated picture.
  - verify: ctest ProjectColorManagement_Test: no tail gives the same cache ID as before; two tails whose cubes have equal size and min/max give different pixels and cache IDs (the collision case); the same tail returns the cached object; the 8-bit path is within one code value of the exact one.
  - size: L

- [x] M1028.P2.T4 — Refuse misread profiles in OCIOFileTransform
  - files: Engine/Nodes/OCIO/OCIOFileTransform.cpp (`transform` ~68), Engine/Nodes/OCIO/docs/ (the node's page), the node's existing test or new Tests/Native/OCIOFileTransformIcc_Test.cpp
  - approach: For `.icc`, `.icm` and `.pf` files, inspect with `IccProfile` first. Matrix profiles go to OCIO as today. A hybrid, LUT or unsupported profile sets a node error that says which kind it is and that the node reads matrix profiles only. Cache the inspection by path, size and modification time, so a render does not reparse the file. Reload clears it.
  - verify: ctest: a matrix profile gives the same pixels as before; the hybrid gives an error instead of matrix pixels; replacing the file and pressing Reload switches between the two outcomes.
  - size: M

## Phase 1028.3: Docs

- [x] M1028.P3.T1 — Design note
  - files: new docs/design/icc-engine.md; docs/cache-invalidation/ (one entry)
  - approach: Explain the split between OpenColorIO and lcms2, the chain, the clamp at the file profile, the four paper/ink cases, the content keys and why the config copy has its processor cache off. Name no other application.
  - verify: the note matches the code; the comment and doc checkers pass.
  - size: M

**Verification gate:** full ctest green, including the new Icc tests and ProjectColorManagement_Test; the packaged bundle passes `check-relocatable.sh` and the OFX smoke test with lcms2 linked; no profile other than the three CC0 built-ins is in the diff. No GUI gate and no UAT.

## Decisions

- 2026-12-23 — lcms2 as a direct Engine dependency (user; `DECISIONS/2026-12-23-photo-print-colour-management-report.md`).
- 2026-12-23 — Split from the report's "ICC Engine And Monitor Profiles": the engine is testable by ctest alone, unblocks four milestones, and touches no viewer file that another PM is editing; finding and applying a monitor profile needs an X11 desktop and the viewers (planner).
- 2026-12-23 — **Gamut distance and blacks (PM):** the relative round trip without BPC marks every black deeper than the ink as out of gamut, which would paint shadows on matte papers. `distance` gets an optional BPC in M1028.P2.T1 so M1026 - Print Preview And Soft Proof can follow the proof setting.
- 2026-12-24 — **Review round 1 (PM):** Claude (opus) reviewed PR #781 because Codex was out of quota: 2 major, 5 minor, 2 nits, all fixed in 7f3e5aa3ff. The two existing gaps it left are M1049 - Search Path Colour File Gaps.
- 2026-12-24 — **Gate green (PM):** run 51516316964 on 7f3e5aa3ff (fast build, tests, AppImage): 1711 tests, none failing after one retry of `USDRenderMoonRayTest`, which this branch doesn't touch. The bundle carries one lcms2 (2.19), and the Arena plug-in, which also links it, loads with that copy. PR CI is run 51540251591.
- 2026-12-24 — **Shipped (PM):** PR #781 squash-merged into `feature/f64-display-rendering-and-print` as 9d97fc20f7. PR CI run 51540251591 green, with three tests passing only on retry (see inbox). main (57319e73bf) merged into the Feature branch afterwards.
