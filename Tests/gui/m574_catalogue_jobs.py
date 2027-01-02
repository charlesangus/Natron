"""Render jobs in the Render Catalogue panel: writer renders and Render To Catalogue as live entries.

The project is saved first, so its catalogue belongs to the project file. Graph: CheckerBoard into a Write of
frames 1-5 to PNG, and USDRead(scene-reference.usda) into USDRender, the panel in its own pane below
the viewer.

Checks:
  - a background render started from the Render dialog adds a live entry at once, which finishes
    with a thumbnail;
  - a foreground render of many frames shows a live entry with progress; Stop Rendering on it stops
    the render, and the entry stays, as Stopped, with the last frame written;
  - with Catalogue Renders off a render adds nothing;
  - USDRender's Render To Catalogue adds a live entry that ends complete, or failed where the scene
    renderer has no GL context, never stuck live.

Screenshots go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Run through
Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 120.0
PANEL = "renderCatalogue"
FRAMES = 5
LONG_FRAMES = 2000

try:
    from PySide6.QtCore import QEvent, QItemSelectionModel, QMetaObject, Qt
    from PySide6.QtGui import QAction, QFocusEvent
    from PySide6.QtWidgets import QApplication, QCheckBox, QListView, QToolButton

    from guitest import (FIXTURES, OUT, check, finish, plugin_problem, report, require, run, run_modal, section, shot,
                         viewer_up, widgets_of)

    work = os.path.join(OUT, "work", "m574-jobs-%d" % int(time.time() * 1000))
    os.makedirs(os.path.join(work, "frames"))
    os.makedirs(os.path.join(work, "long"))
    os.makedirs(os.path.join(work, "off"))

    checker = app.createNode("CheckerBoard")
    require(checker is not None, "create CheckerBoard", plugin_problem("CheckerBoard"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    checker.setPosition(0, 0)
    viewer.setPosition(0, 250)
    require(viewer.connectInput(0, checker), "connect the Viewer to the CheckerBoard")

    def make_write(folder, name, last):
        write = app.createWriter(os.path.join(work, folder, "frame.####.png"))
        require(write is not None, "create the %s Write" % name)
        write.setScriptName(name)
        require(write.connectInput(0, checker), "connect the %s Write" % name)
        write.getParam("frameRange").setValue(2)
        write.getParam("firstFrame").setValue(1)
        write.getParam("lastFrame").setValue(last)
        return write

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

    def entry_named(prefix):
        found = [e for e in entries() if e["name"].startswith(prefix + " x")]
        return found[-1] if found else None

    def written(folder):
        return sorted(f for f in os.listdir(os.path.join(work, folder)) if f.endswith(".png"))

    def first_pane():
        for i in range(1, 64):
            pane = app.getTabWidget("pane%d" % i)
            if pane is not None:
                return pane
        return None

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def background_section():
        section("background render")
        write = make_write("frames", "catalogueWrite", FRAMES)
        name = write.getLabel()
        app.clearSelection()
        app.selectNode(write, True)
        before = len(entries())
        seen = {}

        def fill(dialog):
            box = dialog.findChild(QCheckBox, "renderDialogBackground")
            require(box is not None, "the Render dialog has its background box")
            box.setChecked(True)

        gui = main_gui()
        require(gui is not None, "the main window is found")
        # Render Selected acts on the graph that last had focus, and there is no window manager to
        # give it any under Xvfb.
        graphs = widgets_of("NodeGraph")
        require(bool(graphs), "the node graph exists")
        QApplication.sendEvent(graphs[0], QFocusEvent(QEvent.FocusIn))
        yield from run_modal(lambda: QMetaObject.invokeMethod(gui, "renderSelectedNode"), "RenderDialog", fill)

        def watch():
            e = entry_named(name)
            if e is not None and e["live"]:
                seen["live"] = True
            return e is not None and not e["live"] and e["thumbnailLoaded"]

        ok = yield ("until", watch, RENDER_TIMEOUT_S)
        e = entry_named(name) or {}
        check(len(entries()) == before + 1, "the background render adds one entry (%d)" % len(entries()))
        check(ok and e.get("status") == "complete", "its entry finishes complete with a thumbnail (%r)" % e)
        check(seen.get("live", False), "the entry was live while the render ran")
        check(len(written("frames")) == FRAMES, "the render wrote every frame (%d)" % len(written("frames")))
        check(os.path.isfile(e.get("image", "")), "the entry keeps its image: %r" % e.get("image"))
        shot("m574-jobs-01-background.png")

    def stop_section():
        section("stop rendering")
        write = make_write("long", "longWrite", LONG_FRAMES)
        name = write.getLabel()
        app.render(write, 1, LONG_FRAMES)
        # A file appears when its frame starts writing, so finished frames are told by progress.
        ok = yield ("until", lambda: entry_named(name) is not None and entry_named(name)["live"]
                    and entry_named(name)["progress"] > 0., RENDER_TIMEOUT_S)
        require(ok, "the long render shows a live entry and writes frames")
        shot("m574-jobs-02-live.png")
        e = entry_named(name)
        check(e["progress"] > 0., "the live entry shows progress (%r)" % e["progress"])

        view = child(QListView, "renderCatalogueView")
        model = view.model()
        for r in range(model.rowCount()):
            index = model.index(r, 0)
            if str(model.data(index, Qt.DisplayRole)).startswith(name + " x"):
                view.selectionModel().select(index, QItemSelectionModel.ClearAndSelect)
                view.selectionModel().setCurrentIndex(index, QItemSelectionModel.NoUpdate)
        stop = child(QAction, "renderCatalogueStopRendering")
        ok = yield ("until", lambda: stop.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Stop Rendering is offered for the live render")
        check(not child(QAction, "renderCatalogueCancelSnap").isEnabled(), "Cancel Snap is not, the render not being a snap")
        stop.trigger()
        ok = yield ("until", lambda: entry_named(name) is not None and not entry_named(name)["live"],
                    RENDER_TIMEOUT_S)
        e = entry_named(name) or {}
        check(ok and e.get("status") == "stopped", "the entry stays, as Stopped (%r)" % e.get("status"))
        check(len(written("long")) < LONG_FRAMES, "the render stopped early (%d frames)" % len(written("long")))
        # The thumbnail is decoded off the GUI thread once the card repaints after the entry ends.
        loaded = yield ("until", lambda: entry_named(name) is not None and entry_named(name)["thumbnailLoaded"],
                        POLL_TIMEOUT_S)
        e = entry_named(name) or {}
        check(loaded, "the stopped entry shows the last frame written (%r)" % e)
        shot("m574-jobs-03-stopped.png")

    def off_section():
        section("catalogue renders off")
        toggle = child(QToolButton, "renderCatalogueCatalogueRenders")
        require(toggle is not None, "the toolbar has Catalogue Renders")
        check(toggle.isChecked(), "Catalogue Renders is on by default")
        toggle.setChecked(False)
        before = prop("Total")
        write = make_write("off", "offWrite", 1)
        app.render(write, 1, 1)
        ok = yield ("until", lambda: len(written("off")) == 1, RENDER_TIMEOUT_S)
        require(ok, "the render with Catalogue Renders off writes its frame")
        yield ("sleep", 1000)
        check(prop("Total") == before, "with Catalogue Renders off nothing is added (%r then %r)" % (before, prop("Total")))
        toggle.setChecked(True)

    def usd_section():
        section("render to catalogue")
        scene = app.createNode("USDRead")
        require(scene is not None, "create USDRead", plugin_problem("USDRead"))
        scene.getParam("filename").setValue(os.path.join(FIXTURES, "scene-reference.usda"))
        render = app.createNode("USDRender")
        require(render is not None, "create USDRender", plugin_problem("USDRender"))
        scene.setPosition(300, 0)
        render.setPosition(300, 120)
        require(render.connectInput(0, scene), "connect the USDRender to the USDRead")
        button = render.getParam("renderToCatalogue")
        require(button is not None, "USDRender has renderToCatalogue")
        before = len(entries())
        button.trigger()
        label = render.getLabel()
        ok = yield ("until", lambda: entry_named(label) is not None, POLL_TIMEOUT_S)
        check(ok and len(entries()) == before + 1, "Render To Catalogue adds an entry")
        ok = yield ("until", lambda: entry_named(label) is not None and not entry_named(label)["live"], RENDER_TIMEOUT_S)
        e = entry_named(label) or {}
        report("NOTE Render To Catalogue ended %r: %r" % (e.get("status"), e.get("statusMessage")))
        check(ok and e.get("status") in ("complete", "failed"), "the entry ends, complete or failed (%r)" % e.get("status"))
        if e.get("status") == "complete":
            check(os.path.isfile(e.get("image", "")), "the complete entry has its image")
        shot("m574-jobs-04-render-to-catalogue.png")

    def steps():
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        require(app.saveProjectAs(os.path.join(work, "jobs.ntp")), "save the project")
        pane = first_pane()
        require(pane is not None, "the main window has a pane")
        split = pane.splitVertically()
        require(split is not None, "split the first pane")
        require(app.moveTab(PANEL, split), "move the Render Catalogue into its own pane")
        split = None
        ok = yield ("until", lambda: panel() is not None and panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Render Catalogue shows")
        project = os.path.join(work, "jobs.ntp")
        ok = yield ("until", lambda: project in (prop("Path") or ""), POLL_TIMEOUT_S)
        check(ok, "the catalogue belongs to the saved project (%r)" % prop("Path"))

        yield from background_section()
        yield from stop_section()
        yield from off_section()
        yield from usd_section()
        check(QApplication.activeModalWidget() is None, "no dialog is left open")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
