# M1210 - MoonRay Render Memory Stat

Blocked on: F71's openmoonray pin bump (M1173 - MoonRay Closure Shaders, merged into `feature/f71-materialx-closures-and-bumps`) reaching main. This needs a second bump on top of it, not a parallel one.

Goal: hdMoonray reports the render process's own memory as a render stat, so Natron can count memory growth as stall progress and show MoonRay's memory in the viewer overlay, without reading /proc (user, 2026-12-31).

Findings from 2026-12-31, during M810 - MoonRay Startup Stall Bound:
- **What's sent today:** mcrt_dataio's `McrtNodeInfo` carries only `memTotal` and `memUsage`. `memUsage` is whole-machine `(totalram - freeram) / totalram` from `sysinfo()` (`lib/share/util/SysUsage.cc:122-132`), not the render process's RSS. It arrives on the heartbeat ProgressiveFrames from "Connected" on (mcrt_computation `RenderContextDriver_onIdle.cc:789-801`, `RenderContextDriver.cc:91-94`). But hdMoonray can't read it: the data sits in private `ClientReceiverFb::Impl::mGlobalNodeInfo` (`ClientReceiverFb.cc:383`), with no public getter.
- **Smallest proper change, about 60-80 lines across three forks:**
  - mcrt_dataio: a `procRss` field on `McrtNodeInfo`, with encode and decode, plus a public `ClientReceiverFb` getter.
  - mcrt_computation: `updateInfoData` sets `procRss` from `getrusage` or `/proc/self/statm`. That is the render process reading its own memory.
  - hdMoonray: a `Renderer` virtual, cached in `ArrasRenderer` after decode and exposed as a render stat. Name the key to match Cycles' `totalMemory`, and keep it outside the `!isFrameComplete()` block (`RenderDelegate.cc:238`).
- **Pin bump:** fork commits, then new `submodule_commits` in `tools/ci/local/deps/pins-image.json`, a new openmoonray asset, and a cold `build-moonray.sh` image rebuild. The mcrt_computation commit must descend from the Watcher fix that `check-image-pins.sh` verifies.
- **Natron side once it lands:**
  - count growth of that stat, at least 64 MiB above its high-water mark, as progress in `ProgressStall` and `ProgressWatch`;
  - stop the clock from resetting the stall watch (`progressStatsOf`);
  - show the figure in the 2D and 3D viewer overlays next to the status.
  - This reverses `MoonRayStall.h:140`'s deliberate exclusion of memory, so add a test where memory is flat and only the clock moves: it must stall.
- **Unsettled:** how often the heartbeat's `isEnoughSendIntervalHeartBeat` fires while render prep has a thread busy, and whether `isCpuUsageReady()` (`_onIdle.cc:795`) holds back the first sample. Both need a runtime check.
