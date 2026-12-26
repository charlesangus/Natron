# M1110 - GPU Movie Decode

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Optionally decode H.264, HEVC and AV1 movies in Read on the graphics card's video hardware, for smooth playback of high-resolution long-GOP files. FFmpeg's hardware decoders (VAAPI on AMD and Intel, NVDEC on NVIDIA) feed the picture cache of M1109 - Movie Files In Read, and the CPU decoder stays the default and the fallback. Split out of M1109 - Movie Files In Read (user, 2026-12-26: "CPU now, GPU as a later milestone").

Blocked on: M1109 - Movie Files In Read. Its decoder sessions and picture cache are what this plugs into, and its measured CPU playback speed on real files decides which codecs and sizes need the hardware.

Acceptance sketch:
- With hardware decoding on, a 4K HEVC movie that plays below real time on the CPU plays at its own rate on a supported card.
- Frames match the CPU decoder's exactly in the codec's own pixel format, or the difference is documented.
- No supported card, an unsupported profile, a lost device or a headless render falls back to the CPU, and the node's status says so.
- Final renders give the same pixels on every machine: decide whether they always use the CPU.

## Scope

**Out:**
- Hardware encoding, and Vulkan Video unless elaboration shows it replaces both paths.
