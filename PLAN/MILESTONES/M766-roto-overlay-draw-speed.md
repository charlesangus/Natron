# M766 - Roto Overlay Draw Speed

Make the viewer's Roto overlay draw fast with many shapes. M435 - Overlays Deform Through Warps' GUI bench (cloud VM, RTX 5060 Ti, release AppImage, `.local/vast/runs/cloud-gpu-20261205T021616Z`) measured the plain, unwarped Roto overlay at about 100 ms per redraw (p95) with 500 shapes and 21 ms with 100, with 81–93 viewer stalls (max ~0.5 s) per 500-shape section and no warp at all. Every overlay change waits for a redraw, so this cost is also the floor under M435's warp catch-up times (lens 126 ms, SplineWarp 375 ms, all three warps 461 ms at 500 shapes; user accepted those on 2026-12-04 and asked for this follow-up in F25 - Overlay Flow). Stub: elaborate before starting.

## Scope

**In:**
- Profile the 500-shape Roto overlay redraw (GUI thread and GL) and remove the dominant costs: per-list GL state queries (`NodeOverlayRenderer::draw` calls `glGetDoublev` once per draw list on both the plain and the mapped path), per-shape draw calls and buffer uploads, and any per-redraw rebuild of unchanged draw lists.
- Bring the 500-shape plain redraw well under 50 ms p95 on the bench VM and remove the viewer stalls it causes, without changing what is drawn.
- Re-run M435's `overlay_warp` GUI bench sections and M434's `overlay_draw` bench before and after, in one sitting.

**Out:**
- The warp mapping itself (M435).
- The ~6 s render abort through a CPU warp chain (M765 - Warp Chain Abort Latency).
- Selecting a Roto shape remapping every shape (noted by M435's last fixer: selection changes downstream hashes) — in scope only if the profile shows it on the redraw path; otherwise file it.

**Edge cases:**
- Shapes with feathers, open curves, and selected/hovered shapes draw exactly as before (screenshots before and after).
- HiDPI and the 1920x1080 minimum layout.

**Assumptions:**
- Unconfirmed: the cost is in the overlay draw path (state queries and per-shape GL calls), not in Roto's polygon generation; the profile settles it.

## Decisions

- 2026-12-04 — **Created from M435's budget review (user).** M435 closes on its measured numbers; this milestone takes the base overlay draw cost.
