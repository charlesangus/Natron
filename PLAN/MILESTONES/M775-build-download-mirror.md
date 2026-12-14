# M775 - Build Download Mirror

Makes every pinned download a build needs come from project-owned storage first, so one upstream repo or account going away can't stop a build, as happened when `microsoft/onnxruntime` began returning 404. One pins file lists every external input with its integrity hash. A mirror tool copies each one into release assets on a new `charlesangus/natron-deps` repo. One fetch helper tries the mirror first, then upstream, and enforces sha256 on both. `fetch-assets.sh`, the dev-image Dockerfile and its helper scripts, `cmake/Fetch*.cmake`, the Docker base image, the git submodules and the lint tools all go through it.

## Scope

**In:**
- `tools/ci/local/deps/pins-image.json` and `pins-assets.json`: one entry per input — name, kind (`archive` | `git`), upstream URL (+ commit SHA for git), mirror asset name, sha256 of the mirrored file.
- `tools/ci/local/deps/fetch.py`: fetch an entry by name into a target dir, mirror first, upstream second, sha256 always; git entries fetch a mirrored snapshot tarball (with submodules) and fall back to the existing `clone_at_ref` behaviour.
- `tools/ci/local/deps/mirror.py`: maintainer tool (run with `gh` auth) that uploads any pin missing from `natron-deps` and records its sha256; `--verify` checks every mirror asset exists and matches.
- Everything the build downloads goes through it. That covers `fetch-assets.sh` (OFX plugin repos, SeExpr, Little-CMS, libzip, ImageMagick, rawspeed, lensfun, CImg (which gains a sha256), ONNX Runtime, and ncnn if M772 - ncnn Inference Backend has landed). It also covers the Dockerfile and its helpers (Cycles, OpenVDB/NanoVDB, MoonRay, ISPC, ccache helper, Slang, glslang, git-lfs) and `cmake/FetchSlang.cmake`/`FetchGlslang.cmake`.
- Docker base image `aswf/ci-vfxall:2027-clang21.1` copied to `ghcr.io/charlesangus/ci-vfxall` and referenced by digest.
- Git submodules from `NatronGitHub` (google-test, google-mock, SequenceParsing) forked under `charlesangus` and `.gitmodules` repointed.
- Lint tools in `checks.yml`: shellcheck and actionlint tarballs and the `clang-format==21.1.8` wheel, through the same pins and mirror.

**Out:**
- A scheduled upstream-availability canary: declined (user, grill).
- Cache-key and restore behaviour of the Actions asset cache: M776 - Asset Cache Resilience.
- Runtime AI model downloads users make: the ncnn packages are already project-hosted (M770 - Inference Engine Spike); darktable-ai's own URLs leave the manifest with M772 - ncnn Inference Backend.
- GitHub Actions themselves (`actions/checkout` etc.): pinned by tag already; not mirrored.
- A second, non-GitHub mirror (R2): not chosen; reconsider if GitHub itself proves the outage.

**Edge cases:**
- Upstream re-tags or changes a release asset: the sha256 check fails on upstream, while the mirror still serves the pinned bytes.
- A git snapshot tarball must be reproducible enough to hash once: `mirror.py` creates it once and records its sha256; nobody regenerates it unless the pin changes.
- Large assets (Cycles/MoonRay source, base image layers) stay under GitHub's 2 GB per release asset; `mirror.py` refuses and reports anything larger.
- The Docker build stage has no `dnf` access (Dockerfile comment ~87-97); `fetch.py` needs only `python3` and `curl`/`urllib`, both present in the base image. Confirm that in P2.
- The mirror repo is public; no token is needed to download.

**Assumptions:**
- `charlesangus/natron-deps` can be created as a public repo (user approved the GitHub-release host, 2026-12-05).

## Decisions

- 2026-12-05 — Mirror host is GitHub release assets on `charlesangus/natron-deps` (user, grill): free, no LFS quota, guards against a repo or account vanishing; not against a GitHub-wide outage.
- 2026-12-05 — Mirror first, upstream second, sha256 on both (user, grill).
- 2026-12-05 — Scope includes the Docker base image, the NatronGitHub submodules and the lint tools; no canary (user, grill).
- 2026-12-14 — Freshness check at claim (natron-executor-4, opus consultant, main df90f1b6b8). The helper lives in `tools/ci/local/deps/`, because the Docker build context is `tools/ci/local` and `COPY tools/ci/deps/` can't work. Pins split into `pins-image.json` (hashed into the dev-image tag) and `pins-assets.json` (in the asset cache key), so an asset bump doesn't rebuild Cycles/MoonRay. The inventory gains mold, LLVM (`measure-link-memory.sh`) and NanoVDB. New P1.T3 passes `NATRON_DEPS_MIRROR_ONLY` through remote dispatch, which nothing forwards today. P2.T2 is split (cmake/tooling → P2.T4) and P2.T3 is split three ways (base image / submodule forks P2.T5 / lint tools P2.T6). This host has no Docker: the base image is copied by a workflow with `docker buildx imagetools create`, and verifies that needed Docker are remote dispatches.
- 2026-12-14 — F49 - ncnn Inference Switch (#649, parked on UAT) drops ORT, moves glslang into `fetch-assets.sh`, deletes `FetchGlslang.cmake` and adds ncnn/OpenVINO git pins (PM). P2.T1 and P2.T4 run last; if #649 has merged by then, rebase and re-take the inventory first, otherwise pin today's main and leave the F49 delta to whichever lands second.
- 2026-12-14 — Gate order: the mirror-only run goes first, on a fresh dev-image tag, so an upstream-allowed run's cache can't satisfy it (consultant).
- 2026-12-14 — The base-image copy runs as an opt-in `mirror_base_image` job in `dev-image.yml`, not a new workflow (PM): a new workflow file can't be dispatched before it is on main, and the PM's fine-grained token can't push packages. The ghcr package was anonymously pullable straight away, so no visibility change was needed. nuget.org is unreachable from the dev-host sandbox, so the ORT nupkg can't be mirrored from here; F49 - ncnn Inference Switch removes it, otherwise it is mirrored from an Actions job before the gate.
- 2026-12-14 — Gate URL grep exceptions (PM): `cmake/Fetch*.cmake` keep a mirror-then-upstream URL list because CMake can't read the pins, and `check-image-pins.sh` ties their version and sha256 to `pins-image.json`. The darktable line in fetch-assets.sh is only echoed, never fetched. MoonRay's origin-check pattern and a devshell message aren't downloads.
- 2026-12-14 — Execution fixes found by the mirror-only dev-image runs: snapshots dropped directory symlinks (openmoonray re-pinned as `6a7279ce4912-2`; the other nine git snapshots are byte-identical under the fix), and the openmoonray pin carries `submodule_commits` so `/opt/moonray/SOURCE` keeps the format `generate_moonray_manifest` reads. Pins unreachable from the dev host (nuget.org) are staged by `dev-image.yml`'s `stage_pins` job and uploaded with `mirror.py upload --from-dir`.
- 2026-12-14 — Gate: the mirror-only remote gate passed on edabb1787d (run 49252078387, full ctest); the first try (run 49243419297) failed `LensfunLink.VersionNamesThePinnedCommit` because Tests/CMakeLists.txt grepped the lensfun commit out of fetch-assets.sh, now read from pins-assets.json. `mirror.py verify` is clean for all 25 pins. The upstream-allowed second gate is PR CI rather than a same-SHA remote run, which would hit every cache and download nothing (PM).
- 2026-12-14 — Review round 1 (Codex, PR #659): 8 fixed, 1 declined (CMake ARCHIVE_EXTRACT of hash-verified tarballs). appimagetool 1.9.1 joined the pins and the mirror (26 pins). Re-gate mirror-only with AppImage green on bdfc5f40cc (run 49263090528).

## Phase 775.1: Pins, mirror and fetch helper

- [x] M775.P1.T1 — Write the pins files and the fetch helper
  - files: `tools/ci/local/deps/fetch.py`, `tools/ci/local/deps/pins-image.json`, `tools/ci/local/deps/pins-assets.json`, `tools/ci/local/deps/README.md` (all new)
  - approach: collect every download in the inventory (milestone `## Decisions` 2026-12-14 and Scope) with its current upstream URL/commit and sha256, taken from where it is pinned today; compute CImg's. Image inputs (Cycles, NanoVDB, ISPC, MoonRay super-repo + submodules, ccache helper, Slang, glslang, git-lfs, mold) go in `pins-image.json`; asset inputs (fetch-assets.sh clones, CImg.h/inpaint.h, ORT nupkg from NuGet) and tooling (LLVM/mold for measure-link-memory.sh, shellcheck, actionlint, clang-format wheel) in `pins-assets.json`. `fetch.py <name> <dest> [--extract]` looks a name up in either file; tries `https://github.com/charlesangus/natron-deps/releases/download/<name>-<version>/<asset>`, then upstream, with retries per source; verifies sha256 before moving into place; fails loudly listing both attempts. `NATRON_DEPS_UPSTREAM_ONLY=1` / `NATRON_DEPS_MIRROR_ONLY=1` env switches. Stdlib only, runs with `python3 -I`. Git entries: mirror snapshot tarball first; on miss, init+fetch the SHA like `clone_at_ref`, including submodules.
  - verify: `python3 -I tools/ci/local/deps/fetch.py --self-test` covering a hash mismatch, a mirror miss falling back to upstream, mirror-only refusing upstream, and both failing (file:// URLs in a temp dir).
  - size: M

- [x] M775.P1.T2 — Write the mirror tool and populate natron-deps
  - files: `tools/ci/local/deps/mirror.py` (new), `tools/ci/local/deps/pins-*.json` (snapshot sha256s)
  - approach: `mirror.py upload [names…]` downloads each pin from upstream (archive) or builds a `tar.gz` of the pinned checkout with submodules and no `.git` (git), refuses anything over 2 GB, uploads it with `gh release create/upload --repo charlesangus/natron-deps`, and writes the snapshot sha256 back into the pins file. `mirror.py verify` checks every asset exists and spot-checks hashes. Creates the repo with `gh repo create charlesangus/natron-deps --public` if absent. Downloads go into a fresh empty directory; nothing from them is executed.
  - verify: PM runs `mirror.py upload` then `mirror.py verify`: every pin present and matching.
  - size: M

- [x] M775.P1.T3 — Mirror-only switch on remote dispatch
  - files: `.github/workflows/remote-build.yml`, `.github/workflows/dev-image.yml`, `tools/ci/remote/build.sh`
  - approach: boolean input `deps_mirror_only` on remote-build.yml; set `NATRON_DEPS_MIRROR_ONLY=1` on every "Fetch test assets" step when true; forward it to dev-image.yml as a `workflow_call` and `workflow_dispatch` input that becomes `--build-arg NATRON_DEPS_MIRROR_ONLY=1`. `build.sh --deps-mirror-only` sets the input.
  - verify: `actionlint .github/workflows/*.yml` and `shellcheck tools/ci/remote/build.sh` clean.
  - size: M

## Phase 775.2: Route every download through it

- [x] M775.P2.T2 — Route the dev-image downloads through the fetch helper
  - files: `tools/ci/local/Dockerfile`, `tools/ci/local/build-cycles.sh`, `tools/ci/local/build-moonray.sh`, `tools/ci/local/install-git-lfs.sh`, `tools/ci/local/dev-image-tag.sh`, `tools/ci/local/check-image-pins.sh`
  - approach: COPY `deps/fetch.py` and `deps/pins-image.json` before the Cycles layer; route Cycles, NanoVDB, ISPC, MoonRay super-repo and submodules (mirrored as snapshots), ccache helper, Slang, glslang, mold and git-lfs through fetch.py; accept `ARG NATRON_DEPS_MIRROR_ONLY`. `dev-image-tag.sh` hashes `deps/fetch.py` and `deps/pins-image.json` instead of the per-download pins it hashes now. `check-image-pins.sh` compares against `pins-image.json`.
  - verify: `bash -n` + shellcheck on the scripts; then PM dispatches `dev-image.yml` on the branch with `deps_mirror_only=true` as the first build of the new tag; it succeeds.
  - size: L

- [x] M775.P2.T3 — Mirror the Docker base image to ghcr
  - files: `.github/workflows/mirror-base-image.yml` (new), `tools/ci/local/Dockerfile` (`FROM`)
  - approach: workflow_dispatch job with `packages: write` running `docker buildx imagetools create -t ghcr.io/charlesangus/ci-vfxall:2027-clang21.1 aswf/ci-vfxall:2027-clang21.1` and printing the digest. The user makes the package public in its settings page (no API for it). Then `FROM ghcr.io/charlesangus/ci-vfxall@sha256:<digest>`. Lands before P2.T2's dev-image dispatch so there is one image rebuild.
  - verify: anonymous ghcr token + manifest fetch of the digest with `curl` from this host succeeds.
  - size: M

- [x] M775.P2.T5 — Fork the NatronGitHub submodules
  - files: `.gitmodules`
  - approach: `gh repo fork NatronGitHub/google-test|google-mock|SequenceParsing --clone=false` under charlesangus; repoint `.gitmodules` URLs; `git submodule sync`.
  - verify: `git config -f .gitmodules --get-regexp url` shows only charlesangus; a fresh clone's `git submodule update --init` succeeds.
  - size: S

- [x] M775.P2.T6 — Route the lint tools through the fetch helper
  - files: `.github/workflows/checks.yml`
  - approach: shellcheck and actionlint via `fetch.py`; clang-format 21.1.8 via the mirrored wheel installed with `pip install --no-index <file>`.
  - verify: `actionlint` on checks.yml passes; checks.yml green on the PR.
  - size: M

- [x] M775.P2.T1 — Route fetch-assets.sh through the fetch helper
  - files: `tools/ci/local/fetch-assets.sh`; the asset cache `key:` lines in `.github/workflows/ci.yml`, `release.yml`, `remote-build.yml`, `nightly.yml`
  - approach: replace `clone_at_ref` calls and the ORT/CImg downloads with `python3 -I tools/ci/local/deps/fetch.py <name> <dest>`; the script's `*_SHA`/`*_URL` variables move into `pins-assets.json` (stamp files derived from the pins entry; `--check-pins` compares against it). CImg's version still comes from openfx-misc's Makefile: the pins entry records the expected version and fetch-assets.sh fails if they disagree. Every asset cache key hashes `fetch-assets.sh`, `deps/pins-assets.json` and `deps/fetch.py`.
  - verify: on this host, `NATRON_DEPS_MIRROR_ONLY=1 ASSETS_DIR=<scratch> tools/ci/local/fetch-assets.sh` completes its download steps; `--check-pins` exits 0.
  - size: M

- [x] M775.P2.T4 — Route the cmake and tooling fetches through the mirror
  - files: `cmake/FetchSlang.cmake`, `cmake/FetchGlslang.cmake` (absent if #649 has merged), `tools/ci/local/measure-link-memory.sh`
  - approach: Fetch*.cmake loop over the mirror URL then upstream with the same `EXPECTED_HASH`, honouring `NATRON_DEPS_MIRROR_ONLY`; measure-link-memory.sh fetches mold and LLVM through fetch.py.
  - verify: a `cmake -P` driver including each Fetch file with `NATRON_DEPS_MIRROR_ONLY=1` into a scratch dir succeeds; shellcheck clean.
  - size: M

**Verification gate:** first a remote gate with `--deps-mirror-only`, which forbids upstream fallback, on a fresh dev-image tag: it rebuilds the dev image, runs a cold `fetch-assets.sh`, builds and passes ctest. Then a second remote gate with upstream allowed passes. `mirror.py verify` is clean, `checks.yml` is green on the PR, and `grep -rnE "https?://" tools/ci/local/fetch-assets.sh tools/ci/local/Dockerfile tools/ci/local/*.sh cmake/Fetch*.cmake` lists no download URL outside `tools/ci/local/deps/pins-*.json`.
