"""The UV operators seen in the UV view.

Graph: GeoPrimitive shapes into GeoUVProject, GeoUVFlatten and GeoUVLayout, one at a time into Viewer1,
which stays in UV mode. The view is framed on the tiles and the screen is grabbed; the view exposes no
vertex data to Python, so every measure is taken on the pixels of the wireframe inside tile 1001's
on-screen rectangle, which is computed from the view's centre and scale:
  - islands are the components of the wireframe-coloured pixels, joining pixels up to ISLAND_LINK_PX
    apart. Islands that overlap or touch merge into one component, so a component count equal to the island count the seams cut also
    shows the islands do not overlap;
  - cells are the 4-connected components of the other pixels, so each is closed by the wireframe and
    the tile's edge. GeoUVFlatten packs without padding, so its islands share edges and cannot be told
    apart as wireframe components; the cells Stretch Area fills are counted instead, one per island;
  - the extent of the layout is the bounding box of those pixels in tile units;
  - nothing wireframe-coloured may show in the strips beside the tile, so the layout stays inside it.
Cases:
  - Project: a sphere projected cylindrically is one connected sheet that fills most of the tile;
  - Flatten: a cube with two subdivisions and every edge cut is 24 one-quad islands, which Stretch Area
    fills as 24 cells of about equal size, with a fit of the packing area, and a cube with a spanning
    tree of edges cut is one island; Stretch Area and Angle leave the squares near white;
  - Layout: the 24 small islands packed by GeoUVLayout with an Island Padding of 16 grow to fill the
    tile and stay 24 separate islands.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m735-uvop-*.png) and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
QUIET_MS = 1500
STARTUP_TIMEOUT_S = 60.0
VIEW = "sceneViewControl"
UV_STRETCH_BUTTON = "sceneUVStretch"
INSET_PX = 6
LABEL_W = 70
LABEL_H = 26
WIRE_MIN = 170
MAX_STRAY_PIXELS = 0
MIN_COMPONENT_PIXELS = 12
# The wireframe's edges are drawn one pixel wide and meet at quad corners only diagonally or across a
# one-pixel gap, so wire pixels up to this far apart join; padded islands sit about 8 pixels apart.
ISLAND_LINK_PX = 2
ISLAND_NEIGHBOURS = [(dx, dy) for dx in range(-ISLAND_LINK_PX, ISLAND_LINK_PX + 1)
                     for dy in range(-ISLAND_LINK_PX, ISLAND_LINK_PX + 1) if dx or dy]
MIN_CELL_PIXELS = 50
MIN_FILLED_FRACTION = 0.5
MIN_CELL_RATIO = 0.5
MAX_CELL_RATIO = 1.5
CHANGE_MARGIN = 20
CHROMA_MARGIN = 60
MAX_CHROMATIC_FRACTION = 0.15
MIN_CHANGED_PIXELS = 2000
SPHERE_SEGMENTS = 12
PROJECTION_SCALE = 2.2
MIN_SPHERE_TRIANGLES = 100
CYLINDRICAL_PROJECTION = 2
CUBE_FACES = 6
CUBE_SUBDIVISIONS = 2
CUBE_QUADS = CUBE_FACES * CUBE_SUBDIVISIONS * CUBE_SUBDIVISIONS
SMALL_SIZE = 0.3
# At the default Search Resolution of 1024 this keeps about 8 screen pixels between islands in a
# framed 512-pixel tile; the default of 1 merges neighbouring outlines on screen.
LAYOUT_PADDING = 16
MAX_SMALL_SPAN = 0.45
MIN_FILL_SPAN = 0.7
MIN_FILL_AREA = 0.4
MIN_SPHERE_SPAN = 0.6
BOUNDS_SLACK = 0.03
# Point numbers of a 1 x 1 x 1 cube in the order GeoPrimitive's cube builder meets them; the
# tree runs p5-p4-p1-p0 along the bottom and up the four verticals from p0, p1, p4, p5.
TREE_SEAMS = "p5-4-1-0 p0-3 p1-2 p4-7 p5-6"

try:
    from PySide6.QtCore import QPoint
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget
    from PySide6.QtCore import Qt

    import guitest as gt
    from guitest import check, finish, plugin_problem, report, require, run, shot, widgets_of

    _held = []

    def make(plugin, x, y):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    def chain(upstream, plugin, x, y):
        node = make(plugin, x, y)
        require(node.connectInput(0, upstream), "connect %s" % plugin)
        return node

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").setValue(3)
    param(sphere, "sphereRows").setValue(SPHERE_SEGMENTS)
    param(sphere, "sphereColumns").setValue(SPHERE_SEGMENTS)
    project = chain(sphere, "GeoUVProject", 0, 120)
    param(project, "projection").setValue(CYLINDRICAL_PROJECTION)
    # The projection cylinder is 1 high and the unit sphere 2, so it is scaled past the sphere to
    # keep v inside tile 1001.
    param(project, "scale").set(PROJECTION_SCALE, PROJECTION_SCALE, PROJECTION_SCALE)

    cube = make("GeoPrimitive", 300, 0)
    param(cube, "type").setValue(2)
    param(cube, "cubeSubdivisions").set(CUBE_SUBDIVISIONS, CUBE_SUBDIVISIONS, CUBE_SUBDIVISIONS)
    flatten = chain(cube, "GeoUVFlatten", 300, 120)
    param(flatten, "seams").setValue("*")

    small = chain(cube, "GeoUVFlatten", 600, 120)
    param(small, "seams").setValue("*")
    param(small, "size").set(SMALL_SIZE, SMALL_SIZE)
    layout = chain(small, "GeoUVLayout", 600, 240)
    param(layout, "islandPadding").setValue(LAYOUT_PADDING)

    cube1 = make("GeoPrimitive", 900, 0)
    param(cube1, "type").setValue(2)
    param(cube1, "cubeSubdivisions").set(1, 1, 1)
    tree = chain(cube1, "GeoUVFlatten", 900, 120)
    param(tree, "seams").setValue(TREE_SEAMS)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 380)

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def control():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        top = tabs[0].findChild(QWidget, "sceneTopBar")
        if top is None:
            return None
        found = [w for w in top.findChildren(QWidget) if w.objectName() == VIEW]
        return hold(found[0]) if found else None

    def pick(text):
        c = control()
        menu = c.menu() if c is not None else None
        require(menu is not None, "the view control has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the view control's menu has %s" % text)

    def stretch_button():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        found = [w for w in tabs[0].findChildren(QWidget) if w.objectName() == UV_STRETCH_BUTTON]
        return hold(found[0]) if found else None

    def pick_stretch(text):
        button = stretch_button()
        menu = button.menu() if button is not None else None
        require(menu is not None, "the Stretch button has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the Stretch menu lists %s" % text)

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def frame_tiles():
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
        v = view()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_F)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def uv_ready():
        return (prop("natronSceneUVMode") is True and prop("natronSceneViewMode") == "uv"
                and prop("natronSceneUVPending") is False)

    def tiles():
        return sorted(1001 + int(u) + 10 * v
                      for u, first, last in prop("natronSceneUVTileSpans", [])
                      for v in range(int(first), int(last) + 1))

    def triangles():
        return int(prop("natronSceneUVTriangles", 0))

    def tile_rect():
        """Tile 1001 (u and v in 0..1) in view-local logical pixels as left, top, right, bottom."""
        v = view()
        cu, cv, scale = [float(n) for n in prop("natronSceneUVView")]
        left = v.width() * 0.5 + (0. - cu) * scale
        right = v.width() * 0.5 + (1. - cu) * scale
        top = v.height() * 0.5 - (1. - cv) * scale
        bottom = v.height() * 0.5 - (0. - cv) * scale
        return left, top, right, bottom

    def grab():
        v = view()
        origin = v.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0).toImage(), origin

    def is_wire(c):
        return c.red() > WIRE_MIN and c.green() > WIRE_MIN and c.blue() > WIRE_MIN

    def wire_pixels(image, origin):
        """The wireframe-coloured pixels inside tile 1001, inset from its border and clear of its label."""
        v = view()
        left, top, right, bottom = tile_rect()
        x0, x1 = max(int(left) + INSET_PX, 0), min(int(right) - INSET_PX, v.width())
        y0, y1 = max(int(top) + INSET_PX, 0), min(int(bottom) - INSET_PX, v.height())
        pixels = set()
        for y in range(y0, y1):
            for x in range(x0, x1):
                if left <= x < left + LABEL_W and top <= y < top + LABEL_H:
                    continue
                if is_wire(image.pixelColor(origin.x() + x, origin.y() + y)):
                    pixels.add((x, y))
        return pixels

    def components(pixels):
        """Sizes of the components of a set of pixels joined across ISLAND_LINK_PX, smallest specks dropped."""
        seen = set()
        sizes = []
        for start in pixels:
            if start in seen:
                continue
            seen.add(start)
            stack = [start]
            size = 0
            while stack:
                x, y = stack.pop()
                size += 1
                for dx, dy in ISLAND_NEIGHBOURS:
                    n = (x + dx, y + dy)
                    if n in pixels and n not in seen:
                        seen.add(n)
                        stack.append(n)
            if size >= MIN_COMPONENT_PIXELS:
                sizes.append(size)
        return sorted(sizes, reverse=True)

    def filled_cells(off_image, on_image, origin):
        """Sizes of the cells of tile 1001 in the grab without Stretch whose pixels mostly change in
        the grab with it, and the sizes of all cells."""
        v = view()
        left, top, right, bottom = tile_rect()
        x0, x1 = max(int(left), 0), min(int(right), v.width())
        y0, y1 = max(int(top), 0), min(int(bottom), v.height())
        free = set()
        changed = set()
        for y in range(y0, y1):
            for x in range(x0, x1):
                if left <= x < left + LABEL_W and top <= y < top + LABEL_H:
                    continue
                a = off_image.pixelColor(origin.x() + x, origin.y() + y)
                if is_wire(a):
                    continue
                free.add((x, y))
                b = on_image.pixelColor(origin.x() + x, origin.y() + y)
                if max(abs(a.red() - b.red()), abs(a.green() - b.green()), abs(a.blue() - b.blue())) > CHANGE_MARGIN:
                    changed.add((x, y))
        seen = set()
        filled = []
        cells = []
        for start in free:
            if start in seen:
                continue
            seen.add(start)
            stack = [start]
            size = 0
            hits = 0
            while stack:
                p = stack.pop()
                size += 1
                if p in changed:
                    hits += 1
                x, y = p
                for n in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                    if n in free and n not in seen:
                        seen.add(n)
                        stack.append(n)
            if size < MIN_CELL_PIXELS:
                continue
            cells.append(size)
            if hits >= MIN_FILLED_FRACTION * size:
                filled.append(size)
        return sorted(filled, reverse=True), sorted(cells, reverse=True)

    def check_cells(what, off_image, on_image, origin, expected):
        filled, cells = filled_cells(off_image, on_image, origin)
        check(len(filled) == expected,
              "%s: Stretch Area fills %d cells, one per island (found %d of %d cells: %r)"
              % (what, expected, len(filled), len(cells), filled[:30]))
        if filled:
            median = filled[len(filled) // 2]
            check(all(MIN_CELL_RATIO * median <= n <= MAX_CELL_RATIO * median for n in filled),
                  "%s: the filled cells are about equal in size (%d..%d pixels, median %d)"
                  % (what, filled[-1], filled[0], median))

    def uv_extent(pixels):
        """The bounding box of the pixels in tile units as (u0, v0, u1, v1); None for no pixels."""
        if not pixels:
            return None
        left, top, right, bottom = tile_rect()
        xs = [p[0] for p in pixels]
        ys = [p[1] for p in pixels]
        width, height = right - left, bottom - top
        return ((min(xs) - left) / width, (bottom - max(ys)) / height,
                (max(xs) + 1 - left) / width, (bottom - min(ys)) / height)

    def stray_outside(image, origin):
        """Wireframe-coloured pixels in the strips above, below and beside tile 1001."""
        v = view()
        left, top, right, bottom = tile_rect()
        width, height = right - left, bottom - top
        strips = ((left - width * 0.85, top, left - INSET_PX, bottom),
                  (right + INSET_PX, top, right + width * 0.85, bottom),
                  (left, top - height * 0.85, right, top - INSET_PX),
                  (left, bottom + INSET_PX, right, bottom + height * 0.85))
        total = 0
        for l, t, r, b in strips:
            for y in range(max(int(t), 0), min(int(b), v.height())):
                for x in range(max(int(l), 0), min(int(r), v.width())):
                    if is_wire(image.pixelColor(origin.x() + x, origin.y() + y)):
                        total += 1
        return total

    def measure(what, expected_islands):
        """Checks the islands of the framed view, their count unless expected_islands is None;
        returns the extent as (u0, v0, u1, v1)."""
        image, origin = grab()
        left, top, right, bottom = tile_rect()
        check(right - left > 8 * INSET_PX and bottom - top > 8 * INSET_PX,
              "%s: tile 1001 is a usable size on screen (%.0f x %.0f)" % (what, right - left, bottom - top))
        pixels = wire_pixels(image, origin)
        if expected_islands is not None:
            sizes = components(pixels)
            check(len(sizes) == expected_islands,
                  "%s: the wireframe has %d separate islands, none overlapping or touching (found %d: %r)"
                  % (what, expected_islands, len(sizes), sizes[:30]))
        extent = uv_extent(pixels)
        check(extent is not None, "%s: the wireframe shows inside tile 1001" % what)
        if extent is not None:
            check(extent[0] >= -BOUNDS_SLACK and extent[1] >= -BOUNDS_SLACK
                  and extent[2] <= 1. + BOUNDS_SLACK and extent[3] <= 1. + BOUNDS_SLACK,
                  "%s: the uv bounds lie in 0..1 (u %.3f..%.3f, v %.3f..%.3f)"
                  % (what, extent[0], extent[2], extent[1], extent[3]))
        stray = stray_outside(image, origin)
        check(stray <= MAX_STRAY_PIXELS, "%s: no wireframe colour outside tile 1001 (%d pixels)" % (what, stray))
        check(tiles() == [1001], "%s: only tile 1001 is occupied (%r)" % (what, tiles()))
        return extent

    def spans(extent):
        return extent[2] - extent[0], extent[3] - extent[1]

    def show(node, label, expected_triangles=None):
        current = viewer.getInput(0)
        # connectInput refuses an occupied input, so the node shown now is let go first.
        if current is None or current.getScriptName() != node.getScriptName():
            if current is not None:
                viewer.disconnectInput(0)
            require(viewer.connectInput(0, node), "connect the Viewer to " + label)
        yield ("sleep", QUIET_MS)
        if expected_triangles is None:
            ok = yield ("until", lambda: uv_ready() and triangles() > MIN_SPHERE_TRIANGLES, POLL_TIMEOUT_S)
        else:
            ok = yield ("until", lambda: uv_ready() and triangles() == expected_triangles, POLL_TIMEOUT_S)
        check(ok, "%s: the uv layout is read (%r triangles, expected %r)" % (label, prop("natronSceneUVTriangles"), expected_triangles))
        require(ok, label + " read")
        yield settle()
        frame_tiles()
        yield settle()
        yield settle()

    def differing_pixels(before, after, origin):
        """Pixels of tile 1001 whose colour changed between two grabs, and how many of them are coloured."""
        v = view()
        left, top, right, bottom = tile_rect()
        changed = 0
        chromatic = 0
        for y in range(max(int(top), 0), min(int(bottom), v.height()), 2):
            for x in range(max(int(left), 0), min(int(right), v.width()), 2):
                a = before.pixelColor(origin.x() + x, origin.y() + y)
                b = after.pixelColor(origin.x() + x, origin.y() + y)
                if max(abs(a.red() - b.red()), abs(a.green() - b.green()), abs(a.blue() - b.blue())) > CHANGE_MARGIN:
                    changed += 1
                    if max(b.red(), b.green(), b.blue()) - min(b.red(), b.green(), b.blue()) > CHROMA_MARGIN:
                        chromatic += 1
        return changed, chromatic

    def viewer_ready():
        return gt.viewer_up() or view() is not None

    def steps():
        require(viewer.connectInput(0, project), "connect the Viewer to the GeoUVProject")
        ok = yield ("until", viewer_ready, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the geometry (%r)" % (prop("natronSceneError"),))
        yield settle()
        pick("UV View")
        yield from show(project, "project", None)
        check(1001 in tiles(), "project: tile 1001 is occupied (%r)" % (tiles(),))
        extent = measure("project", 1)
        if extent is not None:
            w, h = spans(extent)
            check(max(w, h) >= MIN_SPHERE_SPAN,
                  "project: the cylindrical projection fills the tile (span %.2f x %.2f)" % (w, h))
        shot("m735-uvop-project.png")

        yield from show(flatten, "flatten", 2 * CUBE_QUADS)
        extent = measure("flatten", None)
        report("NOTE flatten: %d wireframe segments" % int(prop("natronSceneUVSegments", 0)))
        if extent is not None:
            w, h = spans(extent)
            check(max(w, h) >= MIN_FILL_SPAN,
                  "flatten: the islands are packed to fill the packing area (span %.2f x %.2f)" % (w, h))
        shot("m735-uvop-flatten.png")

        image_off, origin = grab()
        for mode, name in (("Area", "area"), ("Angle", "angle")):
            pick_stretch(mode)
            yield settle()
            check(prop("natronSceneUVStretchMode") == name, "flatten: Stretch %s sets the mode (%r)" % (mode, prop("natronSceneUVStretchMode")))
            image_on, origin = grab()
            changed, chromatic = differing_pixels(image_off, image_on, origin)
            if mode == "Area":
                check_cells("flatten", image_off, image_on, origin, CUBE_QUADS)
            check(changed >= MIN_CHANGED_PIXELS, "flatten: Stretch %s fills the faces (%d pixels changed)" % (mode, changed))
            fraction = chromatic / float(max(changed, 1))
            check(fraction <= MAX_CHROMATIC_FRACTION,
                  "flatten: Stretch %s leaves the undistorted squares near white (%.1f%% of %d changed pixels coloured)"
                  % (mode, 100. * fraction, changed))
            if mode == "Area":
                shot("m735-uvop-flatten-stretch.png")
        pick_stretch("Off")
        yield settle()

        yield from show(tree, "tree", 2 * CUBE_FACES)
        measure("tree", 1)
        shot("m735-uvop-flatten-net.png")

        yield from show(small, "small flatten", 2 * CUBE_QUADS)
        extent = measure("small flatten", None)
        if extent is not None:
            w, h = spans(extent)
            check(max(w, h) <= MAX_SMALL_SPAN,
                  "small flatten: Size %.1f packs the islands into a small area (span %.2f x %.2f)" % (SMALL_SIZE, w, h))
        image_off, origin = grab()
        pick_stretch("Area")
        yield settle()
        check(prop("natronSceneUVStretchMode") == "area", "small flatten: Stretch Area sets the mode (%r)" % (prop("natronSceneUVStretchMode"),))
        image_on, origin = grab()
        check_cells("small flatten", image_off, image_on, origin, CUBE_QUADS)
        pick_stretch("Off")
        yield settle()

        yield from show(layout, "layout", 2 * CUBE_QUADS)
        extent = measure("layout", CUBE_QUADS)
        if extent is not None:
            w, h = spans(extent)
            check(max(w, h) >= MIN_FILL_SPAN and w * h >= MIN_FILL_AREA,
                  "layout: the packed islands fill most of the tile (span %.2f x %.2f)" % (w, h))
        shot("m735-uvop-layout.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
