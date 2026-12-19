# Merge when main moved disjointly

A lane whose PR CI (or gate) passed on main at commit X may merge after main has moved, without another CI cycle, if the files changed on main since X share none with the lane's diff. Overlap → merge main in and re-run CI. Chosen by the user on 2026-12-18 after M852 - Utility Renderer Points was re-queued three times by unrelated merges (each CI cycle ~2 h, main moving about hourly). Refines §9a's "merge only if the gate passed on the current default branch" for this project.
