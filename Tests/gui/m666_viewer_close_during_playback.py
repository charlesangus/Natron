"""Closes a viewer while it plays a slow graph, many times over, then plays a fresh viewer.

Graph: CheckerBoard into a Blur whose size is keyed to change every frame, at UHD, so every frame
renders and takes long enough for the viewer to go while one is in flight.

  close-tab     a new Viewer starts playing and its tab is closed after a delay that varies from
                round to round, ROUNDS times;
  delete-node   the same, but the Viewer node is destroyed instead of its tab being closed;
  current-frame a new Viewer, not playing, seeks to a frame no case has rendered and is closed, by
                its tab or by destroying its node in turn, while that one frame renders,
                FRAME_ROUNDS times;
  play-after    a new Viewer plays: its frame advances and it shows the graph.

After each case the app must still be up with no modal dialog open, and the viewer that plays
afterwards must show no error message. Most playback rounds must have closed a viewer that was
playing, read from that viewer's own play button, and no current-frame round may have been
playing.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Results and a screenshot go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/); see guitest.py.
"""
import os
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
PLAY_TIMEOUT_S = 60.0
WATCHDOG_S = 280
ROUNDS = 20
FRAME_ROUNDS = 10
SETTLE_MS = 300
FIRST = 1
LAST = 200
FRAMES_TO_PLAY = 3
PLUGIN_CHECKER = "CheckerBoard"
PLUGIN_BLUR = "Blur"
PLUGIN_VIEWER = "Viewer"

try:
    import faulthandler

    import NatronEngine
    import shiboken6
    from PySide6.QtWidgets import QAbstractButton, QApplication, QDialog, QMessageBox

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def create(plugin_id, x=0, y=0):
        node = app.createNode(plugin_id, -1, None, {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)})
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def set_uhd():
        fmt = app.getProjectParam("outputFormat")
        require(fmt is not None, "the project has an output format")
        ids = [str(o) for o in fmt.getOptions()]
        index = next((i for i, o in enumerate(ids) if o == "UHD_4K"), None)
        require(index is not None, "the UHD format is offered", "options %r" % (ids,))
        fmt.setValue(index)

    def pane_names():
        names = []
        for w in gt.widgets_of("TabWidget"):
            try:
                if w.isVisible() and w.objectName():
                    names.append(w.objectName())
            except RuntimeError:
                continue
        return sorted(names)

    def tab_of(name):
        """(pane, index) of the tab of the viewer node name, or None."""
        for pane in pane_names():
            tw = app.getTabWidget(pane)
            if tw is None:
                continue
            for i in range(tw.count()):
                if tw.getTabLabel(i) == name:
                    return pane, i
        return None

    def open_dialogs():
        """Titles of the modal or message dialogs on screen."""
        found = []
        modal = QApplication.activeModalWidget()
        if modal is not None:
            found.append(modal.windowTitle() or gt.class_name(modal))
        for w in QApplication.topLevelWidgets():
            try:
                if w.isVisible() and isinstance(w, (QDialog, QMessageBox)) and w is not modal:
                    found.append(w.windowTitle() or gt.class_name(w))
            except RuntimeError:
                continue
        return found

    def play_buttons():
        """The play-forward button of every viewer, by C++ address."""
        found = {}
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, QAbstractButton) and w.isCheckable() and "Play forward" in w.toolTip():
                    found[shiboken6.getCppPointer(w)[0]] = w
            except RuntimeError:
                continue
        return found

    def playing(button):
        """Whether the play-forward button of a viewer is down. A viewer's own button goes down when its
        playback starts; a closed viewer's playback never lifts the buttons of the viewers left, so
        only the button of the viewer being closed says whether it was playing."""
        return button is not None and shiboken6.isValid(button) and button.isChecked()

    def close_viewer(viewer, how):
        name = viewer.getScriptName()
        if how == "close-tab":
            where = tab_of(name)
            require(where is not None, "%s still has a tab when it is closed" % name)
            app.getTabWidget(where[0]).closeTab(where[1])
        else:
            viewer.destroy(False)

    def new_viewer(source, round_nb):
        buttons_before = set(play_buttons())
        viewer = create(PLUGIN_VIEWER, 300, 200 + 60 * round_nb)
        require(viewer.connectInput(0, source), "%s shows the Blur" % viewer.getScriptName())
        name = viewer.getScriptName()
        ok = yield ("until", lambda: tab_of(name) is not None and gt.viewer_up(), POLL_TIMEOUT_S)
        require(ok, "%s has a tab on screen" % name)
        py_viewer = app.getViewer(name)
        require(py_viewer is not None, "%s has a Python wrapper" % name)
        added = [w for address, w in play_buttons().items() if address not in buttons_before]
        require(len(added) == 1, "%s has one play-forward button of its own" % name, "found %d" % len(added))
        return viewer, py_viewer, added[0]

    def close_rounds(source, how):
        survived = 0
        closed_playing = 0
        for round_nb in range(ROUNDS):
            viewer, py_viewer, button = yield from new_viewer(source, round_nb)
            py_viewer.seek(FIRST)
            py_viewer.startForward()
            # Spread over a frame's render, so that rounds land before, during and after one.
            yield ("sleep", 60 + 70 * (round_nb % 6))
            if playing(button):
                closed_playing += 1
            # Its wrapper would outlive the C++ button the close deletes.
            button = None
            close_viewer(viewer, how)
            viewer = None
            py_viewer = None
            yield ("sleep", SETTLE_MS)
            dialogs = open_dialogs()
            if dialogs:
                check(False, "round %d leaves no dialog open: %r" % (round_nb, dialogs))
                break
            survived += 1
        report("NOTE %s: %d of %d rounds closed a viewer that was playing" % (how, closed_playing, ROUNDS))
        check(survived == ROUNDS, "%d of %d rounds closed a viewer with no dialog" % (survived, ROUNDS))
        check(2 * closed_playing > ROUNDS, "most rounds closed a playing viewer: %d of %d" % (closed_playing, ROUNDS))

    def current_frame_rounds(source):
        survived = 0
        closed_playing = 0
        for round_nb in range(FRAME_ROUNDS):
            viewer, py_viewer, button = yield from new_viewer(source, ROUNDS + 1 + round_nb)
            # Counted down from the end, which the playback rounds never reach, so every frame renders afresh.
            py_viewer.seek(LAST - round_nb)
            yield ("sleep", 60 + 70 * (round_nb % 6))
            if playing(button):
                closed_playing += 1
            button = None
            close_viewer(viewer, "close-tab" if round_nb % 2 == 0 else "delete-node")
            viewer = None
            py_viewer = None
            yield ("sleep", SETTLE_MS)
            dialogs = open_dialogs()
            if dialogs:
                check(False, "current-frame round %d leaves no dialog open: %r" % (round_nb, dialogs))
                break
            survived += 1
        check(survived == FRAME_ROUNDS, "%d of %d rounds closed a viewer rendering its frame with no dialog" %
              (survived, FRAME_ROUNDS))
        check(closed_playing == 0, "no current-frame round closed a playing viewer: %d did" % closed_playing)

    def startup_viewer():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = create(PLUGIN_VIEWER, 600, 0)
        return viewer

    def steps():
        startup_viewer()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer widget is up")
        gt.close_all_panels()
        yield ("sleep", 1000)

        gt.section("setup")
        app.getProjectParam("frameRange").set(FIRST, LAST)
        set_uhd()
        checker = create(PLUGIN_CHECKER, 0, 0)
        blur = create(PLUGIN_BLUR, 0, 100)
        require(blur.connectInput(0, checker), "the Blur reads the CheckerBoard")
        size = blur.getParam("size")
        require(size is not None, "the Blur has a size parameter")
        size.set(60.0, 60.0, FIRST)
        size.set(160.0, 160.0, LAST)
        # The startup viewer stays, with no input, so the pane the new viewers open in is never left empty.
        startup = startup_viewer()
        startup.disconnectInput(0)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("close-tab")
        yield from close_rounds(blur, "close-tab")
        check(not open_dialogs(), "no dialog is open after the tab rounds")

        gt.section("delete-node")
        yield from close_rounds(blur, "delete-node")
        check(not open_dialogs(), "no dialog is open after the delete rounds")

        gt.section("current-frame")
        yield from current_frame_rounds(blur)
        check(not open_dialogs(), "no dialog is open after the current-frame rounds")

        gt.section("play-after")
        viewer, py_viewer, button = yield from new_viewer(blur, ROUNDS + FRAME_ROUNDS + 1)
        button = None
        gt.close_all_panels()
        where = tab_of(viewer.getScriptName())
        app.getTabWidget(where[0]).setCurrentIndex(where[1])
        py_viewer.seek(FIRST)
        yield ("sleep", SETTLE_MS)
        py_viewer.startForward()
        played = yield ("until", lambda: py_viewer.getCurrentFrame() >= FIRST + FRAMES_TO_PLAY, PLAY_TIMEOUT_S)
        report("NOTE the new viewer reached frame %d" % py_viewer.getCurrentFrame())
        py_viewer.pause()
        check(played, "the new viewer plays %d frames" % FRAMES_TO_PLAY)
        yield ("sleep", 1000)
        colour = gt.viewer_centre_colour()
        check(colour is not None and max(colour) > 0, "the new viewer shows the graph: %r" % (colour,))
        check(not gt.viewer_messages(), "the new viewer shows no error message: %r" % (gt.viewer_messages(),))
        check(not open_dialogs(), "no dialog is open: %r" % (open_dialogs(),))
        check(gt.viewer_up(), "the app and its viewer are still up")
        gt.shot("m666_viewer_close_during_playback.png")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
