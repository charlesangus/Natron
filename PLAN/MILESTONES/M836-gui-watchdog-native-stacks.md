# M836 - GUI Watchdog Native Stacks

When a GUI test script hangs, the harness leaves only Python `faulthandler` stacks, so a hang inside a C++ call (a modal dialog, a blocking quit) cannot be told from a deadlock. This milestone makes a timed-out GUI script record, besides the Python stacks, the native stacks of the Natron process, the active modal widget's class, title and text, and a screen grab. Origin: inbox entry 2026-12-05T23:59:00-05:00 (change-request), found in M631 - Main GUI Check Failures, where m275's hang at `app.resetProject()` had to be diagnosed by inference.

How it works today: `Tests/gui/run-gui-test.sh` runs Natron under `timeout -k 30 $GUI_TEST_TIMEOUT` (default 300 s; the remote gate sets 900) and prints the tail of `natron.log` on a non-zero exit. Each of the 143 or so scripts under `Tests/gui/` starts its own `faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=watchdog.txt)` (for example `m114_rebuild_undo.py` ~51-53) with a `WATCHDOG_S` below the harness timeout, so the process exits on the Python dump before the harness's `timeout` fires. `faulthandler` runs on a C thread without the GIL, so it still dumps when the main thread is stuck in a binding that holds the GIL; a Python thread would not run in that case, so the native dump has to come from outside the interpreter.

## Scope

**In:**
- Native stacks of the Natron process, from outside it, written to `$NATRON_GUI_TEST_OUT/native-stacks.txt` shortly before the harness gives up.
- The active modal widget (`QApplication.activeModalWidget()` class, title, text) and the visible top-level widgets, written to `$NATRON_GUI_TEST_OUT/modal.txt`.
- A screen grab of the test display when a grab tool is present.
- The failure output of `run-gui-test.sh` naming these files and printing the top of the native stacks' main thread, so a gate log shows them without downloading the artifact.

**Out:**
- Changing any script's own `WATCHDOG_S` or the harness timeouts.
- Crash stacks (SIGSEGV, SIGABRT): Natron's own crash handling owns those.
- Windows and macOS: the fork is Linux x86-64 only.

**Edge cases:**
- A script's own `faulthandler` exit would end the process before any dump taken at the harness timeout. The Python side therefore turns `exit=True` requests into dump-only ones (Phase 836.1), leaving the harness `timeout` as the one thing that ends the run.
- Where ptrace of the Natron process is refused (Yama scope, a container without the capability), fall back to each thread's state, kernel wait channel and `/proc/<pid>/task/*/stack` where readable, as `Tests/TestWatchdog.h` does for the execComp children.
- The AppImage's `AppRun` is a launcher: the process to dump is the Natron binary below it, found by walking `/proc/<pid>/task/*/children`, not the launcher.
- No `eu-stack`, `gdb` or grab tool on a runner: the dump says which tool was missing and writes what it can; it never fails the run itself.

**Assumptions:**
- `eu-stack` (elfutils) and `gdb` are present, or can be installed, in the dev image the remote GUI legs run in; Phase 836.2's first task checks and records it. The native dump on the stripped gate AppImage has module-relative addresses only for Natron's own frames; a debug-symbols AppImage gives names.

## Phase 836.1: Python side

- [x] M836.P1.T1 — Make every script's watchdog dump-only and add the modal report
  - files: `Tests/gui/guitest.py` (module top ~1-60, `finish` ~53, `run` ~347), the 143-ish scripts that call `faulthandler.dump_traceback_later` (found by `grep -l dump_traceback_later Tests/gui/*.py tools/bench/gui/*.py`), `Tests/gui/run-gui-test.sh` (exports, in Phase 836.2)
  - approach: in `guitest.py`, at import time wrap `faulthandler.dump_traceback_later` so a call with `exit=True` is registered as `exit=False` and, at the same deadline, a Qt timer on the main thread (which still fires while a modal dialog runs a nested event loop) writes `modal.txt`: `QApplication.activeModalWidget()`'s class name, window title and, for a `QMessageBox` or a widget with text, its text and button labels; then every visible top-level widget's class and title; then the Natron main thread's Python stack as faulthandler already writes it. Log in `modal.txt` that no modal widget was active when there was none, so the absence is data. Keep the wrapper small and inside guitest; do not edit the scripts. Check by grep that every script that sets a watchdog imports `guitest` before calling it, and list any that does not in Decisions (those keep today's behaviour).
  - verify: `Tests/gui/m836_selftest_modal.py` (created in Phase 836.3) run through `run-gui-test.sh` with a 40 s timeout writes `modal.txt` naming the QMessageBox and its text; an ordinary passing script's run writes no extra file and its exit code is unchanged.
  - size: M

**Phase 836.1 gate:** the modal self-test of Phase 836.3 for this part; `m114_rebuild_undo.py` and `m177_background_frozen.py` still pass.

## Phase 836.2: Harness side

- [x] M836.P2.T1 — A native-stack helper for a running process
  - files: `Tests/gui/native-stacks.sh` (new), read `Tests/TestWatchdog.h` (~55-130) and `tools/bench/gui/profile_ops.sh` for the existing eu-stack and gdb recipes
  - approach: `native-stacks.sh <pid> <out-file> [budget-seconds]` dumps one process: `eu-stack -p <pid>` first, then `gdb -p <pid> -batch -ex "thread apply all bt"` with whatever time eu-stack left, under one deadline (60 s by default, as `TestWatchdog::kDumpBudgetSeconds`), and on a refused ptrace writes each thread's `/proc/<pid>/task/<tid>/comm`, `stat` state and `wchan` instead, with a line saying why. The first lines record the tool versions, the ptrace scope (`/proc/sys/kernel/yama/ptrace_scope`) and which tools were missing. Never use `pgrep`/`pkill -f` patterns in the script (they self-match); address processes by pid only. Exit 0 always.
  - verify: `Tests/gui/native-stacks.sh $$ /tmp/out.txt` on a `sleep 100` child writes its stack; run once inside the natron-dev container (note the container needs `-u root --privileged` for eu-stack) and once as an ordinary user, where the fallback section must appear; record which of the two the remote runner image gives in Decisions.
  - size: M

- [x] M836.P2.T2 — Run the helper from `run-gui-test.sh` before the timeout kills Natron
  - files: `Tests/gui/run-gui-test.sh` (the launch ~245-262, the failure report ~263-280)
  - approach: keep `timeout -k 30 "$TIMEOUT"` and the exit-code meanings (124 timed out, 137 killed) exactly. Run Natron through it in the background (`&`, capture `$!`), and start a watcher subshell that sleeps `TIMEOUT - LEAD` seconds (LEAD = 75, the dump budget plus time for output to reach the log; skip the watcher when TIMEOUT is not above LEAD + 30), then finds the Natron process by walking `/proc/<timeout pid>/task/*/children` down to the first process whose `/proc/<pid>/exe` is not a shell, `timeout` or `AppRun` script, and runs `native-stacks.sh` on it into `$OUT/native-stacks.txt`, plus a grab of `$DISPLAY` into `$OUT/screen.png` with the first of `import`, `xwd` (converted) or none. `wait` for Natron, kill the watcher on exit, and keep the final `natron exit=...` line. On a non-zero exit, after the `natron.log` tail, print the paths of the files that exist and the first 40 lines of `native-stacks.txt`. Export `GUI_TEST_TIMEOUT` so `guitest.py` can reach it if needed; export `NATRON_GUI_TEST_DUMP_LEAD_S` for the Python timer to fire at the same moment as the shell, at least 5 s apart so the two dumps do not overlap.
  - verify: with `GUI_TEST_TIMEOUT=90`, a script that blocks writes `native-stacks.txt` at about 15 s before the kill; an ordinary passing script's output and exit code are byte-identical to before apart from the unchanged final line; `.github/workflows/remote-build.yml`'s GUI step (~979-1000) needs no change, since its outer `SCRIPT_TIMEOUT` (1500) is above `GUI_TEST_TIMEOUT` (900).
  - size: M

**Phase 836.2 gate:** the self-test of Phase 836.3 passes in the container with the native and modal files written.

## Phase 836.3: Self-test

- [x] M836.P3.T1 — A hanging script and a driver that checks what the harness recorded
  - files: `Tests/gui/m836_selftest_modal.py` (new), `Tests/gui/test-watchdog.sh` (new)
  - approach: the script opens a `QMessageBox` with a known text through a timer, so the dialog's `exec()` runs on the main thread, and never closes it; with `GUI_TEST_TIMEOUT=60` the harness must dump. `test-watchdog.sh <natron-binary>` runs `run-gui-test.sh` on it with that timeout and asserts: exit status 124 or 137; `modal.txt` names the `QMessageBox` and the known text; `native-stacks.txt` exists and contains a frame in `QDialog::exec` or `QEventLoop::exec` for the main thread (or, when ptrace was refused, the fallback section); the output printed those paths. Print one line per assertion and exit non-zero on a failed one. Add a second case with `app.resetProject()`-style blocking only if one can be made cheaply; otherwise record in Decisions that the dialog case stands for it. The driver is not a gate script (it expects the run to time out), so it is not listed for `build.sh --gui`; document in the script header that it runs in the natron-dev container against any AppImage, and no Natron rebuild is needed to change the harness.
  - verify: `Tests/gui/test-watchdog.sh <AppImage from a gate>` in the natron-dev container exits 0; the same run against a harness with the watcher disabled (temporarily) exits non-zero.
  - size: M

**Verification gate:** `Tests/gui/test-watchdog.sh` passes against a current gate AppImage in the natron-dev container; one remote GUI gate (`build.sh --gui` with two ordinary scripts, for example `Tests/gui/m114_rebuild_undo.py` and `Tests/gui/m177_background_frozen.py`) passes with its logs and exit codes unchanged and no leftover watcher process; a deliberately blocked script in that gate (a temporary commit, not merged) shows `native-stacks.txt` and `modal.txt` in its uploaded output.

## Decisions

- Implemented in 9078505307 on milestone/m836-gui-watchdog-native-stacks.
- Short timeouts: P2.T2's "skip the watcher at or below LEAD + 30" contradicted the 40/60/90 s self-test timeouts. The lead now scales: above 105 s it is 75 s with a 60 s dump budget as planned; at or below 105 s it is half the timeout with a budget 10 s under that; below 40 s there is no native dump.
- `guitest.py` sets the Natron process ptraceable by any process (PR_SET_PTRACER), since the dumper is not Natron's parent and Yama scope 1 would refuse it.
- All 162 scripts that set a watchdog import guitest first, so none keep the old exit-on-watchdog behaviour. A hung script now runs to the harness timeout (900 s on the remote gate) instead of its own WATCHDOG_S; the Python dump still happens at WATCHDOG_S.
- No `app.resetProject()`-style second self-test case; the QMessageBox case stands for it.
- The dev host has no Docker, eu-stack or gdb; native-stacks.sh was checked only through its /proc fallback there. The remote runner's ptrace result is recorded after the gate.
- Remote runner (gate run 49935450862, AppImage of run 49922113033): the dumper runs as uid 0 with ptrace_scope 1, eu-stack 0.194 and gdb 16.3 present; the self-test's `native-stacks.txt` shows the main thread in `QDialog::exec`, and `modal.txt` names the QMessageBox, its text and buttons. `m177_background_frozen` passed; `m114_rebuild_undo` failed identically with main's harness (control run 49938478749), so it is pre-existing and filed to the inbox. That gate's self-test run stands for the "deliberately blocked script" check, so no temporary commit was needed.

Shipped: PR #690 squash-merged as 1b0cc889ed on 2026-12-17.
