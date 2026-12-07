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
  - an asset drags out as its absolute path, and its tooltip shows that path;
  - the grid at 48, 128 and 512 px and the list view; long names do not widen the cells;
  - at 320x240 the panel folds its filters into one menu and every toolbar widget fits.

One screenshot per check goes to $NATRON_GUI_TEST_OUT (default build/gui-test-out/) for sign-off.
Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import json
import os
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
SIDECAR = "natron-gallery.json"
LONG_NAME = "a_very_long_asset_name_that_cannot_fit_under_any_thumbnail_in_the_grid"
SMALL_W = 320
SMALL_H = 240
THUMB_LOADING = 0
THUMB_READY = 1
CHAIR_COLOUR = (160, 110, 60)
TABLE_COLOUR = (90, 90, 110)


try:
    from PySide6.QtCore import QRect, Qt
    from PySide6.QtGui import QAction, QColor, QImage
    from PySide6.QtWidgets import QComboBox, QLabel, QLineEdit, QListView, QSlider, QToolButton, QWidget

    import NatronEngine

    from guitest import OUT, check, finish, menu_of, report, require, run, section, shot, widgets_of

    work = os.path.join(OUT, "work", "m585-%d" % int(time.time() * 1000))
    library = os.path.join(work, "library")
    second = os.path.join(work, "second")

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

    try:
        os.listdir(locked)
        locked_readable = True
    except OSError:
        locked_readable = False

    shown_files = ["chair", "table", "set", "rock", "crate", LONG_NAME]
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
        ok = yield from wait_count(len(shown_files) + 1)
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
        ok = yield from wait_count(len(shown_files) + 1)
        check(ok and "new_prop" in shown_names(), "a file added to the library is listed unasked: %r" % shown_names())
        shot("m585-09-added.png")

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
        shot("m585-10-selected.png")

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
            ok = yield ("until", thumbnails_ready, POLL_TIMEOUT_S)
            check(ok, "the thumbnails are loaded at %d px" % size)
            m = proxy()
            short = cell_width(m, "chair")
            long_cell = cell_width(m, LONG_NAME)
            check(view().iconSize().width() == size and short >= size,
                  "the grid at %d px draws %d px cells (icon size %d)" % (size, short, view().iconSize().width()))
            check(long_cell == short, "a long name does not widen its cell (%d vs %d)" % (long_cell, short))
            shot("m585-%02d-grid-%d.png" % (11 + n, size))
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
        yield from drag_section()
        yield from grid_section()
        yield from small_section(split_name)
        set_roots([])
        os.chmod(locked, stat.S_IRWXU)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
