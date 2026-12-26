# FFmpeg returns for reading movies and audio

Decided 2026-12-26 with the user.

- **FFmpeg is linked into Natron itself**, built from pinned source with every decoder, H.264, HEVC and AAC included, plus dav1d for AV1 (M1108 - FFmpeg In The Build). The OFX plugin bundles and OpenImageIO's `ffmpeg` format stay out of it.
- **Read opens movies** (M1109 - Movie Files In Read), one movie frame per project frame, starting at frame 1. Rec.709 and untagged movies are read as gamma 2.4 Rec.709 by default. Decoding is on the CPU; GPU decoding is M1110 - GPU Movie Decode.
- **Audio means animation curves only** (M1005 - Curve Audio File Source): no playback, and no audio data kind between nodes. A movie's soundtrack follows its picture by default.
- **Read only.** Write still writes no movies.

This supersedes "Video stays unsupported until a native video reader exists" in `2026-10-09-native-read-format-scope.md`. The Write side of `2026-10-10-native-write-mirrors-native-read.md` stands.
