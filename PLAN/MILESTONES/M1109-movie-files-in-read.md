# M1109 - Movie Files In Read

Read opens movie files: MOV, MP4, MKV, WebM, MXF, AVI, MPEG and the rest of what FFmpeg decodes, in any bit depth, with alpha where the codec has it. A movie behaves like an image sequence: it has a frame range, plays, scrubs, loops and proxies through the knobs Read already has. A new `MovieDecodeSupport` decodes through the static FFmpeg from M1108 - FFmpeg In The Build, and Read branches to it wherever it branches to `RawDecodeSupport` for camera raw files.

## Scope

**In:**
- Movie decoding on the CPU, frame-exact in any order: forward, backward, random and several frames at once.
- Every place a file can enter: Read's file knob and proxy knob, the file dialogs, drag and drop, the command line, Precomp.
- Colour: YUV to RGB in float with Matrix and Range knobs, then the existing colourspace menu.
- Per-frame metadata: frame rate, timecode, codec, colour tags.

**Out:**
- Sound: M1005 - Curve Audio File Source. Natron plays no audio (user, 2026-12-26).
- Writing movies: no milestone yet (user, 2026-12-26).
- GPU video decoding: M1110 - GPU Movie Decode.
- Retiming to the project's frame rate, and setting the project's frame rate from a movie.
- Deinterlacing: interlaced frames come through woven, with the field order in the metadata.
- Movies in the Stills Library, and stereo or other extra video streams.
- Camera raw movie formats (R3D, BRAW, ARRIRAW, ProRes RAW).

**Edge cases:**
- Movie rate differs from the project's: movie frame N is project frame N; nothing is skipped or doubled (user, 2026-12-26).
- First frame: frame 1 by default, whatever the timecode says. The existing Start At control moves it (user, 2026-12-26).
- A damaged or cut-off frame counts as missing, so On Missing Frame decides: error (the default), black, or a neighbouring frame (user, 2026-12-26).
- Variable frame rate: frame N is the picture on screen at time `(N - 1) / average rate` from the stream's start, so length and sync hold and a long picture repeats.
- A phone movie with a rotation flag is shown upright. A flag that isn't a multiple of 90 degrees is ignored.
- Non-square pixels set the pixel aspect ratio.
- Cover art is not a video stream. A file with only sound gives "<file> has no picture.".
- `shot01.mov` and `shot02.mov` are two movies, never a sequence, in the dialogs and in drag and drop.
- A file replaced on disk: nothing changes until Reload, as for images.
- A container without an exact frame count (MKV, MPEG-TS): the count comes from duration and rate. A frame past the last real one, by at most one frame, holds the last picture.
- A project loaded where the movie is missing: the saved frame range stays and rendering reports the missing file.

**Assumptions:**
- FFmpeg's container timestamps are reliable enough for frame-exact seeking once decoding starts at the previous keyframe. P1.T4's tests check this per container.
- The bundled OCIO configs have a gamma 2.4 Rec.709 space. P2.T1 checks the names.

## Decisions

- 2026-12-26 — One movie frame per project frame, no rate matching (user).
- 2026-12-26 — Movies start at frame 1, moved by the existing `frameOffsetMode`/`startAt` knobs (user: "Frame 1 by default, with a starts at control"). No new knob is needed. The timecode is metadata.
- 2026-12-26 — Matrix and Range override knobs, both defaulting to Auto (user): movie files are often tagged wrongly or not at all.
- 2026-12-26 — A bad frame follows On Missing Frame (user): no render hides damage unless the user chose that. FFmpeg's concealed pictures are never used.
- 2026-12-26 — Rec.709-tagged and untagged movies default to gamma 2.4 Rec.709 (user): a movie looks as it does on a video monitor. The colourspace menu overrides it.
- 2026-12-26 — CPU decoding only; GPU decoding becomes M1110 (user).
- 2026-12-26 — UAT runs on the user's own phone, camera and editorial files (user).
- 2026-12-26 — Natron's own YUV conversion instead of libswscale (planner): float precision for 10 to 16 bit sources, correct chroma siting, and it splits into Read's row bands.
- 2026-12-26 — Decoded pictures are cached in the codec's own pixel format (planner): a 4:2:0 picture is about a tenth of its float RGBA size, so a whole GOP fits for backward playback. The converted image is cached by the host as usual.
- 2026-12-26 — Alpha is treated as straight and premultiplied after the colour conversion (planner), unless the container marks it premultiplied.

## Phase 1109.1: Decoder

- [ ] M1109.P1.T1 — Extension lists and the FFmpeg file opener
  - files: new `Engine/Nodes/IO/MediaExtensions.h`, new `Engine/Nodes/IO/FFmpegInput.{h,cpp}`, `Engine/FileSystemModel.cpp` (~1826), new `Tests/Native/FFmpegInput_Test.cpp`
  - approach:
    - `MediaExtensions.h` mirrors `RawExtensions.h` (sorted constexpr array, `static_assert`, case-insensitive): `isMovieExtension`, `isMoviePath`, `isAudioExtension`, `isAudioPath`. Movies: 3g2, 3gp, asf, avi, divx, dv, f4v, flv, gxf, m2t, m2ts, m2v, m4v, mkv, mov, mp4, mpeg, mpg, mts, mxf, ogv, qt, ts, vob, webm, wmv, y4m. Audio: aac, ac3, aif, aiff, caf, eac3, flac, m4a, m4b, mka, mp2, mp3, oga, ogg, opus, w64, wav, wma. Leave out any extension OpenImageIO already reads, such as gif.
    - `isVideoFileExtension()` in `FileSystemModel.cpp` becomes a call to the two tests (audio files don't group into sequences either).
    - `FFmpegInput` opens a local file and owns the `AVFormatContext`. It installs an interrupt callback that calls a caller-supplied cancel function, allows only the `file` protocol, rejects playlist demuxers (concat, hls, dash), turns FFmpeg errors into "Could not read <path>: <reason>", and sends FFmpeg's log to the debug log. It is shared with M1005.
  - verify: `FFmpegInput.*`: opens a generated MOV and WAV; a missing file, a text file and an empty file give the documented errors; a cancel during open returns promptly; a `concat` script renamed to `.mov` is refused; the lists are disjoint, sorted and share no entry with `OiioReadSupport::readableExtensions()`.
  - size: M

- [ ] M1109.P1.T2 — Movie header
  - files: new `Engine/Nodes/IO/MovieDecodeSupport.{h,cpp}`, new `Tests/Native/MovieHeader_Test.cpp`
  - approach:
    - `struct Header`: width and height after rotation, `RectI window`, rotation, pixel aspect, frame count, average rate as a rational, stream start time, component count (1, 3 or 4), bits per component, isFloat, intra-only, field order, and the colour tags (matrix, range, primaries, transfer, chroma location) as FFmpeg gives them, plus `ImageMetadata`.
    - `readHeader(path, error)` picks the best video stream, skips attached pictures, and never scans the whole file. Frame count: the container's count for a constant-rate stream, else duration times rate, rounded. Reject a stream with no decoder: "No decoder for <codec> in <path>".
    - Cache and identity follow `RawDecodeSupport`: keyed by path and the `FileStampRegistry` identity, `changedOnDiskMessage` on a changed file, `evict()`, `clearCaches()`, one open per file for concurrent callers.
    - Metadata keys: `natron/framerate`, `natron/timecode` for the first frame (from the tmcd track or the stream's timecode tag), and `movie/codec`, `movie/profile`, `movie/pixelFormat`, `movie/matrix`, `movie/range`, `movie/primaries`, `movie/transfer`, `movie/fieldOrder`, `movie/bitRate`, plus the container's text tags under `movie/tag/`. Follow the existing key conventions in `ImageMetadata.h`.
  - verify: `MovieHeader.*` on generated clips: size, rate (24, 24000/1001, 30), count in MOV and MKV, bit depth, alpha, colour tags, pixel aspect, rotation, timecode, no-picture file, changed-on-disk refusal, evict re-reads.
  - size: L

- [ ] M1109.P1.T3 — YUV to float RGB conversion
  - files: new `Engine/Nodes/IO/MovieColorConvert.{h,cpp}`, new `Tests/Native/MovieColorConvert_Test.cpp`
  - approach:
    - Convert a window of rows of an `AVFrame` to interleaved float RGB(A), y up, honouring rotation, with no state shared between calls, so bands run in parallel. Use FFmpeg's pixel format descriptor and `av_read_image_line2` as the general path for any YUV, RGB, gray, palette or float format, with direct paths for 8-bit and 10 to 16-bit planar and semi-planar 4:2:0, 4:2:2 and 4:4:4.
    - Matrix (BT.601, BT.709, BT.2020 non-constant) and range (limited, full) are arguments. Auto matrix: the file's tag, else BT.709 when the height is 720 or more, else BT.601. Auto range: the tag, else full for `yuvj` and RGB formats, else limited. A tagged matrix outside the three (SMPTE 240M, YCgCo, constant luminance) is converted by its own formula or refused with a message naming it, never silently as BT.709.
    - Chroma is upsampled bilinearly at the tagged chroma location (left when untagged; interlaced 4:2:0 per field). Values outside 0 to 1 are kept, not clipped.
    - The output is still in the file's transfer curve; IoColorSpace linearises it.
  - verify: `MovieColorConvert.*`: 75% bars against closed-form values per matrix and range within 1e-6; 8, 10, 12 and 16-bit ramps; every direct path equals the general path; a chroma edge at left and centre siting; superwhite kept; four rotations; any window equals the same part of the full frame.
  - size: L

- [ ] M1109.P1.T4 — Frame-exact decoding with a shared picture cache
  - files: `Engine/Nodes/IO/MovieDecodeSupport.{h,cpp}`, new `Tests/Native/MovieDecode_Test.cpp`, new `Tests/fixtures/movie/` (tiny H.264, HEVC and AV1 clips, a few KB each, and a script that records the encoder commands)
  - approach:
    - `getPicture(path, frame, cancelled, error)` returns a shared, immutable picture. It has three outcomes: a picture, cancelled, or a bad frame.
    - Each file has a session with a pool of open decoders. For long-GOP codecs a request goes to a decoder already before the frame in the same GOP and decodes forward; otherwise one seeks to the previous keyframe. Every picture decoded on the way goes in the cache, and callers waiting for one of them wake without decoding again. At most two decoders per long-GOP file, using FFmpeg's own threads. Intra-only codecs use one decoder per caller, up to the pool size, single-threaded.
    - Pictures match frames by timestamp, as in Scope. The cancel function is polled between packets and while waiting. A cancelled caller leaves the decoder usable and doesn't cancel other callers.
    - The cache is a byte-budgeted LRU keyed by path, identity and frame, with the budget and locking of `RawDecodeSupport`'s decoded cache. If a GOP is larger than the budget, keep the pictures nearest the requested frame. The most recent picture is always kept. Idle sessions close after the last use beyond a small count, so file handles don't build up.
    - A decode error, a corrupt flag or a missing reference makes that frame bad, and the bad frame is remembered until `evict()`. Later good frames still decode.
  - verify: `MovieDecode.*` on clips whose pictures encode their frame number: all frames forward, backward and shuffled, in MOV, MKV, AVI and MPEG-TS (MXF is left to the UAT files), and the H.264, HEVC and AV1 fixtures with B-frames; 8 threads asking for different frames of one file; a decoded-picture counter shows each frame decoded once in forward play and once per GOP in backward play; a truncated file and a flipped-bytes file give bad frames only where damaged; cancel returns within 100 ms of the poll and the next request succeeds; a variable-rate MKV; the eviction budget.
  - size: L

**Phase 1109.1 gate:** `FFmpegInput*`, `MovieHeader*`, `MovieColorConvert*` and `MovieDecode*` pass in one build, with `MovieDecode*` repeated 20 times and zero FAILED lines.

## Phase 1109.2: Read Node

- [ ] M1109.P2.T1 — Default colourspace of a movie
  - files: `Engine/Nodes/IO/IoColorSpace.{h,cpp}`, `Tests/Native/NativeReadColor_Test.cpp`
  - approach: Add an overload of `defaultInputSpace()` that takes the movie's primaries, transfer and bit depth. The OCIO file rules still win. Next comes a table from tags to candidate names, aliases and interop IDs, using the first that the config has: Rec.709, BT.601, gamma 2.2/2.8 and untagged go to gamma 2.4 Rec.709; sRGB transfer to the sRGB space; PQ and HLG to the Rec.2100 spaces; linear to linear Rec.709. P3 and Rec.2020 primaries with a gamma curve go to their own gamma space. If the config has none of them, use the project's 8-bit or 16-bit default. Check the names in the bundled configs, and prefer a scene-referred texture space to a display space, so no view transform is involved.
  - verify: with each bundled config the table picks the expected space; a file rule on `*.mov` wins; a config without the spaces falls back to the project default; a mid-grey Rec.709 code value converts to `v^2.4`.
  - size: M

- [ ] M1109.P2.T2 — Frame range of a movie
  - files: `Engine/Node.cpp` (~9413 `getOriginalFrameRangeForReader`), `Engine/Nodes/IO/NativeRead.{h,cpp}` (`frameListing`, `targetAtTime`), `Engine/Nodes/IO/ReadTimeDomain.{h,cpp}`, `Tests/Native/NativeReadTime_Test.cpp`, `Tests/Native/ReadTimeDomain_Test.cpp`
  - approach: `getOriginalFrameRangeForReader` returns 1 to the frame count for an existing movie path, else what it does now. `FrameListing` gains a movie frame count: `singleImage` is false, and `pathOf` returns the one file for every frame. Add a `resolve()` overload that takes a predicate for "this frame exists", so a long movie builds no set of frame numbers; the set version calls it. The predicate is also where bad frames are excluded (P2.T3). A path with a view variable keeps one movie per view.
  - verify: a 48-frame movie gives `originalFrameRange` 1 to 48 and sets the project range when that isn't locked; before and after modes, Start At, Frame Offset and a trimmed first and last frame all map to the right movie frame; `NativeReadTime*` and `ReadTimeDomain*` still pass for sequences and stills.
  - size: M

- [ ] M1109.P2.T3 — Render movies in Read
  - files: `Engine/Nodes/IO/NativeRead.{h,cpp}`, new `Tests/Native/NativeReadMovie_Test.cpp`
  - approach:
    - Add the movie branch at every `RawExtensions::isRawPath` site in `NativeRead.cpp`: `rejectUnsupportedFormat`, `automaticInputSpace`, `getPreferredMetadataAt`, `deriveOutputMetadata`, `getRegionOfDefinition`, the components function, `render`, `purgeCaches` and `refreshProxyScale`. The output kind stays image. The colour layer is RGB, or RGBA with alpha.
    - `render` gets the picture once, before the bands, passing `RenderCancellation`. Each band converts its rows with `MovieColorConvert`, applies the colourspace processor, then premultiplies.
    - A bad frame resolves again with that frame excluded, until a good frame, black or an error results. The error is "Frame <n> of <file> is damaged". Previous, next and nearest keep the existing search range.
    - Per-frame metadata adds `natron/timecode` advanced from the start timecode, drop-frame included, and `natron/framerate`. The node's output frame rate stays at the project's.
    - Reload evicts the movie's header, pictures and session.
  - verify: `NativeReadMovie.*`: pixels at full, half and quarter scale and in a partial region; alpha premultiplied; each On Missing Frame choice on a damaged clip; a proxy movie used below the threshold and a proxy sequence for a movie; Reload after an in-place rewrite; metadata per frame; an aborted render returns and the next one is right.
  - size: L

- [ ] M1109.P2.T4 — Matrix and Range knobs
  - files: `Engine/Nodes/IO/NativeRead.{h,cpp}`, `Tests/Native/NativeReadMovie_Test.cpp`
  - approach: Add choices `matrix` (Matrix: `auto`, `bt601`, `bt709`, `bt2020`) and `range` (Range: `auto`, `limited`, `full`) beside the colourspace, shown only for a movie, not animatable. The Auto entry shows what it stands for, as the colourspace's Project default entry does, for example "Auto (BT.709)". They apply to a proxy movie too. For an RGB movie Matrix is disabled. Tooltips say when to change them: washed-out or crushed blacks for Range, shifted reds and greens for Matrix.
  - verify: each choice changes the pixels to the closed-form values and the node's hash; the knobs are hidden for an EXR, a raw file and an empty path, and come back with the movie; a saved project restores them.
  - size: M

## Phase 1109.3: Ways In

- [ ] M1109.P3.T1 — Offer movies in dialogs, command line, Precomp and drag and drop
  - files: `Engine/AppManager.cpp` (~4299-4357), `Gui/SequenceFileDialog.cpp` (~2764), `Engine/CLArgs.cpp` (~540), `Engine/PrecompNode.cpp` (~564), `Tests/Native/NativeReadEntryPoints_Test.cpp`
  - approach: `getSupportedReaderFileFormats()` appends the movie extensions and `getReaderPluginIDForFileType()` returns the Read for them. `getReaderPluginIDForFile()` skips the OpenImageIO deep probe for a movie. `fileSequencesFromFilesList()` never inserts a movie or audio file into an existing sequence. Check the other callers of these functions (listed by `git grep getSupportedReaderFileFormats`): a knob that wants a texture or still must not start offering movies, so filter there. The Stills Library's import list comes straight from OpenImageIO and stays as it is; add a test that says so.
  - verify: the entry-point tests cover `.mov`, `.MP4` and `.mkv`; two numbered movies dropped together give two sequences of one; the Stills Library import list has no movie extension; texture knobs' filters have none.
  - size: M

- [ ] M1109.P3.T2 — GUI script for movies
  - files: new `Tests/gui/m1109_movie_read.py`, `Tests/gui/m75_read.py` (~499, only if the filter check changes)
  - approach: Under the harness at 1920x1080, use the committed H.264 fixture and a ProRes 4444 clip committed beside it. Create a Read from a dropped file URL and from the dialog. Check the project range, step and scrub in both directions reading the viewer's pixel for the frame number, set Range to Full and back, use Start At, and save and reload the project. Take one screenshot each of the Read panel with a movie and of the viewer. Follow the PySide wrapper rules: never call `parentItem()`.
  - verify: passes locally under Xvfb, then in the gate with `--gui Tests/gui/m1109_movie_read.py Tests/gui/m75_read.py`.
  - size: M

- [ ] M1109.P3.T3 — Docs
  - files: `Engine/Nodes/IO/docs/NativeRead.md`, `Engine/Nodes/IO/docs/NativeWrite.md`, `Engine/Nodes/README.md` (~739), `README.md` (~35), `Engine/CLArgs.cpp` (~361)
  - approach: Add a Movies section: formats, frame range and Start At, frame rate, variable rate, Matrix and Range, the default colourspace table, damaged frames, alpha, interlaced files, metadata keys, the picture cache and Reload. Correct "A Read has no frame rate" for movies. Write's page keeps saying it writes no movies. The project README says movies are read, not written.
  - verify: the docs tests pass; every error string is quoted as the code has it; no other application is named.
  - size: M

- [ ] M1109.P3.T4 — UAT build with steps
  - files: none in the repo (`build/appimages/Natron-m1109-movie-files-in-read.AppImage` and its `.md`)
  - approach: Package a release AppImage from a green gate and write the steps: open your own phone, camera and editorial movies; compare the colour with a player; scrub backward on a long-GOP file; try Matrix and Range; put a truncated copy through each On Missing Frame choice; drop two numbered movies; use a movie proxy; save and reopen.
  - verify: the AppImage opens the committed clips on the PM's host; both files are in `build/appimages`, and `Needs` is set to `uat` only then.
  - size: M

**Verification gate:** Full ctest green in a `release` gate, with `MovieDecode*` and `NativeReadMovie*` repeated 20 times and zero FAILED lines. `NativeRead*`, `ReadTimeDomain*` and `OiioReadSupport*` still pass. `Tests/gui/m1109_movie_read.py` and `Tests/gui/m75_read.py` pass with explicit `--gui`. The committed clips total under 200 KB. PR CI is green, debug asserts included. The user accepts the UAT build on their own files.
