# M935 - Island Ray Cast Timing Bench

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Follow-up from M783 - Scene Ray Cast (change-request, 2026-12-14, filed from PR #670). Benches run on the GPU host or a cloud VM, never the dev host.

M783's gate asked for a timing line on the full Island scene (build a caster plus 10k rays, cold and warm). The 15 GB dev host can't produce it: `Usd.Stage.Open` with every payload loaded was OOM-killed after about 2 minutes, before any ray-cast code ran. Run `tools/bench/scene_ray_caster_island.py` (set `BENCH_STAGE` to `island.usda`) under NatronRenderer on the GPU host, or on a high-RAM cloud VM (cloud-gpu skill, one VM at a time), and add the line to PR #670 or the milestone's Decisions. That also tests the Assumption that per-prototype BVH sharing keeps memory proportional to unique prototypes.

Acceptance sketch:
- A cold and warm timing line for a caster plus 10k rays on the full Island scene is recorded in PR #670 or M783's Decisions.
- Memory use is checked against the number of unique prototypes.

## Scope

**In:**
- Running `tools/bench/scene_ray_caster_island.py` with `BENCH_STAGE` set to `island.usda` under NatronRenderer on the GPU host or a high-RAM cloud VM.
- Recording the line and the memory check.

**Out:**
- Running it on the dev host.

## Decisions

- Partial results on the dev host, warm times 0.08-0.12 s: Lobby 5.17 s cold (270 BVHs), isDunesB 9.36 s cold (1392 BVHs), isCoastline 4.13 s cold (7 BVHs).
