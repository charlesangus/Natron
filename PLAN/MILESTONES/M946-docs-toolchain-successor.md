# M946 - Docs Toolchain Successor

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised by natron-executor-3, 2026-12-16 (refs M388 - Docs Site Scaffold).

Material for MkDocs announces end of life on 2027-05-05 (printed by mkdocs-material 9.8.2). Plan a docs-toolchain decision before then: pin and freeze, move to its successor, or switch generator. `tools/docs/build.sh` sets `NO_MKDOCS_2_WARNING=1` to hide the banner.

Acceptance sketch:
- A decision on the docs toolchain is recorded before 2027-05-05, and the docs build follows it.
- The banner suppression in `tools/docs/build.sh` is removed or justified by the decision.

## Scope

**In:**
- Migrating `tools/docs/build.sh` and the docs config to Zensical.

## Decisions

- End of life: 2027-05-05 for Material for MkDocs. The decision must land before then.
- 2026-12-22 — Toolchain chosen (user): keep Material for MkDocs for 1.0, then move to Zensical once its versioning (native, or the mike fork published) and plugin support (awesome-pages) settle, before 2027-05-05. Starlight and Sphinx+MyST were weighed and declined. Zensical builds the existing `mkdocs.yml`, so the pages are untouched.
