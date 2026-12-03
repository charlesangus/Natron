# M721 - Remote Build Attach And Timeout

`tools/ci/remote/build.sh` waits a hard-coded 300 s (`FIND_TIMEOUT_SECS`, line 109) for the dispatched remote-build.yml run to appear. On 2026-12-02 under load, three dispatches appeared 5-6 min later and ran, but build.sh had already exited "no run with token ... appeared", so the gate reported failure with stale local results and a relaunch started a duplicate run.

## Scope

**In:**
- A longer, env-overridable wait, the token printed on timeout, and an attach mode.

**Out:**
- Changing how runs are dispatched.

## Phase 721.1: Wait and attach

- [x] M721.P1.T1 — Lengthen the run lookup wait, make it overridable, and print the token on timeout
  - files: tools/ci/remote/build.sh
  - approach: Default `FIND_TIMEOUT_SECS` to 900, read it from the environment when set, and on timeout print the dispatch token and the exact attach command.
  - verify: bash -n passes; with FIND_TIMEOUT_SECS=5 and no matching run the script exits non-zero printing the token.
  - size: S

- [x] M721.P1.T2 — Add an --attach <run-id> mode that collects an existing run
  - files: tools/ci/remote/build.sh
  - approach: Skip dispatch and lookup and go straight to the existing wait and result collection for the given run id, so a late-appearing run is adopted instead of relaunched.
  - verify: Attaching to a completed recent run collects its results without dispatching anything.
  - size: M

**Verification gate:** `--attach` collects a known finished run, and a forced short timeout prints the token.
- 2026-12-03 (PM) — Merged as PR #493 (352a1c4345) after two green PR CI attempts on run 47019473245. `--attach` infers the run's mode from its title and artifacts; it refuses cache-warm runs and a goldens run from another commit unless NATRON_ATTACH_ANY_HEAD=1.
