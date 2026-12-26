# M1005 - Curve Audio File Source

An **Audio File** curve node (`curve_AudioFile`) decodes an audio file, or a movie's soundtrack, into one curve per audio channel at the file's sample rate. With Resample on, it reduces the sound to an envelope at the Curve page's rate. The curve editor draws the waveform under its curves. Dropping an audio file on the node graph, or picking one in the Read dialog, makes a Curve Network with the node in it. Natron plays no audio.

It came out of M490 - Curve Sources From Images (user, 2026-12-22: wait for FFmpeg support) and is not a member of F32 - Curve Networks. Decoding uses the FFmpeg of M1108 - FFmpeg In The Build and the file opener of M1109 - Movie Files In Read. M490's first draft of these tasks is in commit `5ecdb4f24f` of the plan branch.

## Scope

**In:**
- Every audio format FFmpeg decodes, and the soundtracks of the movies Read opens.
- The node, its decoded-clip cache, the waveform in the curve editor, and the drop and dialog paths.

**Out:**
- Audio playback: Natron plays no audio (user, 2026-12-26).
- An audio data kind between image nodes (user, 2026-12-26).
- Renaming curves: M488 - Curve Operators' Rename.
- The `CurveWidget` internals: M487 - Curve Export And curveNet() owns them.

**Edge cases:**
- A movie whose rate differs from the project's: its soundtrack follows the picture by default, since Read shows one movie frame per project frame. `timing` switches to real time (user, 2026-12-26).
- A soundtrack that starts before or after the picture keeps its offset: before the sound starts the curves read 0, and sound before the first picture is dropped.
- Several audio streams: `stream` picks one, counting from 1. A number past the last is an error naming how many there are.
- A movie without sound: "<file> has no sound."
- Encoder padding (AAC, MP3, Opus) is trimmed as the container says, so sample 0 is the first real sample.
- A file cut short: the good part is kept and the node shows a warning with the time where it stops. A file with no good part is an error.
- A Read pointed at an audio file: an error that names the Audio File node.
- An audio file dropped inside an open Curve Network adds only the Audio File node.

**Assumptions:**
- Starts after F32 - Curve Networks has landed on main with M487 - Curve Export And curveNet() and M490 - Curve Sources From Images (the shared cook and progress plumbing).

## Decisions

- 2026-12-26 — Decoder: FFmpeg, not the `dr_wav`/`dr_flac` of the first draft (user asked for FFmpeg; audio support means curves only).
- 2026-12-26 — A movie's soundtrack follows its picture by default, with a Timing choice for real time (user).
- 2026-12-26 — An audio file dropped on the node graph or picked in the Read dialog makes a Curve Network holding an Audio File wired to its Output (user).
- 2026-12-22 — Curve layout (planner, from M490): with Resample off, curves sit at the file's rate from `startFrame` over the file's length, and the Curve page's range and rate are disabled. With Resample on, they use the Curve page's range and rate, and each sample is the envelope of the box window of one output sample centred on it. Names: `mono` for one channel, `left`/`right` for two, `ch1` to `chN` otherwise; Mix Down gives one `mono` curve.
- 2026-12-22 — The decoded clip is cached and never re-read unprompted (planner, from M490): a fresh launch reads the file as it is on disk, and an edit in place needs Reload.
- 2026-12-22 — The GUI never decodes (planner, from M490): the waveform comes from the decode cache only.

## Phase 1005.1: Decode And Cache

- [ ] M1005.P1.T1 — Decode a file's sound to samples
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetAudioDecode.{h,cpp}`, new `Tests/Network/CurveNetAudioDecode_Test.cpp`
  - approach: `decodeAudio(path, stream, cancelled, progress, CurveNetAudioClip* out, std::string* error)` opens the file with `FFmpegInput` and decodes one audio stream into per-channel doubles, with integer formats scaled to [-1, 1] and float kept as is, at the file's own rate. libswresample only changes the sample layout, never the rate. The clip also carries the rate, channel count, stream count, the movie's average picture rate (0 for a plain audio file), the offset from the first picture, and the time of a truncation if there was one. Poll cancel between packets and report progress by time. Skip attached pictures. A sample format or channel count that changes mid-stream is an error that says where.
  - verify: `CurveNetAudioDecode.*` with files from `MovieFixture`: PCM 16, 24 and float exact; FLAC equals its WAV; AAC sample count and alignment; stereo and 5.1; a movie's soundtrack with an offset; stream 2 of 2 and stream 3 of 2; no sound; truncated WAV and MOV; cancel stops.
  - size: L

- [ ] M1005.P1.T2 — Decoded-clip cache
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetAudioCache.{h,cpp}`, new `Tests/Network/CurveNetAudioCache_Test.cpp`
  - approach: A process-wide, byte-budgeted LRU in the locking style of `CurveNetCache.h`. The key is path, size, mtime, stream and Reload generation. The value holds the clip's facts and a `CurveNetSampleSetConstPtr` at audio rate from frame 0, one curve per channel, which carries the min/max summaries. `find(key)` works on any thread and never decodes. `getOrDecode(key, ...)` runs on workers only; concurrent callers for one key share a decode, a cancelled decode caches nothing, and one caller's cancel doesn't stop the others. The most recent clip is always kept, however long. `statFile(path)` fills the key on the main thread.
  - verify: `CurveNetAudioCache.SharedDecodeOnce`, `.CancelledDecodeNotCached`, `.OneCancelKeepsOthers`, `.EvictsOverBudget`, `.LongestClipKept`, `.MtimeChangeMisses`.
  - size: M

## Phase 1005.2: The Node

- [ ] M1005.P2.T1 — `curve_AudioFile` node
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetAudioFile.{h,cpp}`, `Engine/AppManager.cpp` (registration beside the other curve nodes), new `Tests/Network/CurveNetAudioFile_Test.cpp`
  - approach:
    - Audio page, none animatable: `file` (File, filters from `MediaExtensions.h`, audio and movies), `reload` (Reload), `stream` (Stream, default 1), `startFrame` (Start Frame, default 1), `timing` (Timing: `matchMovie` Match Movie Frames, `realTime` Real Time; default `matchMovie`), `mixDown` (Mix Down, off), `resample` (Resample, off), `envelope` (Envelope: `rms`, `peak`, `mean`; default `rms`, enabled with Resample).
    - Match Movie Frames scales the curves' sample rate by project rate over movie rate, so movie frame N's sound lies on project frame `startFrame + N - 1`. For a plain audio file, or equal rates, both choices give the same curves.
    - On the main thread, load, `file` edits and Reload capture the cache key, published immutably and folded into `appendNodeContentHash()` with the project rate it depends on. `dependsOnProjectFrameRange()` is true only with Resample on and the Curve page on the project range. The Curve page's range and rate are disabled unless Resample is on.
    - Cook through `getOrDecode`. Resample off copies the clip; interpolation, extend modes and the default value come from the Curve page. Resample on reduces the window `[t - h/2, t + h/2)`, `h` being one output sample, with sound outside the file reading 0. Use `CurveNetGenerator::cookCurves` across curves. Progress covers the decode, then the resample.
  - verify: `CurveNetAudioFile.NoResampleSampleExact`, `.ResampleRmsMatchesClosedForm` (a sine with a linear amplitude ramp, RMS = A(t)/sqrt(2) within 1e-6 at 24 fps), `.PeakAndMean`, `.StartFrameShifts`, `.MixDownMono`, `.StreamPick`, `.MatchMovieAt30In24`, `.RealTimeAt30In24`, `.PlainAudioIgnoresTiming`, `.ProjectRateChangeRecooks`, `.ReloadRecooks`, `.MissingFileErrors`, `.TruncatedFileWarns`, `.RangeKnobsDisabledWithoutResample`; `HashInvariants*` and `HashPluginSweep*` still pass.
  - size: L

- [ ] M1005.P2.T2 — Waveform under the Audio File's curves
  - files: `Gui/CurveNetCurveGui.{h,cpp}`, `Gui/CurveNetEditorContext.{h,cpp}`, `Tests/CurveNetCurveGui_Test.cpp`
  - approach: Add `CurveNetCurveGui::setBackdrop(CurveNetSampleSetConstPtr, curveName)`. `drawCurve` draws the backdrop's bands and lines first, through the existing geometry path, in the curve's colour mixed toward the background, then the curve. Cache the backdrop geometry per view as the curve's own is. Only with Resample on, `CurveNetEditorContext::showCurves` asks the node for its published cache key and calls `CurveNetAudioCache::find`. Each curve gets the matching channel, shifted to `startFrame` and scaled by the same timing as the node; Mix Down gets the clip's first channel. It never decodes, and draws no backdrop on a miss. Don't touch `CurveWidget`.
  - verify: GuiTests `CurveNetCurveGui.AudioBackdropDrawnBeforeCurve`, `.NoBackdropOnCacheMiss`, `.BackdropFollowsStartFrame`, `.BackdropFollowsTiming`.
  - size: M

## Phase 1005.3: Ways In, Docs And End To End

- [ ] M1005.P3.T1 — Dropped and picked audio files make a Curve Network
  - files: `Engine/AppInstance.{h,cpp}` (~1365 `createReader`, ~1640 the Read's file dialog), `Gui/Gui50.cpp` (~1282, ~1348-1426), `Gui/Gui20.cpp` (~1458), `Engine/Nodes/IO/NativeRead.cpp` (`rejectUnsupportedFormat`), new `Tests/Network/CurveNetAudioDrop_Test.cpp`
  - approach: Add `AppInstance::createAudioFileNode(path, group, position)`. In a Curve Network's graph it creates one Audio File node. In any other graph it creates a `CurveNetwork` named after the file, with an Audio File wired to its Output, as one undo step. A graph that can hold neither gives the existing refusal message. The drop handler and the dialog that opens when a Read is created call it for `MediaExtensions::isAudioPath`; that dialog's filter lists audio too, but the Read's own File knob doesn't. A Read whose file is an audio file fails with "<file> is an audio file. Read it with an Audio File node in a Curve Network."
  - verify: `CurveNetAudioDrop.*`: a top-level graph, inside a Curve Network, inside a Group, one undo removes everything, two files make two networks; the Read error string; a movie still makes a Read.
  - size: M

- [ ] M1005.P3.T2 — Docs, icon and menu
  - files: new `Engine/Nodes/Network/CurveNet/docs/CurveNetAudioFile.md`, `Engine/CMakeLists.txt` (the curve docs list and its `curve_*.md` aliases), new `tools/icons/src/CurveNetAudioFile.svg`, new `Gui/Resources/Images/NativeNodes/CurveNetAudioFile.png`, `Gui/GuiResources.qrc`, `Gui/Resources/TabTabTab/tabtabtab_natron.py`, `Gui/Resources/Icons/SOURCES.txt`, `Engine/Nodes/IO/docs/NativeRead.md`
  - approach: Mirror `CurveNetFetch.md`: what it does, Knobs with defaults, Timing with a worked 30-in-24 example, movies and streams, Files and Reload, Cancelling, and Errors quoted verbatim. Draw the icon in the style of the other curve nodes. Add the node to the network's tab menu. The Read page gains one line that points audio files here.
  - verify: `CurveNetDocs*` passes; `Tests/gui/node_icons_present.py` and `Tests/gui/curve_network_toolbar.py` pass with the new node.
  - size: M

- [ ] M1005.P3.T3 — End-to-end GUI script
  - files: new `Tests/gui/curve_audio_file.py`, new `Tests/fixtures/movie/sound-30fps.mov` (a few KB, written once with `MovieFixture`)
  - approach: At 1920x1080, write a 1 s stereo 48 kHz WAV with Python's `wave` (a ramped sine) and drop it on the node graph. Check the network that appears, the curve names and five values against the formula. Turn Resample on at 24 fps and compare RMS with the closed form. Move `startFrame` and check that the plot moves. Rewrite the file in place and check that nothing changes until Reload. Load `sound-30fps.mov` in a 24 fps project and switch Timing. Save and reload the project. Take one screenshot each of the network and of the waveform under the envelope.
  - verify: passes locally under Xvfb, then in the gate with `--gui Tests/gui/curve_audio_file.py`; two screenshots.
  - size: M

**Verification gate:** Full ctest green in a `release` gate, with `CurveNetAudio*` repeated 20 times and zero FAILED lines. In `GuiTests`, `CurveNetCurveGui*` and `CurveNetworkUndo*` pass. With explicit `--gui`: `Tests/gui/curve_audio_file.py`, `Tests/gui/curve_network_workflow.py`, `Tests/gui/curve_net_view.py`, `Tests/gui/curve_network_toolbar.py`, `Tests/gui/node_icons_present.py` and `Tests/gui/m1109_movie_read.py`. PR CI is green, debug asserts included. The user approves the two screenshots.
