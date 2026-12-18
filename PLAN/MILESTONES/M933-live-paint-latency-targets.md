# M933 - Live Paint Latency Targets

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Epic E9, Feature F11 - Texture Painting or after it. Filed 2026-12-14 (change-request, refs M845 - GPU Clone And Smear Brushes).

Every texture-paint brush meets the p95 targets on the per-brush GPU-VM bench (`Tests/gui/m819_paint_perf.py`, RTX 3060 at 60 Hz): pen-down <= 33 ms, move <= 33 ms, pen-up <= 50 ms. Smear's pen-down is exempt. The user's 2026-12-07 move target was 16 ms; M845 measured against 33 ms.

Acceptance sketch:
- Every brush meets pen-down <= 33 ms, move <= 33 ms and pen-up <= 50 ms at p95 on the GPU-VM bench (Smear's pen-down exempt).
- The 2026-12-07 move target of 16 ms is revisited once these targets hold.

## Scope

**In:**
- Where M845 left it (bench 16, cloud-gpu-20261214T214526Z, see M845's Decisions): move p95 is 36-55 ms; pen-down is 34-41 ms on Eraser, Clone and Blur, and 68 ms on RevealBase; pen-up on ClonePaint is 51 ms.
- Known causes: a one-sample stroke lag (the user decided to keep it: the curve's last segment needs the next sample); a vsync wait of up to one period between a finished live frame and its swap; fresh-row strokes cost more; RevealBase reads its base pages at pen-down (a hover-time warm-up needs the cursor's mesh position); Smear still uses two submits per lay.
- Candidates: compose live frames just before vsync, letting a newer frame replace the waiting one; warm RevealBase's base pages on hover; a single submit for Smear.

**Out:**
- Swap-interval or vsync changes.
- Extra VRAM copies of the painted state.
- Anything that stops the viewer showing data exactly.
- Removing the one-sample stroke lag (user decision: keep it).

**Assumptions:**
- Benches run on the GPU host or a cloud VM (cloud-gpu skill), never the dev host, with before and after in one sitting.

## Decisions

- 2026-12-07 — (user) Move target was 16 ms. M845 measured against 33 ms.
- The one-sample stroke lag stays: the curve's last segment needs the next sample (user, recorded in M845's Decisions).
