# M1049 - Search Path Colour File Gaps

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Two gaps that were there before M1028 - ICC Engine and were found while fixing its review. Both need that milestone's code, which reaches main with F64 - Display Rendering And Print.

- **Stale renders:** a colour file named through the OCIO config's search path or a context variable is not in the render hash, so replacing it on disk and pressing Reload does not change the hash. `docs/cache-invalidation/icc.md` documents it.
- **Unchecked ICC files:** `OCIOCDLTransform` hands its file to OpenColorIO without the ICC check that `OCIOFileTransform` now makes, so a profile with tables could load as its matrix.

Blocked on: F64 - Display Rendering And Print landing on main.

Acceptance sketch:
- Replacing a search-path file and pressing Reload re-renders every node that reads it.
- `OCIOCDLTransform` reports an error for a file that is an ICC profile.
