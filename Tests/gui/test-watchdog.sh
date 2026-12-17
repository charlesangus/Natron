#!/usr/bin/env bash
# Usage: Tests/gui/test-watchdog.sh <natron-binary or AppImage>
#
# Checks what run-gui-test.sh records about a hung GUI script: it runs m836_selftest_modal.py, which
# blocks in a modal QMessageBox, under a 60 s timeout and asserts that the run timed out, that
# modal.txt names the dialog and its text, that native-stacks.txt holds the main thread in a Qt event
# loop (or, where ptrace was refused, the thread-state fallback) and that the output named both files.
# One line per assertion; exits non-zero if any failed.
#
# Not a gate script: the run it drives is meant to time out, so it is never passed to build.sh --gui.
# Run it in the natron-dev container against any AppImage (a gate's will do); the harness is shell
# and Python, so changing it needs no Natron rebuild. Native stacks need eu-stack or gdb and ptrace
# rights there, e.g. docker exec -u root --privileged natron-dev bash -c 'cd <repo> && Tests/gui/test-watchdog.sh <AppImage>'
#
# Environment: NATRON_GUI_TEST_OUT (default build/test-watchdog-out); the driver's log of the run is
# written beside it as <out>.log.
set -u

if [ $# -lt 1 ]; then
    echo "usage: $0 <natron-binary or AppImage>" >&2
    exit 2
fi
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="${NATRON_GUI_TEST_OUT:-$ROOT/build/test-watchdog-out}"
LOG="$OUT.log"
DIALOG_TEXT="watchdog self-test: this dialog is never closed"
mkdir -p "$OUT"

echo "running m836_selftest_modal.py with GUI_TEST_TIMEOUT=60 (output in $LOG)"
NATRON_GUI_TEST_OUT="$OUT" GUI_TEST_TIMEOUT=60 \
    "$ROOT/Tests/gui/run-gui-test.sh" "$ROOT/Tests/gui/m836_selftest_modal.py" "$1" > "$LOG" 2>&1
rc=$?

failures=0
result() {
    if [ "$1" -eq 0 ]; then
        echo "PASS $2"
    else
        echo "FAIL $2"
        failures=$((failures + 1))
    fi
}

[ "$rc" -eq 124 ] || [ "$rc" -eq 137 ]
result $? "the run timed out (exit $rc)"

MODAL="$OUT/modal.txt"
grep -q '^active modal widget: QMessageBox' "$MODAL" 2>/dev/null
result $? "modal.txt names the active QMessageBox"
grep -qF "$DIALOG_TEXT" "$MODAL" 2>/dev/null
result $? "modal.txt holds the dialog's text"

STACKS="$OUT/native-stacks.txt"
[ -s "$STACKS" ]
result $? "native-stacks.txt was written"

# The main thread's block: eu-stack's "TID <pid>:" or gdb's "Thread 1 ", up to the next thread.
main_pid="$(sed -n 's/^native stacks of pid \([0-9]*\) .*/\1/p' "$STACKS" 2>/dev/null | head -n 1)"
main_thread="$(awk -v tid="TID ${main_pid:-none}:" '
    $0 == tid || /^Thread 1 / { inside = 1; print; next }
    inside && (/^TID [0-9]+:/ || /^Thread [0-9]+ /) { inside = 0 }
    inside { print }' "$STACKS" 2>/dev/null)"
if grep -q '^--- thread states (no native stacks' "$STACKS" 2>/dev/null; then
    echo "NOTE ptrace was refused or no stack tool was found: $(grep -m1 '^--- thread states' "$STACKS")"
    result 0 "native-stacks.txt holds the thread-state fallback"
else
    printf '%s\n' "$main_thread" | grep -Eq 'QDialog::exec|QEventLoop::exec|_ZN7QDialog4execEv|_ZN10QEventLoop4exec'
    result $? "the main thread's native stack is in QDialog::exec or QEventLoop::exec"
fi

grep -q "^--- hang report: .*/modal.txt" "$LOG"
result $? "the output names modal.txt"
grep -q "^--- hang report: .*/native-stacks.txt" "$LOG"
result $? "the output names native-stacks.txt"

if [ "$failures" -ne 0 ]; then
    echo "--- last lines of $LOG"
    tail -n 60 "$LOG"
    echo "test-watchdog: $failures assertion(s) failed"
    exit 1
fi
echo "test-watchdog: all assertions passed"
exit 0
