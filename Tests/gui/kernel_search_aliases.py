"""Checks that the kernel nodes' old names find them in the node graph's Tab menu, under their own
names, with no entry of their own.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/kernel_search_aliases.py

Sections:
  - nodes menu: the nodes menu action of each kernel plug-in carries its old names in
    natronSearchAliases, and no plug-in is registered under an old name;
  - tab menu: for each old name typed in the Tab menu, the first row is the kernel under its own
    label, it is listed once, no row is named after the old name, and choosing the row creates the
    kernel plug-in.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
WATCHDOG_S = 300

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_ALIASES = "natronSearchAliases"

# (plug-in ID, menu label, its search aliases, the old names typed in the Tab menu, the plug-in
# ID of a node selected when the Tab menu opens or None)
# A Pyro microsolver is a network node, which the Tab menu lists with nothing selected or with a
# network node selected, so PyroFieldKernel is searched both ways.
KERNELS = [
    ("GeoKernel", "GeoKernel", ["geowrangle", "wrangle"], ["geowrangle", "GeoWrangle"], None),
    ("ImageKernel", "ImageKernel", ["imagewrangle", "wrangle"], ["imagewrangle"], None),
    ("VolumeKernel", "VolumeKernel", ["volumewrangle", "wrangle"], ["volumewrangle"], None),
    ("ParticleKernel", "ParticleKernel", ["particlewrangle", "wrangle"], ["particlewrangle"], None),
    ("PyroFieldKernel", "PyroFieldKernel", ["pyrofieldwrangle", "wrangle"], ["pyrofieldwrangle"], None),
    ("PyroFieldKernel", "PyroFieldKernel", ["pyrofieldwrangle", "wrangle"], ["pyrofieldwrangle"], "PyroDisturb"),
    ("GeoKernelGraph", "Geo Kernel Graph", ["geovop", "vop"], ["geovop"], None),
    ("ParticleKernelGraph", "Particle Kernel Graph", ["particlevop", "vop"], ["particlevop"], None),
]


try:
    import faulthandler

    import NatronGui
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QMainWindow

    import guitest as gt
    import shader_graph_util as sg
    from guitest import check, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def tab_menu():
        for d in gt.widgets_of("TabTabTabWidget"):
            if d.isVisible():
                return d
        return None

    def plugin_actions(menu, found):
        for a in menu.actions():
            if not a.property(PROP_OWNED):
                continue
            sub = gt.menu_of(a)
            if sub is not None:
                plugin_actions(sub, found)
            elif a.property(PROP_ID):
                found.setdefault(str(a.property(PROP_ID)), []).append(a)
        return found

    def script_names():
        return set(n.getScriptName() for n in app.getChildren())

    def row_name(entry):
        return entry.split("[")[0].strip()

    def search_tab(graph, typed, plugin_id, label, selected_id):
        app.clearSelection()
        if selected_id:
            selected = app.createNode(selected_id)
            require(selected is not None, "a %s is created to select" % selected_id)
            app.clearSelection()
            app.selectNode(selected, False)
        names = script_names()
        QApplication.processEvents()
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        # Creating a kernel graph makes its inner graph the current tab of the pane, hiding the
        # root graph, which then takes no Tab.
        graph = sg.show_root_graph(app)
        require(graph is not None, "the root node graph is shown")
        graph.setFocus()
        QApplication.processEvents()
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the Tab menu opens")
        line_edit = tab_menu().findChildren(QLineEdit)[0]
        list_view = tab_menu().findChildren(QListView)[0]
        line_edit.setText(typed)
        yield ("sleep", SETTLE_MS)
        model = list_view.model()
        entries = [str(model.index(r, 0).data()) for r in range(model.rowCount())]
        rows = [row_name(e) for e in entries]
        first_ok = check(rows[:1] == [label], "'%s' lists %s first (got %r)" % (typed, label, entries))
        check(rows.count(label) == 1, "'%s' lists %s once (got %r)" % (typed, label, entries))
        check(not any(r.lower() == typed.lower() for r in rows),
              "'%s' lists no entry named after the old name (got %r)" % (typed, entries))
        if not first_ok:
            QTest.keyClick(tab_menu(), Qt.Key_Escape)
            QApplication.processEvents()
            return
        list_view.setCurrentIndex(model.index(0, 0))
        QTest.keyClick(line_edit, Qt.Key_Return)
        line_edit = None
        list_view = None
        ok = yield ("until", lambda: tab_menu() is None, 5.0)
        check(ok, "the Tab menu closes after choosing %s" % label)
        ok = yield ("until", lambda: len(script_names() - names) > 0, POLL_TIMEOUT_S)
        if not check(ok, "choosing the row for '%s' creates a node" % typed):
            return
        yield ("sleep", SETTLE_MS)
        created = [n for n in app.getChildren() if n.getScriptName() not in names]
        check(len(created) == 1 and created[0].getPluginID() == plugin_id,
              "'%s' creates one %s (created %r)" % (typed, plugin_id, [n.getPluginID() for n in created]))

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        graph = root_graph()

        gt.section("nodes menu")
        actions = plugin_actions(NatronGui.natron.nodesMenu(), {})
        registered = set(i.lower() for i in NatronGui.natron.getPluginIDs())
        for plugin_id, _label, aliases, _typed, _selected in KERNELS:
            found = actions.get(plugin_id, [])
            if not check(bool(found), "the nodes menu lists %s" % plugin_id):
                continue
            for action in found:
                got = str(action.property(PROP_ALIASES) or "")
                check(got.split(",") == aliases,
                      "%s's nodes menu action has search aliases %r (got %r)" % (plugin_id, aliases, got))
            for alias in aliases:
                check(alias not in registered, "no plug-in is registered as %s" % alias)

        for plugin_id, label, _aliases, typed_names, selected_id in KERNELS:
            for typed in typed_names:
                gt.section("tab menu: %s" % typed)
                yield from search_tab(graph, typed, plugin_id, label, selected_id)
                gt.close_all_panels()

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
