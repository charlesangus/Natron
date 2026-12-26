# M1108 - FFmpeg In The Build

Bring FFmpeg back as a pinned library that Natron links itself, so Read can open movies (M1109 - Movie Files In Read) and the Audio File curve node can open audio (M1005 - Curve Audio File Source). `tools/ci/local/fetch-assets.sh` builds FFmpeg 8 and dav1d (AV1) from source as static libraries under `build/assets/ffmpeg`, the way it builds exiv2. Nothing a user sees changes yet. The OFX plugin bundles stay without FFmpeg, and OpenImageIO's own `ffmpeg` format stays excluded.

## Scope

**In:**
- Static `libavformat`, `libavcodec`, `libavutil`, `libswresample` and `libdav1d`, with every decoder, demuxer and parser FFmpeg builds in (user, 2026-12-26).
- A small set of encoders and muxers so tests generate their own clips: ProRes, FFV1, MPEG-4, PCM, FLAC and AAC; MOV, Matroska, AVI, MPEG-TS, WAV and FLAC (user, 2026-12-26).
- Caches, worktree checks, licence records and CMake wiring.

**Out:**
- Reading movies: M1109 - Movie Files In Read. Reading audio: M1005 - Curve Audio File Source.
- Writing movies: no milestone yet (user, 2026-12-26: read only).
- Hardware decoding: M1110 - GPU Movie Decode.
- The `ffmpeg` and `ffprobe` programs, and any network protocol.

**Edge cases:**
- Another copy of FFmpeg in the process (one that the image's OpenImageIO, a third-party OFX plugin or a Qt plugin loads): Natron's static symbols stay hidden, so neither copy binds to the other.
- An asset directory from before this change: the stamp and worktree checks report it as stale instead of failing at configure.
- The recipe change busts the asset cache, so the first CI run and each worktree rebuild every asset once.

**Assumptions:**
- The dev image has a C compiler, make, ninja and Python 3 but no nasm (none is mentioned under `tools/`). P1.T1 confirms this.
- The current FFmpeg 8 release supports the options below; P1.T1 pins the newest 8.x point release.

## Decisions

- 2026-12-26 — Include all of FFmpeg's decoders, H.264, HEVC and AAC among them, plus dav1d for AV1 (user): almost any camera, phone or editorial file must open. FFmpeg has no software AV1 decoder of its own.
- 2026-12-26 — A small encoder set is built for tests only (user): clips are generated instead of stored in LFS, and a later movie Write can start from it.
- 2026-12-26 — Built in `fetch-assets.sh`, not in the dev image (planner): the image has no FFmpeg, and the asset script needs no image rebuild. nasm and Meson are fetched as pinned sources for the build only.
- 2026-12-26 — Static and LGPL-configured (planner): matches rawspeed, exiv2 and ncnn, needs no staging, and no `--enable-gpl` component is needed for decoding.
- 2026-12-26 — No libswscale (planner): M1109 converts pixels itself in float, so the build disables it.

## Phase 1108.1: Build The Libraries

- [ ] M1108.P1.T1 — Pin the sources and build FFmpeg and dav1d in fetch-assets.sh
  - files: `tools/ci/local/deps/pins-assets.json`, `tools/ci/local/fetch-assets.sh`
  - approach:
    - Add pins for FFmpeg 8.x, dav1d, nasm and Meson (release tarballs, `kind: archive`, sha256 set). Meson runs from its source tree with `python3 meson.py`; nasm builds with configure and make. Neither is installed outside `build/plugins-src`.
    - Follow the exiv2 recipe step for step: `FFMPEG_PREFIX="${ASSETS_DIR}/ffmpeg"`, a `FFMPEG_RECIPE`/`FFMPEG_WANT` stamp covering all four pins and flags, `--print-recipe-key`, `--check-pins`, `--write-stamps-only`, the `mkdir -p` list, `prune_stale_asset`, a `.partial` stage, an installed-file check, then `mv`. dav1d installs into the same prefix.
    - dav1d: `--default-library=static`, tools and tests off, `libdir=lib`.
    - FFmpeg configure: `--enable-static --disable-shared --enable-pic --disable-autodetect --enable-zlib --enable-libdav1d --disable-programs --disable-doc --disable-network --disable-avdevice --disable-avfilter --disable-swscale --disable-hwaccels --disable-encoders --disable-muxers`, then `--enable-encoder=` and `--enable-muxer=` for the test set in Scope, and `--disable-protocols --enable-protocol=file`. Drop a flag the pinned release no longer has. `PKG_CONFIG_PATH` points at the prefix for dav1d; pass `--pkg-config-flags=--static`.
    - If the image lacks zlib or bzip2 headers, record it; zlib is required, bzip2 is optional.
    - Install FFmpeg's and dav1d's licence texts beside the libraries. Write a hand-made `lib/cmake/ffmpeg/ffmpegConfig.cmake`, as `rawspeed_config_cmake` does, with targets `ffmpeg::avformat`, `ffmpeg::avcodec`, `ffmpeg::swresample` and `ffmpeg::avutil` whose link interfaces carry the static dependencies in order (dav1d, zlib, pthread, m).
    - Fix the two comments that say FFmpeg is absent (~168-171 and ~839-840): the plugin bundle still has no FFmpeg plugins, but Natron links its own.
  - verify: `fetch-assets.sh` in the dev container or a remote gate builds the prefix; a second run prints "already built"; `--check-pins` passes; `nm` on `libavcodec.a` shows `ff_h264_decoder`, `ff_hevc_decoder`, `ff_prores_decoder`, `ff_libdav1d_decoder` and x86 asm symbols.
  - size: L

- [ ] M1108.P1.T2 — Mirror the four sources
  - files: `tools/ci/local/deps/pins-assets.json` (hashes only)
  - approach: Run `mirror.py upload --dry-run`, then `mirror.py upload` for the four new pins, as `deps/README.md` describes. A host that can't reach an upstream uses the Dev image workflow's `stage_pins`. This publishes release assets on `charlesangus/natron-deps`, as earlier pins did.
  - verify: `mirror.py verify --hash` passes for the four names; `NATRON_DEPS_MIRROR_ONLY=1 fetch.py <name> <dest>` works for each.
  - size: M

## Phase 1108.2: Link And Prove It

- [ ] M1108.P2.T1 — CMake package, link and hidden symbols
  - files: `CMakeLists.txt` (~176-227), `Engine/CMakeLists.txt` (~361), `Tests/CMakeLists.txt` (~448, ~653)
  - approach: Add `NATRON_FFMPEG_ROOT` with the exiv2 pattern: a cache path, `FATAL_ERROR` with "Run fetch-assets.sh first" when the config is missing, and `find_package(ffmpeg CONFIG REQUIRED PATHS ... NO_DEFAULT_PATH)`. Link the four targets PRIVATE in Engine and repeat them for the test executables where exiv2 is repeated. Hide the archives' symbols in every executable with `-Wl,--exclude-libs,` for each FFmpeg and dav1d archive.
  - verify: the app, renderer, `Tests` and `GuiTests` link; `nm -D --defined-only` on the Natron binary lists no `av_`, `avcodec_`, `avformat_` or `dav1d_` symbol.
  - size: M

- [ ] M1108.P2.T2 — Tests that the linked FFmpeg has what we need
  - files: new `Tests/Native/FFmpegBuild_Test.cpp`, new `Tests/Native/MovieFixture.h`, new `Tests/Native/MovieFixture.cpp`
  - approach:
    - `FFmpegBuild_Test`: look up each decoder by name (h264, hevc, prores, dnxhd, av1 through libdav1d, vp8, vp9, mpeg2video, mpeg4, mjpeg, ffv1, cfhd, aac, mp3float, flac, opus, vorbis, ac3, alac, PCM) and each demuxer (mov, matroska, mxf, avi, mpegts, wav, aiff, flac, mp3, ogg). Check that `av_version_info()` matches the pin, that the configuration string has no `--enable-gpl` or `--enable-nonfree`, and that `file` is the only protocol.
    - `MovieFixture`: a test helper that writes a clip from callbacks. Video takes a codec, pixel format, size, rate, frame count, GOP length, colour tags and a per-frame fill; audio takes a codec, rate, channels and samples. It writes to a `QTemporaryDir`. M1109 and M1005 reuse it.
    - The bundled gtest is old: no `GTEST_SKIP`, `INSTANTIATE_TEST_CASE_P` only.
  - verify: `FFmpegBuild*` passes; a ProRes 4444 clip and an MPEG-4 clip with GOP 12, both written by the helper, reopen with the expected stream, size, rate and frame count.
  - size: M

## Phase 1108.3: CI, Packaging And Licences

- [ ] M1108.P3.T1 — Cache paths and worktree check
  - files: `.github/workflows/ci.yml` (~205, ~364, ~464), `.github/workflows/nightly.yml` (~203), `.github/workflows/release.yml` (~165), `.github/workflows/remote-build.yml` (~255, ~511, ~678), `tools/ci/local/worktree-init.sh` (~89)
  - approach: Add `build/assets/ffmpeg` to every asset cache `path:` list beside exiv2's, and an `assets_current` line for `ffmpeg/lib/libavcodec.a`. Find every list by searching for `build/assets/exiv2`. Keep nightly and release in step with PR CI.
  - verify: `git grep -c build/assets/exiv2` and `git grep -c build/assets/ffmpeg` give the same count in each workflow; a second remote gate restores the cache and skips the FFmpeg build.
  - size: M

- [ ] M1108.P3.T2 — Licence records and packaging
  - files: `tools/license/components/README.md`, `tools/license/components/` (licence texts), `tools/release/stage-bundle.sh` (~594-614)
  - approach: Add FFmpeg (LGPL 2.1 or later) and dav1d (BSD-2-Clause) entries in the rawspeed style, with versions and commits or tarball hashes. Remove the old openfx-io FFmpeg lines and the codec libraries that came only with them (x264, x265, libvpx and so on), after checking that nothing else still uses each one. Stage both licence texts into `lib/ffmpeg/`, as ncnn's is.
  - verify: a packaged AppImage contains `lib/ffmpeg/` with both texts, starts, and has no `libav*.so` of ours; the README lists no codec library Natron doesn't ship.
  - size: M

**Verification gate:** One `release` gate with tests: a cold asset build passes, `FFmpegBuild*` and the full ctest are green, and a second run restores the cache. One `--appimage` build starts and carries both licences. Record the AppImage size before and after in the PR body. PR CI is green, debug asserts included.
