# Local CI reproduction

Before this directory existed, the only way to run Natron's test suite was to
push a commit and wait for a full cold build on GitHub Actions -- tens of
minutes per iteration. Debugging a crash meant pushing `ci(temp)` diagnostic
commits just to read a stack trace.

These scripts reproduce the CI build environment locally with a persistent
build tree, so a one-file edit rebuilds in seconds and `ctest`/`smoke_test.py`/
`gdb` run on demand instead of round-tripping through Actions.

Follow this file top to bottom from a clean clone and you'll reach a passing
`test.sh ctest`.

To build on GitHub Actions instead, and to choose local or remote per host
(`.local/build-mode`), see [`../remote/README.md`](../remote/README.md).

## Prerequisites

- A working Docker daemon. If you are inside a container yourself, the host
  needs something like sysbox so Docker can nest.
- Disk: the base image is ~13.9 GB (measured), and a debug build tree is
  ~4.1 GB.

## Git hooks

Install the project's pre-commit hook to auto-format staged C/C++ changes locally:

```shell
tools/install-git-hooks.sh
pip install --user --break-system-packages clang-format==21.1.8   # only without Docker
```

This prevents formatting issues from reaching CI, using the same `clang-format==21.1.8` the `format` job uses. The natron-dev
image already ships that pinned clang-format and `git-clang-format`, so nothing
needs installing inside the container.

The `pip install` line is only needed on hosts without Docker. When the host
lacks the pin and `docker info` succeeds, a commit that stages C/C++ re-runs
the hook inside the dev container through the main checkout's `devshell.sh`
(starting the container if needed, so the first such commit can be slow). It
runs in the same directory, as your user, with git's `GIT_*` variables
forwarded, so it formats and re-stages into the same index, including the
temporary one `git commit -a` and partial commits use, and from lane
worktrees too. Commits with no staged C/C++ never start the container. If
Docker is unreachable or the container can't run the hook, the hook fails with
the install instructions above.

## 1. Build the image

`Dockerfile` is `FROM aswf/ci-vfxall:2027-clang21.1`, and that base image
already ships everything CI's `dnf install` step provides. It adds three
layers: the Mesa relink (see "Mesa is relinked against the system LLVM"
below), the Slang toolchain (see "Slang layer" below). See the comments at the top of `Dockerfile` for the
full package-by-package breakdown, why this is `ci-vfxall` rather than
`ci-baseqt`, and the one documented gap (`extra-cmake-modules`, below).

You rarely need to build it yourself: `devshell.sh` pulls the published
image (next section) and only builds locally when the pull fails.

### Published image

CI publishes the image to GitHub Container Registry as
`ghcr.io/charlesangus/natron-dev:<content hash>`. The package is public, so
pulling needs no login. The tag is the first 16 hex characters of a SHA-256
over `tools/ci/local/Dockerfile`, `cmake/FetchSlang.cmake`,
`tools/ci/local/install-git-lfs.sh`,
`tools/ci/local/build-cycles.sh` and `tools/ci/local/build-moonray.sh`, the files
that decide the image's contents, so an unchanged image is published once and
every checkout with the same files resolves to the same tag.
`tools/ci/local/dev-image-tag.sh` is the single definition of that tag; `devshell.sh` and the workflows all call it:

```
tools/ci/local/dev-image-tag.sh
```

`.github/workflows/dev-image.yml` ensures the content-hash tag exists on
every run, building and pushing the image when it is missing. Only a run whose
caller ref is `main` (and that is not a pull request) moves `:latest`, and it
does so whether or not that run built the hash tag; any other run leaves
`:latest` alone. The workflow is reusable through `workflow_call`, which
`ci.yml` and `remote-build.yml` do first, so CI and remote builds run inside the published image
(`container:` jobs), and it can be dispatched by hand with
`gh workflow run dev-image.yml --ref <branch>`.

`devshell.sh` resolves the image through `dev-image-tag.sh`. When the
container does not exist yet and the image is not present locally, it runs
`docker pull`; if the pull fails (offline, or a Dockerfile change that is
not yet published) it falls back to `docker build` of
`tools/ci/local/Dockerfile` under the same tag. It then also tags the image
`natron-dev:2027-clang21.1`, the name older commands use. The image is only
resolved when the container is created, and a running container is never
touched. To force the fallback by hand:

```
DOCKER_BUILDKIT=1 docker build --build-arg BUILDKIT_INLINE_CACHE=1 \
  --cache-from ghcr.io/charlesangus/natron-dev:latest \
  -f tools/ci/local/Dockerfile -t "$(tools/ci/local/dev-image-tag.sh)" tools/ci/local/
```

Published images carry inline build cache and both builds pass `:latest` as
`--cache-from`, so a Dockerfile change rebuilds only from the first changed
layer on. Keep the slow layers (Cycles, MoonRay) early in the Dockerfile and
put frequently edited steps after them. A missing or cache-less `:latest`
only produces a warning and a full build.

After a Dockerfile change (or a pull of a newer tag), run
`tools/ci/local/devshell.sh --recreate` to pick the new image up, and only
when no build is running in that container (see "Checking syntax before a
build" for why). The `.ccache` dir and `HOME` volume survive that.

### MoonRay layer

`tools/ci/local/build-moonray.sh` builds DreamWorks' MoonRay and its Hydra
render delegate, hdMoonray, CPU only, against the image's own USD, TBB, Boost,
Embree, OpenVDB, OpenImageIO, OpenEXR and OpenImageDenoise, and installs them
into `/opt/moonray`. The build applies no patches: it takes the forked super-repo from the
`openmoonray` entry of `tools/ci/local/deps/pins-image.json` (fields `repo`,
`commit`, `version`, `asset`, `sha256`, `submodules`, `submodule_commits`),
fetched with `tools/ci/local/deps/fetch.py`, mirror first (snapshot release
asset on `charlesangus/natron-deps`) and upstream second, with the sha256
enforced on both. The image tag is derived from `pins-image.json`, so a new pin
gives a new tag. The ISPC compiler is a checksummed release binary used for the
build only. The image's `SOURCE` file lists every repo's URL and commit. It is
one of the image's two slowest layers and sits right after the Cycles layer,
which changes less often, so a MoonRay change leaves the Cycles layer cached.
See `tools/ci/local/deps/README.md` for the entry schema.

The Natron changes live in forks:

- `charlesangus/openmoonray`, the super-repo: drops six unused subdirectories
  and the unpublished `materialx_shaders` submodule, and points its submodules
  at the forks below.
- `charlesangus/arras4_core`, `charlesangus/moonray` and
  `charlesangus/mcrt_dataio`: the build fixes Natron needs.
- `charlesangus/hdMoonray`: the same, and it also reads the `moonray` material
  render context.

To move the pin:

1. Commit on a branch of the fork and push it. For a submodule fork, push it
   before the super-repo, so the super-repo never references a commit that is
   not published.
2. In `charlesangus/openmoonray`, bump the submodule's gitlink, commit and push
   that branch.
3. In `pins-image.json`, set the `openmoonray` entry's `commit` to the new
   super-repo SHA and each changed submodule's SHA in `submodule_commits` (full
   40-character SHAs). Set a new `version` and `asset` (the first 12 characters
   of the commit, with `-N` for a corrected snapshot of the same commit).
4. Run `python3 -I tools/ci/local/deps/mirror.py --snapshot-only openmoonray
   <empty dir>` and put the sha256 of the tarball it builds into `sha256`.
5. Run `python3 -I tools/ci/local/deps/mirror.py upload openmoonray` to
   publish the snapshot to the mirror.
6. Commit the pin change and dispatch `dev-image.yml` to build the image for the
   new tag.

The prefix is relocatable and is never put on the loader path: MoonRay's
libraries carry `$ORIGIN` RUNPATHs and link the image's `/usr/local/lib`
copies, which the script checks (no unresolved library, no library in two
versions, nothing in `/opt/moonray/lib64` shadowing an image library). Natron
finds the prefix at start-up (`Engine/AppManager.cpp`, the CMake cache variable
`NATRON_MOONRAY_PREFIX`) and points `PXR_PLUGINPATH_NAME`, `RDL2_DSO_PATH`,
`ARRAS_SESSION_PATH` and `PATH` (for `execComp`) at it;
`tools/release/stage-bundle.sh` copies it into the bundle as `moonray/`.
MoonRay's plug-ins keep upstream's priority 99. USD defaults to the delegate
with the lowest priority, so Storm (0) stays the default and MoonRay is only
used when asked for by id.

### Slang layer

The GPU targets need `slangc` at configure time. The `Dockerfile` bakes it
in, at the release and SHA-256 sum that `cmake/FetchSlang.cmake` pins:

- `SLANG_ROOT=/opt/slang` holds the Slang release; only `bin/slangc` and
  `include/slang-cpp-prelude.h` are used.

`SLANG_ROOT` is set in the image, and `FetchSlang.cmake` uses the tree it
points at instead of downloading into `.natron-deps/`. Outside the image (a
bare host, say) it still downloads the pinned release into `.natron-deps/`,
which is gitignored. glslang is not part of the image: `fetch-assets.sh`
builds it into `build/assets/glslang`.

The Slang pin therefore lives in two places, `FetchSlang.cmake` and the
`Dockerfile`'s `ARG NATRON_SLANG_VERSION` / `NATRON_SLANG_SHA256`. The drift
check compares them and exits non-zero, naming the variable, when they differ. It reads
files only and needs no network or Docker:

```
tools/ci/local/check-image-pins.sh
```

It runs as the "Slang pins match local image" step of
`.github/workflows/checks.yml`, so a PR
that bumps one side without the other fails. Bump both together; the
content-hash tag then changes and the next CI run publishes a new image.

### Cycles layer

The image carries the Cycles Hydra render delegate, CPU devices only.
`tools/ci/local/build-cycles.sh` fetches the project's Cycles fork,
`charlesangus/cycles` branch `natron/deep-5.2` (upstream `blender/cycles`
v5.2.0 plus the deep EXR output and traced-lens camera commits first published
at `Niik-l/cycles`), at the repository, commit and SHA-256 of the
`Dockerfile`'s `ARG NATRON_CYCLES_REPO` / `NATRON_CYCLES_COMMIT` /
`NATRON_CYCLES_SHA256` pin, builds only the
`hdCycles` target against the image's own USD, OpenImageIO, OpenEXR, TBB,
Embree and OpenImageDenoise, and installs it into USD's plug-in directory:

- `/usr/local/plugin/usd/hdCycles.so`
- `/usr/local/plugin/usd/hdCycles/resources/plugInfo.json`
- `/usr/local/plugin/usd/hdCycles/LICENSE`
- `/usr/local/plugin/usd/hdCycles/SOURCE` (repository, commit and licences)

Cycles is Apache-2.0. The branch's two deep-sample headers from Blender
(`src/session/IMB_deep_sample*.hh`) are GPL-2.0-or-later. `SOURCE` records both.

USD discovers it there like `hdStorm`, so neither Natron nor its tests set
`PXR_PLUGINPATH_NAME`, and `tools/release/stage-bundle.sh` ships it with the
rest of `plugin/usd`. The script fails the image build when the delegate links
a library from outside the image's prefixes, links epoxy, or pulls in two
versions of one library. It is one of the image's two slowest layers (the CPU
kernels), so it sits first after `FROM`; a change to any later layer reuses it from a local
layer cache, but a CI runner without that cache rebuilds it with every image.

`NATRON_CYCLES_OIDN=OFF` builds without the OpenImageDenoise denoiser, which
removes OpenImageDenoise (about 45 MB compressed) from the AppImage.

To bump Cycles, push the new commit to the fork's branch, set it as
`NATRON_CYCLES_COMMIT`, then set the SHA-256 of
`<NATRON_CYCLES_REPO>/archive/<commit>.tar.gz`.

### If the pull fails partway through

In network-restricted environments, Docker Hub's blob CDN
(`production.cloudfront.docker.com`) can be unreachable even when the
registry API works, so `docker pull`/`docker build` authenticates and then
fails on the first blob. Workaround, verified to give a byte-identical image:

```
docker pull mirror.gcr.io/aswf/ci-vfxall:2027-clang21.1
docker tag mirror.gcr.io/aswf/ci-vfxall:2027-clang21.1 aswf/ci-vfxall:2027-clang21.1
```

Then re-run the `docker build` above; it will resolve `FROM` locally.

## 2. Fetch test assets (one time)

Prepares `build/assets/`: downloads the OCIO configs, and **builds** four OFX
plugin bundles from source at pinned SHAs -- `IO.ofx`, `Misc.ofx`, `CImg.ofx`
and `Arena.ofx` -- along with the dependency libraries (lcms2, libzip,
ImageMagick) `Arena.ofx` needs. Idempotent -- a second run is instant, it
skips anything already present and matching the pins.

The OFX plug-ins the metadata tests drive are built with Natron itself, into
`Tests/TestPlugins` under the build directory, which the test binaries add to
`OFX_PLUGIN_PATH` on their own. The script deletes the OpenFX metadata example
bundles, and the `build/assets/TestPlugins/` directory, that older assets
directories and caches still hold.

```
tools/ci/local/fetch-assets.sh
```

The plugins are built rather than downloaded because the only bundle
published upstream is an Ubuntu 22 build that cannot load on Rocky 9 (it
needs `GLIBCXX_3.4.30`, and links OCIO 1 / OIIO 2.2 / OpenEXR 2.5). The
`aswf/ci-vfxall` image ships OCIO, OIIO, OpenEXR, OpenFX and LibRaw, so the
bundles are built against the container's own libraries instead. SeExpr is
built too (ASWF ships none) and linked statically, so the resulting `IO.ofx`
is self-contained. `Arena.ofx` gets there a different way: its dependencies
are staged into a `Libraries/` directory at the bundle root, which its
existing `RUNPATH` already resolves to. Either way, nothing here or in
`test.sh` needs an `LD_LIBRARY_PATH`. See the header of `fetch-assets.sh` for
the full reasoning and the pinned SHAs.

First run costs a few minutes of compiling; CI caches the result (see the
"Cache test assets" step in `ci.yml`), keyed on `fetch-assets.sh`'s hash so
that bumping a pin correctly invalidates it.

## 3. Build

```
tools/ci/local/build.sh [debug|release|fast] [--tests] [--reconfigure] [--no-ccache-stats]
```

`build.sh` prints the resolved preset, `CMAKE_BUILD_TYPE`, compile flags and
whether debug info is on at the start of every run, so you can confirm what
you are about to build.

**`debug`** (default) -- `build/debug`, `-DCMAKE_BUILD_TYPE=Debug`, compiled
with `-O0 -g -DDEBUG`. Assertions are live: `NDEBUG` is not defined, and
`CMakeLists.txt` strips the `NDEBUG` that the installed Shiboken6 package
exports as an interface definition, which would otherwise silence `assert()`
in every target linking it. Unoptimised, so it runs slowest. Reach for it when
iterating on a single file or chasing a bug where you want assertions and a
debugger-friendly binary.

**`release`** -- `build/release`, no explicit `-DCMAKE_BUILD_TYPE`, so
`CMakeLists.txt` defaults it to `RelWithDebInfo`: `-O2 -g -DNDEBUG`. This
matches CI's release job exactly and is the slowest to build. Use it for
anything you'd ship, profile, or compare against CI.

**`fast`** -- `build/fast`, `-DCMAKE_BUILD_TYPE=Release` with
`CMAKE_C_FLAGS_RELEASE` and `CMAKE_CXX_FLAGS_RELEASE` overridden to
`-O1 -DNDEBUG`: no `-g`, no `-DDEBUG`. Release semantics, so it packages and
runs under llvmpipe like `release` does, at roughly half `release`'s compile
time. Use it for UI/UAT checkpoints where render performance doesn't matter.
It is not a CI configuration.

`fast` builds without the gtest suite (`NATRON_BUILD_TESTS=OFF`) unless
`--tests` is given, so a UI edit does not relink the large Tests binary.
`--tests` is for `fast` only; `debug` and `release` always build tests. The
requested value is passed on every configure, and a cached value that differs
forces a reconfigure.

`--no-ccache-stats` skips the `ccache -s` summary printed at the end.

Configure only runs once, when `CMakeCache.txt` doesn't exist yet; pass
`--reconfigure` after editing `CMakeLists.txt` or similar to force it again.
This is also what re-execs you into the dev container (see "Getting a
shell" below) -- you don't need to start one yourself first.

`ninja` parallelism defaults to the smaller of `nproc - 1` and the memory
available where the compiler runs divided by 2 GiB, at least 1. That memory is
the smaller of `MemAvailable` and the container's cgroup limit (the cap
`memcap.sh` applies, including `NATRON_DEV_MEMORY`). The build banner names the
source. It is overridable via `NATRON_BUILD_JOBS`, e.g. `NATRON_BUILD_JOBS=2 tools/ci/local/build.sh` -- useful when a runner's
core count shouldn't dictate memory pressure.

Concurrent links are limited by a ninja pool, since the large test executables
(Tests, GuiTests) link at about 1 GB each in debug and several at once get
OOM-killed. Its default is total memory (the smaller of `MemTotal` and the cgroup
limit, so it does not drift with `MemAvailable`) divided by 6 GiB, at least 1
and at most the compile job count; the banner prints it next to the compile
jobs. Override it with `NATRON_LINK_JOBS=<n>`. The depth is baked into the
generated build files, so a changed value (including a changed derived one)
reconfigures the tree.

Every translation unit known to peak above 2 GB (the OpenVDB, Pyro, tracker and
heavier USD sources) compiles in a second ninja pool, `natron_heavy` (CMake 4.2+
for per-source pools); `natron_pool_heavy_sources` in each directory's
`CMakeLists.txt` lists them. Its default is the same memory-derived value as the
link pool; override it with `NATRON_HEAVY_COMPILE_JOBS=<n>`.

The pool cannot stop a source above 5 GB (`natron_pool_huge_sources`:
`Geo/GeoVDBConvert.cpp`, `Nodes/Geometry/VDBAnalysis.cpp`, `Gui/SceneViewport.cpp`)
running beside another pooled one. With `NATRON_COMPILE_MEMORY_LOCK=1` (set in CI)
the build configures `-DNATRON_COMPILE_MEMORY_LOCK=ON`, CMake writes
`build/<preset>/natron-compile-weights.tsv` from the two lists, and
`tools/ci/tu-memory-launcher.sh` (in the compiler launcher chain) makes every
listed compile take `flock` tokens from a two-token semaphore in the build
directory first: a huge source takes both, a heavy one takes one. A compile
waiting for a token still occupies its ninja slot. The huge sources also build
with `-fno-var-tracking-assignments` at RelWithDebInfo under GCC, in every build,
since it cuts their memory without changing the generated code.

Under `CI` the build also logs memory every 30 s and writes each compile's peak
RSS to `build/<preset>/tu-memory.tsv`.

Edits to `Global/Enums.h` or `Global/GlobalDefines.h` recompile essentially
every translation unit (~380 objects); batch such changes rather than
touching them mid-iteration. When a rebuild looks bigger than it should,
`ninja -d explain -n` in the build directory names the input that dirtied
each target.

### Checking syntax before a build (`syntax-check.py`)

```
tools/ci/local/syntax-check.py [--root <checkout>] [--base <ref>] [--compdb <path>] [<file> ...]
```

Runs `-fsyntax-only` on translation units inside the dev container (three at
a time) with the flags from the main checkout's `build/fast` compile DB, so
it needs one `build.sh fast` first. Use it before a remote build, where one
failing TU costs a full build cycle. Files are relative to `--root` (default:
the current checkout, e.g. a worktree). With no files it checks what changed
since `--base` (default: the merge base with `origin/main`), including
uncommitted and untracked files. A header is checked through its `.cpp`.
Results are `OK`, `FAIL` (with the error lines), `NO-COMMAND` or
`SKIPPED (header, no owner)`. The exit status is non-zero on any `FAIL` or
`NO-COMMAND`.

A TU missing from the DB, such as a new test, borrows the command of a DB
entry in the same CMake directory (its own directory or a parent that
shares the nearest `CMakeLists.txt`), never across a top-level directory or
into a nested CMake project. A new `Tests/*.cpp` gets the `Tests` target's
flags, including `-I Tests` and `-I libs/xxhash`.

The compile DB can be stale for a TU: its CMake directory may be new to the
DB, or its `CMakeLists.txt` may differ from the checkout's, so the target
that owns the TU is not in the DB. Borrowing a sibling's flags would then be
wrong, so the script instead configures `build/syntax` in the checked
checkout (same `fast` flags, tests on) and checks the TU against that
database. This reconfigure is also refused while `ninja` runs in the
container.

TUs under `Engine/Gpu/`, or that include a generated kernel header
(`GpuKernels.inc`, `*_spirv.h`), need a DB that knows the current kernels. If
the DB predates the last change to `Engine/Gpu/Kernels/` or
`Engine/Gpu/CMakeLists.txt`, the script configures `build/syntax` in the
checked checkout with the `fast` flags and builds only the kernel-header
targets (about 30 s cold, a few seconds after that). It refuses while `ninja`
runs in the container, and fails, naming the header, if a generated header is
still missing. A GPU-era tree is therefore checked without a prior
`build.sh` of that tree and without hand-written stub kernel headers. Inside
the dev image the Slang tree comes from `SLANG_ROOT`; elsewhere a worktree reuses the main checkout's
`.natron-deps` instead of downloading a second copy. `NATRON_DEV_CONTAINER`
picks the container.

The dev container is single-tenant: run one build per container at a time. A
`build.sh` or `ninja` running there while another build, a second
`syntax-check.py` reconfigure or a `--recreate` starts gives slow, flaky
results that look exactly like compile errors. Give a second lane its own
container with `NATRON_DEV_CONTAINER` (see "Where things live").

## 4. Test

```
[NATRON_CTEST_JOBS=<n>] \
  [GTEST_SHUFFLE=1 GTEST_RANDOM_SEED=<n> GTEST_REPEAT=<n>] \
  tools/ci/local/test.sh <ctest|smoke|startup> [debug|release|fast] [--gdb]
```

- `ctest` runs against the build dir. By default (`NATRON_CTEST_JOBS` unset)
  that is the serial `ctest -V`; PR CI sets `NATRON_CTEST_JOBS=4`, which runs
  `ctest -j 4 --output-on-failure`. There is one ctest entry per gtest suite
  (named `<Suite>`), not per case; to run one case, call the test binary with
  `--gtest_filter=Suite.Case`.
- `smoke` locates the built `NatronRenderer` and runs
  `tools/ci/smoke_test.py` through it. This script only exists on branches
  that carry the M2-era `tools/ci/smoke_test.py` addition -- it is not on
  `RB-2.6`, and `test.sh` will tell you plainly and exit if it's missing on
  your checkout.
- `startup` starts the built `App/Natron` under a GLX-capable Xvfb on software
  GL (`Tests/gui/run-gui-test.sh Tests/gui/debug_startup.py`) and fails unless
  the main window is exposed. Run it against `debug`: that build arms the
  floating-point traps for the whole process, which Mesa's llvmpipe trips
  while compiling its shaders unless the GL init path disarms them around the
  driver calls, and no ctest case ever starts the GUI. A SIGFPE shows up as
  exit status 136. `check-startup.sh` cannot take this role, as it needs a
  staged bundle and a debug build is not packaged in the container.
- `NATRON_CTEST_JOBS` (`ctest` only) is how many cases run at once, all as
  clients of the one Xvfb server. Unset or 1 is the serial `ctest -V` run.
  Above 1 only failing cases' output is printed as each finishes; the full
  output of every case is in `Testing/Temporary/LastTest.log`. Cases that
  assert a wall-clock bound run alone (`Tests/SuiteProperties.cmake`). It is
  forwarded into the container when set. When the parallel run fails,
  `test.sh` then re-runs just the failed cases serially with
  `ctest --rerun-failed -V`, so their complete output (including assert
  text that parallel output hides) is in the log. If the parallel run
  exited 8 and the re-run exits 0 with every failed case passed, the step
  passes and each such case is listed as "passed only on retry". Otherwise
  the exit status stays that of the parallel run, and under `GTEST_SHUFFLE`
  or `GTEST_REPEAT` the re-run is diagnostic only.
- `GTEST_SHUFFLE`, `GTEST_RANDOM_SEED` and `GTEST_REPEAT` (`ctest` only) are
  read by gtest itself; ctest passes its environment on to every suite
  process. `GTEST_SHUFFLE=1 GTEST_RANDOM_SEED=<n>` runs the cases within each
  suite in a fixed shuffled order, to flush out leaks between cases;
  `GTEST_REPEAT=<n>` runs each suite n times. Each ctest entry is one suite,
  so the shuffle never crosses suites. All three are forwarded into the
  container when set.
- `--gdb` applies only to `smoke` (`ctest` runs many binaries, not one): it
  runs the target under
  `gdb -batch -ex run -ex "thread apply all bt" -ex bt --args <binary> ...`
  so a crash gives you an immediate backtrace instead of a bare exit code.
  This is the whole point of this script -- it replaces a
  `ci(temp)`-diagnostic-commit-and-push cycle with something that runs
  locally in seconds. Worked example, produced in seconds where this
  previously took a push-and-wait cycle:

  ```
  $ tools/ci/local/test.sh smoke --gdb
  ...
  Program received signal SIGSEGV, Segmentation fault.
  0x00000000007d60a9 in Natron::getFBConfigAttrib (glxInfo=0xa865960,
      fbconfig=<error reading variable: Cannot access memory at address 0x0>,
      attrib=32785) at Engine/OSGLContext_x11.cpp:433
  ```

## 5. Package (tarball + AppImage)

```
tools/ci/local/package.sh [debug|release|fast]
```

Stages the built tree (`stage-bundle.sh`) and packages it into a `.tar.xz`
and an AppImage, landing both -- plus their `.sha256` files -- in
`<build-dir>/artifacts/`, e.g. `build/release/artifacts/`. This is the local
equivalent of `release.yml`'s "Stage bundle" / "Create tarball" / "Create
AppImage" steps, which only run on a tag push and drop their output in
`/tmp/artifacts` instead of the build tree. Defaults to `release` (packaging
a debug build is rarely useful, but supported).

## 6. Verify a release bundle starts outside the dev container

`tools/release/stage-bundle.sh` already runs `check-relocatable.sh` and
`check-startup.sh` on every bundle it stages, and `make-appimage.sh`/
`make-tarball.sh` refuse to package a bundle that fails either. All three of
those, though, run inside whatever container staged the bundle -- your
`natron-dev` container locally, `aswf/ci-vfxall` in `release.yml` -- and that
container has the entire ASWF/Conan VFX stack, Qt's xcb dependencies, and a
matching Python installed system-wide. A bundle that is missing a RUNPATH, or
that should have shipped a library itself but didn't, can therefore still
start there and pass both checks, because the container silently stands in
for whatever the bundle failed to ship. That is how missing RUNPATHs, an
absent xcb stack, no Python stdlib and no OFX plugins each reached a built
artifact before anyone thought to check; the worst of them shipped a bundle
whose own older `libstdc++.so.6` shadowed the host's, breaking the host's
Mesa driver in a way that only ever showed up on a real desktop.

```
tools/release/check-startup-container.sh <staging-dir>
```

This runs the same `check-startup.sh`, completely unmodified, inside a
throwaway `debian:12` container (`tools/release/container/Dockerfile`) that
has never had Natron's dependencies installed -- only `Xvfb` and the small
set of libraries `tools/release/excludelist.txt` says the bundle is entitled
to expect from the host (fontconfig, X11/GLX, Mesa's software rasteriser,
glib, D-Bus). It fails there the same way it would on a user's machine, and
passes only when the bundle is genuinely self-contained. Needs Docker on the
host; the image is ~a few hundred MB and builds once, then is reused.

Run it against `/tmp/natron-stage` after `stage-bundle.sh`, or against
`squashfs-root`/the extracted tarball after `make-appimage.sh`/
`make-tarball.sh` -- anywhere `check-startup.sh` itself would accept.

## Getting a shell

```
tools/ci/local/devshell.sh
```

With no arguments this drops you into an interactive shell in the persistent
dev container, creating it on first use. With arguments it runs a command
inside the container and propagates its exit code -- that's how `build.sh`
and `test.sh` reach the container themselves; you don't need to run
`devshell.sh` before them.

## Running the GUI (X11 forwarding)

`devshell.sh` forwards `DISPLAY` and mounts `/tmp/.X11-unix` into the
container, and passes through `/dev/dri` (with the host's `render`/`video`
group GIDs) when present, so `./build/debug/App/Natron` can open a window on
your host's X server. On the host you may need to allow local Docker clients
to connect first: `xhost +local:docker`.

GPU passthrough only covers Mesa (Intel/AMD) via `/dev/dri`; an NVIDIA GPU
needs `nvidia-container-toolkit`'s `--gpus`, which this script doesn't set up.

**Mesa is relinked against the system LLVM.** The base image's
`ld.so.conf` and `LD_LIBRARY_PATH` both put `/usr/local/lib` (the Conan
clang toolchain's `libLLVM.so.21.1`, built without the AMDGPU target) ahead
of `/usr/lib64` (the system `libLLVM.so.21.1` Mesa was built against), so
unmodified, RADV and radeonsi fail with `undefined symbol:
LLVMInitializeAMDGPUTargetInfo` and only llvmpipe/lavapipe work. Neither
reordering the search path (Qt then picks up the wrong FreeType) nor a
global `LD_PRELOAD` (clang itself links the `/usr/local` copy, so it would
swap the compiler's LLVM) fixes this cleanly. Instead, the `Dockerfile`
rewrites the `NEEDED libLLVM.so.21.1` entry of every Mesa library that has
one (`libgallium`, `libvulkan_radeon`, `libvulkan_lvp`, `libOSMesa`) to the
absolute path `/usr/lib64/libLLVM.so.21.1` with `patchelf`. The dynamic
linker opens a slash-containing `NEEDED` by that exact path, so Mesa always
gets the system LLVM and nothing else's search order changes. CI and remote
build jobs run in the same published image, so they carry the relink too;
llvmpipe (under `xvfb-run`) runs on the system LLVM 21.1.8 rather than the
toolchain one.

A `natron-dev` image built from an older checkout lacks the relink; get the
current image (step 1) and `--recreate` the container. `readelf -d
/usr/lib64/libvulkan_radeon.so | grep LLVM` inside it shows the absolute
path when the relink is present.

## GPU container (Vulkan on the host GPU)

```
tools/ci/local/devshell.sh --gpu                      # shell in natron-dev-gpu
tools/ci/local/devshell.sh --gpu <cmd> [args...]
NATRON_DEV_GPU=1 tools/ci/local/build.sh release     # build there
NATRON_DEV_GPU=1 tools/ci/local/test.sh ctest release
```

`--gpu` (or `NATRON_DEV_GPU=1`, which is what `build.sh`/`test.sh` pick up,
since they re-exec through `devshell.sh` without flags) uses a separate
container, `natron-dev-gpu` (still overridable via `NATRON_DEV_CONTAINER`),
from the same image, sharing the repo bind mount and `.ccache`, with its
own `natron-dev-gpu-home` volume. On top of the normal container it:

- refuses to start unless some `/dev/dri/renderD*` is readable and writable
  by the invoking user, rather than silently falling back to lavapipe;
- on a host with `/dev/nvidiactl` whose Docker daemon has the `nvidia` runtime
  (nvidia-container-toolkit), creates the container with `--runtime=nvidia`
  and `NVIDIA_VISIBLE_DEVICES=all`,
  `NVIDIA_DRIVER_CAPABILITIES=compute,graphics,utility,display`, so the host
  driver, its Vulkan ICD and its EGL vendor file are injected alongside the
  `/dev/dri` passthrough. Inside, `nvidia-smi -L` lists the NVIDIA GPUs and the
  Vulkan device list shows them ahead of llvmpipe. No `VK_*` or
  `__EGL_VENDOR_LIBRARY_DIRS` override is needed.

A container keeps the runtime it was created with, so an existing `--gpu`
container must be recreated to pick up the NVIDIA runtime: pass `--recreate`
(caches are kept) or use a fresh name, e.g.
`NATRON_DEV_CONTAINER=natron-dev-m91-gpu`.

On an AMD RX 7900 XTX host, the Vulkan device list inside it is:

```
[0] AMD Radeon RX 7900 XTX (RADV NAVI31)   driver radv, Mesa 25.2.7
    queue family 0: graphics|compute|transfer|sparse
    queue family 1: compute|transfer|sparse (x4)
    queue family 2: video-decode
    queue family 3: transfer|sparse [transfer-only] (x2)
    queue family 4: sparse
[1] llvmpipe (LLVM 21.1.8, 256 bits)
```

To force lavapipe in that container, select its ICD alone:
`VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json`.
The image has no `vulkaninfo`; list devices with a small Vulkan program.

**Host requirement: render node permissions after a reboot.** The render
node must be openable by the uid the container runs as. With a
user-namespaced Docker daemon, the host's `render`/`video` groups do not map
into the namespace, so the node appears as `nobody:nogroup` (uid 65534) and
the `--group-add` GIDs do not help; only the "other" permission bits count.
Make it world-accessible with a udev rule on the host, e.g.
`/etc/udev/rules.d/70-dri-render.rules`:

```
KERNEL=="renderD*", SUBSYSTEM=="drm", MODE="0666"
```

then `sudo udevadm control --reload && sudo udevadm trigger -s drm` (or
reboot). Without it, a manual `chmod 666 /dev/dri/renderD128` works until
the next reboot, after which `--gpu` refuses to start again. Note this
grants every local user access to the GPU's render node.

## Memory cap

Every container `devshell.sh` makes (normal, `--gpu`, lane) is capped at 75%
of the Docker daemon's memory, keeping at least 4 GiB back for the host. Swap
is capped at the same value, so a build, test or render that outgrows the cap
is OOM-killed inside the container (exit 137, `docker inspect -f
'{{.State.OOMKilled}}'` says `true`) instead of swapping the host until it
stops responding. `tools/ci/local/memcap.sh` holds the rule:

```
tools/ci/local/memcap.sh --mib --docker     # the cap on this host, in MiB
NATRON_DEV_MEMORY=12g tools/ci/local/devshell.sh   # a different cap
NATRON_DEV_MEMORY=0 tools/ci/local/devshell.sh --recreate   # no cap
```

`NATRON_DEV_MEMORY` takes a whole number with an optional `b`/`k`/`m`/`g`
suffix and nothing else; a literal `0` turns the cap off, and a nonzero value
that rounds to 0 MiB (such as `512k`) is rejected. On a host with under 8 GiB
the default is half its memory rather than 75%, since the 4 GiB reserve would
leave next to none.

The cap follows the host, so no host needs its own setting. An existing
container picks up a new or changed cap the next time `devshell.sh` runs,
without `--recreate`. Removing the cap does need `--recreate`.

Work that does not go through `devshell.sh` gets the same cap this way:

- a hand-rolled container: add `$(tools/ci/local/memcap.sh --docker-args)`
  to the `docker run` line (`tools/gpu-spike/run-bench.sh` does this);
- a host-native run, such as an AppImage render or `GpuTests` on the host:
  prefix it with `tools/ci/local/memcap.sh`, which runs it in a systemd
  user scope with `MemoryMax` and `MemorySwapMax=0`. Where there is no
  systemd user session (macOS, inside a container) it runs the command
  uncapped and prints a warning.

## Worktree lanes

A git worktree under `.worktrees/<id>/` has none of the untracked state the
main checkout has built up. `worktree-init.sh` bootstraps it from the host:

```
tools/ci/local/worktree-init.sh [--skip-assets] [<worktree-path>]
```

`<worktree-path>` defaults to the current checkout. Each step does nothing
when its result is already there, so it is safe to re-run:

1. `git submodule sync` and `git submodule update --init --recursive`
   (nested submodules included), only when one is missing or out of date.
2. `fetch-assets.sh` into the worktree's own `build/assets/`, skipped when
   the plugin stamp matches the pins and the bundles exist. `--skip-assets`
   leaves this step out, because `fetch-assets.sh` compiles plugins in the
   shared dev container and a caller may not want to start a build there.
3. `.natron-deps` linked to the main checkout's copy (not needed in the main
   checkout itself).

It prints a summary of what it did, what was already present, and notes. It
never builds Natron.

`build.sh` runs `git submodule update --init --recursive` on the host on every
invocation, which resets each submodule to the commit the superproject
records and so discards a pinned `libs/OpenFX` fork branch. After checking
that branch out, set `NATRON_SKIP_SUBMODULE_UPDATE=1`:

```
NATRON_SKIP_SUBMODULE_UPDATE=1 tools/ci/local/build.sh fast
```

`build.sh` then skips the update and only checks that `Tests/google-mock`,
`Tests/google-test`, `libs/OpenFX` and `libs/SequenceParsing` are checked
out, failing and naming the first one that is not.

## RADV GL display for GUI checks

`xvfb-run` only provides llvmpipe for GL. Its device and driver UUIDs never
match the RADV Vulkan device, so the GL/Vulkan hand-off can only reach the
Readback rung there; the zero-copy rungs need a display whose GL is also
served by RADV. `GlInteropQt` (in `tools/gpu-spike`) prints which rung a given
display reaches: `best`, the `missing` extensions, and a checksum line
(`RESULT best=... checksum=... PASS`). Candidate recipes, in the order to try
them:

1. An existing desktop session on the AMD GPU (`DISPLAY` or
   `WAYLAND_DISPLAY` already set, `QT_QPA_PLATFORM` unset or `xcb`).
2. A headless compositor with a GL renderer:
   `weston --backend=headless --renderer=gl --socket=natron-gl &`, then
   `QT_QPA_PLATFORM=wayland WAYLAND_DISPLAY=natron-gl <binary>`.
3. Xorg with a dummy or modesetting config bound to the AMD card, then
   `DISPLAY=:N <binary>`.

On hosts whose `LD_LIBRARY_PATH` carries another application's Qt, run
AppImages and binaries as `env -u LD_LIBRARY_PATH <binary>`, otherwise that Qt
shadows Natron's.

The host has no Qt6, so the probe built in the container cannot start there.
Pack it with the container's Qt first, then run the check on the host from a
terminal in the desktop session:

```
tools/gpu-spike/make-probe-bundle.sh
tools/gpu-spike/desktop-handoff-check.sh --glinterop build/gpu-spike/probe-bundle.tar.gz
```

The bundle (`build/gpu-spike/probe-bundle/`, also accepted as a directory)
carries Qt6, the Qt `xcb` platform and GLX integration plugins, a `qt.conf`, and
an `$ORIGIN` RUNPATH; GL, EGL, Vulkan, DRM and libc come from the host. The
container's Qt has no Wayland platform plugin, so a Wayland session is probed
through XWayland (`xcb`). The check runs the probe under `xcb` and/or `wayland`,
records the GL renderer and Vulkan device, and writes `handoff-report.txt`
(first line `VERDICT ...`) plus raw logs into `--out` (default: a new temp
directory). It warns when the GL renderer is not radeonsi.

Confirmed recipe: not yet recorded.

## Where things live, and how to reset them

| What | Where | Reset |
|---|---|---|
| Build tree | `build/debug`, `build/release`, `build/fast` (gitignored) | delete the directory |
| Packaged artifacts | `build/<type>/artifacts` (gitignored) | delete the directory |
| Test assets | `build/assets` (gitignored) | delete, then re-run `fetch-assets.sh` |
| ccache | `.ccache` (repo root, gitignored, host bind mount) | delete the directory |
| Remote cache config | `.local/ccache-remote` (main checkout, gitignored) | delete the file to go local-only |
| `HOME` | Docker named volume `natron-dev-home` | `docker volume rm` |
| Container | `natron-dev` | `docker rm -f natron-dev`, or see below |
| GPU container | `natron-dev-gpu`, home volume `natron-dev-gpu-home` | `docker rm -f natron-dev-gpu` |

`CCACHE_MAXSIZE` defaults to `80G`, overridable via env var (`devshell.sh`
passes it on every exec, so a changed value needs no `--recreate`). The container
name is overridable via `NATRON_DEV_CONTAINER` -- use this to give a second
worktree its own container and caches, e.g.
`NATRON_DEV_CONTAINER=natron-dev-wt2 tools/ci/local/devshell.sh`.

### Sharing the cache with worktrees

`build.sh` sets `CCACHE_BASEDIR` to the main checkout's root and
`CCACHE_NOHASHDIR=1`, so a worktree build is served from entries the main
tree built (and vice versa) when the worktree sits under the main checkout
and builds in the same `build/<type>` layout relative to its own root, as
`.worktrees/<id>/build/<type>` does. Debug info from a cache hit
can name the other tree's source paths. Under `base_dir`, `__FILE__`
expands to a path relative to the build dir, so code must not locate files
from `__FILE__`.

### Remote cache

A shared ccache remote storage server lets the main tree, worktrees and other
hosts reuse each other's objects. The local `.ccache` stays the first layer:
ccache asks the remote only on a local miss, and writes new objects to both.
The server is not part of this repo; it is an HTTP cache that speaks ccache's
`layout=bazel` and requires basic auth.

It is off unless the gitignored file `.local/ccache-remote` exists in the
main checkout. Worktrees read the main checkout's copy, found through the git
common dir. The file holds `KEY=value` lines; blank lines and lines starting
with `#` are skipped:

```
# Credentials; already embedded in the URLs below. devshell.sh ignores them.
user=USER
password=PASS
# Used by devshell.sh: for containers on the server's docker network.
docker_url=http://USER:PASS@CACHE_SERVICE:PORT|layout=bazel
# Ignored by devshell.sh: for processes on the cache host, and for anywhere.
host_url=http://USER:PASS@HOST:PORT|layout=bazel
wan_url=https://USER:PASS@cache.example.com|@layout=bazel
# Optional overrides of what devshell.sh picks from the keys above.
url=...
network=CACHE_NETWORK
```

The values above are placeholders; the file carries the password, so keep it
private. `devshell.sh` resolves two things from it:

- **The storage URL** is `url` if set, otherwise `docker_url`. With neither,
  the remote cache is off.
- **The network** the container joins is `network` if set; otherwise
  `docker_default`, the generic docker compose default network name, when
  `docker_url` was chosen; otherwise none. The default `bridge` network can't
  reach ports the server only publishes on the host's LAN, so a `docker_url`
  container has to join the server's network.

`user`, `password`, `host_url` and `wan_url` are recognised and silently
ignored, as other tools read them; any other key draws a warning naming it.
To use the public HTTPS address from the container, set `url=` to the
`wan_url` value (and no `network=`). `https://` URLs go through the
`ccache-storage-https` helper, which the image installs in `/usr/local/bin`;
ccache's built-in client serves `http://` URLs. The helper takes its layout as a custom attribute (`@layout=bazel`, where an `http://` URL has `layout=bazel`) and defaults to a different key layout without it. `devshell.sh` therefore replaces any layout attribute on an `http://` or `https://` URL with the right bazel spelling, so a plain URL works (a value that is not an `http://` or `https://` URL turns the remote cache off, with a warning that never prints it) and local builds share keys with the remote CI workflow, which applies the same rule.

`devshell.sh` reads the file on every call and passes `CCACHE_REMOTE_STORAGE`
on every `docker exec`, so a running container picks up a new or changed file
without `--recreate`. When the resolved network is one the container hasn't
joined, it runs `docker network connect` first; that is live too. The URL and
the network name are never printed. `build.sh`'s banner says only
`remote cache: yes` or `no`, and its closing `ccache -s` counts remote hits
and misses under "Remote storage".

If the server is down or slow, ccache marks it failed for that compile and
carries on locally, so the cache can't fail a build. To turn the remote cache
off, delete `.local/ccache-remote`; `ccache -p | grep remote_storage` inside
the container then shows it empty. While the file is in place, `ccache -p`
prints the URL with its password, so keep its output out of logs and issues.

## Running build.sh/test.sh/package.sh from inside a container already (e.g. CI)

`build.sh`, `test.sh` and `package.sh` normally re-exec themselves through
`devshell.sh` so they can be invoked directly from the host. If something
already runs them inside a container -- `devshell.sh` itself, or a CI job
whose container *is* the dev image -- they need to detect that and run
directly instead of trying (and failing, for lack of a Docker daemon) to
nest another container.

- `NATRON_IN_CONTAINER=1` is the explicit signal: `devshell.sh` sets it on
  every container it creates, and setting it yourself forces `build.sh`/
  `test.sh`/`package.sh` to skip the re-exec and run directly -- e.g.
  `tools/ci/local/devshell.sh env NATRON_IN_CONTAINER=1 tools/ci/local/build.sh`.
- Failing that, both scripts also infer "already in a container" from `CI`
  (checked case-insensitively, so `CI=true` as set by GitHub Actions and
  `CI=True` as set by `devshell.sh` both count -- a strict compare against
  one spelling would have silently mis-detected Actions' lowercase value).
  `/.dockerenv` was considered as a further, runtime-level fallback but
  rejected: it is not specific to the `natron-dev` container, and on hosts
  that are themselves already inside some unrelated container (e.g. certain
  sandboxed dev environments) its presence would falsely report "already in
  the dev container" and run cmake/ninja directly on the wrong filesystem.

## Two gotchas

- **Editing `devshell.sh` does not affect an already-running container.**
  Environment (image, mounts, env vars) is only applied at container
  creation. After changing `devshell.sh` or the `Dockerfile`, run
  `tools/ci/local/devshell.sh --recreate` to pick it up. Caches (`.ccache`,
  `HOME`) survive a recreate; for a full teardown, also
  `rm -rf .ccache && docker volume rm natron-dev-home`.

- **`bash -l` inside the container prints noise you should ignore.** An
  interactive `devshell.sh` shell prints a large NVIDIA/CUDA banner on
  stdout (once, at container start) and `id: cannot find name for user ID
  1000` on stderr (because the image has no passwd entry for the invoking
  uid). Both are harmless artifacts of the base image, but they will confuse
  anyone trying to parse script output.

## Keeping this in sync with CI

The entire point of this directory is that it reproduces CI closely enough
to trust locally reproduced failures. That only holds if it's kept in sync:

- `Dockerfile`'s documented package list must be kept in sync with
  `.github/workflows/ci.yml`'s "Install Linux system packages" step.
- `test.sh`'s environment (`OFX_PLUGIN_PATH`, `OCIO`, running everything
  under `xvfb-run`) must stay in sync with what `ci.yml` sets for the test
  steps.
- `package.sh`'s stage/tarball/AppImage sequence must stay in sync with
  `release.yml`'s "Stage bundle" / "Create tarball" / "Create AppImage"
  steps -- it exists to reproduce them locally, and both call the same
  `tools/release/*.sh` scripts, so a step added, reordered or reflagged in
  one place needs the same change in the other.
- `fetch-assets.sh`'s pinned plugin SHAs are the test fixture. Bumping one
  changes what `BaseTest` loads; re-run `fetch-assets.sh` (it rebuilds when
  the stamp no longer matches) and expect CI's asset cache to miss once.

If a local result disagrees with CI and you haven't touched either file
recently, check here before assuming the local environment is broken.

## Known divergences from CI

- **Ninja locally, make in CI.** Deliberate, for build speed.
- **`build.sh` passes `-DCMAKE_PREFIX_PATH=/usr/local`.** `RB-2.6`'s
  `ci.yml` omits this entirely; the `ci-smoke-test-m2p3t1a` branch's
  `ci.yml` passes it too. Where CI omits it, it's a no-op locally.
- **`test.sh smoke` needs `tools/ci/smoke_test.py`**, which only exists on
  branches carrying the M2-era smoke test addition -- not on `RB-2.6`.

## Measured performance

- Full cold build: ~28 minutes on 4 cores.
- No-op rebuild: 0 seconds.
- One-file rebuild (touching `Gui/SpinBox.cpp`): 13 seconds.
