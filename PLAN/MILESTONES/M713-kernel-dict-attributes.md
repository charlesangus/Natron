# M713 - Kernel Dict Attributes

Give the kernel language a dict type: `d@name` reads and writes of dict attributes (`eGeoStorageDict`, added by M362 - Geometry Operators II), plus core dict functions (keys, has, get/set by key, typed getters). Today kernels refuse to read a dict, naming the attribute, and untouched dicts pass through. Dict programs are CPU-only under M408 - Kernel Language GPU Backend. M362 - Geometry Operators II ships in F21 - Geometry Operators, so this milestone waits for F21's landing.

## Scope

**In:**
- `d@name` read and write in kernels, and the core dict functions.
- A clear compile error when a dict program is placed on the GPU backend.

**Out:**
- GPU dict support, owned by no milestone (CPU-only by M408 - Kernel Language GPU Backend).

## Phase 713.1: Language support

- [x] M713.P1.T1 — Add the dict type and d@ attribute access to the kernel language
  - files: kernel language parser, type checker and CPU evaluator (find with grep for the existing `f@`/`s@` attribute handling), Engine/Nodes/Geometry kernel binding
  - approach: Mirror how typed attribute prefixes are parsed and bound; read and write `eGeoStorageDict` values through the attribute accessors; remove the "refuses to read a dict" diagnostic for dict attributes.
  - verify: gtest: a kernel reads and writes `d@meta` and the attribute round-trips through the geometry.
  - size: L

- [x] M713.P1.T2 — Add the core dict functions
  - files: kernel language function table and CPU evaluator, Tests for the kernel language
  - approach: Add keys, has, get and set by key, and typed getters (float, int, string, vector) with a default argument; get on a missing key returns the default.
  - verify: gtest per function including a missing key and a wrong-typed value.
  - size: M

- [x] M713.P1.T3 — Reject dict programs on the GPU backend with a clear error
  - files: kernel GPU backend selection and diagnostics (M408 area)
  - approach: When a compiled program touches a dict attribute or dict function, mark it CPU-only and fall back to the CPU path; report the reason in the node message.
  - verify: gtest: a dict kernel on a GPU-placed node runs on the CPU and reports why.
  - size: M

**Verification gate:** the new kernel dict gtests pass; the existing kernel language tests still pass; PR CI green.

## Decisions

- 2026-12-31 — All tasks landed as 5ba5835364 on milestone/m713-kernel-dict-attributes. A dict program on the GPU falls back to the CPU and says why (T3), rather than the compile error Scope In mentions. Every CPU-only geometry kernel program now reports "Ran on the CPU: <reason>" when a GPU is available, not only dict programs, matching ImageKernel and GeoKernel.md. `setkey` returns a new dict (`d@m = setkey(d@m, k, v)`).
- 2026-12-31 — Gate 1 (fast ctest 1932/1932) green on 5ba5835364. PR #940 review round 1 (Claude; Codex exec failing): 3 low, all fixed in 337a6890e6 (dict bridge cleared per item; dead NaN branch dropped). PR CI on 6953ed7fc9 verifies the fixes.
- 2027-01-01 — PR #940 merged into main as 4574a8ab9e (PR CI 53101658068 green on 548dd77b2c, after merging main for F32 - Curve Networks).
