#!/usr/bin/env bash
# Usage: Tests/gui/native-stacks.sh <pid> <out-file> [budget-seconds]
#
# Writes the native stacks of every thread of one running process to <out-file>: eu-stack first,
# then gdb with whatever of the budget (default 60 s) eu-stack left. Where neither can attach
# (Yama ptrace scope, a container without CAP_SYS_PTRACE, no tool installed) it writes each
# thread's name, state, kernel wait channel and, where readable, kernel stack instead.
#
# The header records the tool versions, the ptrace scope and the missing tools. It always exits 0:
# it runs from a test harness that is already reporting a failure of its own.
set -u

if [ $# -lt 2 ]; then
    echo "usage: $0 <pid> <out-file> [budget-seconds]" >&2
    exit 0
fi
PID="$1"
OUT_FILE="$2"
BUDGET="${3:-60}"
case "$PID" in
    ''|*[!0-9]*) echo "not a pid: $PID" >&2; exit 0 ;;
esac
case "$BUDGET" in
    ''|*[!0-9]*) BUDGET=60 ;;
esac
DEADLINE=$((SECONDS + BUDGET))
PROC="/proc/$PID"

if ! : > "$OUT_FILE" 2>/dev/null; then
    echo "cannot write $OUT_FILE" >&2
    exit 0
fi
exec 3>> "$OUT_FILE"

first_line() {
    local line=""
    IFS= read -r line < "$1" 2>/dev/null
    printf '%s' "$line"
}

# The state letter follows the last ')' of /proc/.../stat, since the command name may hold both.
state_of() {
    local stat
    stat="$(first_line "$1/stat")"
    stat="${stat##*) }"
    printf '%s' "${stat%% *}"
}

MISSING=""
echo "native stacks of pid $PID at $(date -u +%Y-%m-%dT%H:%M:%SZ), budget ${BUDGET}s" >&3
echo "process: $(first_line "$PROC/comm") exe $(readlink "$PROC/exe" 2>/dev/null || echo unreadable) state $(state_of "$PROC")" >&3
echo "dumper uid $(id -u), ptrace_scope $(first_line /proc/sys/kernel/yama/ptrace_scope || true)" >&3
for tool in eu-stack gdb; do
    if command -v "$tool" > /dev/null 2>&1; then
        echo "$tool: $("$tool" --version 2>&1 | head -n 1)" >&3
    else
        MISSING="$MISSING $tool"
    fi
done
echo "missing tools:${MISSING:- none}" >&3

if [ ! -d "$PROC" ]; then
    echo "pid $PID is gone; nothing to dump" >&3
    exit 0
fi

KILL_GRACE=5
remaining() {
    echo $((DEADLINE - SECONDS))
}

# Runs one tool against the process into the output file and succeeds when its output holds a
# stack, judged by pattern: both tools can exit 0 after a refused attach.
dump_with() {
    local pattern="$1" left start rc
    shift
    # The kill grace below comes out of the budget, so the budget is a hard deadline.
    left=$(($(remaining) - KILL_GRACE))
    if [ "$left" -le 0 ]; then
        echo "--- $1 skipped: the ${BUDGET}s budget is spent" >&3
        return 1
    fi
    echo "--- $* (up to ${left}s)" >&3
    start="$(wc -c < "$OUT_FILE")"
    timeout -k "$KILL_GRACE" "$left" "$@" >&3 2>&1 < /dev/null
    rc=$?
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ]; then
        echo "--- $1 ran out of time" >&3
        # A tracer killed mid-attach can leave the process stopped.
        kill -CONT "$PID" 2>/dev/null
    fi
    tail -c +"$((start + 1))" "$OUT_FILE" | grep -Eq "$pattern"
}

DUMPED=0
REASON=""
if command -v eu-stack > /dev/null 2>&1; then
    if dump_with '^TID [0-9]+:' eu-stack -p "$PID"; then
        DUMPED=1
    else
        REASON="eu-stack could not attach"
    fi
fi
if [ "$DUMPED" -eq 0 ] && command -v gdb > /dev/null 2>&1; then
    if dump_with '^#[0-9]+ ' gdb -p "$PID" -nx -batch -ex "set pagination off" -ex "thread apply all bt"; then
        DUMPED=1
    else
        REASON="${REASON:+$REASON; }gdb could not attach"
    fi
fi

if [ "$DUMPED" -eq 0 ]; then
    if [ -n "$MISSING" ] && [ -z "$REASON" ]; then
        REASON="no stack tool installed (missing:$MISSING)"
    elif [ -n "$MISSING" ]; then
        REASON="$REASON; missing:$MISSING"
    fi
    echo "--- thread states (no native stacks: $REASON)" >&3
    for task in "$PROC"/task/*; do
        [ -d "$task" ] || continue
        echo "TID ${task##*/} ($(first_line "$task/comm")) state $(state_of "$task") wchan $(first_line "$task/wchan")" >&3
        if [ -r "$task/stack" ] && stack="$(cat "$task/stack" 2>/dev/null)" && [ -n "$stack" ]; then
            printf '%s\n' "$stack" | sed 's/^/    /' >&3
        fi
    done
fi
exit 0
