"""Two 3D views: presenting per tab, real pointer and key input, focus, shortcuts and the cursor.

The 3D view presents from a window of its own inside the viewer. Graph: USDCube into Viewer1 and
Viewer2. Pointer, button, wheel and key events are injected through XTEST, as from real devices,
so they take the window system's route to the views rather than being sent to a widget. Checks:
  - tabs: with both viewers as tabs of one pane, the hidden view presents no frame while the shown
    one does, and switching back makes the hidden view present again within RESHOW_S;
  - both: once one viewer is moved to a pane of its own, both views show the cube on screen at once;
  - input: a pointer move over a view reaches it at the pointer's position, a press gives it the
    keyboard focus, the wheel reaches it, Ctrl+G with the view focused toggles its grid, and no
    event reaches the present window itself (natronScenePresentWindowInput stays unset);
  - cursor: the view keeps the arrow of its default tool, and the cursor X shows over it is the one
    set on the view, the same image X shows for that shape over another widget;
  - float: the pane holding Viewer2 is floated, its view keeps presenting, and moves and presses
    still reach it.
Tablet events take the same route through X as pointer events; Xvfb has no tablet to drive them.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import ctypes
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
ACTIVATE_TIMEOUT_S = 10.0
RESHOW_S = 2.0
HIDDEN_MS = 1500
SETTLE_MS = 500
POINTER_MS = 250
KEY_MS = 150
MIN_LIT_PIXELS = 400
LIT_LEVEL = 40

try:
    import shiboken6
    from PySide6.QtCore import QEvent, QObject, QPoint, Qt
    from PySide6.QtGui import QCursor, QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, plugin_problem, report, require, run, section, shot, widgets_of

    class XInput(object):
        """Pointer, button and key events injected through XTEST, and the cursor X shows, through XFIXES."""

        class CursorImage(ctypes.Structure):
            _fields_ = [("x", ctypes.c_short), ("y", ctypes.c_short), ("width", ctypes.c_ushort),
                        ("height", ctypes.c_ushort), ("xhot", ctypes.c_ushort), ("yhot", ctypes.c_ushort),
                        ("cursor_serial", ctypes.c_ulong), ("pixels", ctypes.POINTER(ctypes.c_ulong))]

        def __init__(self):
            self.error = None
            self.dpy = None
            try:
                self.x11 = ctypes.CDLL("libX11.so.6")
                self.xtst = ctypes.CDLL("libXtst.so.6")
                self.xfixes = ctypes.CDLL("libXfixes.so.3")
            except OSError as e:
                self.error = "no libX11/libXtst/libXfixes (%s)" % e
                return
            x11, xtst, xfixes = self.x11, self.xtst, self.xfixes
            x11.XOpenDisplay.restype = ctypes.c_void_p
            x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
            x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
            x11.XFree.argtypes = [ctypes.c_void_p]
            x11.XStringToKeysym.restype = ctypes.c_ulong
            x11.XStringToKeysym.argtypes = [ctypes.c_char_p]
            x11.XKeysymToKeycode.restype = ctypes.c_ubyte
            x11.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
            x11.XSetInputFocus.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
            xtst.XTestFakeMotionEvent.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_ulong]
            xtst.XTestFakeButtonEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
            xtst.XTestFakeKeyEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
            xfixes.XFixesGetCursorImage.restype = ctypes.POINTER(XInput.CursorImage)
            xfixes.XFixesGetCursorImage.argtypes = [ctypes.c_void_p]
            self.dpy = x11.XOpenDisplay(None)
            if not self.dpy:
                self.error = "cannot open the display"

        def _flush(self):
            self.x11.XSync(self.dpy, 0)

        def move(self, p):
            ratio = QGuiApplication.primaryScreen().devicePixelRatio()
            self.xtst.XTestFakeMotionEvent(self.dpy, -1, int(round(p.x() * ratio)), int(round(p.y() * ratio)), 0)
            self._flush()

        def button(self, number, down):
            self.xtst.XTestFakeButtonEvent(self.dpy, number, 1 if down else 0, 0)
            self._flush()

        def key(self, name, down):
            code = self.x11.XKeysymToKeycode(self.dpy, self.x11.XStringToKeysym(name.encode("ascii")))
            self.xtst.XTestFakeKeyEvent(self.dpy, code, 1 if down else 0, 0)
            self._flush()

        def focus(self, window_id):
            self.x11.XSetInputFocus(self.dpy, window_id, 1, 0)
            self._flush()

        def cursor(self):
            """(width, height, xhot, yhot, pixels) of the cursor X shows now."""
            image = self.xfixes.XFixesGetCursorImage(self.dpy)
            if not image:
                return None
            c = image.contents
            shape = (c.width, c.height, c.xhot, c.yhot, tuple(c.pixels[i] & 0xffffffff for i in range(c.width * c.height)))
            self.x11.XFree(image)
            return shape

    class Recorder(QObject):
        """Records the pointer events that reach a view, in its coordinates."""

        def __init__(self):
            QObject.__init__(self)
            self.events = []

        def eventFilter(self, obj, event):
            t = event.type()
            if t in (QEvent.MouseMove, QEvent.MouseButtonPress, QEvent.MouseButtonRelease):
                self.events.append((t, event.position().toPoint(), event.button()))
            elif t == QEvent.Wheel:
                self.events.append((t, event.position().toPoint(), Qt.NoButton))
            return False

        def last(self, kind):
            found = [e for e in self.events if e[0] == kind]
            return found[-1] if found else None

    xin = XInput()
    recorders = {}

    def ptr(obj):
        return shiboken6.getCppPointer(obj)[0]

    def views():
        return list(widgets_of("SceneViewport"))

    def view_at(address):
        """The live view at address, looked up anew rather than held across a yield."""
        return next((w for w in views() if ptr(w) == address), None)

    def prop(address, name):
        v = view_at(address)
        return v.property(name) if v is not None else None

    def swapped(address):
        return int(prop(address, "natronSceneSwappedFrames") or 0)

    def drawn(address):
        v = view_at(address)
        return (v is not None and v.isVisible() and bool(v.property("natronSceneSynced"))
                and bool(v.property("natronSceneShown")) and not v.property("natronSceneError"))

    def ancestor_of_class(widget, name):
        w = widget.parentWidget() if widget is not None else None
        while w is not None:
            if gt.class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def pane_of(address):
        pane = ancestor_of_class(view_at(address), "TabWidget")
        return pane.objectName() if pane is not None else None

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def centre(address):
        v = view_at(address)
        return v.mapToGlobal(QPoint(v.width() // 2, v.height() // 2))

    def lit_pixels(address, screen):
        """Pixels of the view's part of screen brighter than LIT_LEVEL in some channel."""
        v = view_at(address)
        ratio = screen.devicePixelRatio()
        at = v.mapToGlobal(QPoint(0, 0))
        image = screen.toImage().copy(int(at.x() * ratio), int(at.y() * ratio), int(v.width() * ratio),
                                      int(v.height() * ratio))
        lit = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                c = image.pixelColor(x, y)
                if max(c.red(), c.green(), c.blue()) > LIT_LEVEL:
                    lit += 1
        return lit

    def activate():
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 1.0)
        if not ok:
            xin.focus(int(main_window().winId()))
            ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(),
                        ACTIVATE_TIMEOUT_S)
        return ok

    def watch(address):
        recorder = recorders.get(address)
        if recorder is None:
            recorder = Recorder()
            recorders[address] = recorder
            view_at(address).installEventFilter(recorder)
        recorder.events = []
        return recorder

    def pointer_checks(tag, address):
        """Moves, presses and wheels over the view through XTEST and checks what reaches it."""
        recorder = watch(address)
        target = centre(address)
        xin.move(QPoint(target.x() + 7, target.y() + 5))
        yield ("sleep", POINTER_MS)
        xin.move(target)
        yield ("sleep", POINTER_MS)
        expected = view_at(address).mapFromGlobal(QCursor.pos())
        got = recorder.last(QEvent.MouseMove)
        check(got is not None and abs(got[1].x() - expected.x()) <= 1 and abs(got[1].y() - expected.y()) <= 1,
              "%s: a pointer move over the view reaches it at the pointer (%r, expected %r)"
              % (tag, got[1] if got else None, expected))
        xin.button(2, True)
        yield ("sleep", KEY_MS)
        xin.button(2, False)
        yield ("sleep", POINTER_MS)
        got = recorder.last(QEvent.MouseButtonPress)
        check(got is not None and got[2] == Qt.MiddleButton and abs(got[1].x() - expected.x()) <= 1
              and abs(got[1].y() - expected.y()) <= 1,
              "%s: a middle press over the view reaches it there (%r)" % (tag, got[1:] if got else None))
        focus = QApplication.focusWidget()
        check(focus is not None and ptr(focus) == address,
              "%s: the press gives the view the keyboard focus (%s)" % (tag, gt.class_name(focus) if focus else None))
        xin.button(4, True)
        xin.button(4, False)
        yield ("sleep", POINTER_MS)
        xin.button(5, True)
        xin.button(5, False)
        yield ("sleep", POINTER_MS)
        check(recorder.last(QEvent.Wheel) is not None, "%s: the wheel over the view reaches it" % tag)
        check(not prop(address, "natronScenePresentWindowInput"),
              "%s: no input event reaches the present window (%r)" % (tag, prop(address, "natronScenePresentWindowInput")))

    def shortcut_checks(tag, address):
        """Ctrl+G through XTEST with the view focused toggles its grid, and again restores it."""
        before = bool(prop(address, "natronSceneShowGrid"))
        for flip in (1, 2):
            xin.key("Control_L", True)
            xin.key("g", True)
            yield ("sleep", KEY_MS)
            xin.key("g", False)
            xin.key("Control_L", False)
            want = before if flip == 2 else (not before)
            ok = yield ("until", lambda: bool(prop(address, "natronSceneShowGrid")) == want, 3.0)
            check(ok, "%s: Ctrl+G with the view focused %s the grid (natronSceneShowGrid %r)"
                  % (tag, "toggles" if flip == 1 else "restores", prop(address, "natronSceneShowGrid")))

    def cursor_checks(address, elsewhere):
        """The view keeps the arrow, and X shows over it the cursor set on it, as over another widget."""
        v = view_at(address)
        check(v.cursor().shape() == Qt.ArrowCursor,
              "cursor: the view shows the arrow of its default tool (%r)" % v.cursor().shape())
        xin.move(centre(address))
        yield ("sleep", POINTER_MS)
        arrow = xin.cursor()
        view_at(address).setCursor(Qt.CrossCursor)
        yield ("sleep", POINTER_MS)
        over_view = xin.cursor()
        view_at(address).unsetCursor()
        elsewhere.setCursor(Qt.CrossCursor)
        xin.move(elsewhere.mapToGlobal(QPoint(elsewhere.width() // 2, elsewhere.height() // 2)))
        yield ("sleep", POINTER_MS)
        over_other = xin.cursor()
        elsewhere.unsetCursor()
        require(arrow is not None and over_view is not None and over_other is not None,
                "cursor: XFIXES reports the cursor image")
        check(over_view == over_other, "cursor: the cross set on the view shows over it (%dx%d vs %dx%d)"
              % (over_view[0], over_view[1], over_other[0], over_other[1]))
        check(over_view != arrow, "cursor: the cross differs from the arrow shown over the view before it")
        xin.move(centre(address))
        yield ("sleep", POINTER_MS)
        check(xin.cursor() == arrow, "cursor: unset, the view shows the arrow again")

    def tab_index(pane_name, label):
        pane = app.getTabWidget(pane_name)
        for i in range(pane.count()):
            if pane.getTabLabel(i) == label:
                return i
        return -1

    def steps():
        section("setup")
        require(xin.error is None, "XTEST and XFIXES are available", xin.error or "")
        cube = app.createNode("USDCube")
        require(cube is not None, "create USDCube", plugin_problem("USDCube"))
        cube.setPosition(0, 0)
        viewer1 = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer1 is not None and viewer1.connectInput(0, cube), "connect Viewer1 to the USDCube")
        ok = yield ("until", lambda: any(drawn(ptr(w)) for w in views()), STARTUP_TIMEOUT_S)
        require(ok, "Viewer1's view draws the cube")
        v1 = next(ptr(w) for w in views() if drawn(ptr(w)))
        name1 = viewer1.getScriptName()
        viewer2 = app.createNode("Viewer")
        require(viewer2 is not None, "create a second Viewer")
        viewer2.setPosition(200, 150)
        require(viewer2.connectInput(0, cube), "connect the second Viewer to the USDCube")
        name2 = viewer2.getScriptName()
        ok = yield ("until", lambda: any(ptr(w) != v1 and drawn(ptr(w)) for w in views()), POLL_TIMEOUT_S)
        require(ok, "%s's view draws the cube" % name2)
        v2 = next(ptr(w) for w in views() if ptr(w) != v1 and drawn(ptr(w)))
        report("NOTE %s in pane %s, %s in pane %s" % (name1, pane_of(v1), name2, pane_of(v2)))

        section("tabs")
        home = pane_of(v2)
        require(home is not None, "%s's view is in a pane" % name2)
        if pane_of(v1) != home:
            require(app.moveTab(name1, app.getTabWidget(home)), "move %s into %s" % (name1, home))
        index1, index2 = tab_index(home, name1), tab_index(home, name2)
        require(index1 >= 0 and index2 >= 0, "both viewers are tabs of %s (%d, %d)" % (home, index1, index2))
        app.getTabWidget(home).setCurrentIndex(index2)
        ok = yield ("until", lambda: drawn(v2) and not view_at(v1).isVisible(), POLL_TIMEOUT_S)
        require(ok, "%s's tab is shown and %s's hidden" % (name2, name1))
        hidden_before, shown_before = swapped(v1), swapped(v2)
        view_at(v2).update()
        yield ("sleep", HIDDEN_MS)
        check(swapped(v1) == hidden_before, "tabs: the hidden view presents no frame (%d -> %d)"
              % (hidden_before, swapped(v1)))
        report("NOTE tabs: the shown view presented %d frames meanwhile" % (swapped(v2) - shown_before))
        app.getTabWidget(home).setCurrentIndex(index1)
        ok = yield ("until", lambda: view_at(v1).isVisible() and swapped(v1) > hidden_before, RESHOW_S)
        check(ok, "tabs: shown again, the view presents within %.1f s (%d -> %d)" % (RESHOW_S, hidden_before, swapped(v1)))
        ok = yield ("until", lambda: drawn(v1), POLL_TIMEOUT_S)
        check(ok, "tabs: shown again, the view draws the cube")

        section("both")
        split = app.getTabWidget(home).splitHorizontally()
        require(split is not None, "split %s" % home)
        split_name = split.getScriptName()
        split = None
        require(app.moveTab(name2, app.getTabWidget(split_name)), "move %s to %s" % (name2, split_name))
        ok = yield ("until", lambda: drawn(v1) and drawn(v2), POLL_TIMEOUT_S)
        require(ok, "both views are shown and draw the cube")
        yield ("sleep", SETTLE_MS)
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        path = os.path.join(gt.OUT, "m845-two-views.png")
        screen.save(path)
        report("SHOT " + path)
        for name, address in ((name1, v1), (name2, v2)):
            lit = lit_pixels(address, screen)
            check(lit >= MIN_LIT_PIXELS, "both: %s's view shows a frame on screen (%d lit samples)" % (name, lit))

        section("input")
        ok = yield from activate()
        require(ok, "the main window is active")
        # The view pressed last keeps the focus for the shortcut.
        for name, address in ((name2, v2), (name1, v1)):
            yield from pointer_checks("input %s" % name, address)
        yield from shortcut_checks("input %s" % name1, v1)

        section("cursor")
        graph = next((w for w in widgets_of("NodeGraph") if w.isVisible()), None)
        require(graph is not None, "the node graph is on screen")
        yield from cursor_checks(v1, graph.viewport())
        graph = None

        section("float")
        app.getTabWidget(split_name).floatPane()
        ok = yield ("until", lambda: ancestor_of_class(view_at(v2), "FloatingWidget") is not None and drawn(v2),
                    POLL_TIMEOUT_S)
        require(ok, "floated, %s's view draws the cube" % name2)
        window = ancestor_of_class(view_at(v2), "FloatingWidget")
        window.activateWindow()
        window.raise_()
        window = None
        yield ("sleep", SETTLE_MS)
        before = swapped(v2)
        view_at(v2).update()
        ok = yield ("until", lambda: swapped(v2) > before, RESHOW_S)
        check(ok, "float: the floated view presents (%d -> %d)" % (before, swapped(v2)))
        yield from pointer_checks("float %s" % name2, v2)
        shot("m845-float.png")
        check(app.moveTab(name2, app.getTabWidget(home)), "float: move %s back to %s" % (name2, home))
        yield ("sleep", SETTLE_MS)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
