# M384 - Plugin Forks Rename

Rename Natron to Nucleon throughout the OFX plug-in forks the app bundles. Their plug-in IDs (`fr.inria.openfx.*`), the OFX Support library's `isNatron` host check and its Natron extension properties (`kNatronOfx*`) all change, and each fork's remaining Natron mentions go too (user, 2026-11-10). The work sits on a `opennucleon-rename` branch in each fork. Nothing merges into a fork's default branch here, because other milestones keep pinning those default branches until the flag day. In this repo the milestone adds only a manifest of those branches. M385 - OpenNucleon Code Rename rebases the branches, merges them and pins them.

Context:
- **Forks** (from `tools/ci/local/fetch-assets.sh` and `.gitmodules` on `main`):
  - `charlesangus/openfx-io`: `OPENFX_IO_REF`
  - `charlesangus/openfx-misc`: `OPENFX_MISC_REF`
  - `charlesangus/openfx-arena`: `OPENFX_ARENA_REF`
  - `charlesangus/openfx-supportext`
  - `charlesangus/openfx-natron`: the `libs/OpenFX` submodule
  - Each plug-in repo also carries its own `openfx` (and possibly `SupportExt`) submodule. Which fork each one points at is P1.T1's to find out.
- **Host name.** The new OFX host name is `io.github.opennucleon.Nucleon`. The Support library's Natron check (named `isNatron` in NatronGitHub/openfx) becomes `isNucleon` and matches only the new name.
- **Extension properties.** `kNatronOfx*` property names and their string values are shared between the host (`libs/OpenFX_extensions/`, which M385 - OpenNucleon Code Rename renames through `tools/rename/rename.py`) and the plug-ins. Both sides must use the same new strings. Take them from `rules.toml`, applied with `rename.py --root <fork>`.
- **Repo transfer.** The user transfers the forks to the `opennucleon` org and renames `openfx-natron` → `openfx-nucleon` before the flag day (see the F17 - OpenNucleon Flag Day open question). Work here uses the current `charlesangus/*` URLs; GitHub redirects them after the transfer.

## Scope

**In:**
- An `opennucleon-rename` branch on each of the five forks, and on any further fork that a plug-in's openfx submodule points at, with every Natron mention renamed apart from preserved copyright and credit lines.
- Each plug-in's openfx submodule pointing at the renamed Support library branch.
- `tools/rename/forks.toml` in this repo, listing each fork, its branch and the head SHA.

**Out:**
- Merging into any fork's default branch, and bumping the pins in this repo: M385 - OpenNucleon Code Rename.
- Transferring or renaming GitHub repos: a user action before the flag day.
- Plug-ins the app does not bundle, such as openfx-gmic.

**Edge cases:**
- **Upstream openfx submodule.** If a plug-in's openfx submodule points at `NatronGitHub/openfx` rather than a charlesangus fork, fork it as `charlesangus/openfx-natron` (if that is the same code) or a new fork. Record which in `## Decisions`.
- **Fork default branches keep moving.** Other milestones' fork-and-fix PRs may land on a fork's default branch after this milestone. M385 - OpenNucleon Code Rename rebases each rename branch at the flag day and re-runs `rename.py --root`.
- **Plug-in IDs inside the plug-ins' own presets and tests** are renamed like every other mention.

**Assumptions:**
- `rename.py --root` from M383 - Rename Script And Guard handles the forks' trees with the same rules, plus a per-fork allowlist where needed.

## Phase 384.1: Survey

- [x] M384.P1.T1 — Map where each fork defines the host check, the extensions and the plug-in IDs
  - files: read-only: the five forks at their pinned SHAs, plus their submodules
  - approach: For each fork, record its submodule URLs and SHAs, the file and line where the Natron host-name comparison and `isNatron` are defined, which files use `kNatronOfx*`, the `fr.inria.*` plug-in IDs, and a count of other Natron mentions. Write the findings into this milestone's `## Decisions`.
  - verify: Every fork and submodule is covered. `isNatron` has exactly one defining site per Support-library copy.
  - size: S

## Phase 384.2: Rename Branches

- [x] M384.P2.T1 — Rename the OFX Support library forks
  - files: `charlesangus/openfx-natron` and any further openfx or SupportExt fork P1.T1 found: the `opennucleon-rename` branch
  - approach: Branch `opennucleon-rename` off each fork's pinned SHA and run `rename.py --root <fork>`. Hand-check the host-name comparison so `isNucleon` matches only `io.github.opennucleon.Nucleon`. Build the Support library the way `fetch-assets.sh` builds the plug-ins against it. Push the branch, but open no PR into the default branch yet.
  - verify: `grep -rni 'natron\|fr\.inria'` on the branch shows only allowlisted lines, and the Support library compiles.
  - size: M

- [x] M384.P2.T2 — Rename openfx-io, openfx-misc and openfx-arena
  - files: `charlesangus/openfx-{io,misc,arena}`: the `opennucleon-rename` branch of each
  - approach: Branch off each pinned SHA, point the openfx and SupportExt submodules at P2.T1's branches, and run `rename.py --root <fork>`. Plug-in IDs `fr.inria.openfx.*` become `io.github.opennucleon.openfx.*`. Build each bundle with the `fetch-assets.sh` recipe, then push the branches.
  - verify: Each bundle builds. `strings <bundle>.ofx | grep -c 'fr\.inria'` prints 0, and the grep from P2.T1 is clean.
  - size: L

- [x] M384.P2.T3 — Record the branch manifest
  - files: `tools/rename/forks.toml` (new)
  - approach: One entry per fork: repository URL, rename branch, head SHA, the default-branch SHA it was cut from, and the variable or submodule in this repo that pins it (`OPENFX_IO_REF`, `libs/OpenFX`, …).
  - verify: Every SHA in the file resolves with `git ls-remote` against its fork.
  - size: S

**Verification gate:**
- Every fork's `opennucleon-rename` branch builds, as checked in P2.T1 and P2.T2.
- `forks.toml` SHAs resolve.
- No fork's default branch changed.
- The PR into `feature/f17-opennucleon-flag-day` contains only `tools/rename/forks.toml`.

## Decisions
- 2026-12-16: The P1.T1 survey covered 4 repos (openfx-io, openfx-misc, openfx-arena, `libs/OpenFX`). SupportExt has no pin of its own and arrives only as a plug-in submodule. Pins come from `tools/ci/local/deps/pins-assets.json`.
  - **`isNatron`:** each Support copy defines it in one place. It is declared at `Support/include/ofxsImageEffect.h:503` (504 in `libs/OpenFX`) and assigned at `Support/Library/ofxsImageEffect.cpp:3896` (3902), from `kNatronOfxHostIsNatron` (`include/ofxNatron.h:20`). No code compares host-name strings.
  - **Counts:**
    - `kNatronOfx*` uses: io 38, misc 238, arena 0, `libs/OpenFX` 385.
    - `fr.inria` uses: io 389, misc 55, arena 157, `libs/OpenFX` 1.
  - **Upstream submodules:** the plug-ins' `openfx` submodules point at upstream NatronGitHub/openfx, at 2303ff81 (io, misc, arena's nested OpenFX-IO) and c7637189 (arena). Both are ancestors of the openfx-natron pin a454199a. SupportExt has three SHAs: bc361202, 32b4b59b and db19d2f1. Arena's nested OpenFX-IO is at 6d84b613, an ancestor of the io pin.
  - The full survey is in `.local/tmp/m384-forks/` (`/tmp/m384-survey.md`).
- 2026-12-16 (PM): **No new GitHub forks.** Upstream openfx is the same code lineage as charlesangus/openfx-natron, so the plug-ins' `openfx` submodules are repointed there. Each distinct pinned SHA gets its own branch: `opennucleon-rename` for the main pin, `opennucleon-rename-<sha8>` for the others. This applies in openfx-natron, openfx-supportext and openfx-io (for arena's nested copy). Each plug-in therefore keeps the Support code it was built with, and only the names change.
- 2026-12-16: P2 branches. There are 11 `opennucleon-rename*` branches: 3 in openfx-natron, 3 in openfx-supportext, 2 in openfx-io, and 1 each in openfx-misc, openfx-arena and SequenceParsing. They were pushed with no default branch touched; each repo's default-branch head is unchanged.
  - **SequenceParsing** is renamed too. It has a `NATRON_DIALOG_MAX_SEQUENCES_HOLE` macro, not just credit lines.
  - **Per-fork allowlists** (`tools/rename/allowlist.txt` on each plug-in branch) do three things:
    - They skip `.gitmodules`, so submodule URLs keep resolving to existing repos.
    - openfx-io keeps `INRIA.IO.manifest`.
    - Arena keeps `NatronGitHub/clut`, the run-time LUT source.
  - **openfx-misc** needed hand edits: `README-hosts.txt` has NUL bytes, and the `hold` readthedocs and forum links were dropped.
  - **Support library:** on the `libs/OpenFX` branch it passes `g++ -std=c++20 -fsyntax-only` locally.
  - **Manifest:** `tools/rename/forks.toml` is committed as e9a881cd47, and every head resolves with `git ls-remote`.
- 2026-12-16: Plug-in build check on throwaway branch `scratch/m384-plugin-build`, with pins at the rename heads and sha256 null so the assets fetch from git.
  - **Run 49790903455:** IO, CImg, Misc and Arena all compiled and linked. The only failure was `fetch-assets.sh`'s export check for `fr.inria.openfx.OIIOText`, the old ID. M385 must change that check and `Tests/BaseTest.cpp` to the new IDs.
  - **Run 49792736481:** green with the scratch export check expecting `io.github.opennucleon.openfx.OIIOText`.
  - **Run 49799696290:** scanned `strings` of each built bundle. The `fr.inria`/`natron` counts were IO 0, CImg 0, Arena 0, and Misc 4. Misc's 4 are the Shadertoy help text's links to `NatronGitHub/natron-plugins`, kept by the M383 allowlist because that repo has no fork.
  - The gate's `fr.inria` count is 0 for every bundle.
  - The scratch branch was deleted after the PR merged.
- 2026-12-16: Review round 1 (Claude opus, because Codex had hit its cap) raised 8 findings, all fixed. The host↔plug-in shared strings and the gitlinks were confirmed consistent.
  - **Shared tool (94e377e829, 32 pytest tests):**
    - skips vendored `expat-*/`;
    - keeps upstream issue, commit and PR links, `Natron-Tests` and `tinydir`;
    - holds `natron.inria.fr`;
    - reports `.gitmodules` URLs through `hold` lines instead of a whole-file skip.
  - **Fork branches:** each got a new commit, with no force-push. openfx-io's Windows CI file is allowlisted and restored. `forks.toml` now records the host's `libs/SequenceParsing` pin.
  - **Rebuild:** run 49805145815 at the new heads built all four bundles, with the same scan result.
  - **Deviation:** the PR carries the rule and allowlist fixes as well as `forks.toml`, because M385 re-runs the tool.
  - **Merge:** squash-merged as #683 into `feature/f17-opennucleon-flag-day` (6bf416fb27).
