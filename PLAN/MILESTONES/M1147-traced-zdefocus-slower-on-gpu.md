# M1147 - Traced ZDefocus Slower On GPU

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Traced-lens ZDefocus frames are far slower with the GPU on than with `NATRON_GPU=off`. Measured during M1057 - Faster Anamorphic Lens Tables on an RTX 5070 with a Ryzen 9 5900XT, at 320 x 180, High, render time per frame with the bake included, GPU on / off:

- Orion 50mm at 0.8 m: 20.8 s / 0.47 s.
- Nanomorph-style 35mm at 0.8 m: 41.5 s / 0.40 s, but 0.91 s / 0.78 s at 7.9 m.
- Master Anamorphic 50mm at 0.8 m: 74.9 s / 0.74 s.

The GPU-on racks ran 3 warm-up steps first and may overlap frames, so the ratios are not exact. The build before M1057 - Faster Anamorphic Lens Tables is slow too. During one such frame the card was idle and 11 CPU cores were busy, which points to a slow fallback path. The halo limits in M1101 - Tighter Traced Lens Halo Limits are another suspect. Logs: `.local/tmp/m1057/vm8-results/out/`.

Blocked on: M294 - ZDefocus Engine Revisit and M1057 - Faster Anamorphic Lens Tables, which are changing the same code. Measure again once both are done.

Acceptance sketch:
- The cause is named from a profile.
- With the GPU on, none of the three cases is slower than with it off.
