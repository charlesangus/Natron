"""Automatic snapshots from the Render Catalogue panel.

Graph: Constant into Grade into Viewer1, the panel in its own pane below the viewer.

Checks:
  - the options popup turns Auto on with a 1 s wait and a 2 s limit, and the toolbar's Auto button
    follows it;
  - three Grade edits within a second, each re-rendering the viewer, make one automatic entry once
    the last render is done and the wait has passed;
  - with no further edit no further entry is taken;
  - another edit after the limit makes a second one; the older automatic entry is collapsed and the
    newest is not;
  - Show Non-Auto hides both, and starring one keeps it shown;
  - turning Auto off takes no more.

Screenshots go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Run through
Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import json
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SNAP_TIMEOUT_S = 60.0
PANEL = "renderCatalogue"
WAIT_S = 1.0
LIMIT_S = 2.0
QUIET_MS = 4000

try:
    from PySide6.QtCore import QItemSelectionModel
    from PySide6.QtGui import QAction
    from PySide6.QtWidgets import QCheckBox, QDoubleSpinBox, QListView, QToolButton, QWidget

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    constant = app.createNode("Constant")
    require(constant is not None, "create Constant", plugin_problem("Constant"))
    grade = app.createNode("Grade")
    require(grade is not None, "create Grade", plugin_problem("Grade"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    constant.setPosition(0, 0)
    grade.setPosition(0, 100)
    viewer.setPosition(0, 200)
    constant.getParam("color").set(0.2, 0.3, 0.4, 1.0)
    require(grade.connectInput(0, constant), "connect the Grade to the Constant")
    require(viewer.connectInput(0, grade), "connect the Viewer to the Grade")
    multiply = grade.getParam("multiply")
    require(multiply is not None, "the Grade has a multiply parameter")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    _found = {}

    def panel():
        if "panel" not in _found:
            panels = widgets_of("RenderCataloguePanel")
            if panels:
                _found["panel"] = hold(panels[0])
        return _found.get("panel")

    def child(cls, name):
        if name not in _found:
            p = panel()
            c = hold(p.findChild(cls, name)) if p is not None else None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def prop(name):
        return panel().property("natronRenderCatalogue" + name)

    def entries():
        text = prop("Entries")
        return json.loads(text) if text else []

    def auto_entries():
        return [e for e in entries() if e["auto"]]

    def done(e):
        return not e["live"]

    def set_multiply(value):
        multiply.set(value, value, value, 1.0)

    def first_pane():
        for i in range(1, 64):
            pane = app.getTabWidget("pane%d" % i)
            if pane is not None:
                return pane
        return None

    def options_section():
        section("options")
        child(QToolButton, "renderCatalogueAutoOptions").click()
        ok = yield ("until", lambda: child(QWidget, "renderCatalogueOptionsPopup") is not None
                    and child(QWidget, "renderCatalogueOptionsPopup").isVisible(), POLL_TIMEOUT_S)
        check(ok, "Options... opens its popup")
        child(QDoubleSpinBox, "renderCatalogueWaitSeconds").setValue(WAIT_S)
        child(QDoubleSpinBox, "renderCatalogueLimitSeconds").setValue(LIMIT_S)
        child(QCheckBox, "renderCatalogueOptionsAuto").setChecked(True)
        shot("m574-auto-01-options.png")
        child(QWidget, "renderCatalogueOptionsPopup").hide()
        ok = yield ("until", lambda: bool(prop("Auto")), POLL_TIMEOUT_S)
        check(ok, "Auto is on")
        check(child(QToolButton, "renderCatalogueAuto").isChecked(), "the toolbar's Auto button follows the popup")

    def burst_section():
        section("burst of edits")
        for value in (1.1, 1.2, 1.3):
            set_multiply(value)
            yield ("sleep", 200)
        ok = yield ("until", lambda: len(auto_entries()) == 1 and done(auto_entries()[0]), SNAP_TIMEOUT_S)
        check(ok, "three quick edits make one automatic entry: %r" % [e["name"] for e in entries()])
        yield ("sleep", QUIET_MS)
        check(len(entries()) == 1, "no edit, no further entry (%d)" % len(entries()))
        shot("m574-auto-02-first.png")

    def second_section():
        section("second edit")
        set_multiply(1.6)
        ok = yield ("until", lambda: len(auto_entries()) == 2 and all(done(e) for e in auto_entries()), SNAP_TIMEOUT_S)
        check(ok, "an edit after the limit makes a second entry (%d)" % len(auto_entries()))
        autos = auto_entries()
        if len(autos) == 2:
            check(autos[0]["collapsed"] and not autos[1]["collapsed"],
                  "the older automatic entry is collapsed, the newest is not: %r" % [e["collapsed"] for e in autos])
            check(autos[0]["itemWidth"] < autos[1]["itemWidth"],
                  "the collapsed entry is narrower (%d vs %d px)" % (autos[0]["itemWidth"], autos[1]["itemWidth"]))
        shot("m574-auto-03-second.png")

    def filter_section():
        section("show non-auto")
        show_non_auto = child(QToolButton, "renderCatalogueShowNonAuto")
        show_non_auto.setChecked(True)
        ok = yield ("until", lambda: prop("Count") == 0 and prop("Total") == 2, POLL_TIMEOUT_S)
        check(ok, "Show Non-Auto hides both automatic entries (%r of %r)" % (prop("Count"), prop("Total")))
        show_non_auto.setChecked(False)
        yield ("until", lambda: prop("Count") == 2, POLL_TIMEOUT_S)

        view = child(QListView, "renderCatalogueView")
        model = view.model()
        view.selectionModel().select(model.index(0, 0), QItemSelectionModel.ClearAndSelect)
        view.selectionModel().setCurrentIndex(model.index(0, 0), QItemSelectionModel.NoUpdate)
        child(QAction, "renderCatalogueStar").trigger()
        ok = yield ("until", lambda: entries() and entries()[0]["starred"] and not entries()[0]["auto"], POLL_TIMEOUT_S)
        check(ok, "starring an automatic entry keeps it")
        show_non_auto.setChecked(True)
        ok = yield ("until", lambda: prop("Count") == 1, POLL_TIMEOUT_S)
        check(ok and entries()[0]["starred"], "Show Non-Auto still shows the starred one")
        shot("m574-auto-04-kept.png")
        show_non_auto.setChecked(False)

    def off_section():
        section("auto off")
        child(QToolButton, "renderCatalogueAuto").setChecked(False)
        ok = yield ("until", lambda: not prop("Auto"), POLL_TIMEOUT_S)
        check(ok, "Auto turns off")
        before = prop("Total")
        set_multiply(2.0)
        yield ("sleep", QUIET_MS)
        check(prop("Total") == before, "with Auto off an edit takes no snapshot (%r then %r)" % (before, prop("Total")))

    def steps():
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        pane = first_pane()
        require(pane is not None, "the main window has a pane")
        split = pane.splitVertically()
        require(split is not None, "split the first pane")
        require(app.moveTab(PANEL, split), "move the Render Catalogue into its own pane")
        split = None
        ok = yield ("until", lambda: panel() is not None and panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Render Catalogue shows")
        report("NOTE catalogue folder %s" % prop("Path"))
        yield ("sleep", 1000)

        yield from options_section()
        yield from burst_section()
        yield from second_section()
        yield from filter_section()
        yield from off_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
