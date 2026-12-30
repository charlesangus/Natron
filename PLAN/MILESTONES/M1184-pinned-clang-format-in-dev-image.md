# M1184 - Pinned Clang-Format In Dev Image

Sessions that commit from a host or sandbox without the pinned `clang-format==21.1.8` have to
`pip install` it again every time before the pre-commit hook will run. This milestone puts the
pin in the natron-dev image (`tools/ci/local/Dockerfile`). When the host lacks the pin, the hook
then runs itself inside the devshell container instead of failing. A drift check keeps the
Dockerfile, the hook, `tools/install-git-hooks.sh` and the CI `format` job on one version.

## Scope

**In:**
- A clang-format layer in the natron-dev image, pinned by an `ARG` and checked at build time.
- `check-image-pins.sh` fails when any copy of the clang-format pin differs from the Dockerfile's.
- The pre-commit hook falls back to running inside the devshell container when the host has
  no pinned clang-format and Docker is reachable.

**Out:**
- The claude-docker image these sessions run in. It is defined outside this repo (user,
  2026-12-30).
- Moving the CI `format` job off `ubuntu-latest` into the dev image. Its pip install takes
  seconds, and the job would then wait on the dev-image job.
- Formatting rules or the changed-lines-only policy (`DECISIONS/2026-09-01-format-gate-changed-lines-only.md`).

**Edge cases:**
- A commit with no C/C++ staged (including every `.plan/` commit) still exits before any tool
  lookup, so it never starts a container.
- No Docker, or the devshell fails to start: the hook fails with the existing install message,
  which now also mentions the devshell fallback.
- `git commit -a` and partial commits use a temporary index (`GIT_INDEX_FILE`). The in-container
  run must format and re-stage into that same index.
- Commits from a lane worktree at `.worktrees/<id>/` must work, as well as from the main checkout.
- Already inside the container (`NATRON_IN_CONTAINER=1`): never re-exec, so the fallback cannot
  loop.

**Assumptions:**
- `aswf/ci-vfxall:2027-clang21.1` has a `python3` with `pip`, and the base's own clang-format
  21.1.x does not shadow the pip one. The hook already resolves the pip module's binary by path.
- devshell mounts the main checkout at its host path, so worktree paths, the git common dir and
  `GIT_INDEX_FILE` resolve the same inside the container.
- The container's git reads an index written by the host's git.

## Decisions

- 2026-12-30 — Pin goes into natron-dev, and the hook falls back to devshell (user): the claude-docker image these sessions commit from is defined outside the repo, so the hook reaches the pinned tool through the dev container instead.

- 2026-12-30 — Freshness check: clang-format is already a fetch.py pin (pins-assets.json) and CI installs the mirrored wheel, so the image layer moves that entry to pins-image.json and installs the wheel offline; the pins entry, not a Dockerfile ARG, is the one version the drift check compares against.

## Phase 1184.1: Image

- [x] M1184.P1.T1 — Bake clang-format 21.1.8 into the natron-dev image
  - files: tools/ci/local/Dockerfile, tools/ci/local/README.md
  - approach: The pin is already a fetch.py entry (`clang-format`, the 21.1.8 wheel) in
    `tools/ci/local/deps/pins-assets.json`; names are unique across both pins files, so **move**
    that entry into `pins-image.json` (fetch.py reads both, so checks.yml's
    `fetch.py clang-format` keeps working). Add a `# --- clang-format: ...` layer as the **last**
    layer of the Dockerfile, so `--cache-from :latest` keeps every earlier layer. Fetch the
    wheel with `python3 -I /opt/natron-deps/fetch.py clang-format <tmp>/<asset name>` like the
    other fetch.py layers, then `python3 -m pip install --no-cache-dir --no-index <wheel>`
    system-wide with the image's own Python (not `--user`: the container's HOME is a volume).
    End the RUN with checks that fail the build: the hook's module-path lookup
    (`python3 -c 'import clang_format, os; ...data/bin/clang-format'`) gives an executable whose
    `--version` contains the version from `fetch.py --list`, and `git-clang-format` is on PATH.
    Short comment in the house style of the other layers: why the layer exists and why it is
    last. In README.md, say the image ships the pin. dev-image-tag.sh already hashes the
    Dockerfile and pins-image.json.
  - verify: `tools/ci/local/dev-image-tag.sh` prints a new tag. Building the image locally (if
    Docker is reachable) or in the PR's dev-image job succeeds, and its in-RUN checks pass.
    `tools/ci/local/devshell.sh --recreate clang-format --version` reports 21.1.8 through the
    pip module path.
  - size: M

- [x] M1184.P1.T2 — Fail check-image-pins.sh on clang-format pin drift
  - files: tools/ci/local/check-image-pins.sh
  - approach: Add a check, like the existing Slang/glslang ones, that reads the
    `clang-format` entry's `version` from `tools/ci/local/deps/pins-image.json` (after P1.T1
    moves it there). Compare it against `PIN_VERSION="..."` in `.git-hooks/pre-commit` and in
    `tools/install-git-hooks.sh`, and against the version in the wheel file name in
    `.github/workflows/checks.yml`'s "Install clang-format" step and in the entry's `asset`.
    Report each mismatch, or each copy that can't be read, in the script's existing message
    format, and set `status=1`. Update the header comment to name clang-format. The script
    already runs in checks.yml, so CI needs no change.
  - verify: The script exits 0 on the tree. Temporarily change the pin in each of the three
    copies in turn, one at a time, and the script exits non-zero naming that file. Revert each
    change.
  - size: M

## Phase 1184.2: Hook Fallback

- [x] M1184.P2.T1 — Run the pre-commit hook inside devshell when the host lacks the pin
  - files: .git-hooks/pre-commit, tools/ci/local/README.md
  - approach: Put the fallback after the "no C/C++ staged" early exit and before the tool
    checks. If the pinned binary can't be resolved, `NATRON_IN_CONTAINER` is unset, and
    `docker info` succeeds, re-run this same hook inside the dev container through
    `tools/ci/local/devshell.sh`. Locate devshell.sh from `git rev-parse --show-toplevel`, which
    works from `.worktrees/<id>/` too. Then `exit` with the hook's status. The container run must
    start in the same working directory, and git must see the same index there: forward
    `GIT_INDEX_FILE` (git sets it to a temporary index for `commit -a` and partial commits) and
    any other `GIT_*` variable git exports to hooks. Check how devshell.sh passes environment
    into `docker exec`, and extend it there only if it has no way to pass env. Inside the
    container the hook runs unchanged: it formats, re-stages into the forwarded index, and its
    exit code becomes the commit's verdict. If Docker is unreachable or devshell fails to start,
    fall through to the existing `fail_missing_tool` path. Add one line to its message saying the
    hook also runs through devshell when Docker is available. Print one line before the re-exec,
    so a slow first container start is explained. Document the fallback in README.md beside the
    pip install line, and keep that line for hosts without Docker. Never pass `--force` to
    git-clang-format. Keep the existing exit-code handling.
  - verify: On a host without the pip module and with Docker reachable, test in a scratch
    branch, both from the main checkout and from a `.worktrees/<id>` lane: (a) stage a
    misformatted `.cpp` hunk and `git commit`; the commit holds the formatted hunk. (b) Edit a
    tracked `.cpp` unstaged and `git commit -a`; same result. (c) Stage a hunk in a file that
    also has unstaged changes; the hook refuses with the "unstaged changes" message. (d) Commit
    a `.md` only; no container starts. Then hide Docker (`DOCKER_HOST=unix:///nonexistent`) and
    repeat (a): the commit fails with the install message. Drop the scratch branch afterwards.
  - size: L

**Verification gate:** `tools/ci/local/check-image-pins.sh` passes, and fails for each drifted
copy (P1.T2's verify). P2.T1's hook cases (a)–(d) and the no-Docker case behave as listed, from
the main checkout and from a lane worktree. PR CI is green, including the dev-image job that
builds the new image with its in-RUN clang-format checks, and the `format` job.

- 2026-12-30 — The hook uses the main checkout's devshell.sh (found via `--git-common-dir`), not the worktree's: a worktree-created container would mount only that worktree, not the shared git dir. devshell.sh gained `NATRON_DEVSHELL_NO_BUILD=1`, which the hook sets so a commit never starts a local image build. Hook cases (a)–(d) and no-Docker verified from a scratch clone and its lane worktree against a locally built test image, under a separate container name.
