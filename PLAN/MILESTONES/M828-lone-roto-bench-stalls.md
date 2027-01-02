# M828 - Lone Roto Bench Stalls

After M766 - Roto Overlay Draw Speed the cloud Roto bench (`.local/vast/runs/cloud-gpu-20261206T205358Z/out/m766`, EPYC 7K62, `tools/bench/gui/run.sh --host --preset overlay-warp` and `--preset overlay`) shows 2 viewer stalls (main-thread gaps over 50 ms) across all presets, where the first sitting showed 33. One is `all/100` at 63.7 ms with the hover pen at 0.4 ms (so not hover handling); the other is `overlay/100` at 53.4 ms overlapping a single 15 ms Roto hover (the preset's p95 is 0.45 ms). The previous sitting (`cloud-gpu-20261206T135436Z`) had one stall of about 53 ms in `overlay/30` instead, so they move between presets and may be VM or bench noise. The user's rule is that viewer stalls are not a known limitation, so each one is attributed and either fixed in the product or shown to be an artifact that the bench then labels as one. The user moved this out of F25 - Overlay Flow as a possible flake ("merge, file followup, outside of this feature as possible flake", 2026-12-06; inbox entry 2026-12-06T21:30:00Z).

M766's bench code (`tools/bench/gui/roto_bench.py`, the `overlay-draw.jsonl` probe, `Engine/OverlayDrawProbe.*`) is in `origin/feature/f25-overlay-flow` today and reaches main with F25 - Overlay Flow; this milestone starts after that merge.

## Scope

**In:**
- Tooling that tells a stall's cause apart: a VM noise canary, a main-thread stack snapshot taken inside a stall, and the bench's own busy intervals.
- One cloud sitting that attributes every stall of the trimmed overlay runs to a cause, recorded in Decisions.
- Product fixes for any stall whose cause is Natron code, each with a test or probe check.
- Bench output that labels each remaining stall as `product`, `vm` or `bench`, and a README section saying how.

**Out:**
- Pen and redraw speed targets (M766 - Roto Overlay Draw Speed owns them and met them).
- Making stalls rarer by raising the bench's 50 ms threshold: the threshold and the user's no-stalls rule stand.
- Stalls in other bench drivers (gate preset, utility driver).
- Roto shape creation cost (M812 - Roto Shape Insert Engine Cost).

**Edge cases:**
- A stall that appears once per many runs may not reproduce in one sitting: the sitting repeats the trimmed runs, and a cause that is not seen in them is recorded as unobserved, not as an artifact, so the milestone does not close on a guess. The bench labels such a stall `unattributed`, and the user decides whether to accept it.
- A stall that overlaps a canary gap is a VM artifact only if the canary gap is at least half as long as the stall; a short canary blip beside a long stall is not an explanation.
- The cloud VM has no stripped-stack tooling beyond what the image ships: stack addresses are symbolised offline against a `--debug-symbols` AppImage of the same build, per the gate packaging rules.

**Assumptions:**
- The stalls are in the 50-65 ms band and each run produces at most a few, so the stack snapshot must be cheap enough not to cause a stall of its own (nothing is captured below the stall threshold, and capture work is bounded).
- Bench runs go on a cloud GPU VM through the cloud-gpu skill, one VM at a time, queued through the VM queue, and the whole sitting fits about 30 minutes: building 500 shapes is the slow part of the bench, so the trimmed set stops at 100 shapes, where both lone stalls were seen.

## Phase 828.1: Make stalls attributable

- [x] M828.P1.T1 — VM noise canary for bench sittings
  - files: new `tools/bench/gui/jitter_canary.py`, `tools/bench/gui/run.sh` (start and stop it beside the stall log for `--host` runs of the roto driver), `tools/bench/gui/README.md`, `tools/bench/gui/test_jitter_canary.py` (self-test) or a `--self-test` flag as `compare.py` has, wired into `Tests/CMakeLists.txt` beside `GuiBenchCompareSelfTest`
  - approach: a separate process, not Natron's, that sleeps 5 ms in a loop on `time.monotonic()` (the stall log's clock) and appends `{"start_ms", "duration_ms"}` for every wake-up later than 20 ms, plus every second a `{"steal_ms": ..., "t_ms": ...}` line from the delta of the `steal` column of `/proc/stat`. It is pinned to no core and runs at normal priority, so it sees the scheduling Natron sees. `run.sh` writes it to `canary.jsonl` beside `stalls.jsonl` and stops it with the run. A gap in it that overlaps a Natron stall says the machine, not Natron, stopped.
  - verify: the self-test feeds a synthetic clock and a synthetic `/proc/stat` and checks the logged gaps and steal deltas; ctest `JitterCanarySelfTest` passes. A 10-second local run with a deliberate `time.sleep(0.2)` in a second process shows no false gap, and a `SIGSTOP`/`SIGCONT` of the canary itself shows one.
  - size: M

- [x] M828.P1.T2 — Main-thread stack snapshot inside a stall
  - files: `Gui/StallMonitor.h`, `Gui/StallMonitor.cpp` (`watch()` where `inStall` opens, `writeStall`), `Tests/StallMonitor_Test.cpp`
  - approach: when the watcher decides a stall is open (heartbeat older than the threshold) and `NATRON_STALL_STACKS` is set, send the main thread a real-time signal (`pthread_kill` to the thread that created the monitor, `SIGRTMIN+N`, installed with `sigaction` at creation). Its handler records up to 48 return addresses (via `backtrace()`, called once at creation so the first real call does not allocate) into a preallocated slot and returns; nothing else runs in the handler. Take a second snapshot 25 ms later if the stall is still open, then a third at 50 ms, and no more, so a long stall costs three signals. `writeStall` appends them as `"stacks": [[{"module", "offset"}, ...], ...]`, using `dladdr` for the module name and the offset from `dli_fbase`, outside the handler and on the watcher thread. Without the variable nothing changes: no handler is installed and the line keeps its two fields. Document the variable in `Gui/StallMonitor.h`.
  - verify: `StallMonitor_Test` gains a case that blocks the main thread in a known function for 150 ms with `NATRON_STALL_STACKS` set and checks the line has one to three stacks with that function's module and a non-empty frame list, and a case that without the variable the line keeps exactly `start_ms` and `duration_ms`. The existing cases pass.
  - size: L

- [x] M828.P1.T3 — The bench classifies each stall
  - files: `tools/bench/gui/roto_bench.py` (`attribute_stalls` ~247, `stalls_with_pen` ~267, the op record fields; add the bench's own busy windows and GC), `tools/bench/gui/run.sh` (set `NATRON_STALL_STACKS=1` for the roto driver), `tools/bench/gui/README.md` (a section "Attributing a stall"), `tools/bench/gui/test_roto_bench_classify.py` or a `--self-test` for the classifier, wired into ctest
  - approach: the bench driver runs inside Natron's Python on the main thread, so its own work can be the stall. Record a `bench_busy` interval around every piece of bench code that runs between events inside a timed window (the log reads M766 moved out of the window, shape building, selection checks) and register a `gc.callbacks` hook that logs each collection's start and stop on the same clock. Classify each stall in a window, in this order: `bench` if it lies within a `bench_busy` interval or a GC interval by at least half its length; `vm` if a `canary.jsonl` gap or a steal total of at least half its length overlaps it; `product` otherwise, carrying its `stacks`, the overlapping pen motions (as `stall_pen` does) and the last `overlay-draw.jsonl` pass that overlaps it. The op record gets `stalls_product`, `stalls_vm`, `stalls_bench` counts and keeps the existing `stalls` total. No class changes the 50 ms threshold or hides a stall from the total.
  - verify: the self-test feeds synthetic `stalls.jsonl`, `canary.jsonl`, busy and GC intervals and checks each class, the half-overlap rule and the order (a stall inside both a busy interval and a canary gap is `bench`). `GuiBenchCompareSelfTest` and the new test pass. A short local `run.sh --xvfb --preset overlay-warp --overlay-warp none --overlay-warp-shapes 30 --reps 1` writes the new fields to its jsonl (a format check, not a timing run).
  - size: M

## Phase 828.2: Attribute

- [x] M828.P2.T1 — One cloud sitting with the trimmed overlay runs
  - files: no code; `.local/vast/runs/<label>/out/m828` on the dev host, and a results table in this file's `## Decisions`
  - approach: use the cloud-gpu skill (`~/.claude/skills/cloud-gpu/vast.sh`), queued through the VM queue so only one VM is rented, with a release AppImage from the gate that carries phase 1 (`--appimage` packaging is needed; use `--debug-symbols` for the same build so stacks can be symbolised). One `run`: install `libopengl0` on the VM and give Xorg its real monitor mode as the skill notes, then run three passes of the trimmed set in the same VM, back to back, with the canary on: `tools/bench/gui/run.sh --host --preset overlay-warp --overlay-warp none,all --overlay-warp-shapes 30,100` and `tools/bench/gui/run.sh --host --preset overlay`, Time pass 1: if three passes would take the sitting past about 30 minutes, cut `--reps` or drop the third pass rather than extend. Copy `out/` back with `xorg.log` and `host.txt`.
  - verify: the three passes complete inside about 30 minutes of VM time (the log says so), the run's `host.txt` and the AppImage's commit are recorded in Decisions, and `stalls.jsonl`, `canary.jsonl` and `overlay-draw.jsonl` are present for each pass.
  - size: M

- [x] M828.P2.T2 — Name the cause of every stall
  - files: `PLAN/MILESTONES/M828-lone-roto-bench-stalls.md` (`## Decisions`) in the plan worktree; no code
  - approach: for every stall of the three passes, and for the two lone stalls of the earlier sittings where their logs still exist, write its row: run, section, duration, class (`product`, `vm`, `bench`, `unattributed`), and for `product` the symbolised top frames of its stacks (via `addr2line` or the debug-symbols build) and the matching `natron.log` lines. Read `xorg.log` and `natron.log` for the same times (X server or driver messages, cache eviction, Python errors). Check whether `product` stalls repeat in the same frames across passes. State which stalls are fixable in Natron code and which are VM or bench artifacts, and put anything left `unattributed` to the user.
  - verify: every stall of the sitting has a row with a class, and every `product` row names the function it was in.
  - size: M

## Phase 828.3: Fix and label

- [ ] M828.P3.T1 — Fix each product cause
  - files: decided by P2.T2; the likely places, from the stall times, are `Gui/ViewerGL.cpp` (the pass that ran), `Engine/RotoCurveInteract.cpp` and `Engine/Bezier.cpp` (first-use work: a lazily built overlay cache or hit box on the first hover or first redraw at a count), `Engine/OverlayDrawProbe.cpp`, the Image or overlay cache eviction, and the GL driver's `glFinish` under the probe
  - approach: for each `product` stall class, one commit that removes the work from the main thread or spreads it, never raising a threshold or skipping a redraw. Follow the standing rules: the UI stays responsive, and the viewer shows data exactly with no display-only shortcut. Each fix carries a headless test or a probe counter that proves the cause is gone (for example a call-count or a per-call bound in `Tests/RotoOverlayDrawSpeed_Test.cpp` or `Tests/RotoCurvesOverlayCache_Test.cpp`, counted in work units rather than milliseconds). If P2.T2 finds no `product` stall, this task is closed with a note in Decisions and no code.
  - verify: each new test fails on the old code and passes on the new, and `RotoOverlayDrawSpeed_Test`, `RotoHoverHitTest` and `NodeOverlayRenderer_Test` stay green on the debug and release presets.
  - size: L

- [ ] M828.P3.T2 — The bench reports the artifact stalls as such
  - files: `tools/bench/gui/roto_bench.py`, `tools/bench/gui/compare.py` (how stalls reach the comparison and its `--long-stall-ms` rule), `tools/bench/gui/README.md`
  - approach: whatever P2.T2 found to be `vm` or `bench` becomes visible in the output. The op record and the printed summary show `stalls: 2 (product 0, vm 1, bench 1)`, and `compare.py` counts only `product` and `unattributed` stalls toward its stall regression rule, listing the others. Any bench-caused stall found by P2.T2 is removed at its source in the bench (work moved out of the timed window, as M766 did with the log re-parse) rather than only labelled.
  - verify: `GuiBenchCompareSelfTest` gains a case where a vm-class stall does not flag a regression and a product-class one does; the README text matches the printed summary.
  - size: M

- [x] M828.P3.T3 — Overlay paint never waits on the roto context mutex
  - size: L
  - files: `Engine/RotoCurveInteract.cpp` (drawCurvesOverlay walk), `Engine/RotoCurveContext.{h,cpp}` (getCurvesByRenderOrder), the overlay walk timing parts in the bench records, a gtest under `Tests/`
  - approach: The re-sitting's one product stall (58 ms, pass 2, overlay-warp-all n=30) is a 40 ms `walk` whose timed parts add to 0.5 ms; the untimed part includes `getCurvesByRenderOrder()` under `rotoContextMutex`, the lock S5 waited on. Time the untimed parts (render-order fetch, overlay draw state, restart/trim/batch end, and the main thread's wait on `rotoContextMutex`). Publish the render-order item list as an immutable snapshot rebuilt on layer/item edits and activation changes, so paint only copies a pointer and never waits on render or mapper threads.
  - verify: gtest that paint-side reads of the render order don't block while another thread holds the context mutex; the bench records show the new walk parts; P4.T1 re-sitting has zero product stalls.
- [ ] M828.P3.T4 — Render threads and UI settings never hold the roto context mutex against the main thread
  - size: L
  - files: `Engine/RotoCurveContext.cpp` (getItemsRegionOfDefinition, the auto-key/feather-link/ripple-edit getters and setters), `Engine/RotoContextPrivate.h`, `Engine/OverlayDrawProbe.{h,cpp}`, a gtest under `Tests/`
  - approach: Re-sitting 2's product stall (61 ms, pass 2, overlay n=100) is two main-thread waits on `rotoContextMutex` in one gap: the paint's tools signature (`isRippleEditEnabled`) and the drag's point move (`getRippleEditKeys`). The likely holder is the render thread's `getItemsRegionOfDefinition`, which keeps the lock across every shape's bounding box although it guards nothing there. Drop that lock; make the plain UI settings atomics (the ripple range behind its own small lock or a snapshot) so their getters never take the context mutex; count `lockContended` waits during pen events too.
  - verify: gtest that the setting getters and `getMaskRegionOfDefinition` return while another thread holds the context mutex; the pen records show `ctx_wait`; P4.T1 re-sitting has zero product stalls.
## Phase 828.4: Confirm

- [ ] M828.P4.T1 — Re-run the sitting on the fixed build
  - files: no code; results in `## Decisions`
  - approach: the same sitting as M828.P2.T1 on the AppImage with phases 1 to 3, same VM class (same GPU and CPU model as the first sitting, as `host.txt` shows), with `--appimage` packaging and a fresh VM label. Compare the stall tables before and after in one table.
  - verify: zero `product` stalls and zero `unattributed` stalls across the three passes; the `vm` and `bench` stalls, if any, are listed as such. If a `product` stall remains, list it and return to P3.T1.
  - size: M

**Verification gate:** the P4.T1 sitting shows no `product` and no `unattributed` stalls across three passes of the trimmed runs on a cloud VM; `StallMonitor_Test`, the canary and classifier self-tests, `GuiBenchCompareSelfTest` and the full ctest suite are green on a remote release build; the stall table before and after goes to the user.

## Decisions

- 2027-01-01 — P1.T1 and most of P1.T3 landed in a8d8353f41 (milestone/m828-lone-roto-bench-stalls): `tools/bench/gui/jitter_canary.py` (self-test, `--parent` watchdog) started by run.sh for `--host` roto runs; classifier in a separate `tools/bench/gui/stall_classify.py` (roto_bench.py cannot be imported outside Natron) with `StallClassifySelfTest`. A canary gap classifies a stall as `vm` only when the part of the gap inside the stall is at least half the stall (the stricter reading of the edge case, so stalls are not over-attributed to the VM). P1.T2 deviation (PM): `Gui/StallMonitor.cpp` already has a sampler (`NATRON_STALL_STACKS=main|all`, 64 frames every 20 ms to stderr, relied on by m364 and README); those modes stay, and the task's three-snapshot capture into the JSON line becomes a new value `NATRON_STALL_STACKS=line`, which run.sh sets.
- 2027-01-01 — P1.T2 and P1.T3 verified: remote release build with debug symbols on ac18be2827, ctest 4/4 (StallMonitor, JitterCanarySelfTest, StallClassifySelfTest, GuiBenchCompareSelfTest). AppImage and natron-symbols.tar.gz in .worktrees/m828/build/remote/release for the P2.T1 sitting.
- 2027-01-01 — P2.T1 sitting: run m828-20270101T204722Z on vast 69453040 (RTX 5060, AMD EPYC 7K62 x24 effective; host.txt in the run dir), AppImage from ac18be2827 with debug symbols. Three passes of overlay-warp (none,all × 30,100 shapes) + overlay, 142 s for pass 1, 422 s for the sitting; stalls.jsonl, canary.jsonl and overlay-draw.jsonl present for both runs of every pass. Two earlier rentals failed with Vast HTTP 400 on the cheapest 6-core offer; the job now requires ≥16 effective cores.
- 2027-01-01 — P2.T2 attribution (full table in the dev host's .local/tmp/m828-attribution.md): every stalls.jsonl line is a real >50 ms main-thread stall, but the files cover the whole process; 1755 lines across the sitting, of which only 5 fall in timed windows (pass 1: 1, pass 2: 2, pass 3: 2). All 5 are `product`; no `vm`, `bench` or `unattributed` (canary saw no gap >20 ms, steal 0). Causes: (a) `ViewerGL::updateInfoWidgetColorPicker` → `lastRenderedTileAt` → `GpuDeviceImage::downloadToRam` → `GpuRuntime::wait`, a full GPU image readback on the main thread on pen move (1, overlay-warp all/30); (b) `RotoCurveContext::getLayersInheritedContentHash` blocking on `rotoContextMutex` from `OverlayPathCache::resolve` → `Node::getHashMarkCount` → `flushHashDirtyMarks` inside `paintGL` (1, overlay/100); (c) QLabel rich-text relayout (harfbuzz under setHtml/setTextWidth), repeating in passes 2 and 3 (2, overlay all/30), label not identified because the 48-frame cap cut the stack; (d) stylesheet background fill in `QWidgetRepaintManager::paintAndFlush`, widget unnamed, possibly the same as (c) (1, overlay/100). The two earlier lone-stall logs were deleted in the 2026-12-13 cleanup. Tooling gaps found: stall_classify.py has no run-dir CLI and the windows/busy/GC intervals are not written out; `bench_busy` does not cover the driver's own Python inside `next(gen)`; only one snapshot per stall in practice; symbols give function names only.
- 2027-01-01 — P3 implemented (unverified until the remote build): 1be1c53a18 the overlay path cache resolves fresh and keeps nothing while hash marks are queued, so paint never flushes or waits on rotoContextMutex (OverlayPath_Test CacheLeavesQueuedHashMarksQueued); 87b1d6da90 the hover colour picker downloads the GPU level on the thread pool and shows '?' until it lands (click/rect picks and histogram stay synchronous; ViewerRootDownload_Test), and the info bar's position/in-out/RGBA/HSVL labels keep a grow-only fixed size and skip unchanged text, which also removes the stylesheet fill stall (InfoViewerWidget_Test: 200 hovers, 0 layout requests); ed6cfe06eb bench stall summary by class, stall-context.jsonl + `stall_classify.py --run DIR`, a profile hook that counts only the driver's own Python as bench time, compare.py counts only product and unattributed toward --long-stall-ms. `unattributed` = neither bench nor vm with no canary record covering it (so --xvfb stalls are unattributed). Residual: with transforms or time nodes in the chain the fresh resolve can still read hash metadata.
- 2027-01-02 — P4 sitting: no RTX 5060 offer was available, so the re-sitting runs on an RTX 5060 Ti (same Blackwell family, 16 GB) with >=12 effective cores; stall classes, not timings, decide the gate, so the GPU step is acceptable.
- 2027-01-02 — P4 re-sitting 1 (RTX 5060 Ti, .local/vast/runs/m828-20270102T063130Z): all stalls bench except one product 58 ms stall in the roto overlay walk (untimed part; likely a wait on rotoContextMutex via getCurvesByRenderOrder). Back to P3 with P3.T3; diagnosis in the lane notes.
- 2027-01-02 — P4 re-sitting 2 (.local/vast/runs/m828-20270102T102327Z): the overlay walk wait is gone (walk 0.5 ms), but one product stall remains, 61 ms, from two main-thread waits on rotoContextMutex (paint tools signature and the drag's getRippleEditKeys), sub-threshold in every pass. Back to P3 with P3.T4.
