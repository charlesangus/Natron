# M1171 - Reset Keeps Other Projects' Stamps

> Stub — elaborate at claim.

Blocked on: F58 - Cache Key Correctness landing on main.

**Goal:** a project reset keeps every file stamp that another open project recorded, not just each file knob's current resolved path.

**Context:** deferred from the PR #889 review (F58 - Cache Key Correctness, M1086 - Fresh File Stamps For New Readers). `Project::doResetEnd` calls `FileStampRegistry::clearExcept(keep)`, where `keep` lists only other projects' current file-knob paths plus files OpenUSD still has open. Stamps for animated or frame-varying paths in those projects are dropped, so they can pick up a file edit without a Reload. The fix needs per-project ownership of stamps in `FileStampRegistry`, or `KnobFile` recording every path it stamps. The M940 Decisions already accept a related limit for animated and expression-driven paths.
