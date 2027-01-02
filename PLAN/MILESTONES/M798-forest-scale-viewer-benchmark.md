# M798 - Forest Scale Viewer Benchmark

Measure the 3D viewer against a Clarisse-class environment. Clarisse claimed interactive viewing of hundreds of billions of instanced polygons. This milestone generates a synthetic forest stage and benchmarks open time, first frame, orbit frame rate and memory in Storm across draw modes, on a cloud GPU VM. It also runs the Island scene. The output is a report. Findings become follow-up milestones, and there is no pass bar (user, 2026-12-05).

Code and tools (2026-12-05):
- Viewer budgets: M481 - Viewer Polygon Budgets (stand-ins, cull distance, fraction drawing). Orbit work: M679 - Viewer Budget Orbit Performance. Draw states: F4 - Heavy Scene Viewer.
- Bench tooling: `tools/bench/` (README, scripts, baselines). GUI bench runner: `run.sh --xvfb` detaches, so wait for `<out>/*.done`. Cloud GPU: the `cloud-gpu` skill (`--stage` inputs via R2, one VM at a time, queue through `build/vast-logs/vm-queue.sh`).
- Island scene: in `.local` on both hosts.

## Scope

**In:**
- A generator script `tools/bench/forest/make_forest.py`. It writes a USD stage of:
  - A 4 km × 4 km terrain mesh.
  - 10 tree prototypes of about 1M triangles each, procedurally generated, each with a proxy-purpose stand-in.
  - A PointInstancer of 1M instances, with optional 10 nested instancers of 100k.
  - About 10^12 instanced triangles in all, deterministic by seed.
- A bench script that opens the stage in Natron under real Xorg on the VM and records:
  - Time to first frame.
  - Orbit fps over a fixed camera path in BBox, Budgeted (default M481 budgets) and Full draw modes.
  - Peak RSS and VRAM.
  - The same runs on Island.
- Within the ~30 min bench budget per run (trim reps if needed).
- Report `tools/bench/forest/REPORT.md`: the table, a comparison with Clarisse's published claim, and ranked bottlenecks with profile evidence. Each actionable bottleneck is listed as a proposed follow-up milestone in the PR body and under the board's `# Open questions` for `/cat-plan`.

**Out:**
- Fixing anything found: follow-up milestones.
- Cycles/MoonRay render benchmarks: no milestone.

**Edge cases:**
- Full draw mode exceeds VRAM: recorded as the result, not a failure (project rule: GPU VRAM is a real limit).
- The VM's tunnel drops mid-run: the run is re-queued, never overlapping another VM.

## Phase 798.1: Benchmark

- [x] M798.P1.T1 — Forest generator
  - files: `tools/bench/forest/make_forest.py` (new), `tools/bench/forest/README.md` (new)
  - approach: Use pxr Python to write terrain, procedural tree prototypes (recursive branch cylinders and leaf cards to reach the triangle target), proxies and the instancer(s), with seed and scale flags (`--instances`, `--tris-per-tree`) so a small variant runs locally.
  - verify: `make_forest.py --instances 1000 --tris-per-tree 10000` writes a stage that `usdchecker` accepts. The full size stage's summary line reports instance and triangle counts.
  - size: M
- [x] M798.P1.T2 — Viewer bench script
  - files: `tools/bench/forest/bench_viewer.py` (new, a Natron GUI script), `tools/bench/forest/run_forest_bench.sh` (new)
  - approach: Load the stage into USDRead, look through a bench camera, and step a fixed 360° orbit path, timing frames per draw mode. Record first-frame time, RSS and VRAM (`nvidia-smi` sampling). Output JSONL to the bench out dir, with a `.done` marker.
  - verify: A local small-variant run under Xvfb writes a JSONL with all three modes and a `.done` file.
  - size: M
- [ ] M798.P1.T3 — VM run and report
  - files: `tools/bench/forest/REPORT.md` (new)
  - approach: Run on one cloud GPU VM (staging the generated stage through R2) for the forest and Island. Profile the slowest mode, then write the table, the Clarisse comparison and the ranked bottlenecks with proposed follow-ups.
  - verify: The report has numbers for every mode on both scenes, and every proposed follow-up cites profile evidence.
  - size: M

**Verification gate:** The generator and bench scripts are merged with CI green. `REPORT.md` is complete with both scenes. Proposed follow-ups are listed in the PR body and logged under `# Open questions`.

## Decisions
- 2026-12-05 — Synthetic 1M-instance forest plus Island, as a report with no fps pass bar (user, grill).
- 2027-01-02 — P1.T1 in 99a16a80ee (milestone/m798-forest-scale-viewer-benchmark): make_forest.py writes a .usdc with each prototype stored once; small variant (1000 instances, 10k tris) 13.9 MB, full size (1M instances, 10 × ~1M-tri prototypes, 10^12 instanced tris) 222 MB in 38 s, byte-identical across runs with the same seed; usdchecker (natron-dev container) passes small, --nested 10 and full. P1.T2 deviation: the bench orbits the viewer's own camera framed on the stage with exact mouse deltas instead of a stage bench camera, since a stage camera can't be made the view from Python and animating one by knob edits re-syncs the stage (it would time the sync, not the draw). BBox mode = USDRead Levels draw, Budgeted = Geometry with the default viewer polygon budget, Full = budget off.
- 2027-01-02 — P1.T2 in b89b3ad34d: local Xvfb run of the small stage on a release AppImage (llvmpipe) wrote open + bbox + budgeted + full records and a .done marker (exit 0): first frame 1.8 s, BBox 30.5 fps, Budgeted 0.11 fps, Full 0.14 fps, peak RSS 1.1 GB; software GL numbers only, the real ones come from the VM.
- 2027-01-02 — VM runs 2 and 3 (RTX 3090): Island BBox/Budgeted/Full valid (15.9/13.9/0.23 fps), forest BBox valid (115-141 fps). Forest Budgeted is not a valid draw (the budget counts proxies while Storm draws render meshes, ~1.9e11 tris) and forest Full fails (empty image, garbage timers, later passes poisoned) — both viewer bugs. Bench fails invalid Storm frames and keeps Full last (b09e59ebcf). Follow-ups M1225-M1230 added. User chose to hold this milestone until M1225 and M1226 land, then re-run the forest (2027-01-02).
