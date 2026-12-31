# M1192 - Clang-Format Pin Single Source

Follow-up to M1184 - Pinned Clang-Format In Dev Image and M1182 - Dev Loop Remote Tier, which crossed on main. M1184 moved the `clang-format` fetch.py entry from `tools/ci/local/deps/pins-assets.json` to `pins-image.json`, and added `tools/ci/local/check-image-pins.sh`, which reads the wheel version out of `.github/workflows/checks.yml`. M1182 then added `tools/ci/local/clang-format-check.sh` (`version | install | diff`), which reads the pin from `pins-assets.json`, and changed `checks.yml` to call it rather than name the wheel. On main 46cdb51b66 both break: `clang-format-check.sh install` finds no clang-format entry, so the Format check fails, and `check-image-pins.sh` exits 1 with "could not read clang-format version (.github/workflows/checks.yml='')".

## Phase 1.1 - One pin, one reader

- [x] **M1192.P1.T1** — Point clang-format-check.sh at pins-image.json and make check-image-pins.sh compare the remaining copies.
  - size: M
  - files: tools/ci/local/clang-format-check.sh, tools/ci/local/check-image-pins.sh, possibly .git-hooks/pre-commit, tools/install-git-hooks.sh, tools/ci/local/README.md
  - approach: `clang-format-check.sh` reads `deps/pins-image.json`. `check-image-pins.sh` drops the checks.yml wheel-name comparison (checks.yml no longer carries a version) and keeps the comparisons against the hook, the install script, the README and the entry's url/asset; if the hook or installer now go through `clang-format-check.sh` too, drop those comparisons as well rather than compare a file with itself.
  - verify: `tools/ci/local/check-image-pins.sh` exits 0; `tools/ci/local/clang-format-check.sh version` prints 21.1.8; `clang-format-check.sh install` in a scratch venv installs the wheel; a deliberate drift in a remaining copy makes check-image-pins.sh exit 1 naming the file; PR CI Lint and Format pass.

**Verification gate:** PR CI green, including the Format and pin checks.

## Decisions
- 2026-12-31 — P1.T1 done in 288b8fbc34 on milestone/m1192-clang-format-pin-single-source. check-image-pins.sh also compares the root README.md pin now; install-git-hooks.sh and the pre-commit hook still hard-code PIN_VERSION, so their comparisons stay.
- 2026-12-31 — Review round 1 (Claude sonnet): no findings. Lint, Format and Code rules green on PR #910; merging as soon as the required Build and test run passes (branch protection), since main's Format check is broken for every PR until this lands.
- 2026-12-31 — Merged as 65a3b5b837 with --admin (user approved the force merge) before the required Build and test run finished; Lint and Format were green.
