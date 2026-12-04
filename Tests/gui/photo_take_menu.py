"""Checks the photo take File menu actions.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_take_menu.py

Asserts:
  - an untitled project shows neither Version Up nor Save As Take;
  - a project saved as "<image>.v001.ntpz" beside an image (a dotted image name) is a take: both actions
    appear enabled and the window title names the image, the take and the version;
  - Version Up writes v002, then skips an existing v003 and writes v004, the title following;
  - Save As Take, answered through its name dialog, writes "<image>.bw.v001.ntpz" and the title follows;
  - Save writes the current version file again;
  - a project saved under a plain name shows neither action again.

Shot: photo-take-menu.png (the File menu open on a take).
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 120

VERSION_UP = "Version Up"
SAVE_AS_TAKE = "Save As Take..."
SAVE = "Save Project"

try:
    import NatronGui
    from PySide6.QtCore import QTimer
    from PySide6.QtGui import QAction, QImage
    from PySide6.QtWidgets import QApplication, QGraphicsView, QInputDialog, QMenu

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def graph_up():
        guis = gui_widgets()
        return bool(guis) and any(gt.class_name(g) == "NodeGraph" and g.isVisible()
                                  for g in guis[0].findChildren(QGraphicsView))

    def action_named(gui, text):
        for a in gui.findChildren(QAction):
            if a.text().replace("&", "") == text:
                return a
        return None

    def answer_name_dialog(name):
        def fill():
            for w in QApplication.topLevelWidgets():
                if isinstance(w, QInputDialog) and w.isVisible() and w.objectName() == "SaveAsTakeDialog":
                    w.setTextValue(name)
                    w.accept()
                    return
            QTimer.singleShot(100, fill)
        QTimer.singleShot(300, fill)

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        folder = os.path.join(gt.OUT, "photo_take_menu")
        os.makedirs(folder, exist_ok=True)
        image = os.path.join(folder, "a.b.png")
        QImage(8, 8, QImage.Format_RGB32).save(image)

        def take_file(take, version):
            return image + "." + (take + "." if take else "") + "v%03d.ntpz" % version

        version_up = action_named(gui, VERSION_UP)
        save_as_take = action_named(gui, SAVE_AS_TAKE)
        save = action_named(gui, SAVE)
        require(version_up is not None and save_as_take is not None and save is not None,
                "the File menu has Version Up, Save As Take and Save")

        gt.section("untitled project")
        check(not version_up.isVisible() and not version_up.isEnabled(), "Version Up is hidden and disabled")
        check(not save_as_take.isVisible() and not save_as_take.isEnabled(), "Save As Take is hidden and disabled")

        gt.section("take project")
        require(app.createNode("Dot") is not None, "create a node so the project is not empty")
        require(app.saveProjectAs(take_file("", 1)), "save the project as the main take's first version")
        yield ("sleep", SETTLE_MS)
        check(version_up.isVisible() and version_up.isEnabled(), "Version Up is shown and enabled")
        check(save_as_take.isVisible() and save_as_take.isEnabled(), "Save As Take is shown and enabled")
        title = gui.windowTitle()
        check("a.b.png" in title and "main" in title and "v001" in title,
              "the title names the image, take and version: %r" % title)

        menu_bar_menus = [m for m in gui.findChildren(QMenu) if m.title().replace("&", "") == "File"]
        if menu_bar_menus:
            menu_bar_menus[0].popup(gui.mapToGlobal(gui.rect().topLeft()))
            yield ("sleep", SETTLE_MS)
            gt.shot("photo-take-menu.png")
            menu_bar_menus[0].close()
            popup = QApplication.activePopupWidget()
            if isinstance(popup, QMenu):
                popup.close()
            yield ("sleep", SETTLE_MS)

        gt.section("version up")
        version_up.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(take_file("", 2)), "Version Up wrote v002")
        check("v002" in gui.windowTitle(), "the title shows v002: %r" % gui.windowTitle())
        open(take_file("", 3), "w").close()
        version_up.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(take_file("", 4)), "Version Up skipped the existing v003 and wrote v004")
        check("v004" in gui.windowTitle(), "the title shows v004: %r" % gui.windowTitle())

        gt.section("save")
        before = os.path.getmtime(take_file("", 4))
        time.sleep(1.1)
        app.createNode("Dot")
        save.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.getmtime(take_file("", 4)) > before, "Save rewrote v004")
        check(not os.path.exists(take_file("", 5)), "Save wrote no new version")

        gt.section("save as take")
        answer_name_dialog("bw")
        save_as_take.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(take_file("bw", 1)), "Save As Take wrote the bw take's v001")
        title = gui.windowTitle()
        check("bw" in title and "v001" in title, "the title shows the bw take at v001: %r" % title)

        gt.section("plain project")
        require(app.saveProjectAs(os.path.join(folder, "plain.ntpz")), "save the project under a plain name")
        yield ("sleep", SETTLE_MS)
        check(not version_up.isVisible() and not version_up.isEnabled(), "Version Up is hidden again")
        check(not save_as_take.isVisible() and not save_as_take.isEnabled(), "Save As Take is hidden again")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
