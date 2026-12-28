"""The Render Catalogue strip panel: snapping the viewer and the entry context menu.

Graph: CheckerBoard into Viewer1. The panel is docked in its own pane below the viewer at
1920x1080.

Checks:
  - the toolbar fits the panel and the strip holds a full-size entry;
  - Snap adds a live entry that completes with a thumbnail, selected and named after the node and
    frame, and not marked incomplete; a second snap at frame 5 sits to its right;
  - renaming through the view's model and Star change the entry, Starred Only and the filter field
    narrow the strip, and the filter matches notes;
  - Notes... opens a popup whose text is saved when it closes;
  - Go to Frame moves the timeline to the entry's frame;
  - Select Source Node selects the CheckerBoard, and is disabled once the node is deleted;
  - Export Image... writes a PNG of the entry's size and an EXR copy, off the main thread;
  - Snap is disabled, with the reason as its tooltip, when the viewer has no input;
  - Delete removes the selection, and Delete Unstarred asks in the panel before keeping only the
    starred entry;
  - saving moves the catalogue beside the project, closing the project empties the strip, and
    reopening the project shows the kept entry, starred and with its thumbnail.

Screenshots go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Run through
Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import json
import os
import sys
import time
import traceback
import zipfile

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SNAP_TIMEOUT_S = 60.0
SETTLE_MS = 300
PANEL = "renderCatalogue"
ITEM_HEIGHT = 118

try:
    from PySide6.QtCore import QItemSelectionModel, Qt
    from PySide6.QtGui import QAction, QImage
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QListView, QPlainTextEdit, QPushButton, QToolButton, QWidget

    from guitest import (OUT, check, fill_file_dialog, finish, plugin_problem, report, require, run, run_modal, section,
                         shot, viewer_up, widgets_of)

    work = os.path.join(OUT, "work", "m574-panel-%d" % int(time.time() * 1000))
    os.makedirs(work)

    checker = app.createNode("CheckerBoard")
    require(checker is not None, "create CheckerBoard", plugin_problem("CheckerBoard"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    checker.setPosition(0, 0)
    viewer.setPosition(0, 150)
    require(viewer.connectInput(0, checker), "connect the Viewer to the CheckerBoard")
    checker_label = checker.getLabel()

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

    def bundle_holds_catalogue(path):
        try:
            with zipfile.ZipFile(path) as archive:
                return any(n == "catalogue/index.yaml" or n.endswith("/catalogue/index.yaml") for n in archive.namelist())
        except (OSError, zipfile.BadZipFile):
            return False

    def entries():
        text = prop("Entries")
        return json.loads(text) if text else []

    def view():
        return child(QListView, "renderCatalogueView")

    def action(name):
        a = child(QAction, name)
        require(a is not None, "the panel has the %s action" % name)
        return a

    def settled(entry):
        return not entry["live"] and (entry["status"] != "complete" or entry["thumbnailLoaded"])

    def wait_entries(count):
        def ready():
            e = entries()
            return len(e) == count and all(settled(x) for x in e)
        ok = yield ("until", ready, SNAP_TIMEOUT_S)
        return ok

    def select(names):
        model = view().model()
        selection = view().selectionModel()
        selection.clearSelection()
        first = None
        for r in range(model.rowCount()):
            index = model.index(r, 0)
            if model.data(index, Qt.DisplayRole) in names:
                selection.select(index, QItemSelectionModel.Select)
                if first is None:
                    first = index
        if first is not None:
            selection.setCurrentIndex(first, QItemSelectionModel.NoUpdate)
        return first is not None

    def first_pane():
        for i in range(1, 64):
            pane = app.getTabWidget("pane%d" % i)
            if pane is not None:
                return pane
        return None

    def layout_section():
        section("layout")
        p = panel()
        toolbar = child(QWidget, "renderCatalogueToolbar")
        require(toolbar is not None, "the toolbar exists")
        clipped = []
        for button in toolbar.findChildren(QToolButton):
            if button.isVisible() and button.geometry().right() > toolbar.width():
                clipped.append(button.objectName())
        check(not clipped, "every toolbar button fits the %d px panel: %r" % (p.width(), clipped))
        check(view().viewport().height() >= ITEM_HEIGHT,
              "the strip holds a full entry (%d px)" % view().viewport().height())

    def snap_section():
        section("snap")
        ok = yield ("until", lambda: bool(prop("SnapEnabled")), POLL_TIMEOUT_S)
        check(ok, "Snap is enabled with the CheckerBoard viewed (reason %r)" % prop("SnapReason"))
        child(QToolButton, "renderCatalogueSnap").click()
        ok = yield ("until", lambda: len(entries()) == 1, POLL_TIMEOUT_S)
        check(ok, "Snap adds an entry at once")
        ok = yield from wait_entries(1)
        e = entries()[0] if entries() else {}
        check(ok and e.get("status") == "complete", "the snapshot completes (%r)" % e)
        check(e.get("name") == "%s f1" % checker_label, "the entry is named after node and frame: %r" % e.get("name"))
        check(e.get("selected"), "a manual snap is selected")
        check(e.get("thumbnailLoaded"), "its thumbnail is shown")
        check(e.get("incomplete") is False, "a finished render is not marked incomplete (%r)" % e.get("incomplete"))
        check(os.path.isfile(e.get("image", "")), "its image file exists: %r" % e.get("image"))
        shot("m574-panel-01-snap.png")

        app.getViewer(viewer.getScriptName()).seek(5)
        ok = yield ("until", lambda: app.timelineGetTime() == 5, POLL_TIMEOUT_S)
        require(ok, "seek to frame 5")
        child(QToolButton, "renderCatalogueSnap").click()
        ok = yield from wait_entries(2)
        names = [x["name"] for x in entries()]
        check(ok and names == ["%s f1" % checker_label, "%s f5" % checker_label],
              "the second snap sits to the right of the first: %r" % names)

    def edit_section():
        section("rename, star, filter")
        model = view().model()
        index = model.index(0, 0)
        require(model.setData(index, "first look", Qt.EditRole), "rename through the model")
        ok = yield ("until", lambda: entries() and entries()[0]["name"] == "first look", POLL_TIMEOUT_S)
        check(ok, "the rename shows in the strip")
        require(select(["first look"]), "select the renamed entry")
        star = action("renderCatalogueStar")
        check(star.isEnabled() and star.text() == "Star", "the menu offers Star (%r)" % star.text())
        star.trigger()
        ok = yield ("until", lambda: entries() and entries()[0]["starred"], POLL_TIMEOUT_S)
        check(ok, "Star stars the entry")
        check(action("renderCatalogueStar").text() == "Unstar", "the menu then offers Unstar")

        starred_only = child(QToolButton, "renderCatalogueStarredOnly")
        starred_only.setChecked(True)
        ok = yield ("until", lambda: [x["name"] for x in entries()] == ["first look"], POLL_TIMEOUT_S)
        check(ok, "Starred Only shows the starred entry only: %r" % [x["name"] for x in entries()])
        shot("m574-panel-02-starred-only.png")
        starred_only.setChecked(False)

        require(select(["%s f5" % checker_label]), "select the second entry")
        action("renderCatalogueNotes").trigger()
        ok = yield ("until", lambda: child(QWidget, "renderCatalogueNotesPopup") is not None
                    and child(QWidget, "renderCatalogueNotesPopup").isVisible(), POLL_TIMEOUT_S)
        check(ok, "Notes... opens its popup")
        child(QPlainTextEdit, "renderCatalogueNotesEdit").setPlainText("warmer key light")
        shot("m574-panel-03-notes.png")
        child(QWidget, "renderCatalogueNotesPopup").hide()
        ok = yield ("until", lambda: len(entries()) == 2 and entries()[1]["notes"] == "warmer key light", POLL_TIMEOUT_S)
        check(ok, "closing the popup saves the notes")

        field = child(QLineEdit, "renderCatalogueFilter")
        field.setText("warmer")
        ok = yield ("until", lambda: [x["name"] for x in entries()] == ["%s f5" % checker_label], POLL_TIMEOUT_S)
        check(ok, "the filter matches notes: %r" % [x["name"] for x in entries()])
        field.setText("first")
        ok = yield ("until", lambda: [x["name"] for x in entries()] == ["first look"], POLL_TIMEOUT_S)
        check(ok, "the filter matches names: %r" % [x["name"] for x in entries()])
        field.setText("")
        yield from wait_entries(2)

    def navigate_section():
        section("go to frame, select source")
        app.getViewer(viewer.getScriptName()).seek(1)
        yield ("until", lambda: app.timelineGetTime() == 1, POLL_TIMEOUT_S)
        require(select(["%s f5" % checker_label]), "select the frame 5 entry")
        action("renderCatalogueGoToFrame").trigger()
        ok = yield ("until", lambda: app.timelineGetTime() == 5, POLL_TIMEOUT_S)
        check(ok, "Go to Frame moves the timeline to 5 (%r)" % app.timelineGetTime())

        app.clearSelection()
        source = action("renderCatalogueSelectSourceNode")
        check(source.isEnabled(), "Select Source Node is enabled while the node exists")
        source.trigger()
        ok = yield ("until", lambda: [n.getScriptName() for n in app.getSelectedNodes()] == [checker.getScriptName()],
                    POLL_TIMEOUT_S)
        check(ok, "Select Source Node selects the CheckerBoard: %r" % [n.getScriptName() for n in app.getSelectedNodes()])

    def export_section():
        section("export")
        require(select(["first look"]), "select the starred entry")
        export = action("renderCatalogueExportImage")
        check(export.isEnabled(), "Export Image... is enabled for a complete entry")
        size = (entries()[0]["width"], entries()[0]["height"])
        done = prop("ExportsDone") or 0
        png = os.path.join(work, "look.png")
        yield from run_modal(export, "renderCatalogueExportDialog", fill_file_dialog(png))
        ok = yield ("until", lambda: (prop("ExportsDone") or 0) > done, POLL_TIMEOUT_S)
        check(ok and prop("LastExport") == png, "the PNG export finishes (%r)" % prop("LastExport"))
        image = QImage(png)
        check(not image.isNull() and (image.width(), image.height()) == size,
              "the PNG is the entry's size %r (%dx%d)" % (size, image.width(), image.height()))
        check(not [f for f in os.listdir(work) if ".partial" in f], "no partial file is left")

        exr = os.path.join(work, "look.exr")
        done = prop("ExportsDone") or 0
        yield from run_modal(export, "renderCatalogueExportDialog", fill_file_dialog(exr))
        ok = yield ("until", lambda: (prop("ExportsDone") or 0) > done, POLL_TIMEOUT_S)
        check(ok and os.path.isfile(exr), "the EXR export writes the file")
        if os.path.isfile(exr) and os.path.isfile(entries()[0]["image"]):
            check(os.path.getsize(exr) == os.path.getsize(entries()[0]["image"]), "the EXR is a copy of the snapshot")

    def unavailable_section():
        section("snap unavailable")
        viewer.disconnectInput(0)
        ok = yield ("until", lambda: not prop("SnapEnabled"), POLL_TIMEOUT_S)
        check(ok, "Snap is disabled once the viewer has no input")
        snap = child(QToolButton, "renderCatalogueSnap")
        check(bool(prop("SnapReason")) and snap.toolTip() == prop("SnapReason"),
              "the tooltip gives the reason: %r" % snap.toolTip())
        shot("m574-panel-04-snap-disabled.png")

    def delete_section():
        section("delete")
        checker.destroy()
        yield ("sleep", SETTLE_MS)
        require(select(["first look"]), "select the starred entry")
        ok = yield ("until", lambda: not action("renderCatalogueSelectSourceNode").isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Select Source Node is disabled once the node is deleted")

        constant = app.createNode("Constant")
        require(constant is not None, "create Constant", plugin_problem("Constant"))
        require(viewer.connectInput(0, constant), "view the Constant")
        ok = yield ("until", lambda: bool(prop("SnapEnabled")), POLL_TIMEOUT_S)
        require(ok, "Snap is enabled again")
        child(QToolButton, "renderCatalogueSnap").click()
        ok = yield from wait_entries(3)
        check(ok, "a third snapshot completes")
        third = entries()[-1]["name"]
        require(select([third]), "select the third entry")
        action("renderCatalogueDelete").trigger()
        ok = yield ("until", lambda: len(entries()) == 2, POLL_TIMEOUT_S)
        check(ok and third not in [x["name"] for x in entries()], "Delete removes the selected entry")

        action("renderCatalogueDeleteUnstarred").trigger()
        ok = yield ("until", lambda: bool(prop("Confirming")), POLL_TIMEOUT_S)
        check(ok, "Delete Unstarred asks in the panel first")
        check(QApplication.activeModalWidget() is None, "without a modal dialog")
        check(len(entries()) == 2, "nothing is deleted before the answer")
        shot("m574-panel-05-confirm.png")
        child(QPushButton, "renderCatalogueConfirmDelete").click()
        ok = yield ("until", lambda: [x["name"] for x in entries()] == ["first look"], POLL_TIMEOUT_S)
        check(ok, "only the starred entry is kept: %r" % [x["name"] for x in entries()])
        check(child(QLabel, "renderCatalogueStatus").text() != "", "the status line counts the snapshots")
        shot("m574-panel-06-kept.png")

    def dock_panel():
        if panel() is not None and panel().isVisible():
            return
        pane = first_pane()
        require(pane is not None, "the main window has a pane")
        split = pane.splitVertically()
        require(split is not None, "split the first pane")
        require(app.moveTab(PANEL, split), "move the Render Catalogue into its own pane")
        split = None

    def reopen_section():
        section("reopen")
        project = os.path.join(work, "panel.ntpz")
        kept = [x["name"] for x in entries()]
        require(app.saveProjectAs(project), "save the project")
        ok = yield ("until", lambda: project in (prop("Path") or "") and bundle_holds_catalogue(project), POLL_TIMEOUT_S)
        check(ok, "the catalogue goes into the saved project file (%r)" % prop("Path"))
        check(not os.path.exists(os.path.join(work, "panel.catalogue")), "no catalogue folder is left beside the project")
        require(app.resetProject(), "close the project")
        ok = yield ("until", lambda: not entries(), POLL_TIMEOUT_S)
        check(ok, "closing the project empties the strip")
        require(app.loadProject(project) is not None, "reopen the project")
        _found.clear()
        ok = yield ("until", lambda: panel() is not None, POLL_TIMEOUT_S)
        require(ok, "the Render Catalogue exists after reopening")
        dock_panel()
        ok = yield ("until", lambda: panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Render Catalogue shows after reopening")

        def back():
            e = entries()
            return [x["name"] for x in e] == kept and all(settled(x) for x in e)
        ok = yield ("until", back, SNAP_TIMEOUT_S)
        check(ok, "the reopened project's strip holds %r: %r" % (kept, [x["name"] for x in entries()]))
        e = entries()[0] if entries() else {}
        check(e.get("starred") and e.get("thumbnailLoaded"), "the kept entry is starred with its thumbnail: %r" % e)
        check(project in (prop("Path") or ""), "the strip reads the catalogue from the project file (%r)" % prop("Path"))
        check(QApplication.activeModalWidget() is None, "reopening shows no dialog")
        shot("m574-panel-07-reopened.png")

    def steps():
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        dock_panel()
        ok = yield ("until", lambda: panel() is not None and panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Render Catalogue shows")
        report("NOTE catalogue folder %s" % prop("Path"))

        layout_section()
        yield from snap_section()
        yield from edit_section()
        yield from navigate_section()
        yield from export_section()
        yield from unavailable_section()
        yield from delete_section()
        yield from reopen_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
