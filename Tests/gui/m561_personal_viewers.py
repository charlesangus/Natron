"""A two-process GUI test of personal viewers in a live session. "host" hosts, "alice" joins (see
Tests/gui/live_peers.py):

- The host's own Viewer1 is claimed (owner "host") and stays its active tab.
- Alice's join creates Viewer_alice right of Viewer1: it is current on her side, the host keeps
  Viewer1 active, and the host has a Viewer_alice tab. Screenshots of both windows are saved.
- Right after joining alice has nothing to undo, and Ctrl+Z does not remove Viewer_alice.
- Alice picks R in her viewer's channel menu: the host's Viewer_alice shows R, Viewer1 does not.
- Alice follows the host and her pane shows Viewer1.
- Alice leaves: the host's Viewer_alice node and tab are gone. She rejoins: there is exactly one
  Viewer_alice and it is current on her side.
- A second process joining as "alice" is refused.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    NATRON_GUI_TEST_OUT=build/m561/out GUI_TEST_TIMEOUT=400 \\
        Tests/gui/run-gui-test.sh Tests/gui/m561_personal_viewers.py <AppImage or build/release/App/Natron>
"""
import os
import subprocess
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 380
HOST_NAME = "host"
CLIENT_NAME = "alice"
PERSONAL = "Viewer_alice"
DISPLAY_CHANNELS_R = 2
POLL_S = 15.0

try:
    from PySide6.QtCore import QMetaObject, Q_ARG, Qt
    from PySide6.QtWidgets import QApplication, QMessageBox, QTreeWidget

    import guitest as gt
    from guitest import check, require
    import live_peers as lp

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    ROLE, SYNC = lp.bind(app, "M561_PERSONAL_ROLE")

    def panes():
        found = []
        for w in gt.widgets_of("TabWidget"):
            try:
                name = w.objectName()
            except RuntimeError:
                continue
            pane = app.getTabWidget(name) if name else None
            if pane is not None:
                found.append(pane)
        return found

    def tab_labels():
        labels = []
        for pane in panes():
            labels.extend(pane.getTabLabel(i) for i in range(pane.count()))
        return labels

    def shown_viewer():
        gl = lp.viewer_gl()
        return (gl.property("natronLiveSessionViewer") or "") if gl is not None else ""

    def viewer_nodes():
        return sorted(n.getScriptName() for n in app.getChildren() if n.getPluginID() == "Viewer")

    def personal_nodes():
        return [n for n in viewer_nodes() if n.startswith(PERSONAL)]

    def param(node, name):
        n = app.getNode(node)
        p = n.getParam(name) if n is not None else None
        return p.get() if p is not None else None

    def channels_combo():
        for w in gt.widgets_of("ComboBox"):
            try:
                if w.isVisible() and "Display Channels:" in (w.toolTip() or ""):
                    return w
            except RuntimeError:
                continue
        return None

    def follow_item(user):
        win = lp.main_gui()
        tree = win.findChild(QTreeWidget, "liveSessionUsers") if win is not None else None
        if tree is None:
            return None
        for i in range(tree.topLevelItemCount()):
            if tree.topLevelItem(i).text(0) == user:
                return tree.topLevelItem(i)
        return None

    def client_command(words):
        verb = words[0]
        if verb == "shown":
            return shown_viewer()
        if verb == "tabs":
            return ",".join(sorted(l for l in tab_labels() if l.startswith("Viewer")))
        if verb == "viewers":
            return ",".join(viewer_nodes())
        if verb == "owner":
            return str(param(words[1], "owner"))
        if verb == "channels":
            combo = channels_combo()
            if combo is None:
                return "no channel menu"
            items = [str(i) for i in (combo.property("natronItems") or [])]
            index = next((i for i, item in enumerate(items) if item in ("R", "Red")), -1)
            if index < 0:
                return "the channel menu has no R item: %r" % items
            QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
            QApplication.processEvents()
            return "ok"
        if verb == "undo":
            lp.activate()
            graph = lp.graph_view()
            if graph is None:
                return "no node graph"
            offered = lp.undo_text()
            if offered:
                return "Undo offers %r right after joining" % offered
            graph.setFocus()
            lp.send_key(graph, Qt.Key_Z, Qt.ControlModifier)
            return "ok"
        if verb == "follow":
            item = follow_item(words[1])
            if item is None:
                return "Session Users lists no %s" % words[1]
            item.setCheckState(2, Qt.Checked)
            QApplication.processEvents()
            return "ok"
        if verb == "leave":
            if not lp.trigger_action("actionLeaveLiveSession"):
                return "no Leave action"
            ok = yield ("until", lambda: lp.status_text() == "" and lp.action_enabled("actionJoinLiveSession"), 30.0)
            return "ok" if ok else "the client still shows a session (%r)" % lp.status_text()
        if verb == "tryjoin":
            seen = {}
            lp.fill_dialog("joinLiveSessionDialog", {"host": "127.0.0.1", "port": words[1], "displayName": words[2]}, seen)
            lp.trigger_action("actionJoinLiveSession")
            if not seen.get("dialog"):
                return "the join dialog did not show"

            def refusal():
                for w in QApplication.topLevelWidgets():
                    if isinstance(w, QMessageBox) and w.objectName() == "liveSessionEndedMessage" and w.isVisible():
                        return w.text()
                return ""

            ok = yield ("until", lambda: refusal() != "", 30.0)
            if not ok:
                return "the join was not refused (status %r)" % lp.status_text()
            text = refusal()
            if "already in this session" not in text:
                return "the refusal does not name the duplicate: %r" % text
            if lp.status_text().startswith("Live: joined"):
                return "the status bar says joined after the refusal"
            return "ok"
        if verb == "shot":
            lp.activate()
            yield ("sleep", 500)
            gt.shot(words[1])
            return "ok"
        return "unknown command " + verb

    def second_client(port):
        """Starts another Natron on its own sync directory, has it try to join as alice and returns
        what it said."""
        sync = os.path.join(gt.OUT, "sync2")
        out = os.path.join(gt.OUT, "client2")
        for d in (sync, out):
            if not os.path.isdir(d):
                os.makedirs(d)
        for leftover in os.listdir(sync):
            os.remove(os.path.join(sync, leftover))
        env = dict(os.environ)
        env["M561_PERSONAL_ROLE"] = "client"
        env["M561_PERSONAL_ROLE_SYNC"] = sync
        env["NATRON_GUI_TEST_OUT"] = out
        log = open(os.path.join(out, "natron.log"), "w")
        proc = subprocess.Popen([os.environ["NATRON_GUI_TEST_BINARY"], os.environ["NATRON_GUI_TEST_SCRIPT"]],
                                env=env, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        ready = os.path.join(sync, "ready")
        ok = yield ("until", lambda: os.path.exists(ready) or proc.poll() is not None, lp.STARTUP_TIMEOUT_S)
        if not (ok and proc.poll() is None):
            return "the second client Natron did not start"
        ack = os.path.join(sync, "ack-001")
        lp.write_file(os.path.join(sync, "cmd-001"), "tryjoin %d %s" % (port, CLIENT_NAME))
        ok = yield ("until", lambda: os.path.exists(ack) or proc.poll() is not None, lp.COMMAND_TIMEOUT_S)
        answer = lp.read_file(ack) if os.path.exists(ack) else "no answer from the second client"
        lp.write_file(os.path.join(sync, "cmd-002"), "quit")
        try:
            proc.wait(30)
        except Exception:
            proc.kill()
            proc.wait(10)
        return answer

    def host_steps():
        ok = yield ("until", lambda: lp.main_gui() is not None, lp.STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gt.close_all_panels()
        src = app.createNode("Constant")
        blur = app.createNode("Blur")
        require(src is not None and blur is not None, "create the starting comp")
        src.setScriptName("Src")
        blur.setScriptName("Blur1")
        src.setPosition(0, 0)
        blur.setPosition(0, 150)
        blur.connectInput(0, src)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        viewer.setPosition(0, 300)
        viewer.connectInput(0, blur)
        project_file = os.path.join(gt.OUT, "m561_personal_host.ntpz")
        require(app.saveProjectAs(project_file), "save the host project to " + project_file)

        gt.section("host")
        port = yield from lp.host_and_join("M561_PERSONAL_ROLE", HOST_NAME, CLIENT_NAME)

        gt.section("alice joins")
        check(param("Viewer1", "owner") == HOST_NAME, "Viewer1 is owned by the host (%r)" % param("Viewer1", "owner"))
        ok = yield ("until", lambda: app.getNode(PERSONAL) is not None and PERSONAL in tab_labels(), POLL_S)
        require(ok, "the host has a %s node and tab (viewers %r)" % (PERSONAL, viewer_nodes()))
        check(param(PERSONAL, "owner") == CLIENT_NAME, "%s is owned by alice (%r)" % (PERSONAL, param(PERSONAL, "owner")))
        check(personal_nodes() == [PERSONAL], "the host has exactly one personal viewer (%r)" % personal_nodes())
        check(shown_viewer() == "Viewer1", "the host's active tab is still Viewer1 (%r)" % shown_viewer())
        v1 = app.getNode("Viewer1").getPosition()
        va = app.getNode(PERSONAL).getPosition()
        check(va[0] > v1[0], "%s sits right of Viewer1 (x %r vs %r)" % (PERSONAL, va[0], v1[0]))
        answer = yield from lp.until_client("shown", PERSONAL, POLL_S)
        check(answer == PERSONAL, "alice's active tab is %s (%r)" % (PERSONAL, answer))
        answer = yield from lp.client_do("owner " + PERSONAL)
        check(answer == CLIENT_NAME, "alice sees the owner knob (%r)" % answer)
        lp.activate()
        gt.shot("m561_host_after_join.png")
        answer = yield from lp.client_do("shot m561_client_after_join.png")
        check(answer == "ok", "alice's window screenshot: %s" % answer)

        gt.section("undo")
        answer = yield from lp.client_do("undo")
        check(answer == "ok", "alice has nothing to undo after joining, and presses Ctrl+Z: %s" % answer)
        answer = yield from lp.client_do("viewers")
        check(PERSONAL in answer.split(","), "alice still has %s after Ctrl+Z (%s)" % (PERSONAL, answer))

        gt.section("channels")
        before = param("Viewer1", "displayChannels")
        answer = yield from lp.client_do("channels")
        require(answer == "ok", "alice picks R in her channel menu", answer)
        want = DISPLAY_CHANNELS_R
        ok = yield ("until", lambda: param(PERSONAL, "displayChannels") == want, POLL_S)
        check(ok, "the host's %s shows R (%r)" % (PERSONAL, param(PERSONAL, "displayChannels")))
        check(param("Viewer1", "displayChannels") == before,
              "Viewer1's channels are unchanged (%r, was %r)" % (param("Viewer1", "displayChannels"), before))
        # Alice's edits reach the host in order, so a deletion from her Ctrl+Z would have come first.
        check(app.getNode(PERSONAL) is not None, "the host still has %s after alice's Ctrl+Z" % PERSONAL)

        gt.section("follow")
        answer = yield from lp.client_do("follow " + HOST_NAME)
        require(answer == "ok", "alice follows the host", answer)
        answer = yield from lp.until_client("shown", "Viewer1", POLL_S)
        check(answer == "Viewer1", "alice's pane shows Viewer1 while following (%r)" % answer)

        gt.section("leave and rejoin")
        answer = yield from lp.client_do("leave")
        require(answer == "ok", "alice leaves", answer)
        ok = yield ("until", lambda: app.getNode(PERSONAL) is None and PERSONAL not in tab_labels(), POLL_S)
        check(ok, "the host's %s node and tab are gone (viewers %r)" % (PERSONAL, viewer_nodes()))
        check(app.getNode("Viewer1") is not None, "the host's own Viewer1 stays")
        answer = yield from lp.client_do("join %d %s" % (port, CLIENT_NAME))
        require(answer == "ok", "alice rejoins", answer)
        ok = yield ("until", lambda: app.getNode(PERSONAL) is not None and PERSONAL in tab_labels(), POLL_S)
        check(ok, "the host has %s again (viewers %r)" % (PERSONAL, viewer_nodes()))
        check(personal_nodes() == [PERSONAL], "exactly one personal viewer after the rejoin (%r)" % personal_nodes())
        answer = yield from lp.until_client("shown", PERSONAL, POLL_S)
        check(answer == PERSONAL, "%s is current on alice's side after the rejoin (%r)" % (PERSONAL, answer))
        answer = yield from lp.client_do("viewers")
        check(answer.split(",").count(PERSONAL) == 1 and not [v for v in answer.split(",") if v.startswith(PERSONAL) and v != PERSONAL],
              "alice has exactly one %s (%s)" % (PERSONAL, answer))

        gt.section("duplicate name")
        answer = yield from second_client(port)
        check(answer == "ok", "a second 'alice' is refused: %s" % answer)
        check(personal_nodes() == [PERSONAL], "the refused join created no viewer (%r)" % personal_nodes())
        check("1 user" in lp.status_text(), "the host still counts one user: %r" % lp.status_text())

        answer = yield from lp.client_do("quit")
        check(answer == "bye", "the client quits (%s)" % answer)

    lp.run(ROLE, host_steps, client_command)
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
