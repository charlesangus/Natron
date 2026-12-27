# M1130 - Stills Thumbnail Job Load And Lifetime

> Stub — elaborate at claim.

**Goal:** The Stills Library's background thumbnail job must not hurt session interactivity, must make visible progress, and must die with Natron.

**Context (user, 2026-12-27, seen while testing F65 - Edit Mode):**
- The stills thumbnails background job uses far too much memory and CPU and makes the session less responsive.
- It doesn't exit when Natron is closed or killed (orphaned child process).
- It is very slow: it ran for a long time showing "0 of 2 thumbnails".

Related done work: M950 - Background Take Thumbnails, M963 - Photo Thumbnail Renderer Surfaces Child Errors (F45 - Stills Library).

Likely tasks: lower priority/nice and bounded threads/memory for the child; tie the child's lifetime to the parent (PR_SET_PDEATHSIG or a pipe watchdog); find why two thumbnails take so long.
