# M775 - Build Download Mirror

Makes every pinned download a build needs come from project-owned storage first, so one upstream repo or account going away can't stop a build, as happened when `microsoft/onnxruntime` began returning 404. One pins file lists every external input with its integrity hash. A mirror tool copies each one into release assets on a new `charlesangus/natron-deps` repo. One fetch helper tries the mirror first, then upstream, and enforces sha256 on both. `fetch-assets.sh`, the dev-image Dockerfile and its helper scripts, `cmake/Fetch*.cmake`, the Docker base image, the git submodules and the lint tools all go through it.

## Scope

**In:**
- `tools/ci/deps/pins.json` (or similar): one entry per input — name, kind (`archive` | `git`), upstream URL (+ commit SHA for git), mirror asset name, sha256 of the mirrored file.
- `tools/ci/deps/fetch.py`: fetch an entry by name into a target dir, mirror first, upstream second, sha256 always; git entries fetch a mirrored snapshot tarball (with submodules) and fall back to the existing `clone_at_ref` behaviour.
- `tools/ci/deps/mirror.py`: maintainer tool (run with `gh` auth) that uploads any pin missing from `natron-deps` and records its sha256; `--verify` checks every mirror asset exists and matches.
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

## Phase 775.1: Pins, mirror and fetch helper

- [ ] M775.P1.T1 — Write the pins file and the fetch helper
  - files: `tools/ci/deps/pins.json` (new), `tools/ci/deps/fetch.py` (new), `tools/ci/deps/README.md` (new, short)
  - approach: collect every download listed in Scope with its current upstream URL/commit and sha256 (take hashes from where they are pinned today; compute CImg's). `fetch.py <name> <dest> [--extract]`: try `https://github.com/charlesangus/natron-deps/releases/download/<name>-<version>/<asset>`, then upstream, `--retry`-style retries per source, verify sha256 before moving into place, fail loudly listing both attempts. `NATRON_DEPS_UPSTREAM_ONLY=1` / `NATRON_DEPS_MIRROR_ONLY=1` env switches for testing. Stdlib only, runs with `python3 -I`, no third-party imports. Git entries: mirror snapshot tarball first; on miss, init+fetch the SHA (same as `clone_at_ref`), including submodules.
  - verify: unit-style self-test `python3 -I tools/ci/deps/fetch.py --self-test` covering a hash mismatch, a mirror miss falling back to upstream, and both failing (using `file://` URLs in a temp dir).
  - size: M

- [ ] M775.P1.T2 — Write the mirror tool and populate natron-deps
  - files: `tools/ci/deps/mirror.py` (new), `tools/ci/deps/pins.json` (mirror sha256s for git snapshots)
  - approach: `mirror.py upload [names…]` downloads each pin from upstream (archive) or builds a `tar.zst`/`tar.gz` of the pinned checkout with submodules and no `.git` (git), and uploads it as a release asset with `gh release create/upload --repo charlesangus/natron-deps`, then writes the snapshot's sha256 back into `pins.json`. `mirror.py verify` HEADs every asset and spot-checks hashes. Create the repo with `gh repo create charlesangus/natron-deps --public` if absent. ONNX Runtime's nupkg is mirrored from NuGet (M757 - ONNX Runtime Live Source). Downloads go into a fresh empty directory; nothing from them is executed.
  - verify: `mirror.py verify` reports every pin present and matching.
  - size: M

## Phase 775.2: Route every download through it

- [ ] M775.P2.T1 — Route fetch-assets.sh through the fetch helper
  - files: `tools/ci/local/fetch-assets.sh`
  - approach: replace `clone_at_ref` calls and the ORT/CImg `curl`s with `python3 -I tools/ci/deps/fetch.py <name> <dest>`; the script's own `*_SHA`/`*_URL` variables move into `pins.json` (keep the stamp files, now derived from the pins entry, and `--check-pins` comparing against `pins.json`). CImg's version still comes from openfx-misc's Makefile: `pins.json` records the version it expects and `fetch-assets.sh` fails if they disagree.
  - verify: in the container, with `NATRON_DEPS_MIRROR_ONLY=1` and a scratch `build/assets` copy, `fetch-assets.sh` completes; `--check-pins` exits 0.
  - size: M

- [ ] M775.P2.T2 — Route the dev-image downloads through the fetch helper
  - files: `tools/ci/local/Dockerfile`, `tools/ci/local/build-cycles.sh`, `tools/ci/local/build-moonray.sh`, `tools/ci/local/install-git-lfs.sh`, `cmake/FetchSlang.cmake`, `cmake/FetchGlslang.cmake`, `tools/ci/local/dev-image-tag.sh` (hash input list gains `tools/ci/deps/*`)
  - approach: `COPY tools/ci/deps/` into the build stage early and replace each `curl`/`wget`/`git clone` of a pinned input with `fetch.py`. MoonRay's super-repo and its `dreamworksanimation/` submodules become git pins mirrored as snapshots. `Fetch*.cmake` try the mirror URL first via a `file(DOWNLOAD)` list loop, with the same `EXPECTED_HASH`. Check `python3` exists in the base image before relying on it.
  - verify: `docker build` of the dev image in the container host with `NATRON_DEPS_MIRROR_ONLY=1` passed as a build arg succeeds (or, if the local image build is too slow, a remote `dev-image.yml` dispatch on the branch).
  - size: L

- [ ] M775.P2.T3 — Mirror the base image, submodules and lint tools
  - files: `tools/ci/local/Dockerfile` (`FROM`), `.gitmodules`, `.github/workflows/checks.yml`, `tools/ci/deps/pins.json`
  - approach: `docker pull` / `docker tag` / `docker push` (or `crane copy` if available) `aswf/ci-vfxall:2027-clang21.1` to `ghcr.io/charlesangus/ci-vfxall:2027-clang21.1`, make the package public, and `FROM ghcr.io/charlesangus/ci-vfxall@sha256:<digest>`. Fork `NatronGitHub/google-test`, `google-mock`, `SequenceParsing` to `charlesangus` (`gh repo fork --clone=false`), repoint `.gitmodules`, `git submodule sync`. `checks.yml`: shellcheck/actionlint via `fetch.py`; clang-format via `pip download`-mirrored wheel in `pins.json` installed with `pip install --no-index <file>`.
  - verify: `git submodule update --init` on a fresh clone uses only `charlesangus` URLs; `docker manifest inspect` of the digest succeeds unauthenticated; `actionlint` on `checks.yml` passes.
  - size: M

**Verification gate:** with `NATRON_DEPS_MIRROR_ONLY=1` set on the dispatch, which forbids upstream fallback, a remote gate passes. It rebuilds the dev image and runs a cold `fetch-assets.sh` (the asset cache is busted by the script edit). It also builds and passes ctest. A second remote run with upstream allowed also passes. `mirror.py verify` is clean, `checks.yml` is green on the PR, and `grep -rnE "https?://" tools/ci/local/fetch-assets.sh tools/ci/local/Dockerfile tools/ci/local/*.sh cmake/Fetch*.cmake` lists no download URL outside `tools/ci/deps/pins.json`.
