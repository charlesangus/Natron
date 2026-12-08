"""The Asset Gallery panel listing a USD library built under $NATRON_GUI_TEST_OUT.

The library follows the component folder layout (<name>/<name>.usd, payload.usdc, geo.usdc, mtl.usdc,
extra.usdc, thumbnail.png, textures/, <name>_layerN.usd and variants/<name>_<variant>.usd): two
components, chair (with oak and pine variant layers) and table, and plain .usda, .usdc and .usdz files,
one with a long name, a layer beside its file, a folder nobody may read, and a natron-gallery.json
starring the chair. A second library holds a lamp.

Checks:
  - with no library folder the panel shows its empty state;
  - setting assetGalleryPaths lists every asset, without the hidden layer files;
  - search, Starred, Tags, Kind and the folder menu narrow the list;
  - the unreadable folder is reported in the status line;
  - another writer's edit of natron-gallery.json and a file added to the library show up unasked;
  - the star overlay, Star/Unstar and Ctrl+B star the selection, and the tag dialog (tri-state for a
    mixed selection) tags it; natron-gallery.json holds the edits, the Starred and Tags filters show
    them, an outside tag edit appears unasked, and a read-only library refuses with a message;
  - an asset drags out as its absolute path, and its tooltip shows that path;
  - dropping the chair on the node graph of a saved project makes one USDReference at the drop,
    named by its class (USDReference<N>) with the asset name chair in its label, prim
    /chair and File [Project]/library/assets/chair/chair.usd, whose scene holds the
    component's /chair prim;
  - dropping two assets makes two nodes side by side, and one undo removes both;
  - dropping a variant layer references its variants/ file;
  - double-clicking an asset makes a USDReference connected to the selected node, and Enter on two
    selected assets connects each new node to that node rather than chaining them;
  - the grid at 48, 128 and 512 px and the list view; long names do not widen the cells;
  - dropping gallery assets onto the gallery itself creates no node;
  - 5000 component folders (a tiny usda and a 64 px PNG each) under $NATRON_GUI_TEST_OUT: a 50 ms
    timer keeps firing with no gap over 500 ms while they are scanned, the rows arrive in batches,
    scrolling to the end requests thumbnails for about the rows in view only, a view scrolled a few
    pixels at a time while thumbnails load ends with every row in view ready, and changing the
    folders mid-scan clears the busy flag and lists the new folder;
  - at 320x240 the panel folds its filters into one menu and every toolbar widget fits.

One screenshot per check goes to $NATRON_GUI_TEST_OUT (default build/gui-test-out/) for sign-off.
Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import json
import os
import re
import stat
import sys
import time
import traceback
import zipfile

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 300
PANEL = "assetGallery"
MIME = "application/x-natron-asset-paths"
ROLE_ABS_PATH = 4
ROLE_STAR = 6
SIDECAR = "natron-gallery.json"
LONG_NAME = "a_very_long_asset_name_that_cannot_fit_under_any_thumbnail_in_the_grid"
BIG_COUNT = 5000
MAX_STALL_S = 0.5
TIMER_MS = 50
SMALL_W = 320
SMALL_H = 240
THUMB_LOADING = 0
THUMB_READY = 1
CHAIR_COLOUR = (160, 110, 60)
TABLE_COLOUR = (90, 90, 110)
REFERENCE_ID = "USDReference"


try:
    from PySide6.QtCore import QEvent, QPoint, QPointF, QRect, Qt, QTimer
    from PySide6.QtGui import QAction, QColor, QDragEnterEvent, QDropEvent, QImage, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import (QApplication, QCheckBox, QComboBox, QDialog, QDialogButtonBox, QLabel, QLineEdit, QListView, QMainWindow,
                                   QSlider, QToolButton, QWidget)
    from PySide6.QtCore import QItemSelectionModel

    import NatronEngine

    from guitest import OUT, check, class_name, finish, menu_of, report, require, run, section, shot, widgets_of

    work = os.path.join(OUT, "work", "m585-%d" % int(time.time() * 1000))
    library = os.path.join(work, "library")
    second = os.path.join(work, "second")
    big = os.path.join(work, "big")
    readonly = os.path.join(work, "readonly")

    def write(path, text="#usda 1.0\n"):
        folder = os.path.dirname(path)
        if not os.path.isdir(folder):
            os.makedirs(folder)
        with open(path, "w") as f:
            f.write(text)

    def write_png(path, colour):
        folder = os.path.dirname(path)
        if not os.path.isdir(folder):
            os.makedirs(folder)
        image = QImage(64, 64, QImage.Format_RGB32)
        image.fill(QColor(*colour))
        require(image.save(path), "write " + path)

    def write_component(root, name, variants, colour):
        folder = os.path.join(root, name)
        write(os.path.join(folder, name + ".usd"),
              '#usda 1.0\n(\n    defaultPrim = "%s"\n)\n\ndef Xform "%s" (\n    kind = "component"\n)\n{\n}\n' % (name, name))
        for part in ("payload.usdc", "geo.usdc", "mtl.usdc", "extra.usdc"):
            write(os.path.join(folder, part), "PXR-USDC")
        write(os.path.join(folder, name + "_layer1.usd"))
        write_png(os.path.join(folder, "thumbnail.png"), colour)
        write_png(os.path.join(folder, "textures", "base.png"), colour)
        for variant in variants:
            write(os.path.join(folder, "variants", "%s_%s.usd" % (name, variant)))

    def write_sidecar(root, assets):
        write(os.path.join(root, SIDECAR), json.dumps({"format": 1, "assets": assets}, indent=2))

    write_component(os.path.join(library, "assets"), "chair", ("oak", "pine"), CHAIR_COLOUR)
    write_component(os.path.join(library, "assets"), "table", (), TABLE_COLOUR)
    write(os.path.join(library, "sets", "set.usda"))
    write(os.path.join(library, "sets", "set_layer1.usda"))
    write(os.path.join(library, "sets", "rock.usdc"), "PXR-USDC")
    with zipfile.ZipFile(os.path.join(library, "sets", "crate.usdz"), "w", zipfile.ZIP_STORED) as z:
        z.writestr("crate.usda", "#usda 1.0\n")
    write(os.path.join(library, "sets", LONG_NAME + ".usda"))
    locked = os.path.join(library, "locked")
    write(os.path.join(locked, "hidden.usda"))
    os.chmod(locked, 0)
    write_sidecar(library, {
        "assets/chair/chair.usd": {"star": True, "tags": ["wood"]},
        "assets/table/table.usd": {"tags": ["metal"]},
    })
    write_component(second, "lamp", (), (200, 200, 120))
    write(os.path.join(readonly, "ro.usda"))
    can_lock = os.geteuid() != 0
    if can_lock:
        os.chmod(readonly, stat.S_IRUSR | stat.S_IXUSR)

    try:
        os.listdir(locked)
        locked_readable = True
    except OSError:
        locked_readable = False

    shown_files = ["chair", "table", "set", "rock", "crate", LONG_NAME]
    if locked_readable:
        shown_files.append("hidden")
    variant_layers = ["chair · oak", "chair · pine"]

    paths_param = NatronEngine.natron.getSettings().getParam("assetGalleryPaths")
    require(paths_param is not None, "the preferences have an assetGalleryPaths parameter")

    def set_roots(roots):
        paths_param.setTable([[os.path.basename(r), r] for r in roots])

    set_roots([])

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    _found = {}

    def panel():
        if "panel" not in _found:
            panels = widgets_of("AssetGalleryPanel")
            if panels:
                _found["panel"] = hold(panels[0])
        return _found.get("panel")

    def child(cls, name):
        if name not in _found:
            p = panel()
            try:
                c = hold(p.findChild(cls, name)) if p is not None else None
            except RuntimeError:
                return None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def state(name):
        return panel().property("natronAssetGallery" + name)

    def view():
        return child(QListView, "assetGalleryView")

    def proxy():
        return hold(view().model())

    def shown_names():
        m = proxy()
        return sorted(str(m.data(m.index(r, 0), Qt.DisplayRole)) for r in range(m.rowCount()))

    def settled(count=None):
        if state("Busy") or state("Count") is None:
            return False
        return count is None or state("Count") == count

    def wait_count(count):
        ok = yield ("until", lambda: settled(count), POLL_TIMEOUT_S)
        return ok

    def wait_listed(count, name):
        ok = yield ("until", lambda: settled(count) and name in shown_names(), POLL_TIMEOUT_S)
        return ok

    def wait_names(present, absent=()):
        def ready():
            if not settled():
                return False
            names = shown_names()
            return all(n in names for n in present) and not any(n in names for n in absent)
        ok = yield ("until", ready, POLL_TIMEOUT_S)
        return ok

    def library_files():
        added = ["new_prop"] if os.path.exists(os.path.join(library, "new_prop.usda")) else []
        return shown_files + added

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def first_pane():
        for i in range(1, 64):
            pane = app.getTabWidget("pane%d" % i)
            if pane is not None:
                return pane
        return None

    def menu_action(owner, text):
        menu = menu_of(owner)
        if menu is None:
            return None
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text() == text:
                return hold(action)
        return None

    def empty_section():
        section("empty")
        ok = yield ("until", lambda: child(QWidget, "assetGalleryEmpty") is not None
                    and child(QWidget, "assetGalleryEmpty").isVisible(), POLL_TIMEOUT_S)
        check(ok, "with no library folder the empty state shows")
        shot("m585-01-empty.png")

    def listing_section():
        section("listing")
        set_roots([library])
        ok = yield from wait_count(len(shown_files))
        check(ok, "the library's %d assets are listed (count %r, busy %r)" % (len(shown_files), state("Count"), state("Busy")))
        check(shown_names() == sorted(shown_files), "the names are the assets', without layer files: %r" % shown_names())
        check(state("Total") == len(shown_files) + len(variant_layers),
              "the variant layers are found but hidden by default (total %r)" % state("Total"))
        if locked_readable:
            report("NOTE the locked folder is readable to this user (root?), so its error is not checked")
        else:
            errors = list(state("Errors") or [])
            check(any(locked in e for e in errors), "the unreadable folder is reported: %r" % errors)
            status = child(QLabel, "assetGalleryStatus")
            check(status is not None and "problem" in status.text(), "the status line counts the problem: %r"
                  % (status.text() if status else None))
        shot("m585-02-listed.png")

    def filter_section():
        section("filters")
        search = child(QLineEdit, "assetGallerySearch")
        require(search is not None, "the search field exists")
        search.setText("chair")
        ok = yield from wait_count(1)
        check(ok and shown_names() == ["chair"], "searching chair lists the chair: %r" % shown_names())
        search.setText("wood")
        ok = yield from wait_count(1)
        check(ok and shown_names() == ["chair"], "searching a tag lists its asset: %r" % shown_names())
        shot("m585-03-search.png")
        search.setText("")
        yield from wait_count(len(shown_files))

        starred = child(QAction, "assetGalleryStarredAction")
        require(starred is not None, "the Starred action exists")
        starred.setChecked(True)
        ok = yield from wait_count(1)
        check(ok and shown_names() == ["chair"], "Starred lists the starred chair: %r" % shown_names())
        shot("m585-04-starred.png")
        starred.setChecked(False)
        yield from wait_count(len(shown_files))

        tags_button = child(QToolButton, "assetGalleryTags")
        metal = menu_action(tags_button, "metal")
        check(metal is not None, "the Tags menu offers the library's tags")
        if metal is not None:
            metal.setChecked(True)
            ok = yield from wait_count(1)
            check(ok and shown_names() == ["table"], "the metal tag lists the table: %r" % shown_names())
            shot("m585-05-tag.png")
            metal.setChecked(False)
            yield from wait_count(len(shown_files))

        kind_button = child(QToolButton, "assetGalleryKind")
        layers = menu_action(kind_button, "Variant Layers")
        files = menu_action(kind_button, "Files")
        require(layers is not None and files is not None, "the Kind menu has Files and Variant Layers")
        layers.setChecked(True)
        ok = yield from wait_count(len(shown_files) + len(variant_layers))
        check(ok and all(v in shown_names() for v in variant_layers), "Variant Layers adds the chair's variants: %r"
              % shown_names())
        files.setChecked(False)
        ok = yield from wait_count(2 + len(variant_layers))
        check(ok, "without Files only components and variant layers are left: %r" % shown_names())
        shot("m585-06-kind.png")
        layers.setChecked(False)
        files.setChecked(True)
        yield from wait_count(len(shown_files))

        set_roots([library, second])
        ok = yield from wait_listed(len(shown_files) + 1, "lamp")
        check(ok and "lamp" in shown_names(), "a second library adds its lamp: %r" % shown_names())
        combo = child(QComboBox, "assetGalleryRoot")
        require(combo is not None, "the folder list exists")
        index = combo.findData(os.path.realpath(second))
        check(index > 0, "the folder list holds the second library")
        if index > 0:
            combo.setCurrentIndex(index)
            ok = yield from wait_count(1)
            check(ok and shown_names() == ["lamp"], "picking the second library lists only its lamp: %r" % shown_names())
            shot("m585-07-folder.png")
            combo.setCurrentIndex(0)
            yield from wait_count(len(shown_files) + 1)
        set_roots([library])
        yield from wait_count(len(shown_files))

    def live_section():
        section("live")
        write_sidecar(library, {
            "assets/chair/chair.usd": {"star": True, "tags": ["wood"]},
            "assets/table/table.usd": {"star": True, "tags": ["metal"]},
        })
        starred = child(QAction, "assetGalleryStarredAction")
        starred.setChecked(True)
        ok = yield from wait_count(2)
        check(ok and shown_names() == ["chair", "table"], "a star written by another program shows: %r" % shown_names())
        shot("m585-08-sidecar.png")
        starred.setChecked(False)
        yield from wait_count(len(shown_files))

        write(os.path.join(library, "new_prop.usda"))
        ok = yield from wait_listed(len(shown_files) + 1, "new_prop")
        check(ok and "new_prop" in shown_names(), "a file added to the library is listed unasked: %r" % shown_names())
        shot("m585-09-added.png")

    def read_sidecar():
        with open(os.path.join(os.path.realpath(library), SIDECAR)) as f:
            return json.load(f)["assets"]

    def select_names(names):
        selection = view().selectionModel()
        selection.clearSelection()
        for name in names:
            index = row_of(name)
            require(index is not None, "%s is listed" % name)
            selection.select(index, QItemSelectionModel.Select)
        yield ("sleep", SETTLE_MS)

    def open_tag_dialog():
        child(QAction, "assetGalleryEditTagsAction").trigger()
        ok = yield ("until", lambda: bool(widgets_of("AssetGalleryTagDialog")), POLL_TIMEOUT_S)
        require(ok, "the tag dialog opens")
        dialog = hold(widgets_of("AssetGalleryTagDialog")[0])
        yield ("sleep", SETTLE_MS)
        return dialog

    def dialog_box(dialog, tag):
        return hold(dialog.findChild(QCheckBox, "assetGalleryTag_" + tag))

    def click_star_overlay(name, icon_size):
        index = row_of(name)
        view().scrollTo(index)
        rect = view().visualRect(index)
        side = max(12, min(28, icon_size // 6))
        x = rect.x() + (rect.width() - icon_size) // 2 + icon_size - side - 2 + side // 2
        y = rect.y() + 6 + 2 + side // 2
        viewport = view().viewport()
        local = QPointF(x, y)
        glob = QPointF(viewport.mapToGlobal(QPoint(x, y)))
        for kind in (QEvent.MouseButtonPress, QEvent.MouseButtonRelease):
            event = hold(QMouseEvent(kind, local, glob, Qt.LeftButton, Qt.LeftButton, Qt.NoModifier))
            QApplication.sendEvent(viewport, event)

    def edit_section():
        section("edit")
        list_action = child(QAction, "assetGalleryViewModeAction")
        list_action.setChecked(False)
        child(QSlider, "assetGallerySize").setValue(128)
        yield ("sleep", SETTLE_MS)
        star_action = child(QAction, "assetGalleryStarAction")
        require(star_action is not None, "the Star action exists")
        require(child(QAction, "assetGalleryEditTagsAction") is not None, "the Edit Tags action exists")
        message = child(QLabel, "assetGalleryMessage")
        key = os.path.join(os.path.realpath(library), SIDECAR)

        yield from select_names([])
        check(not star_action.isEnabled(), "Star is disabled without a selection")
        click_star_overlay("rock", 128)
        yield ("sleep", SETTLE_MS)
        check(read_sidecar().get("sets/rock.usdc", {}).get("star") is True,
              "clicking the star overlay stars the rock: %r" % read_sidecar().get("sets/rock.usdc"))
        shot("m585-16-star-click.png")

        yield from select_names(["set", "rock"])
        check(star_action.text() == "Star", "a mixed selection offers Star: %r" % star_action.text())
        check(star_action.shortcut().toString() == "Ctrl+B", "Star is on Ctrl+B: %r" % star_action.shortcut().toString())
        star_action.trigger()
        yield ("sleep", SETTLE_MS)
        assets = read_sidecar()
        check(assets.get("sets/set.usda", {}).get("star") is True and assets.get("sets/rock.usdc", {}).get("star") is True,
              "Star stars both selected assets: %r" % {k: assets.get(k) for k in ("sets/set.usda", "sets/rock.usdc")})
        check(assets.get("assets/chair/chair.usd", {}).get("tags") == ["wood"], "the other entries are kept: %r" % assets.get("assets/chair/chair.usd"))
        check(star_action.text() == "Unstar", "with both starred the action offers Unstar: %r" % star_action.text())
        shot("m585-17-star.png")

        dialog = yield from open_tag_dialog()
        check(dialog_box(dialog, "wood") is not None and dialog_box(dialog, "wood").checkState() == Qt.Unchecked,
              "the dialog lists the tags in use, unchecked for this selection")
        word = hold(dialog.findChild(QLineEdit, "assetGalleryTagWord"))
        word.setText("prop")
        word.returnPressed.emit()
        box = dialog_box(dialog, "prop")
        check(box is not None and box.checkState() == Qt.Checked, "a typed word becomes a checked tag")
        shot("m585-18-tag-dialog.png")
        hold(dialog.findChild(QDialogButtonBox, "assetGalleryTagButtons")).button(QDialogButtonBox.Ok).click()
        yield ("sleep", SETTLE_MS)
        assets = read_sidecar()
        check(assets.get("sets/set.usda") == {"star": True, "tags": ["prop"]}
              and assets.get("sets/rock.usdc") == {"star": True, "tags": ["prop"]},
              "the sidecar holds both edits: %r" % {k: assets.get(k) for k in ("sets/set.usda", "sets/rock.usdc")})

        yield from select_names(["chair", "set"])
        dialog = yield from open_tag_dialog()
        wood = dialog_box(dialog, "wood")
        prop = dialog_box(dialog, "prop")
        check(wood is not None and wood.checkState() == Qt.PartiallyChecked
              and prop is not None and prop.checkState() == Qt.PartiallyChecked,
              "a mixed selection shows its tags as partial")
        shot("m585-19-tag-partial.png")
        hold(dialog.findChild(QDialogButtonBox, "assetGalleryTagButtons")).button(QDialogButtonBox.Cancel).click()
        yield ("sleep", SETTLE_MS)
        check(read_sidecar().get("assets/chair/chair.usd", {}).get("tags") == ["wood"], "cancelling changes nothing")

        starred = child(QAction, "assetGalleryStarredAction")
        starred.setChecked(True)
        ok = yield from wait_count(4)
        check(ok and shown_names() == ["chair", "rock", "set", "table"], "Starred lists the four starred assets: %r" % shown_names())
        shot("m585-20-starred-edit.png")
        starred.setChecked(False)
        yield from wait_count(len(shown_files) + 1)

        prop_action = menu_action(child(QToolButton, "assetGalleryTags"), "prop")
        check(prop_action is not None, "the Tags menu offers the new tag")
        if prop_action is not None:
            prop_action.setChecked(True)
            ok = yield from wait_count(2)
            check(ok and shown_names() == ["rock", "set"], "the prop tag lists the two tagged assets: %r" % shown_names())
            shot("m585-21-tag-filter.png")
            prop_action.setChecked(False)
            yield from wait_count(len(shown_files) + 1)

        outside = json.load(open(key))
        outside["assets"]["sets/rock.usdc"]["tags"].append("outside")
        with open(key, "w") as f:
            json.dump(outside, f)
        ok = yield ("until", lambda: menu_action(child(QToolButton, "assetGalleryTags"), "outside") is not None, POLL_TIMEOUT_S)
        check(ok, "a tag added by another program joins the Tags menu without Refresh")
        shot("m585-22-outside-tag.png")

        yield from select_names(["set"])
        star_action.trigger()
        yield ("sleep", SETTLE_MS)
        check("star" not in read_sidecar().get("sets/set.usda", {}), "Unstar clears the star: %r" % read_sidecar().get("sets/set.usda"))
        check(sorted(read_sidecar().get("sets/rock.usdc", {}).get("tags", [])) == ["outside", "prop"],
              "the other program's tag survives the next edit: %r" % read_sidecar().get("sets/rock.usdc"))

        if not can_lock:
            report("NOTE running as root: a read-only folder is still writable, so the refusal is not checked")
            return
        set_roots([library, readonly])
        ok = yield from wait_count(len(shown_files) + 2)
        require(ok, "the read-only library is listed")
        yield from select_names(["ro"])
        star_action.trigger()
        yield ("sleep", SETTLE_MS)
        text = message.text() if message is not None else ""
        check(bool(text) and message.isVisible(), "a write to a read-only folder shows a message: %r" % text)
        check(not os.path.exists(os.path.join(readonly, SIDECAR)), "and writes nothing")
        check(not proxy().data(row_of("ro"), Qt.UserRole + ROLE_STAR), "and the star is not shown")
        shot("m585-23-read-only.png")
        set_roots([library])
        yield from wait_count(len(shown_files) + 1)

    def drag_section():
        section("drag")
        m = proxy()
        row = next((r for r in range(m.rowCount()) if m.data(m.index(r, 0), Qt.DisplayRole) == "chair"), -1)
        require(row >= 0, "the chair is listed")
        index = m.index(row, 0)
        path = str(m.data(index, Qt.UserRole + ROLE_ABS_PATH))
        expected = os.path.join(os.path.realpath(library), "assets", "chair", "chair.usd")
        check(path == expected, "the chair's path is absolute: %r" % path)
        mime = hold(m.mimeData([index]))
        require(mime is not None, "the chair drags")
        paths = bytes(mime.data(MIME)).decode("utf-8").splitlines()
        check(paths == [expected], "it drags as its absolute path: %r" % paths)
        urls = [u.toLocalFile() for u in mime.urls()]
        check(urls == [expected], "and as a file URL: %r" % urls)
        tip = str(m.data(index, Qt.ToolTipRole))
        check(expected in tip, "its tooltip shows the path: %r" % tip)
        view().setCurrentIndex(index)
        yield ("sleep", SETTLE_MS)
        shot("m585-10-selected.png")

    def main_window():
        for w in QApplication.topLevelWidgets():
            try:
                if isinstance(w, QMainWindow) and class_name(w) == "Gui":
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def show_graph_tab():
        for i in range(1, 9):
            pane = app.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            for t in range(pane.count()):
                if pane.getTabLabel(t) == "Node Graph":
                    pane.setCurrentIndex(t)
                    QApplication.processEvents()
                    return True
        return False

    def root_graph():
        for attempt in range(2):
            graphs = [w for w in widgets_of("NodeGraph") if not w.objectName() and w.isVisible()]
            if graphs:
                return hold(graphs[0])
            if attempt == 0:
                show_graph_tab()
        return None

    def close_stray_windows():
        win = main_window()
        for w in QApplication.topLevelWidgets():
            try:
                if w is not win and w.isVisible() and isinstance(w, QDialog) and class_name(w) != "AssetGalleryTagDialog":
                    report("NOTE closing a leftover dialog: %s" % class_name(w))
                    w.close()
            except RuntimeError:
                continue
        QApplication.processEvents()

    def references():
        return dict((n.getScriptName(), n) for n in app.getChildren() if n.getPluginID() == REFERENCE_ID)

    def node_label(node):
        param = node.getParam("userTextArea")
        return param.getValue() if param is not None else None

    def created_since(before):
        now = references()
        return [now[name] for name in sorted(now) if name not in before]

    def edit_menu_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = menu_of(hold(act))
            if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().replace("&", "").lower().startswith(prefix):
                        return hold(a)
        return None

    def drop_assets(names, fx=0.5, fy=0.5):
        """Drops the named assets' drag data on the node graph at (fx, fy) of its size and returns
        the drop's scene position. Qt 6 delivers a drop only to the widget the drag entered, so the
        drop is preceded by its enter."""
        win = main_window()
        graph = root_graph()
        require(win is not None and graph is not None,
                "the main window and its node graph are up (window %r, graph %r, NodeGraph widgets %r)"
                % (win is not None, graph is not None,
                   [(w.objectName(), w.isVisible()) for w in widgets_of("NodeGraph")]))
        indexes = [row_of(name) for name in names]
        require(all(i is not None for i in indexes), "%r are listed" % (names,))
        mime = hold(proxy().mimeData(indexes))
        local = QPoint(int(graph.width() * fx), int(graph.height() * fy))
        at = QPointF(win.mapFromGlobal(graph.mapToGlobal(local)))
        scene = graph.mapToScene(local)
        QApplication.sendEvent(win, QDragEnterEvent(at.toPoint(), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier))
        QApplication.sendEvent(win, QDropEvent(at, Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier))
        yield ("sleep", SETTLE_MS)
        return scene

    def double_click(name):
        index = row_of(name)
        require(index is not None, "%s is listed" % name)
        view().scrollTo(index)
        yield ("sleep", SETTLE_MS)
        centre = view().visualRect(index).center()
        viewport = view().viewport()
        local = QPointF(centre)
        glob = QPointF(viewport.mapToGlobal(centre))
        for kind, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton),
                              (QEvent.MouseButtonDblClick, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
            event = hold(QMouseEvent(kind, local, glob, Qt.LeftButton, buttons, Qt.NoModifier))
            QApplication.sendEvent(viewport, event)
        yield ("sleep", SETTLE_MS)

    def scene_section(node):
        try:
            from pxr import Usd
        except ImportError:
            check(False, "pxr imports in the GUI's Python")
            return
        writer = app.createNode("USDWrite")
        require(writer is not None, "create USDWrite")
        writer.setPosition(node.getPosition()[0], node.getPosition()[1] + 150)
        writer.connectInput(0, node)
        out = os.path.join(work, "m585-scene.usda")
        writer.getParam("filename").setValue(out)
        app.renderBlocking(writer, 1, 1)
        ok = os.path.isfile(out)
        check(ok, "the dropped chair's scene writes out: %r" % (writer.getPersistentMessage() or ""))
        if ok:
            stage = Usd.Stage.Open(out)
            prim_path = "/chair"
            prim = stage.GetPrimAtPath(prim_path) if stage else None
            check(prim is not None and prim.IsValid(), "the scene holds the component's %s prim" % prim_path)
            if prim is not None and prim.IsValid():
                kind = Usd.ModelAPI(prim).GetKind()
                check(kind == "component", "%s keeps its component kind: %r" % (prim_path, kind))
        writer.destroy()
        yield ("sleep", SETTLE_MS)
        close_stray_windows()
        show_graph_tab()

    def graph_section():
        section("graph")
        project = os.path.join(os.path.realpath(work), "m585.ntpz")
        require(app.saveProjectAs(project), "save the project as " + project)
        project_root = os.path.dirname(project)
        assets = os.path.join(os.path.realpath(library), "assets")
        expected_file = "[Project]/" + os.path.relpath(os.path.join(assets, "chair", "chair.usd"), project_root)

        app.clearSelection()
        before = references()
        scene = yield from drop_assets(["chair"], 0.3, 0.4)
        made = created_since(before)
        check(len(made) == 1, "dropping the chair makes one USDReference: %r" % [n.getScriptName() for n in made])
        require(made, "the chair drop made a node")
        chair = made[0]
        check(re.match(r"^USDReference\d+$", chair.getScriptName()) is not None,
              "it is named by its class: %r" % chair.getScriptName())
        check(node_label(chair) == "chair", "its label is the asset name: %r" % node_label(chair))
        file_value = chair.getParam("file").getValue()
        check(file_value == expected_file, "its File is %r: %r" % (expected_file, file_value))
        prim_path = chair.getParam("primPath").getValue()
        check(prim_path == "/chair", "its prim is /chair: %r" % prim_path)
        x, y = chair.getPosition()
        check(abs(x - scene.x()) < 50 and abs(y - scene.y()) < 50,
              "it sits at the drop (%.0f, %.0f), not elsewhere (%.0f, %.0f)" % (scene.x(), scene.y(), x, y))
        check(chair.getInput(0) is None, "a dropped node is not connected")
        shot("m585-16-drop.png")
        yield from scene_section(chair)

        app.clearSelection()
        before = references()
        yield from drop_assets(["chair", "table"], 0.3, 0.7)
        made = created_since(before)
        check(len(made) == 2, "dropping two assets makes two nodes: %r" % [n.getScriptName() for n in made])
        if len(made) == 2:
            ys = [n.getPosition()[1] for n in made]
            xs = sorted(n.getPosition()[0] for n in made)
            check(abs(ys[0] - ys[1]) < 1 and xs[1] > xs[0], "they sit side by side: %r" % [n.getPosition() for n in made])
        shot("m585-17-drop-two.png")
        undo = edit_menu_action("undo")
        require(undo is not None, "the Edit menu has Undo")
        undo.trigger()
        yield ("sleep", SETTLE_MS)
        check(sorted(references()) == sorted(before), "one undo removes both: %r" % sorted(references()))
        shot("m585-18-drop-undone.png")

        kind_button = child(QToolButton, "assetGalleryKind")
        layers = menu_action(kind_button, "Variant Layers")
        require(layers is not None, "the Kind menu has Variant Layers")
        layers.setChecked(True)
        ok = yield from wait_names(variant_layers)
        require(ok, "the variant layers are listed: %r" % shown_names())
        app.clearSelection()
        before = references()
        yield from drop_assets([variant_layers[0]], 0.6, 0.4)
        made = created_since(before)
        check(len(made) == 1, "dropping a variant layer makes one node: %r" % [n.getScriptName() for n in made])
        if made:
            expected_variant = "[Project]/" + os.path.relpath(os.path.join(assets, "chair", "variants", "chair_oak.usd"), project_root)
            value = made[0].getParam("file").getValue()
            check(value == expected_variant, "it references %r: %r" % (expected_variant, value))
            check(re.match(r"^USDReference\d+$", made[0].getScriptName()) is not None,
                  "it is named by its class: %r" % made[0].getScriptName())
            check(node_label(made[0]) == "chair_oak", "its label is the layer name: %r" % node_label(made[0]))
            oak_prim = made[0].getParam("primPath").getValue()
            check(oak_prim == "/chair_oak", "its prim is /chair_oak: %r" % oak_prim)
        shot("m585-19-drop-variant.png")
        layers.setChecked(False)
        yield from wait_names(library_files(), variant_layers)

        def chair_inputs(node):
            found = []
            for i in range(node.getMaxInputCount()):
                src = node.getInput(i)
                if src is not None and src.getScriptName() == chair.getScriptName():
                    found.append(i)
            return found

        app.selectNode(chair, True)
        yield ("sleep", SETTLE_MS)
        before = references()
        yield from double_click("table")
        made = created_since(before)
        check(len(made) == 1, "double-clicking the table makes one node: %r" % [n.getScriptName() for n in made])
        if made:
            require(len(chair_inputs(made[0])) == 1, "it is connected to the selected chair on one input: %r" % (chair_inputs(made[0]),))
            check(made[0].getParam("file").getValue().endswith("assets/table/table.usd"), "it references the table")
        shot("m585-20-double-click.png")
        app.clearSelection()

        app.selectNode(chair, True)
        yield ("sleep", SETTLE_MS)
        before = references()
        yield from select_names(["table", "rock"])
        view().selectionModel().setCurrentIndex(row_of("table"), QItemSelectionModel.NoUpdate)
        view().setFocus()
        for kind in (QEvent.KeyPress, QEvent.KeyRelease):
            QApplication.sendEvent(view(), hold(QKeyEvent(kind, Qt.Key_Return, Qt.NoModifier)))
        yield ("sleep", SETTLE_MS)
        made = created_since(before)
        check(len(made) == 2, "Enter on two selected assets makes two nodes: %r" % [n.getScriptName() for n in made])
        for node in made:
            check(len(chair_inputs(node)) == 1,
                  "%s is connected to the selected chair on one input, not to the other new node: %r"
                  % (node.getScriptName(), chair_inputs(node)))
        shot("m585-20b-enter-two.png")
        app.clearSelection()

    def cell_width(m, name):
        for r in range(m.rowCount()):
            if m.data(m.index(r, 0), Qt.DisplayRole) == name:
                return view().visualRect(m.index(r, 0)).width()
        return -1

    def row_of(name):
        m = proxy()
        for r in range(m.rowCount()):
            if m.data(m.index(r, 0), Qt.DisplayRole) == name:
                return m.index(r, 0)
        return None

    def state_role():
        for role, name in proxy().roleNames().items():
            if bytes(name).decode() == "thumbnailState":
                return role
        return None

    def thumbnail_state(name):
        index = row_of(name)
        return None if index is None else proxy().data(index, state_role())

    def thumbnail_colour(name):
        pixmap = proxy().data(row_of(name), Qt.DecorationRole)
        image = pixmap.toImage()
        c = image.pixelColor(image.width() // 2, image.height() // 2)
        return (c.red(), c.green(), c.blue())

    def thumbnails_ready():
        return thumbnail_state("chair") == THUMB_READY and thumbnail_state("table") == THUMB_READY

    def grid_section():
        section("grid")
        slider = child(QSlider, "assetGallerySize")
        require(slider is not None, "the thumbnail size slider exists")
        list_action = child(QAction, "assetGalleryViewModeAction")
        require(list_action is not None, "the List View action exists")
        list_action.setChecked(False)
        slider.setValue(128)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", thumbnails_ready, POLL_TIMEOUT_S)
        check(ok, "the components' thumbnails load (chair %r, table %r)" % (thumbnail_state("chair"), thumbnail_state("table")))
        check(thumbnail_state("rock") == THUMB_LOADING, "a plain file without a sibling thumbnail keeps its placeholder")
        check(thumbnail_colour("chair") == CHAIR_COLOUR, "the chair's decoration is its thumbnail image, not a placeholder: %r" % (thumbnail_colour("chair"),))
        check(thumbnail_colour("table") == TABLE_COLOUR, "the table's decoration is its thumbnail image: %r" % (thumbnail_colour("table"),))
        check(thumbnail_colour("rock") != CHAIR_COLOUR and thumbnail_colour("rock") != thumbnail_colour("chair"),
              "the plain file's decoration differs from a component's thumbnail")
        for n, size in enumerate((48, 128, 512)):
            slider.setValue(size)
            yield ("sleep", SETTLE_MS)
            # At 512 px the gallery shows about one cell, and only cells the view paints decode, so
            # each component is brought into view before its thumbnail is expected.
            states = {}
            for name in ("chair", "table"):
                view().scrollTo(row_of(name))
                yield ("sleep", SETTLE_MS)
                shown = view().visualRect(row_of(name)).intersects(view().viewport().rect())
                ok = yield ("until", lambda name=name: thumbnail_state(name) == THUMB_READY, POLL_TIMEOUT_S)
                states[name] = (shown, ok)
            check(all(shown and ok for shown, ok in states.values()),
                  "the thumbnails are loaded at %d px once shown (shown, ready): %r" % (size, states))
            m = proxy()
            short = cell_width(m, "chair")
            long_cell = cell_width(m, LONG_NAME)
            check(view().iconSize().width() == size and short >= size,
                  "the grid at %d px draws %d px cells (icon size %d)" % (size, short, view().iconSize().width()))
            check(long_cell == short, "a long name does not widen its cell (%d vs %d)" % (long_cell, short))
            shot("m585-%02d-grid-%d.png" % (11 + n, size))
            view().scrollToTop()
        slider.setValue(128)

        list_action.setChecked(True)
        yield ("sleep", SETTLE_MS)
        m = proxy()
        rect = view().visualRect(m.index(0, 0))
        check(view().viewMode() == QListView.ListMode and rect.height() < 64,
              "List View shows one row per asset (%d px high)" % rect.height())
        shot("m585-14-list.png")
        list_action.setChecked(False)
        yield ("sleep", SETTLE_MS)

    def drop_on_gallery_section():
        section("drop-on-gallery")
        win = main_window()
        require(win is not None, "the main window is up")
        index = row_of("chair")
        require(index is not None, "the chair is listed")
        mime = hold(proxy().mimeData([index]))
        viewport = view().viewport()
        at = QPointF(win.mapFromGlobal(viewport.mapToGlobal(viewport.rect().center())))
        before = references()
        QApplication.sendEvent(win, QDragEnterEvent(at.toPoint(), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier))
        QApplication.sendEvent(win, QDropEvent(at, Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier))
        yield ("sleep", SETTLE_MS)
        check(sorted(references()) == sorted(before), "dropping the chair on the gallery itself creates no node: %r"
              % [n for n in references() if n not in before])
        shot("m585-21-drop-on-gallery.png")

    def write_big_library():
        started = time.time()
        template = os.path.join(work, "big-thumbnail.png")
        write_png(template, (120, 160, 200))
        with open(template, "rb") as f:
            png = f.read()
        for i in range(BIG_COUNT):
            name = "c%04d" % i
            folder = os.path.join(big, name)
            os.makedirs(folder)
            with open(os.path.join(folder, name + ".usda"), "w") as f:
                f.write("#usda 1.0\n")
            with open(os.path.join(folder, "thumbnail.png"), "wb") as f:
                f.write(png)
        report("NOTE wrote %d component folders in %.1f s" % (BIG_COUNT, time.time() - started))

    def visible_rows():
        m = proxy()
        port = view().viewport().rect()
        return sum(1 for r in range(m.rowCount()) if view().visualRect(m.index(r, 0)).intersects(port))

    def scale_section():
        section("scale")
        write_big_library()

        set_roots([big])
        yield ("sleep", 20)
        was_busy = bool(state("Busy"))
        set_roots([second])
        ok = yield from wait_count(1)
        check(ok and shown_names() == ["lamp"], "changing the folders mid-scan lists only the new folder: %r" % shown_names()[:5])
        check(not state("Busy"), "the busy flag clears after the folders change mid-scan")
        check(state("Total") == 1, "nothing of the abandoned scan is left (total %r)" % state("Total"))
        if not was_busy:
            report("NOTE the first scan had already finished when the folders changed")

        set_roots([library])
        yield from wait_names(library_files(), ["lamp", "c0000"])
        requests_before = panel().property("natronAssetGalleryThumbnailRequests")
        require(requests_before is not None, "the panel exposes natronAssetGalleryThumbnailRequests")

        ticks = {"last": time.monotonic(), "worst": 0.0, "count": 0}
        batches = []

        def tick():
            now = time.monotonic()
            ticks["worst"] = max(ticks["worst"], now - ticks["last"])
            ticks["last"] = now
            ticks["count"] += 1

        timer = hold(QTimer())
        timer.setInterval(TIMER_MS)
        timer.timeout.connect(tick)
        m = proxy()

        def inserted(parent, first, last):
            batches.append(last - first + 1)

        m.rowsInserted.connect(inserted)
        ticks["last"] = time.monotonic()
        timer.start()
        set_roots([big])
        ok = yield from wait_count(BIG_COUNT)
        timer.stop()
        m.rowsInserted.disconnect(inserted)
        check(ok, "the %d components are listed (count %r, busy %r)" % (BIG_COUNT, state("Count"), state("Busy")))
        check(ticks["count"] > 0, "the %d ms timer fired during the scan (%d ticks)" % (TIMER_MS, ticks["count"]))
        check(ticks["worst"] <= MAX_STALL_S, "no stall over %.0f ms while scanning: worst gap %.0f ms"
              % (MAX_STALL_S * 1000, ticks["worst"] * 1000))
        check(len(batches) >= 3 and max(batches) < BIG_COUNT, "the rows arrive in batches: %d batches, largest %d"
              % (len(batches), max(batches) if batches else 0))

        view().scrollToTop()
        yield ("sleep", SETTLE_MS * 2)
        shot("m585-22-big-grid.png")
        first_screen = visible_rows()
        view().scrollToBottom()
        yield ("sleep", SETTLE_MS * 2)
        last_screen = visible_rows()
        previous = -1
        for _ in range(40):
            now = panel().property("natronAssetGalleryThumbnailRequests")
            if now == previous:
                break
            previous = now
            yield ("sleep", SETTLE_MS)
        requested = panel().property("natronAssetGalleryThumbnailRequests") - requests_before
        limit = 3 * max(first_screen, last_screen) + 50
        check(first_screen > 0 and last_screen > 0, "rows are in view at the top (%d) and the end (%d)" % (first_screen, last_screen))
        check(requested <= limit and requested < BIG_COUNT // 4,
              "thumbnails were requested for about the visible rows only: %d requests, %d rows in view, limit %d"
              % (requested, max(first_screen, last_screen), limit))
        shot("m585-23-big-grid-end.png")

        # Small pixel scrolls while the newly exposed rows load: Qt repaints only the exposed strip,
        # so rows that stay in view must still end up with their thumbnails.
        bar = view().verticalScrollBar()
        bar.setValue(max(0, bar.value() - 3 * view().viewport().height()))
        for _ in range(6):
            yield ("sleep", 15)
            bar.setValue(bar.value() + 3)
        port = view().viewport().rect()
        in_view = [m.index(r, 0) for r in range(m.rowCount()) if view().visualRect(m.index(r, 0)).intersects(port)]
        role = state_role()

        def not_ready():
            return [i.row() for i in in_view if m.data(i, role) != THUMB_READY]

        ok = yield ("until", lambda: not not_ready(), POLL_TIMEOUT_S)
        check(ok and in_view, "after scrolling stops every row in view shows its thumbnail (%d rows, %d not ready)"
              % (len(in_view), len(not_ready())))
        shot("m585-23b-big-grid-scrolled.png")
        view().scrollToTop()
        set_roots([library])
        yield from wait_names(library_files(), ["lamp", "c0000"])

    def small_section(split_name):
        section("small")
        app.getTabWidget(split_name).floatPane()
        ok = yield ("until", lambda: ancestor_of_class(panel(), "FloatingWidget") is not None and panel().isVisible(),
                    POLL_TIMEOUT_S)
        require(ok, "the gallery's pane floats")
        window = hold(ancestor_of_class(panel(), "FloatingWidget"))
        window.resize(SMALL_W, SMALL_H)
        yield ("sleep", SETTLE_MS)
        size = window.size()
        check(size.width() <= SMALL_W + 2 and size.height() <= SMALL_H + 2,
              "the floating window shrinks to %dx%d (%dx%d)" % (SMALL_W, SMALL_H, size.width(), size.height()))
        check(bool(state("Collapsed")), "a narrow panel folds its filters")
        filters = child(QToolButton, "assetGalleryFilters")
        check(filters is not None and filters.isVisible(), "the Filters button shows")
        menu = menu_of(filters) if filters is not None else None
        texts = [a.text() for a in menu.actions()] if menu is not None else []
        check("Starred" in texts and "List View" in texts, "the Filters menu holds the filters: %r" % texts)
        toolbar = child(QWidget, "assetGalleryToolbar")
        bounds = QRect(0, 0, toolbar.width(), toolbar.height())
        overflow = [w.objectName() for w in toolbar.findChildren(QWidget)
                    if w.isVisible() and w.parentWidget() is not None and w.parentWidget().objectName() == "assetGalleryToolbar"
                    and not bounds.contains(w.geometry())]
        check(not overflow, "every toolbar widget fits at %d px: %r" % (toolbar.width(), overflow))
        search = child(QLineEdit, "assetGallerySearch")
        check(search.isVisible() and search.width() >= 40, "the search field keeps room (%d px)" % search.width())
        check(view().isVisible() and view().height() > 40, "the assets keep room (%d px)" % view().height())
        shot("m585-15-small.png")
        window.close()
        yield ("sleep", SETTLE_MS)

    def steps():
        pane = first_pane()
        require(pane is not None, "the main window has a pane")
        split = pane.splitHorizontally()
        require(split is not None, "split the first pane")
        split_name = split.getScriptName()
        require(app.moveTab(PANEL, split), "move the Asset Gallery into its own pane")
        split = None
        ok = yield ("until", lambda: panel() is not None and panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Asset Gallery shows")

        yield from empty_section()
        yield from listing_section()
        yield from filter_section()
        yield from live_section()
        yield from edit_section()
        yield from drag_section()
        yield from graph_section()
        yield from grid_section()
        yield from drop_on_gallery_section()
        yield from scale_section()
        yield from small_section(split_name)
        set_roots([])
        os.chmod(locked, stat.S_IRWXU)
        os.chmod(readonly, stat.S_IRWXU)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
