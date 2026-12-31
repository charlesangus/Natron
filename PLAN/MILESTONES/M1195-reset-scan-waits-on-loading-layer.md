# M1195 - Reset Scan Waits On Loading Layer

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

After M1188 - Open Layer Scan Reset Crash, `Project::reset` checks each stamped USD path with `SdfLayer::Find` (`SceneCaches::appendOpenFileLayerPaths`, `Engine/Nodes/Scene/SceneQueryPool.cpp`). `Find` waits for a layer another thread is still opening (`_WaitForInitializationAndCheckIfSuccessful`, OpenUSD `layer.cpp` ~:1229), so a reset issued while a query stage is mid-load can block the UI thread for up to one layer load. It can also run a layer's last release on the calling thread. Decide whether to stop or cancel query builds before the scan (`stopQueryBuilds`), or to move the scan off the UI thread, so reset never stalls the UI.

Filed from the PR #911 review of M1188 - Open Layer Scan Reset Crash (2026-12-31).

Blocked on: elaboration at claim time.
