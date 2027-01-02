"""Plumbing shared by the Natron GUI test scripts that Tests/gui/run-gui-test.sh runs.

Results go to $NATRON_GUI_TEST_OUT/results.txt (default build/gui-test-out/) as PASS/FAIL/SHOT/
NOTE lines, one SECTION line per section when sections are used, and a final SUMMARY line; the
process exits 0 only if every check passed.

Steps run as a generator on the Qt event loop (see run()), so Natron keeps rendering between them:
    yield ("sleep", ms)
    ok = yield ("until", predicate, timeout_seconds)
"""
import ctypes
import ctypes.util
import faulthandler
import os
import sys
import time
import traceback

import NatronEngine
from PySide6.QtCore import QEvent, QPointF, Qt, QThread, QTimer
from PySide6.QtGui import QColor, QGuiApplication, QMouseEvent
from PySide6.QtWidgets import QAbstractButton, QApplication, QDialog, QLabel, QLineEdit

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
OUT = os.environ.get("NATRON_GUI_TEST_OUT", os.path.join(ROOT, "build", "gui-test-out"))
FIXTURES = os.path.join(ROOT, "Tests", "fixtures")

if not os.path.isdir(OUT):
    os.makedirs(OUT)
_results = open(os.path.join(OUT, "results.txt"), "w")
_failures = []
_sections = []


def report(line):
    _results.write(line + "\n")
    _results.flush()


def section(name):
    """Later checks count towards, and are prefixed with, this section until the next one."""
    _sections.append([name, 0, 0])


def check(ok, label):
    prefix = ("[%s] " % _sections[-1][0]) if _sections else ""
    report(("PASS " if ok else "FAIL ") + prefix + label)
    if _sections:
        _sections[-1][1 if ok else 2] += 1
    if not ok:
        _failures.append(prefix + label)
    return ok


def _stop_present_threads():
    """os._exit can cut a 3D view's presenting thread off mid-swap, which can leave the display
    without GLX for the next client. Destroying the window's surface joins that thread first."""
    app = QGuiApplication.instance()
    if app is None or QThread.currentThread() is not app.thread():
        return
    for window in QGuiApplication.allWindows():
        if window.metaObject().className().endswith("ScenePresentWindow"):
            window.destroy()


def finish():
    for name, passed, failed in _sections:
        report("SECTION %s: %d passed, %d failed" % (name, passed, failed))
    report("SUMMARY %d failure(s)" % len(_failures))
    _results.close()
    try:
        _stop_present_threads()
    except Exception:
        traceback.print_exc()
    os._exit(1 if _failures else 0)


def require(ok, label, detail=""):
    """A failed setup step ends the run at once: nothing after it could mean anything."""
    check(ok, label + (" (" + detail + ")" if detail and not ok else ""))
    if not ok:
        finish()


def _disable_scene_stand_in():
    """Under llvmpipe a Storm frame often exceeds the stand-in budget, so a camera move would show
    boxes instead of the frame the script waits on. GUI_TEST_KEEP_STAND_IN=1 keeps the product default."""
    if os.environ.get("GUI_TEST_KEEP_STAND_IN"):
        return
    param = NatronEngine.natron.getSettings().getParam("sceneStandInMode")
    if param is None:
        report("NOTE Preferences have no sceneStandInMode; the stand-in stays at its default")
        return
    param.setValue(0)


_disable_scene_stand_in()


def _allow_stack_dumpers():
    """run-gui-test.sh's native-stack dump attaches from a sibling of this process, which Yama's
    default ptrace scope refuses unless the process names any tracer as allowed."""
    pr_set_ptracer = 0x59616D61
    try:
        ctypes.CDLL(None, use_errno=True).prctl(pr_set_ptracer, ctypes.c_ulong(-1), ctypes.c_ulong(0),
                                                 ctypes.c_ulong(0), ctypes.c_ulong(0))
    except (AttributeError, OSError):
        pass


_allow_stack_dumpers()

# The shell's native dump stops the process while it attaches, so the modal report keeps clear of it.
_MODAL_REPORT_GAP_S = 10
_real_dump_traceback_later = faulthandler.dump_traceback_later
_real_cancel_dump_traceback_later = faulthandler.cancel_dump_traceback_later
_modal_timers = []


def _process_age_s():
    with open("/proc/self/stat") as f:
        after_comm = f.read().rsplit(")", 1)[1].split()
    with open("/proc/uptime") as f:
        uptime = float(f.read().split()[0])
    # starttime is field 22 of stat; after_comm starts at field 3.
    return uptime - int(after_comm[19]) / float(os.sysconf("SC_CLK_TCK"))


def _harness_dump_lead_s():
    try:
        return float(os.environ.get("NATRON_GUI_TEST_DUMP_LEAD_S", "0"))
    except ValueError:
        return 0.0


def _modal_report_delay_s(timeout):
    """The script's own deadline, unless run-gui-test.sh dumps native stacks before it: then a little
    before that dump, so both describe the same moment of a hang."""
    try:
        harness = float(os.environ.get("GUI_TEST_TIMEOUT", "0"))
        lead = _harness_dump_lead_s()
        if harness > 0 and lead > 0:
            return min(float(timeout), max(1.0, harness - lead - _MODAL_REPORT_GAP_S - _process_age_s()))
    except (ValueError, OSError, IndexError):
        pass
    return float(timeout)


def _widget_text(w):
    lines = []
    text = getattr(w, "text", None)
    if callable(text):
        try:
            lines.append("text: %r" % text())
        except TypeError:
            pass
    for name in ("informativeText", "detailedText"):
        extra = getattr(w, name, None)
        if callable(extra) and extra():
            lines.append("%s: %r" % (name, extra()))
    if not lines:
        lines.extend("label: %r" % label.text() for label in w.findChildren(QLabel) if label.text())
    buttons = [b.text() for b in w.findChildren(QAbstractButton) if b.isVisible()]
    if buttons:
        lines.append("buttons: %s" % ", ".join(repr(b) for b in buttons))
    return lines


def _write_modal_report():
    try:
        f = open(os.path.join(OUT, "modal.txt"), "w")
    except OSError as e:
        sys.stderr.write("modal report not written: %s\n" % e)
        return
    with f:
        try:
            f.write("modal report %.1fs after Natron started\n" % _process_age_s())
            modal = QApplication.activeModalWidget()
            if modal is None:
                f.write("no modal widget was active\n")
            else:
                f.write("active modal widget: %s, title %r\n" % (class_name(modal), modal.windowTitle()))
                for line in _widget_text(modal):
                    f.write("    " + line + "\n")
            f.write("visible top-level widgets:\n")
            for w in QApplication.topLevelWidgets():
                if w.isVisible():
                    f.write("    %s, title %r%s\n" % (class_name(w), w.windowTitle(), ", modal" if w.isModal() else ""))
        except Exception:
            f.write("modal report failed: " + traceback.format_exc())
        f.write("python stacks:\n")
        f.flush()
        faulthandler.dump_traceback(file=f, all_threads=True)


def _dump_traceback_later(timeout, repeat=False, file=None, exit=False):
    """faulthandler.dump_traceback_later, except that under run-gui-test.sh's native dump exit=True
    only dumps: the process is left for the harness to dump its native stacks and end, and a Qt timer,
    which still fires inside a modal dialog's event loop, writes modal.txt. Without that dump coming,
    exit=True keeps its meaning."""
    if file is None:
        file = sys.stderr
    harness_dumps = _harness_dump_lead_s() > 0
    _real_dump_traceback_later(timeout, repeat=repeat, file=file, exit=exit and not harness_dumps)
    for timer in _modal_timers:
        timer.stop()
    del _modal_timers[:]
    if exit and harness_dumps:
        timer = QTimer()
        timer.setSingleShot(True)
        timer.timeout.connect(_write_modal_report)
        timer.start(int(_modal_report_delay_s(timeout) * 1000))
        _modal_timers[:] = [timer]


def _cancel_dump_traceback_later():
    for timer in _modal_timers:
        timer.stop()
    del _modal_timers[:]
    _real_cancel_dump_traceback_later()


faulthandler.dump_traceback_later = _dump_traceback_later
faulthandler.cancel_dump_traceback_later = _cancel_dump_traceback_later


_plugin_ids = set(NatronEngine.natron.getPluginIDs())


def plugin_problem(plugin_id):
    return "plugin %s; OFX_PLUGIN_PATH=%r" % (
        "registered but createNode returned None" if plugin_id in _plugin_ids else "not registered",
        os.environ.get("OFX_PLUGIN_PATH"))


def node_error(node):
    """The error or warning node shows, or "" when it shows none or only an info report."""
    message = node.getPersistentMessage() or ""
    if message and node.getPersistentMessageType() == NatronEngine.Natron.MessageTypeEnum.eMessageTypeInfo:
        return ""
    return message


def class_name(w):
    return w.metaObject().className().split("::")[-1]


_menu_owners = {}


def menu_of(owner):
    """owner.menu() for a QAction or QToolButton, usable for the rest of the run.

    PySide makes the returned menu's wrapper a child of owner's wrapper, and marks it deleted once
    owner's wrapper is collected, although the C++ menu lives on; keeping owner's wrapper alive
    keeps the menu's. Every call must go through here: a plain .menu() on a temporary wrapper
    re-parents the menu's wrapper to that temporary."""
    menu = owner.menu()
    if menu is not None:
        _menu_owners[id(owner)] = owner
    return menu


def widgets_of(name):
    found = []
    for w in QApplication.allWidgets():
        try:
            if class_name(w) == name:
                found.append(w)
        except RuntimeError:
            continue
    return found


def close_all_panels():
    from PySide6.QtCore import QMetaObject
    for w in QApplication.allWidgets():
        try:
            if w.metaObject().indexOfMethod("closePanel()") >= 0 and w.isVisible():
                QMetaObject.invokeMethod(w, "closePanel")
        except RuntimeError:
            continue
    QApplication.processEvents()


def any_panel_open():
    for w in QApplication.allWidgets():
        try:
            if class_name(w) == "NodeSettingsPanel" and w.isVisible():
                return True
        except RuntimeError:
            continue
    return False


def double_click(widget, pos, modifiers=Qt.NoModifier):
    """Sends a left press, release, double click and release at pos, in widget coordinates.

    QApplication.sendEvent() skips the double-click detection that native input goes through, so a
    second press alone would arrive as a single click."""
    local = QPointF(pos)
    world = widget.mapToGlobal(local)
    for kind, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton),
                          (QEvent.MouseButtonDblClick, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
        QApplication.sendEvent(widget, QMouseEvent(kind, local, world, Qt.LeftButton, buttons, modifiers))
    QApplication.processEvents()


def edit_target(view):
    """The prims a double click in the 3D view targeted for editing, sorted."""
    value = view.property("natronSceneEditTarget") if view is not None else None
    return sorted(str(p) for p in value) if value else []


def viewer_up():
    return any(w.isVisible() for w in widgets_of("ViewerGL"))


POLL_TIMEOUT_S = 20.0


def viewer_interface_ready(node):
    """No main window lists the node's script name as waiting for its panel's viewer step; a node
    whose panel never deferred that step has nothing listed."""
    name = node.getScriptName()
    for w in widgets_of("Gui"):
        if name in (w.property("natronPanelViewerPending") or []):
            return False
    return True


def wait_viewer_interface(node, timeout_s=POLL_TIMEOUT_S):
    """Waits until the viewer toolbar a node's panel adds one event-loop step after it opens is in
    place; adding it re-fits the viewer zoom, so a press or measurement made earlier lands wrong.
    Use as `ok = yield from wait_viewer_interface(node, POLL_TIMEOUT_S)` and require ok."""
    ok = yield ("until", lambda: viewer_interface_ready(node), timeout_s)
    return ok


FETCH_MORE_LIMIT = 256


def fetch_rows(model, parent):
    """Asks model for parent's rows that are still to come, a bounded number of times.

    A model that reads its rows on a worker only posts the read in fetchMore(); the rows arrive on
    a later turn of the event loop, so asking until canFetchMore() is false could never end. A poll
    that calls this again picks the rows up once they have arrived.
    """
    for _ in range(FETCH_MORE_LIMIT):
        if not model.canFetchMore(parent):
            return
        model.fetchMore(parent)


def viewer_messages():
    """The persistent messages the viewer is drawing, one string per message."""
    messages = []
    for w in widgets_of("ViewerGL"):
        value = w.property("natronPersistentMessages")
        if value:
            messages.extend(str(m) for m in value)
    return messages


def viewer_centre_colour(offset=(0, 0)):
    """The colour on screen at the centre of the first visible viewer (plus offset in pixels), or None
    if there is none.
    Read from a screen grab: a widget grab of the GL viewer can come out blank under llvmpipe."""
    visible = [w for w in widgets_of("ViewerGL") if w.isVisible()]
    if not visible:
        return None
    w = visible[0]
    centre = w.mapToGlobal(w.rect().center())
    image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
    c = image.pixelColor(centre.x() + offset[0], centre.y() + offset[1])
    return (c.red(), c.green(), c.blue())


WHITE_MIN = 235


def is_white(c):
    return c is not None and min(c.red(), c.green(), c.blue()) >= WHITE_MIN


def grab_view(graph):
    QApplication.processEvents()
    return graph.viewport().grab().toImage()


def device_scale(graph, image):
    return abs(graph.transform().m11()) * image.devicePixelRatio()


def to_device(graph, image, scene_x, scene_y):
    """Where a scene point falls in the grab, in fractional image pixels."""
    p = graph.viewportTransform().map(QPointF(scene_x, scene_y))
    ratio = image.devicePixelRatio()
    return p.x() * ratio, p.y() * ratio


def pixel(image, x, y):
    if x < 0 or y < 0 or x >= image.width() or y >= image.height():
        return None
    return QColor(image.pixel(x, y))


def shot(name):
    QApplication.processEvents()
    path = os.path.join(OUT, name)
    if QGuiApplication.primaryScreen().grabWindow(0).save(path):
        report("SHOT " + path)
    else:
        report("NOTE could not save screenshot " + path)
    return path


HOST_DISPLAY = bool(os.environ.get("GUI_TEST_HOST_DISPLAY"))
HOST_WINDOW_SIZE = tuple(int(n) for n in os.environ.get("GUI_TEST_SCREEN_SIZE", "1920x1080").split("x"))
HOST_ON_SCREEN_TIMEOUT_S = 60.0
_host_window = []
HOST_KEEP_ABOVE_S = 1.0
_host_keep_above_at = [0.0]


def pin_host_window():
    """On a shared desktop, pins the main window above others at the primary screen's top left:
    screen grabs read the root window, so a covering window or another monitor would be grabbed
    instead of the viewer.

    Returns True the first time, when the caller must wait for host_window_on_screen(). The
    keep-above request is repeated at most every HOST_KEEP_ABOVE_S: the window manager drops it for
    a window it has not mapped yet, and other windows get raised over ours later. Repeating it on
    every step would put a raise and a nested event loop, with the paints it runs, inside each poll
    of a script that polls back to back."""
    if not HOST_DISPLAY:
        return False
    if _host_window:
        now = time.monotonic()
        if now < _host_keep_above_at[0]:
            return False
        _host_keep_above_at[0] = now + HOST_KEEP_ABOVE_S
        w = _host_window[0]
        w.raise_()
        _ask_window_manager_keep_above(int(w.winId()))
        return False
    w = _find_main_window()
    if w is None:
        return False
    w.showNormal()
    area = QGuiApplication.primaryScreen().availableGeometry()
    w.setGeometry(area.x(), area.y(), min(HOST_WINDOW_SIZE[0], area.width()), min(HOST_WINDOW_SIZE[1], area.height()))
    w.activateWindow()
    w.raise_()
    above = _ask_window_manager_keep_above(int(w.winId()))
    QApplication.processEvents()
    _host_window.append(w)
    _host_keep_above_at[0] = time.monotonic() + HOST_KEEP_ABOVE_S
    report("NOTE host display: main window pinned, kept above: %s" % above)
    return True


def _find_main_window():
    for w in QApplication.topLevelWidgets():
        if class_name(w) == "Gui" and w.isVisible() and w.windowHandle() is not None and w.windowHandle().isExposed():
            return w
    return None


def host_window_on_screen():
    """Whether a root-window grab shows the main window's panes painted. A compositor can take
    seconds to show a newly mapped window, and the panes can stay unpainted after the menu bar is
    drawn."""
    from PySide6.QtCore import QRect
    from PySide6.QtGui import QImage
    QApplication.processEvents()
    w = _host_window[0]
    area = QRect(w.width() // 20, w.height() // 10, w.width() * 9 // 10, w.height() * 17 // 20)
    own = w.grab(area).toImage().convertToFormat(QImage.Format_RGBX8888)
    origin = w.mapToGlobal(area.topLeft())
    seen = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), area.width(), area.height())
    seen = seen.toImage().convertToFormat(QImage.Format_RGBX8888)
    if own.size() != seen.size():
        return False
    a = bytes(own.constBits())[:own.sizeInBytes()]
    b = bytes(seen.constBits())[:seen.sizeInBytes()]
    samples = range(0, len(a) - 3, 4 * 97)
    if len(set(a[i:i + 3] for i in samples)) < 16:
        return False
    _host_screen_colours[:] = [len(set(b[i:i + 3] for i in samples))]
    same = sum(1 for i in samples if a[i:i + 3] == b[i:i + 3])
    return same >= 0.9 * len(samples)


# Distinct colours in the last root-window grab of the main window's area.
_host_screen_colours = []
HOST_BLANK_SCREEN_S = 10.0


def host_screen_unreadable():
    """Whether root-window grabs come back as one flat colour, as under a compositor (XWayland)
    that does not let X clients read the screen: no wait makes the window appear there."""
    return bool(_host_screen_colours) and _host_screen_colours[0] <= 1


class _ClientMessage(ctypes.Structure):
    _fields_ = [("type", ctypes.c_int), ("serial", ctypes.c_ulong), ("send_event", ctypes.c_int),
                ("display", ctypes.c_void_p), ("window", ctypes.c_ulong), ("message_type", ctypes.c_ulong),
                ("format", ctypes.c_int), ("data", ctypes.c_long * 5), ("pad", ctypes.c_long * 12)]


_x11 = []
_x11_error = []
_x11_display = []


def _load_x11():
    if _x11:
        return _x11[0]
    if _x11_error:
        return None
    try:
        x11 = ctypes.CDLL(ctypes.util.find_library("X11") or "libX11.so.6")
    except OSError as e:
        _x11_error.append("no libX11 (%s)" % e)
        return None
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    x11.XDefaultRootWindow.restype = ctypes.c_ulong
    x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
    x11.XInternAtom.restype = ctypes.c_ulong
    x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
    x11.XSendEvent.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_long, ctypes.c_void_p]
    x11.XFlush.argtypes = [ctypes.c_void_p]
    _x11.append(x11)
    return x11


def _ask_window_manager_keep_above(window_id):
    """Sends the EWMH _NET_WM_STATE_ABOVE request for window_id. Qt's WindowStaysOnTopHint would
    recreate the native window, and the viewer's GL context with it."""
    x11 = _load_x11()
    if x11 is None:
        return _x11_error[0]
    if not _x11_display:
        dpy = x11.XOpenDisplay(None)
        if not dpy:
            return "cannot open the display"
        _x11_display.append(dpy)
    dpy = _x11_display[0]
    ev = _ClientMessage()
    ev.type = 33
    ev.send_event = 1
    ev.display = dpy
    ev.window = window_id
    ev.message_type = x11.XInternAtom(dpy, b"_NET_WM_STATE", 0)
    ev.format = 32
    ev.data[0] = 1
    ev.data[1] = x11.XInternAtom(dpy, b"_NET_WM_STATE_ABOVE", 0)
    ev.data[3] = 1
    substructure_notify_and_redirect = (1 << 19) | (1 << 20)
    sent = x11.XSendEvent(dpy, x11.XDefaultRootWindow(dpy), 0, substructure_notify_and_redirect, ctypes.byref(ev))
    x11.XFlush(dpy)
    return "requested" if sent else "XSendEvent failed"


def run_modal(trigger, object_name, fill=None, accept=True, timeout_s=15.0):
    """Generator (use with `yield from`): runs trigger() from a timer so its modal exec() does not block
    the step generator, waits for the active modal widget named object_name, fills and accepts (or
    rejects) it, then waits for trigger() to return. On timeout or error the modal is closed so the
    script cannot hang. trigger is a callable or a QAction (its trigger() is called).
    Returns the dialog's result as True when it was driven to the end."""
    state = {}
    call = trigger if callable(trigger) else trigger.trigger

    def opener():
        try:
            call()
        except Exception:
            state["error"] = traceback.format_exc()
        finally:
            state["returned"] = True

    def modal():
        w = QApplication.activeModalWidget()
        return w if w is not None and w.isVisible() else None

    def named():
        w = modal()
        return w if w is not None and w.objectName() == object_name else None

    def close_stray():
        w = modal()
        if w is not None:
            w.done(QDialog.Rejected)

    QTimer.singleShot(0, opener)
    ok = yield ("until", lambda: named() is not None or state.get("returned", False), timeout_s)
    dialog = named()
    if dialog is None:
        w = modal()
        what = "none" if w is None else "%s %r" % (class_name(w), w.objectName())
        check(False, "modal dialog %r opens (active modal: %s)" % (object_name, what))
        close_stray()
        yield ("until", lambda: state.get("returned", False), timeout_s)
        return False
    try:
        if fill is not None:
            fill(dialog)
        if accept:
            dialog.accept()
            if dialog.isVisible():
                dialog.done(QDialog.Accepted)
        else:
            dialog.reject()
    except Exception:
        check(False, "modal dialog %r fill failed: %s" % (object_name, traceback.format_exc()))
        close_stray()
    ok = yield ("until", lambda: state.get("returned", False), timeout_s)
    check(ok, "modal dialog %r closes and its trigger returns" % object_name)
    if "error" in state:
        check(False, "modal trigger raised: " + state["error"])
    return ok


def fill_file_dialog(path):
    """A fill for a non-native QFileDialog: selects path and types it into the file name edit."""
    def fill(dialog):
        dialog.selectFile(path)
        edit = dialog.findChild(QLineEdit, "fileNameEdit")
        if edit is not None:
            edit.setText(path)
    return fill


def run(gen):
    """Drives gen on the Qt event loop and calls finish() when it ends or raises."""
    window_deadline = time.time() + HOST_ON_SCREEN_TIMEOUT_S

    def advance(value):
        if HOST_DISPLAY and not _host_window and _find_main_window() is None:
            if time.time() > window_deadline:
                check(False, "host display: the main window is exposed within %ds" % HOST_ON_SCREEN_TIMEOUT_S)
            else:
                QTimer.singleShot(200, lambda: advance(value))
                return
        if pin_host_window():
            started = time.time()
            deadline = started + HOST_ON_SCREEN_TIMEOUT_S
            report("NOTE host display: main window pinned; waiting for it to show on screen")

            def wait_on_screen():
                if host_window_on_screen():
                    g = _host_window[0].geometry()
                    report("NOTE host display: main window on screen at %d,%d %dx%d after %.1fs" %
                           (g.x(), g.y(), g.width(), g.height(), time.time() - started))
                    advance(value)
                elif host_screen_unreadable() and time.time() > started + HOST_BLANK_SCREEN_S:
                    report("NOTE host display: screen grabs come back blank, so checks that read the screen "
                           "cannot pass; run on an X11 session for those")
                    advance(value)
                elif time.time() > deadline:
                    check(False, "host display: the main window appears on screen within %ds" % HOST_ON_SCREEN_TIMEOUT_S)
                    advance(value)
                else:
                    QTimer.singleShot(200, wait_on_screen)

            QTimer.singleShot(200, wait_on_screen)
            return
        try:
            cmd = gen.send(value)
        except StopIteration:
            finish()
            return
        except Exception:
            check(False, "script error: " + traceback.format_exc())
            finish()
            return
        if not (isinstance(cmd, tuple) and ((len(cmd) == 2 and cmd[0] == "sleep") or (len(cmd) == 3 and cmd[0] == "until"))):
            check(False, "script error: a step yielded %r, not ('sleep', ms) or ('until', predicate, timeout); "
                  "drive a helper generator with yield from" % (cmd,))
            finish()
            return
        if cmd[0] == "sleep":
            QTimer.singleShot(cmd[1], lambda: advance(None))
            return
        predicate, timeout = cmd[1], cmd[2]
        deadline = time.time() + timeout

        def poll():
            try:
                ok = bool(predicate())
            except Exception:
                ok = False
            if ok:
                advance(True)
            elif time.time() > deadline:
                advance(False)
            else:
                QTimer.singleShot(50, poll)

        poll()

    QTimer.singleShot(0, lambda: advance(None))
