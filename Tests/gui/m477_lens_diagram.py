"""The Lens Diagram in ZDefocus's panel: it shows only with a traced lens, redraws as the f-stop and
the focus distance change, and the panel with it fits a 1920x1080 screen.

The node is a ZDefocus with no input. The Petzval 100 mm lens is selected, and the diagram is grabbed
at f/1.8 and f/8 at one focus distance, then at a near and a far focus at f/2.8.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m477_lens_diagram.py <Natron>

Shots: m477_lens_diagram_f1_8.png, m477_lens_diagram_f8.png, m477_lens_diagram_focus_near.png and
m477_lens_diagram_focus_far.png (the node's panel), m477_lens_diagram_procedural.png.
Results and screenshots go where Tests/gui/run-gui-test.sh puts them; see guitest.py.
"""
import os
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
WATCHDOG_S = 300
SETTLE_MS = 700
SCREEN = (1920, 1080)
PLUGIN_ZDEFOCUS = "ZDefocus"
LENS = "Classic Designs/petzval100"
FOCAL_LENGTH = 100.0
FILM_BACK = 36.0
FOCUS_NEAR = 1.5
FOCUS_FAR = 30.0
F_WIDE = 1.8
F_NARROW = 8.0
F_MID = 2.8
# A redraw has landed once the grab differs from the previous one and holds still this many polls.
STABLE_POLLS = 6

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import QRect
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    import guitest as gt
    from guitest import check, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def diagram_widget():
        for w in QApplication.allWidgets():
            try:
                if w.objectName().startswith("LensDiagram_") and w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def grab_diagram():
        w = diagram_widget()
        return w.grab().toImage() if w is not None else None

    def settled_after(previous):
        """True once the diagram differs from previous and then holds still."""
        state = {"last": None, "still": 0}

        def poll():
            image = grab_diagram()
            if image is None or image.isNull():
                return False
            if previous is not None and image == previous:
                return False
            if state["last"] is not None and image == state["last"]:
                state["still"] += 1
            else:
                state["last"] = image
                state["still"] = 0
            return state["still"] >= STABLE_POLLS

        return poll

    def inked(image):
        """How many pixels differ from the top-left corner's colour: the lens drawn, not the background."""
        background = image.pixel(0, 0)
        count = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                if image.pixel(x, y) != background:
                    count += 1
        return count

    def fits_screen(widget, what):
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        rect = QRect(top_left, widget.size())
        return check(rect.left() >= 0 and rect.top() >= 0 and rect.right() < SCREEN[0] and rect.bottom() < SCREEN[1],
                     "%s fits %dx%d: %d,%d %dx%d" % (what, SCREEN[0], SCREEN[1], rect.x(), rect.y(), rect.width(), rect.height()))

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a parameter %r" % (node.getPluginID(), name))
        return p

    def steps():
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        node = app.createNode(PLUGIN_ZDEFOCUS, -1, None, props)
        require(node is not None, "create " + PLUGIN_ZDEFOCUS, gt.plugin_problem(PLUGIN_ZDEFOCUS))
        node.setPosition(0, 0)
        yield ("sleep", SETTLE_MS)

        diagram = node.getParam("lensDiagram")
        require(diagram is not None, "ZDefocus has the lensDiagram knob")
        check(diagram.getLabel() == "Lens Diagram", "the knob's label is Lens Diagram: %r" % diagram.getLabel())

        param(node, "mode").set("lens")
        param(node, "focalLength").set(FOCAL_LENGTH)
        param(node, "filmBackWidth").set(FILM_BACK)
        param(node, "fStop").set(F_WIDE)
        param(node, "focalPlane").set(FOCUS_NEAR)
        param(node, "lensModel").set("procedural")
        yield ("sleep", SETTLE_MS)

        gt.section("procedural")
        panel = panel_of(node)
        require(panel is not None, "the ZDefocus panel is open")
        check(diagram_widget() is None, "no diagram is shown for the procedural lens")
        gt.shot("m477_lens_diagram_procedural.png")

        gt.section("traced")
        param(node, "lensModel").set("database")
        param(node, "lens").set(LENS)
        ok = yield ("until", lambda: diagram_widget() is not None, POLL_TIMEOUT_S)
        require(ok, "the diagram shows once a traced lens is selected")
        ok = yield ("until", settled_after(None), POLL_TIMEOUT_S)
        require(ok, "the diagram is drawn for the Petzval lens")
        wide = grab_diagram()
        check(inked(wide) > 200, "the Petzval cross-section is drawn: %d marked pixels" % inked(wide))
        gt.shot("m477_lens_diagram_f1_8.png")

        gt.section("f-stop")
        param(node, "fStop").set(F_NARROW)
        ok = yield ("until", settled_after(wide), POLL_TIMEOUT_S)
        check(ok, "the diagram redraws at f/%g" % F_NARROW)
        narrow = grab_diagram()
        check(narrow is not None and narrow != wide, "the diagram at f/%g differs from f/%g" % (F_NARROW, F_WIDE))
        gt.shot("m477_lens_diagram_f8.png")

        gt.section("focus")
        param(node, "fStop").set(F_MID)
        ok = yield ("until", settled_after(narrow), POLL_TIMEOUT_S)
        require(ok, "the diagram redraws at f/%g" % F_MID)
        param(node, "focalPlane").set(FOCUS_NEAR)
        ok = yield ("until", settled_after(None), POLL_TIMEOUT_S)
        near = grab_diagram()
        require(near is not None, "the diagram is drawn with the near focus")
        gt.shot("m477_lens_diagram_focus_near.png")
        param(node, "focalPlane").set(FOCUS_FAR)
        ok = yield ("until", settled_after(near), POLL_TIMEOUT_S)
        check(ok, "the diagram redraws as the focus moves from %g to %g" % (FOCUS_NEAR, FOCUS_FAR))
        far = grab_diagram()
        check(far is not None and far != near, "the diagram at the far focus differs from the near focus")
        gt.shot("m477_lens_diagram_focus_far.png")

        gt.section("screen")
        panel = panel_of(node)
        require(panel is not None, "the ZDefocus panel is still open")
        fits_screen(panel.window(), "the panel's window")
        fits_screen(diagram_widget(), "the diagram")

        gt.section("hide")
        param(node, "lensModel").set("procedural")
        ok = yield ("until", lambda: diagram_widget() is None, POLL_TIMEOUT_S)
        check(ok, "the diagram hides again with the procedural lens")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
