# M1223 - Lint On Pushes To Main

M1058 - Leaner CI removed every push-to-main trigger, Lint among them, so two PRs that pass separately but break together go unseen on `main` until the next PR runs Lint. M1184 - Pinned Clang-Format In Dev Image and M1182 - Dev Loop Remote Tier did exactly that: together they broke Format on `main` at 46cdb51b66, and it only came to light as a failed Format check on other PRs, fixed by M1192 - Clang-Format Pin Single Source. Lint takes minutes and needs no build, so it goes back on pushes to `main` (user, 2027-01-01). `Build and test` and the fast cache-warm build stay daily.

## Scope

**In:**
- `.github/workflows/checks.yml` (workflow `Lint`: jobs Format, Lint CI, Code rules) runs on `push` to `main`.
- Format on a push checks the lines the push changed, `github.event.before`..`github.sha`.
- Pushes to `main` never cancel each other's Lint run. Every merge gets its own result.

**Out:**
- `Build and test`, the fast cache-warm build and any other workflow on push to `main`. They stay as M1058 - Leaner CI left them (user, 2027-01-01).
- Lint on pushes to `feature/**` branches.
- Notifications beyond the red commit status and the Actions run.

**Edge cases:**
- `before` is all zeros, or not in the clone (a force-push): fall back to `github.sha~1`, or to the empty tree for a root commit. This is the logic M1058 - Leaner CI removed (`git show bc319b285a -- .github/workflows/checks.yml`).
- A push holding several commits: the Format diff covers them all, since it runs from `before`.

## Phase 1223.1: Push trigger

- [x] M1223.P1.T1 — Run the Lint workflow on pushes to main
  - files: .github/workflows/checks.yml
  - approach: add `push: branches: [main]` under `on:`. Restore the `push)` case in the Format step's `case "${{ github.event_name }}"`, following the block M1058 - Leaner CI removed (see `git show bc319b285a -- .github/workflows/checks.yml`), and fit it to the current `tools/ci/local/clang-format-check.sh diff "$base_rev"` call. Change the workflow's `concurrency.cancel-in-progress` to `${{ github.event_name != 'push' }}` so PR runs still cancel superseded ones while main pushes don't. Update the `workflow_dispatch` comment that says "no PR base" if it now reads wrong. Leave Lint CI and Code rules as they are: they don't depend on the event.
  - verify: `actionlint .github/workflows/checks.yml` and the PR's own Lint pass. Once it merges, the push to `main` starts a `Lint` run with event `push` (`gh run list --workflow checks.yml --branch main --event push`), and its Format log prints `Checking changed C/C++ lines against <before sha>`.
  - size: M

**Verification gate:** PR CI green. After the merge, the push to `main` produces a green `Lint` run (event `push`) whose Format step diffed against the push's `before` sha, and no `Build and test` or cache-warm run started for that push.
- 2027-01-02 — Claimed by natron-executor-1 at the user's request, to merge after F38 - Scene Authoring And Lighting. Overlaps M388 - Docs Site Scaffold in `checks.yml` (it adds a Docs job; this changes `on:`, concurrency and the Format step); started anyway, second to land rebases (user rule 2026-12-31).
- 2027-01-02 — Implemented at 959f980e72 (PR #961, actionlint clean). Review round 1: 3 findings fixed — concurrency group is `github.sha` for pushes (GitHub keeps one pending run per group, so a shared group could drop a merge's Lint run or let a dispatch cancel it), SHAs passed via env. Merges after F38 - Scene Authoring And Lighting (user).
