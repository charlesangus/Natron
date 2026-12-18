# M947 - Optional Libgcc Glibc Floor

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Found by natron-executor-3, 2026-12-16, while writing M388 - Docs Site Scaffold's Install page.

The release AppImage's `lib/optional/libgcc/libgcc_s.so.1` needs `GLIBC_2.35` (`_dl_find_object`), but the documented floor and the main binaries are glibc 2.34 (Rocky 9). EL9 back-ports the symbol, so the distros we list are fine, but a plain glibc 2.34 system such as Fedora 35 would probably fail whenever the optional libgcc is selected. Either build the optional libgcc against 2.34 or raise the documented floor to 2.35.

Acceptance sketch:
- The optional libgcc loads on every system the documented floor allows, or the documented floor says 2.35.

## Scope

**In:**
- Choosing between building the optional libgcc against glibc 2.34 and raising the documented floor to 2.35, and doing it.
- Updating the Install page if the floor changes.

**Assumptions:**
- Linux x86-64 only. The Fedora 35 failure is probable, not verified.
