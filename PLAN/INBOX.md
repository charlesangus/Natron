## Pending

### 2026-11-29 — change-request — Layered read breakout script (from M79)
- refs: M79
- from: bosley-executor (user request at M79 UAT)

New milestone, **Layered Read Breakout**: a script (menu action / Python) that takes a Read of a layered document (PSD and the other formats M79 - Layered Document Readers added) and "breaks it out" into one node per layer — each layer read on its own, with its blend mode, opacity, visibility, mask and offset carried onto merge/grade nodes — and re-assembles them in layer order so the rebuilt tree matches the Read's composite. Acceptance: on the M79 fixtures the re-assembled result matches the composite within tolerance; groups/folders become nested assemblies or backdrops; unsupported blend modes or effects are flagged rather than silently dropped. Like Nuke's PSD breakout, but no Nuke references in code or docs.
