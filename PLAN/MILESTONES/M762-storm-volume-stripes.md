# M762 - Storm Volume Stripes

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

On the user's laptop (Intel UHD 620, Mesa 25.2.8, Ubuntu 24.04), Storm draws volumes with green/magenta stripes. The stripes appear with both the Intel driver and llvmpipe. An AMD workstation and the container's llvmpipe (Mesa 25.2.7) render the same scenes clean. Reported during the UAT of F22 - Native VDB.

Already ruled out:
- the texture budget (Natron never downsamples fields);
- our volume shader's colours;
- the Mesa minor version;
- the grade shader's non-finite guard (22b43e36c4), which did not fix it.

Blocked on: gathering more data, then the user deciding whether to proceed (user, 2026-12-03: "let it go for now").

Data to gather when this is picked up, with the repro scripts in `build/f22-stripes/` on the dev host:
- which view shows the stripes: the 3D viewer, USDRender, or both;
- a run with a fresh HOME;
- display transform None/Raw;
- `MESA_SHADER_CACHE_DISABLE=1`;
- `LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=1`;
- `$XDG_SESSION_TYPE` and the display scaling;
- a Storm EXR checked for NaN/Inf.

## Scope

**Out:**
- Volume rendering in the Natron Utility renderer: M760 - Utility Renderer Volumes.

## Decisions

- 2027-01-01 (user) — Cancelled; F56 - Delegate Render Fixes ships without it.
