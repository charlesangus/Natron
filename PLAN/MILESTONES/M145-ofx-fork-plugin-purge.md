# M145 - OFX Fork Plugin Purge

Once every port in this round has landed, delete the OFX plug-ins they replaced from our forks and remove the host-side skip mechanism M120 - Native Node Port Kit built. After this, a retired plug-in leaves no trace in the shipped bundles or in the host. That is the clean break the skip list was standing in for.

Deps: every milestone that adds `Engine/OfxRetired/<ofx-id>` markers, which are M113 - Native Warp Nodes, M121 - Native Routing And Mix, M122 - Native Colour Utilities, M123 - Native Sharpen And Glow, M124 - Native Time Remaps, M125 - Native Multi-Frame Nodes, M127 - Native OCIO Nodes, M128 - Native Shape Generators, M129 - Clean-Sheet Noise Node, M130 - Native Edge-Preserving And Directional Filters, M132 - Native Lens Distortion and M140 - Native Metadata Utilities. It also depends on M143 - Bundled Plugin Bug Fixes, which bumps the same fork refs. M131 - Native Defocus Family retires nothing.

Context:
- The forks are `charlesangus/openfx-misc` (`OPENFX_MISC_REF`, `Misc.ofx` and `CImg.ofx`) and `charlesangus/openfx-io` (`OPENFX_IO_REF`, the OCIO plug-ins in `IO.ofx`), pinned in `tools/ci/local/fetch-assets.sh`. M140 - Native Metadata Utilities already drops the openfx-metadata build from the asset fetch.
- The markers in `Engine/OfxRetired/` are the authoritative list of what to delete. Each marker's file name is an OFX plug-in ID.

## Scope

**In:**
- Deleting every plug-in that has a marker from the openfx-misc and openfx-io fork builds.
- Bumping both refs.
- Removing `Engine/OfxRetired/`, its generator, the `loadOFXPlugins()` skip and the test hook.
- Updating the docs and tests that describe the mechanism.

**Out:**
- Retiring plug-ins that have no native replacement yet: none, since they stay OFX.
- Upstreaming the deletions: none, because the forks are ours.

**Edge cases:**
- A marker ID that is shared code inside a plug-in that stays OFX (for example a helper used by several CImg filters): delete only the registration and the plug-in's own sources, and keep the shared code.
- A port milestone that was cancelled instead of landing: its plug-ins were never marked, so they stay.

**Assumptions:**
- Each fork plug-in is registered through its bundle's plug-in list (`ofxsMain`/`getPluginIDs` sources), so it can be dropped by removing its factory and sources.

## Phase 145.1: Fork deletions

- [x] M145.P1.T1 — Delete retired plug-ins from the openfx-misc fork
  - files: the openfx-misc fork: each marked plug-in's source directory, the bundle plug-in lists (`Misc/Misc.cpp`, `CImg/CImg.cpp` or their equivalents) and the Makefiles or CMake lists
  - approach: list `Engine/OfxRetired/` on main, keep the IDs that the openfx-misc bundles provide, and remove each one's factory registration and its now-unused sources in one fork commit. Keep shared helpers that remaining plug-ins still use. Push to a branch of the fork.
  - verify: the fork builds, and its plug-in list, dumped by loading `Misc.ofx` and `CImg.ofx` into Natron and listing `getPluginIDs()`, contains none of the marked IDs and still contains every unmarked one.
  - size: M

- [x] M145.P1.T2 — Delete retired OCIO plug-ins from the openfx-io fork
  - files: the openfx-io fork: `OCIO/` plug-in sources and the `IO.ofx` plug-in list and build lists
  - approach: same as P1.T1, for the `fr.inria.openfx.OCIO*` markers. The readers and writers in `IO.ofx` stay.
  - verify: the fork builds, and `IO.ofx`'s plug-in list has no OCIO IDs while its readers and writers remain.
  - size: M

## Phase 145.2: Host cleanup

- [x] M145.P2.T1 — Bump the fork refs
  - files: `tools/ci/local/fetch-assets.sh`
  - approach: point `OPENFX_MISC_REF` and `OPENFX_IO_REF` at the P1 commits once they are merged into the forks' main branches. Update the comment above each ref with a one-line summary of the deletions.
  - verify: at the phase build, a fresh `fetch-assets.sh` run fetches the new refs, and the full ctest passes with the markers still present.
  - size: S

- [x] M145.P2.T2 — Remove the retired-ID skip mechanism
  - files: `Engine/OfxRetired/` (deleted), `Engine/OfxHost.cpp`, `Engine/OfxHost.h`, `Engine/CMakeLists.txt`, `Tests/OfxRetired_Test.cpp` (deleted)
  - approach:
    - Delete the markers and their README, the CMake generator and the skip set, the skip in `loadOFXPlugins()` and the test hook.
    - Delete `OfxRetired_Test`.
    - In `NativePluginList_Test`, drop the marker-consistency checks but keep `RetiredOfxIdsResolveToASingleNativeVersion`, which now holds because the bundles no longer contain the IDs.
  - verify: at the phase build, the full ctest passes and `git grep -n OfxRetired` finds nothing outside the plan.
  - size: M

- [x] M145.P2.T3 — Drop the retirement step from the port checklist
  - files: `Engine/Nodes/README.md`
  - approach: remove the marker line from the "Adding a native node" checklist. A future port deletes its plug-in from the fork directly and bumps the ref, since lanes are no longer running in parallel for this round.
  - verify: the checklist has no `OfxRetired` reference and names the fork deletion step instead.
  - size: S

**Verification gate:**
- Full build and ctest pass on a clean build dir with freshly fetched assets.
- `python3 tools/ci/smoke_test.py` passes against the AppImage.
- A dump of every loaded plug-in ID contains none of the formerly marked IDs, and every native replacement is registered.

## Decisions

- **Phase 1 fork commits (2026-12-16):** the deletions are on branch `m145-plugin-purge` in both forks: openfx-misc 0f5f557771, removing every marked Misc.ofx and CImg.ofx plug-in, and openfx-io 1e212293a6, removing `OCIO/`. All 85 marker IDs were found in these two forks. TransformPlugin and TransformMaskedPlugin left with `Transform/`; their factories were already unregistered. The refs are bumped to these branch commits for the gate, and the branches merge into each fork's master before this milestone's PR merges.
- **Phase 2 (2026-12-16, 331d47f4e0):**
  - **Pins:** the fork refs are pinned in `tools/ci/local/deps/pins-assets.json`, which `fetch-assets.sh` reads through `pin_field`, with `sha256` null until a mirror snapshot is uploaded. `fetch.py` falls back to `git fetch --depth 1 <sha>`, so commits that live only on a branch resolve.
  - **Marker count:** there were 84 marker IDs; the 85th file was the README.
  - **Test rename:** `RetiredOfxIdsResolveToASingleNativeVersion` had been renamed to `EveryNativeIdHasASingleVersion` in M111 and does not use the markers. The old name now belongs to a new test that lists all 84 IDs and their native replacements, and checks that no old ID is registered. `Log2Lin` and `PLogLin` have no replacement.
  - **GUI test:** `Tests/gui/m95_knobs_keyer.py` used DirBlur as its overlay-knob plug-in and needs a shipped replacement.
- **Gate (2026-12-16):**
  - **Gate run:** remote gate 49657158811 at 167a1a5464 passed ctest 1405/1405. A `LiveSessionConvergence` failure passed on retry and is filed to the inbox. `m128_shapes` and `m132_lens_distortion` passed.
  - **`m95_knobs_keyer`:** passed 134/134 in 49669233373 at 200f378943. It now uses CopyRectangle, because ReConverge sits entirely inside `#ifdef DEBUG` in the fork, so a release build never registers it.
  - **`m127_ocio`:** its view-switch check fails, but the failure predates this milestone and is a test bug: index 0, "Project default", and index 1, the first view, resolve to the same view. It is filed to the inbox, and this milestone changes no OCIO code.
  - **Smoke test:** `tools/ci/smoke_test.py` cannot run against the AppImage. It needs the `fetch-assets.sh` tree, including its `verify_plugin_loads` probe, and no CI job runs it. Against the extracted gate AppImage its bundle-set check passed: Arena, CImg, IO and Misc.
  - **Plug-in ID check:** `NativePluginList_Test` and a string check of the built `Misc.ofx` cover it, with no retired IDs present.
- **Shipped (2026-12-16):** PR #675 was squash-merged to main as 3fa9802760 after review round 1 (7 findings fixed), gate 2 49670646388 (1405/1405) and PR CI 49679391294. openfx-misc master is merge cc99d76a and openfx-io master fast-forwarded to 1e212293a6. Both pinned commits are on the forks' master, and both snapshots are in the deps mirror.
