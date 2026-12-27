"""Writes the native stacks of every thread of this Natron process to a file when it is still
running after a delay.

faulthandler only names the Python frame a hang sits under. A main thread blocked in C++ (a lock,
a condition variable, a thread join) needs the C++ frames of every thread to name what it waits
for, and the thread it waits on. The dump is taken by gdb (else eu-stack) from a separate process,
so it does not need the event loop, the Python lock or any Natron thread to be free.

    import native_stacks
    native_stacks.arm(WATCHDOG_S - 30, os.path.join(gt.OUT, "native-stacks.txt"))
"""
import ctypes
import os
import shutil
import subprocess

PR_SET_PTRACER = 0x59616D61
PR_SET_PTRACER_ANY = ctypes.c_ulong(-1).value

_WATCHER = r'''
pid=$1; delay=$2; out=$3; shift 3
waited=0
while kill -0 "$pid" 2>/dev/null; do
    if [ "$waited" -ge "$delay" ]; then
        echo "native stacks of pid $pid after ${waited}s:" > "$out"
        "$@" >> "$out" 2>&1
        exit 0
    fi
    sleep 1
    waited=$((waited + 1))
done
'''

_watchers = []


def _dump_command(pid):
    gdb = shutil.which("gdb")
    if gdb:
        return [gdb, "-p", str(pid), "-batch", "-nx", "-ex", "set pagination off",
                "-ex", "set print frame-arguments none", "-ex", "thread apply all bt"]
    eu_stack = shutil.which("eu-stack")
    if eu_stack:
        return [eu_stack, "-p", str(pid)]
    return None


def _allow_any_tracer():
    # Yama's ptrace_scope 1, the usual default, only lets an ancestor attach; the dumper is a child.
    try:
        libc = ctypes.CDLL(None, use_errno=True)
        libc.prctl.argtypes = [ctypes.c_int, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_ulong]
        return libc.prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0) == 0
    except Exception:
        return False


def arm(delay_s, path):
    """Dumps the stacks to path if this process still runs delay_s seconds from now. Returns
    False, with the reason in path, when neither gdb nor eu-stack is installed."""
    pid = os.getpid()
    command = _dump_command(pid)
    if command is None:
        with open(path, "w") as f:
            f.write("no native stacks: neither gdb nor eu-stack is installed\n")
        return False
    if not _allow_any_tracer():
        with open(path + ".note", "w") as f:
            f.write("prctl(PR_SET_PTRACER_ANY) failed; attaching may need CAP_SYS_PTRACE\n")
    _watchers.append(subprocess.Popen(
        ["sh", "-c", _WATCHER, "native-stacks", str(pid), str(int(delay_s)), path] + command,
        stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True, close_fds=True))
    return True
