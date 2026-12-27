"""USDRender takes its format from the stage's render settings once they are read, with no edit to ask again.

Fixture: Tests/fixtures/scene-settings-320x180.usda, a coloured card, a camera, a dome light and a render settings prim of
320x180 that the stage names as its render settings. Graph: USDRead on the fixture into a USDRender
on Scene Default, viewed in Viewer1. With no other edit the script:
  - waits until the viewer's info bar shows 320x180, polling the viewer rather than sleeping;
  - checks that the USDRender's and the Viewer's formats and the USDRender's region of definition
    are 320x180, not the project format;
  - waits until the centre of the viewer is not black, so the card rendered;
  - saves the project, closes it, opens it again and checks the same once more;
  - saves one screenshot of the viewer showing the format (m749-settings-format.png).

Run through Tests/gui/run-gui-test.sh, at 1920x1080. The screenshot, the saved project and results.txt
go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 90.0
LOAD_TIMEOUT_S = 60.0
SIZE = (320, 180)
FRAME = 1

try:
    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QApplication, QLabel

    import guitest as gt
    from guitest import check, report, require, section

    FIXTURE = os.path.join(gt.FIXTURES, "scene-settings-320x180.usda")
    PROJECT_PATH = os.path.join(gt.OUT, "m749-settings-refresh.ntpz")

    # Only script names are kept, so that no node wrapper outlives the project reset.
    state = {}

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def info_bar_sizes():
        """The (width, height) of every format the visible info bars show."""
        sizes = []
        for bar in gt.widgets_of("InfoViewerWidget"):
            if not bar.isVisible():
                continue
            for label in bar.findChildren(QLabel):
                text = re.sub(r"<[^>]*>", "", label.text() or "").replace("&nbsp;", " ").strip()
                found = re.fullmatch(r"(?:\S+ )?(\d+)x(\d+)(?::[\d.]+)?", text)
                if found and label.isVisible():
                    sizes.append((int(found.group(1)), int(found.group(2))))
        return sizes

    def displayed_frame():
        for widget in gt.widgets_of("ViewerGL"):
            if widget.isVisible() and widget.property("natronDisplayedFrame") is not None:
                return widget.property("natronDisplayedFrame")
        return None

    def fit_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            if tab.isVisible():
                QMetaObject.invokeMethod(tab, "centerViewer")
                break
        QApplication.processEvents()

    def check_settings_format(label):
        """Waits for the viewer to show the settings' format, then reads it back from the nodes."""
        # Only the viewer is polled: asking a node for its format from here would post a fresh
        # settings read and could hide a summary that is never refreshed on its own.
        ok = yield ("until", lambda: displayed_frame() is not None and SIZE in info_bar_sizes(), RENDER_TIMEOUT_S)
        report("NOTE %s: info bar sizes %r, displayed frame %r" % (label, info_bar_sizes(), displayed_frame()))
        check(ok, "%s: the viewer's info bar shows %dx%d with no edit" % ((label,) + SIZE))
        render = app.getNode(state["render"])
        viewer = app.getNode(state["viewer"])
        require(render is not None and viewer is not None, "%s: the USDRender and the Viewer exist" % label)
        for node, name in ((render, "the USDRender"), (viewer, "the Viewer")):
            fmt = node.getOutputFormat(FRAME, 0)
            check((fmt.x1, fmt.y1, fmt.width(), fmt.height()) == (0, 0) + SIZE,
                  "%s: %s's format is %dx%d at the origin (got %dx%d at %d,%d)"
                  % ((label, name) + SIZE + (fmt.width(), fmt.height(), fmt.x1, fmt.y1)))
        rod = render.getRegionOfDefinition(FRAME, 0)
        check((rod.x1, rod.y1, rod.x2, rod.y2) == (0, 0) + SIZE,
              "%s: the USDRender's region of definition is 0,0 to %d,%d (got %g,%g to %g,%g)"
              % ((label,) + SIZE + (rod.x1, rod.y1, rod.x2, rod.y2)))
        # CI renders on the CPU, so the viewer always carries warnings; only errors fail the check.
        errors = [m for m in gt.viewer_messages() if " warning:" not in m.split("\n")[0]]
        check(not errors, "%s: the viewer shows no error (%r)" % (label, errors))
        # The info bar shows the settings' format once the viewer asks for the frame, which can be before
        # the CPU render's pixels reach it; until then the viewer draws black inside the format.
        def centre_lit():
            colour = gt.viewer_centre_colour()
            return colour is not None and max(colour) > 0

        lit = yield ("until", centre_lit, RENDER_TIMEOUT_S)
        colour = gt.viewer_centre_colour()
        check(lit, "%s: the frame is not black at its centre within %gs (%r)" % (label, RENDER_TIMEOUT_S, colour))

    def steps():
        section("fresh graph")
        require(os.path.isfile(FIXTURE), "the fixture exists: " + FIXTURE)
        read = make("USDRead", 0, 0)
        render = make("USDRender", 0, 100)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 200)
        state.update(read=read.getScriptName(), render=render.getScriptName(), viewer=viewer.getScriptName())
        read.getParam("filename").setValue(FIXTURE)
        require(render.connectInput(0, read), "connect the USDRead to the USDRender")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()
        fit_viewer()
        yield from check_settings_format("fresh graph")
        fit_viewer()
        gt.shot("m749-settings-format.png")

        section("reopened project")
        require(app.saveProjectAs(PROJECT_PATH), "save the project to " + PROJECT_PATH)
        require(app.resetProject(), "close the project, keeping the window")
        # The reopened project's nodes take the same script names, and its viewer check passes at once on
        # an info bar still showing the closed project's format, so both must be gone before reopening.
        ok = yield ("until", lambda: (all(app.getNode(state[k]) is None for k in ("read", "render", "viewer"))
                                      and SIZE not in info_bar_sizes()), POLL_TIMEOUT_S)
        report("NOTE after closing the project the info bars show %r" % (info_bar_sizes(),))
        require(ok, "closing the project removes its nodes and clears %dx%d from the info bar" % SIZE)
        require(os.path.isfile(PROJECT_PATH), "the saved project exists: " + PROJECT_PATH)
        require(app.loadProject(PROJECT_PATH) is not None, "reopen " + PROJECT_PATH)
        ok = yield ("until", lambda: all(app.getNode(state[k]) is not None for k in ("read", "render", "viewer")), LOAD_TIMEOUT_S)
        require(ok, "the USDRead, the USDRender and the Viewer are back after reopening")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up after reopening")
        gt.close_all_panels()
        fit_viewer()
        yield from check_settings_format("reopened project")

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
