# open-display-transform (vendored DCTL reference)

| | |
|---|---|
| Repository | https://github.com/jedypod/open-display-transform |
| Commit | `d6e81ea69be2bea68ad93fc08bf4b711d1460395` |
| Commit date | 2026-10-28T07:18:17-07:00 |
| Author | Jed Smith |
| Licence | GPL-3.0 (`LICENSE`, copied from the same commit) |

## Files

Each file is a byte-identical copy of `git show d6e81ea69be2bea68ad93fc08bf4b711d1460395:<path>`,
kept under the same relative path:

- `LICENSE`
- `display-transforms/opendrt/OpenDRT.dctl`
- `display-transforms/opendrt/OpenDRT.nk` (control audit only; not compiled)
- `display-transforms/opendrt/docs/opendrt-parameters.md`
- `utilities/GamutConvert.dctl`
- `utilities/GamutConvertFull.dctl`
- `utilities/LogConvert.dctl`

## Rules

- Never edit these files. They are compiled as C++ through `Tests/Dctl/DctlShim.h` and serve as
  the live parity reference for the native ODT nodes; formatters and comment checks skip this
  directory.
- New DCTLs come from the same commit, under their upstream path, and are added to the list above.
- A repin replaces every file here from the new commit, updates the commit and date above, and
  re-runs every test suite under `Tests/Dctl/` (the `Dctl*` suites and every parity suite that
  compares against these programs).
