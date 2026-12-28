"""UV view in the scene viewport.

Graph: GeoPrimitive (a card with a 4x4 grid of faces) into GeoUVProject (uv) into a second
GeoUVProject (uv2) into Viewer1. Then it:
  - views the geometry in 3D, picks UV View from the view control and checks the view mode, that the
    uv layout is read (tile 1001 occupied, segments and triangles present, no pending read);
  - grabs the screen and checks the wireframe colour inside tile 1001's on-screen rectangle and not in
    the strips beside it, with the rectangle computed from the view's centre and scale;
  - changes an upstream knob and waits, and checks the 3D render counter did not advance in UV mode;
  - switches the UV Attribute to the other attribute, toggles Show Points from the toolbar menu and
    checks the toolbar button is enabled only in UV mode;
  - shows a Constant red, connected to a second viewer input, as the UV texture from the toolbar menu,
    and checks the texture is fetched (source name and width) and is red-dominant inside tile 1001 on
    screen, not red at opacity 0, and not red with the texture set to none;
  - sets the second GeoUVProject to a polar projection, which stretches the layout, and checks the toolbar Stretch menu
    (Off, Area, Angle) colours the faces in UV mode and Off clears them;
  - presses F and checks the view was reframed on the tiles;
  - leaves UV mode and checks 3D renders again;
  - in 3D (shaded), with the polar projection again, checks the Stretch button is enabled, that Stretch
    Area colours the mesh at the view's centre (and the shown display overrides list it) and Off
    restores the centre's colour within a tolerance and drops the overrides;
  - in 3D (shaded), with the orthographic projection, checks the Checker button is enabled (in UV
    mode too), that Checker on shows display overrides and puts checker edges across the
    view's centre row, with at least half the rows across the middle of the view alternating several
    times between two clearly separated brightness levels where none did before, that opacity 0 leaves
    the card a smoothly shaded grey with no pattern about its trend, and that Off drops
    the overrides, restores the centre's colour and leaves no row alternating;
  - back in UV mode, Checker on draws one image per UDIM tile in use, read in 3D through a <UDIM>
    path in the cache, starts at the default opacity, has its opacity box in a menu the button opens on
    right-click, blends toward the background in proportion as the opacity is lowered, and follows the
    uvs when they move to other tiles;
  - point, vertex and primitive numbers and point uvs label the UV view at the card's uvs, one
    primitive number per face and vertex numbers nudged off the corners, and turning each off clears it;
  - views a USD mesh with an indexed faceVarying st primvar (a 2x2 grid fixture inset from the tile
    border) and checks the uv mesh, the tiles and the wireframe colour inside tile 1001;
  - views a GeoScatter point cloud without uv, waits for the uv read to finish with no uv mesh (UV mode
    draws no 3D frame), and checks the tiles are empty and the view still lives.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m735-*.png) and results.txt go to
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
UV_BUTTON = "sceneUVAttribute"
UV_MENU = "sceneUVAttributeMenu"
UV_TEXTURE_BUTTON = "sceneUVTexture"
UV_TEXTURE_OPACITY = "sceneUVTextureOpacity"
UV_STRETCH_BUTTON = "sceneUVStretch"
UV_CHECKER_BUTTON = "sceneUVChecker"
UV_CHECKER_OPACITY = "sceneUVCheckerOpacity"
DEFAULT_CHECKER_OPACITY = 0.7
LOW_CHECKER_OPACITY = 0.4
# Inside one checker cell, clear of its label, the arrows, the centre lines, the card's wireframe and
# its face diagonals.
CHECKER_PROBE_U = 0.66
CHECKER_PROBE_V = 0.13
MIN_CHECKER_CONTRAST = 20
CHECKER_EDGE_STEP = 20
CHECKER_TIMEOUT_S = 90.0
MIN_CHECKER_EDGES = 4
# A row's most common level is the viewer background. The card's shading and both levels of the
# soft checker lie further than this from it, so the longest run of a row away from the background is
# the card (plus at most a floor grid line touching it).
CARD_BACKGROUND_MARGIN = 10
CHECKER_LEVEL_GAP = 20
# The card's near edge lies about a tenth of the view's width from the centre on the centre row.
CARD_PROBE_HALF_WIDTH = 0.08
# Wider than a grid or axis line crossing the card, narrower than a checker square.
THIN_LINE_FILTER_PX = 11
# A flat-grey card still shades smoothly across its width, so the spread is measured about the
# row's straight-line trend.
GREY_MAX_SPREAD = 6
# Runs shorter than this are grid or axis lines crossing the card, not checker squares.
MIN_CHECKER_RUN_PX = 4
MIN_CHECKER_ALTERNATIONS = 4
CHECKER_ROWS = 21
POLAR_PROJECTION = 1
# The card lies in the plane through the polar projection's centre, where every point has one of
# two longitudes and the faces fold flat. Moving the projection behind the card gives a layout
# whose faces have area, stretched most at the middle and least at the corners.
POLAR_OFFSET_Z = -0.25
CHROMA_MARGIN = 60
MIN_CHROMATIC_PIXELS = 200
TEXTURE_INPUT = 2
PROBE_U = 0.4
PROBE_V = 0.3
PROBE_RADIUS = 4
RED_MARGIN = 60
RESTORE_TOLERANCE = 16
GRID_FACES = 4
MIN_WIRE_PIXELS = 40
MAX_STRAY_PIXELS = 0
INSET_PX = 6
LABEL_W = 70
LABEL_H = 26
BRIGHT = 170
VIEW_TOLERANCE = 1e-6

try:
    from PySide6.QtCore import Q_ARG, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QWheelEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import FIXTURES, check, finish, plugin_problem, report, require, run, shot, widgets_of

    # The grid's st stays clear of the tile border, which the wireframe probe skips.
    grid_path = os.path.join(FIXTURES, "m735-uv-grid.usda")
    require(os.path.isfile(grid_path), "fixture exists: " + grid_path)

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

    card = make("GeoPrimitive", 0, 0)
    param(card, "type").setValue(0)
    param(card, "cardRows").setValue(GRID_FACES)
    param(card, "cardColumns").setValue(GRID_FACES)
    project = make("GeoUVProject", 0, 120)
    require(project.connectInput(0, card), "connect the first GeoUVProject to the card")
    param(project, "UVAttribute").setValue("uv")
    project2 = make("GeoUVProject", 0, 240)
    require(project2.connectInput(0, project), "connect the second GeoUVProject to the first")
    param(project2, "UVAttribute").setValue("uv2")
    scatter = make("GeoScatter", 300, 120)
    require(scatter.connectInput(0, card), "connect the GeoScatter to the card")
    param(scatter, "transferUV").setValue(False)
    red = make("Constant", 300, 240)
    param(red, "color").set(1., 0., 0., 1.)
    usd = make("USDRead", 600, 0)
    param(usd, "filename").setValue(grid_path)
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

    def uv_button():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        found = [w for w in tabs[0].findChildren(QWidget) if w.objectName() == UV_BUTTON]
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

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def key(k):
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
        v = view()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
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

    def uv_view():
        value = prop("natronSceneUVView")
        return [float(n) for n in value] if value else None

    def same_view(a, b):
        return (a is not None and b is not None and len(a) == len(b)
                and all(abs(x - y) <= VIEW_TOLERANCE * max(1., abs(x)) for x, y in zip(a, b)))

    def zoom(v, delta):
        centre = QPointF(v.width() * 0.5, v.height() * 0.5)
        event = QWheelEvent(centre, v.mapToGlobal(centre), QPoint(0, 0), QPoint(0, delta), Qt.NoButton,
                            Qt.NoModifier, Qt.NoScrollPhase, False)
        QApplication.sendEvent(v, event)
        QApplication.processEvents()

    def render_count():
        return int(prop("natronSceneRenderCount", 0))

    def bright_pixels(image, origin, left, top, right, bottom, skip=None):
        """Counts bright pixels of the screen grab in a rectangle of view-local coordinates, clipped to the view."""
        v = view()
        left, top = max(int(left), 0), max(int(top), 0)
        right, bottom = min(int(right), v.width()), min(int(bottom), v.height())
        count = 0
        for y in range(top, bottom):
            for x in range(left, right):
                if skip is not None and skip[0] <= x < skip[2] and skip[1] <= y < skip[3]:
                    continue
                c = image.pixelColor(origin.x() + x, origin.y() + y)
                if c.red() > BRIGHT and c.green() > BRIGHT and c.blue() > BRIGHT:
                    count += 1
        return count

    def tile_rect():
        """Tile 1001 (u and v in 0..1) in view-local logical pixels as left, top, right, bottom."""
        v = view()
        cu, cv, scale = uv_view()
        left = v.width() * 0.5 + (0. - cu) * scale
        right = v.width() * 0.5 + (1. - cu) * scale
        top = v.height() * 0.5 - (1. - cv) * scale
        bottom = v.height() * 0.5 - (0. - cv) * scale
        return left, top, right, bottom

    def probe_wireframe(what):
        v = view()
        origin = v.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        left, top, right, bottom = tile_rect()
        check(right - left > 4 * INSET_PX and bottom - top > 4 * INSET_PX,
              "%s: tile 1001 is a usable size on screen (%.0f x %.0f)" % (what, right - left, bottom - top))
        inside = bright_pixels(image, origin, left + INSET_PX, top + INSET_PX, right - INSET_PX, bottom - INSET_PX,
                               skip=(left, top, left + LABEL_W, top + LABEL_H))
        check(inside >= MIN_WIRE_PIXELS, "%s: the wireframe colour shows inside tile 1001 (%d pixels)" % (what, inside))
        width = right - left
        strips = ((left - width * 0.85, top + INSET_PX, left - INSET_PX, bottom - INSET_PX),
                  (right + INSET_PX, top + INSET_PX, right + width * 0.85, bottom - INSET_PX))
        for i, (l, t, r, b) in enumerate(strips):
            area = max(0, min(int(r), v.width()) - max(int(l), 0)) * max(0, min(int(b), v.height()) - max(int(t), 0))
            if area < 400:
                report("NOTE %s: strip %d beside tile 1001 is off screen" % (what, i))
                continue
            stray = bright_pixels(image, origin, l, t, r, b)
            check(stray <= MAX_STRAY_PIXELS, "%s: no wireframe colour beside tile 1001, strip %d (%d pixels)" % (what, i, stray))

    def tile_mean_colour(u, v):
        """The mean screen colour of a small square at (u, v) of tile 1001, off the face diagonals."""
        view_widget = view()
        origin = view_widget.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        left, top, right, bottom = tile_rect()
        x = int(left + (right - left) * u)
        y = int(bottom - (bottom - top) * v)
        sums = [0, 0, 0]
        count = 0
        for yy in range(y - PROBE_RADIUS, y + PROBE_RADIUS + 1):
            for xx in range(x - PROBE_RADIUS, x + PROBE_RADIUS + 1):
                if 0 <= xx < view_widget.width() and 0 <= yy < view_widget.height():
                    c = image.pixelColor(origin.x() + xx, origin.y() + yy)
                    sums[0] += c.red()
                    sums[1] += c.green()
                    sums[2] += c.blue()
                    count += 1
        return [n / max(count, 1) for n in sums]

    def centre_colour():
        """The mean screen colour of a small square at the view's centre."""
        view_widget = view()
        origin = view_widget.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        x = view_widget.width() // 2
        y = view_widget.height() // 2
        sums = [0, 0, 0]
        count = 0
        for yy in range(y - PROBE_RADIUS, y + PROBE_RADIUS + 1):
            for xx in range(x - PROBE_RADIUS, x + PROBE_RADIUS + 1):
                c = image.pixelColor(origin.x() + xx, origin.y() + yy)
                sums[0] += c.red()
                sums[1] += c.green()
                sums[2] += c.blue()
                count += 1
        return [n / max(count, 1) for n in sums]

    def chroma(colour):
        return max(colour) - min(colour)

    def colour_distance(a, b):
        return max(abs(x - y) for x, y in zip(a, b))

    def override_prims():
        return int(prop("natronGeoSurfaceColourPrims", 0))

    def is_red(colour):
        return colour[0] > colour[1] + RED_MARGIN and colour[0] > colour[2] + RED_MARGIN

    def texture_button():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        found = [w for w in tabs[0].findChildren(QWidget) if w.objectName() == UV_TEXTURE_BUTTON]
        return hold(found[0]) if found else None

    def texture_menu_texts():
        button = texture_button()
        menu = button.menu() if button is not None else None
        if menu is None:
            return None
        hold(menu)
        menu.aboutToShow.emit()
        return [a.text().replace("&", "") for a in menu.actions() if a.text()]

    def pick_uv_texture(text):
        button = texture_button()
        menu = button.menu() if button is not None else None
        require(menu is not None, "the UV Texture button has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the UV Texture menu lists %s" % text)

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

    def stretch_menu_texts():
        button = stretch_button()
        menu = button.menu() if button is not None else None
        if menu is None:
            return None
        hold(menu)
        menu.aboutToShow.emit()
        return [a.text().replace("&", "") for a in menu.actions() if a.text()]

    def checker_button():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        found = [w for w in tabs[0].findChildren(QWidget) if w.objectName() == UV_CHECKER_BUTTON]
        return hold(found[0]) if found else None

    def centre_row_luma():
        """The luma of every pixel of the view's centre row, grabbed from the screen."""
        v = view()
        origin = v.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        y = v.height() // 2
        row = []
        for x in range(v.width()):
            c = image.pixelColor(origin.x() + x, origin.y() + y)
            row.append(0.2126 * c.red() + 0.7152 * c.green() + 0.0722 * c.blue())
        return row

    def luma_edges(row):
        """The x of each step in brightness along a row, one per run of steps two pixels wide."""
        edges = []
        for x in range(len(row) - 2):
            if abs(row[x + 2] - row[x]) > CHECKER_EDGE_STEP:
                if not edges or x - edges[-1] > 2:
                    edges.append(x + 1)
        return edges

    def checker_alternations(row):
        """How often the card's span of a row alternates between a dark and a light level, and the
        gap between the two levels' means; (0, 0) when the span has a single level."""
        best, start, last = (0, 0), None, None
        levels_seen = {}
        for value in row:
            levels_seen[int(round(value))] = levels_seen.get(int(round(value)), 0) + 1
        background = max(levels_seen, key=levels_seen.get) if levels_seen else 0
        # Antialiased edges between dark and light squares can pass through the background's level,
        # so gaps narrower than a checker run stay inside the span.
        for x, value in enumerate(row + [background] * MIN_CHECKER_RUN_PX):
            on_card = abs(value - background) > CARD_BACKGROUND_MARGIN
            if on_card:
                if start is None:
                    start = x
                last = x
            elif start is not None and x - last >= MIN_CHECKER_RUN_PX:
                if last + 1 - start > best[1] - best[0]:
                    best = (start, last + 1)
                start = None
        span = row[best[0]:best[1]]
        if len(span) < 2 * MIN_CHECKER_RUN_PX:
            return 0, 0.0
        threshold = (min(span) + max(span)) / 2.0
        for _ in range(16):
            dark = [v for v in span if v <= threshold]
            light = [v for v in span if v > threshold]
            if not dark or not light:
                return 0, 0.0
            threshold = (sum(dark) / len(dark) + sum(light) / len(light)) / 2.0
        gap = sum(light) / len(light) - sum(dark) / len(dark)
        runs = []
        for value in span:
            level = value > threshold
            if runs and runs[-1][0] == level:
                runs[-1][1] += 1
            else:
                runs.append([level, 1])
        levels = []
        for level, length in runs:
            if length >= MIN_CHECKER_RUN_PX and (not levels or levels[-1] != level):
                levels.append(level)
        return max(len(levels) - 1, 0), gap

    def checker_rows():
        """The alternation count and level gap of rows spread over the middle half of the view."""
        v = view()
        origin = v.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        rows = []
        for i in range(CHECKER_ROWS):
            y = int(v.height() * (0.25 + 0.5 * i / (CHECKER_ROWS - 1)))
            row = []
            for x in range(v.width()):
                c = image.pixelColor(origin.x() + x, origin.y() + y)
                row.append(0.2126 * c.red() + 0.7152 * c.green() + 0.0722 * c.blue())
            rows.append(checker_alternations(row))
        return rows

    def centre_row_spread():
        """The spread of luma, 5th to 95th percentile, about its straight-line fit over the middle of the
        centre row, which lies on the card, with thin lines crossing the card filtered out."""
        row = centre_row_luma()
        probe = row[int(len(row) * (0.5 - CARD_PROBE_HALF_WIDTH)):int(len(row) * (0.5 + CARD_PROBE_HALF_WIDTH))]
        half = THIN_LINE_FILTER_PX // 2
        smooth = [sorted(probe[x - half:x + half + 1])[half] for x in range(half, len(probe) - half)]
        n = len(smooth)
        mean_x = (n - 1) / 2.0
        mean_y = sum(smooth) / n
        slope = (sum((x - mean_x) * (y - mean_y) for x, y in enumerate(smooth))
                 / sum((x - mean_x) ** 2 for x in range(n)))
        residual = sorted(y - mean_y - slope * (x - mean_x) for x, y in enumerate(smooth))
        return residual[int(n * 0.95) - 1] - residual[int(n * 0.05)]

    def set_checker_opacity(opacity):
        boxes = [w for w in widgets_of("QDoubleSpinBox") if w.objectName() == UV_CHECKER_OPACITY]
        if boxes:
            hold(boxes[0]).setValue(opacity)
        QApplication.processEvents()
        return bool(boxes)

    def striped_rows(rows):
        return sum(1 for alternations, gap in rows
                   if alternations >= MIN_CHECKER_ALTERNATIONS and gap > CHECKER_LEVEL_GAP)

    def checker_shown():
        return 2 * striped_rows(checker_rows()) >= CHECKER_ROWS

    def chromatic_pixels():
        """Pixels of the whole view, grabbed from the screen, whose channels differ by a clear margin."""
        v = view()
        origin = v.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        count = 0
        for y in range(0, v.height(), 2):
            for x in range(0, v.width(), 2):
                c = image.pixelColor(origin.x() + x, origin.y() + y)
                if max(c.red(), c.green(), c.blue()) - min(c.red(), c.green(), c.blue()) > CHROMA_MARGIN:
                    count += 1
        return count

    def texture_width():
        return int(prop("natronSceneUVTextureWidth", 0))

    def attribute_menu_texts():
        button = uv_button()
        menu = button.menu() if button is not None else None
        if menu is None:
            return None
        hold(menu)
        menu.aboutToShow.emit()
        return [a.text().replace("&", "") for a in menu.actions() if a.text()]

    def pick_uv_attribute(name):
        button = uv_button()
        menu = button.menu() if button is not None else None
        require(menu is not None, "the UV Attribute button has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == name:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the UV Attribute menu lists %s" % name)

    def viewer_ready():
        return gt.viewer_up() or view() is not None

    def steps():
        require(viewer.connectInput(0, project2), "connect the Viewer to the second GeoUVProject")
        ok = yield ("until", viewer_ready, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the geometry (%r)" % (v.property("natronSceneError") if v else None,))
        yield settle()
        check(prop("natronSceneUVMode") is not True, "the view starts in 3D (%r)" % (prop("natronSceneViewMode"),))
        button = uv_button()
        check(button is not None and not button.isEnabled(), "the UV Attribute button is disabled in 3D")
        renders_3d = render_count()
        check(renders_3d > 0, "the 3D view rendered frames before UV mode (%d)" % renders_3d)

        pick("UV View")
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        check(ok, "UV View shows the uv mode, not pending (%r, %r, %r)"
              % (prop("natronSceneViewMode"), prop("natronSceneUVMode"), prop("natronSceneUVPending")))
        require(ok, "the uv read finished")
        yield settle()
        check(1001 in tiles(), "tile 1001 is occupied (%r)" % (tiles(),))
        check(int(prop("natronSceneUVSegments", 0)) > 0, "the wireframe has segments (%r)" % (prop("natronSceneUVSegments"),))
        check(int(prop("natronSceneUVTriangles", 0)) >= 2 * GRID_FACES * GRID_FACES,
              "the card's faces are triangles in the uv layout (%r)" % (prop("natronSceneUVTriangles"),))
        check(len(prop("natronSceneUVMeshes", [])) >= 1,
              "a uv mesh is read (%r)" % (prop("natronSceneUVMeshes"),))
        attributes = [str(a) for a in prop("natronSceneUVAttributes", [])]
        check(len(attributes) >= 2, "the uv attributes list both attributes (%r)" % (attributes,))
        button = uv_button()
        check(button is not None and button.isEnabled(), "the UV Attribute button is enabled in UV mode")

        key(Qt.Key_F)
        yield settle()
        framed = uv_view()
        check(framed is not None and framed[2] > 0., "the view reports a centre and scale (%r)" % (framed,))
        yield settle()
        probe_wireframe("framed")
        shot("m735-uv-framed.png")

        base_renders = render_count()
        param(card, "cardSize").set(2., 2.)
        yield ("sleep", QUIET_MS)
        ok = yield ("until", lambda: prop("natronSceneUVPending") is False, POLL_TIMEOUT_S)
        check(ok, "the uv read finishes after an upstream change")
        yield ("sleep", QUIET_MS)
        check(render_count() == base_renders,
              "the 3D render counter does not advance in UV mode (%d, %d)" % (base_renders, render_count()))
        check(uv_ready(), "the view stays in UV mode after an upstream change (%r)" % (prop("natronSceneViewMode"),))
        param(card, "cardSize").set(1., 1.)
        ok = yield ("until", lambda: prop("natronSceneUVPending") is False, POLL_TIMEOUT_S)
        yield ("sleep", QUIET_MS)

        first = str(prop("natronSceneUVAttribute", ""))
        require("uv2" in attributes, "uv2 is listed (current %r, listed %r)" % (first, attributes))
        others = ["uv2"]
        texts = attribute_menu_texts()
        check(texts is not None and others[0] in texts and "Show Points" in texts,
              "the UV Attribute menu lists the attributes and Show Points (%r)" % (texts,))
        pick_uv_attribute(others[0])
        ok = yield ("until", lambda: prop("natronSceneUVAttribute") == others[0] and prop("natronSceneUVPending") is False,
                    POLL_TIMEOUT_S)
        check(ok, "the UV Attribute switches to %s (%r)" % (others[0], prop("natronSceneUVAttribute")))
        check(1001 in tiles(), "tile 1001 is occupied for %s (%r)" % (others[0], tiles()))
        check(int(prop("natronSceneUVSegments", 0)) > 0, "the wireframe has segments for %s" % others[0])
        pick_uv_attribute("Show Points")
        yield settle()
        check(prop("natronSceneUVPoints") is True, "Show Points turns the points on (%r)" % (prop("natronSceneUVPoints"),))
        pick_uv_attribute("Show Points")
        yield settle()
        check(prop("natronSceneUVPoints") is False, "Show Points turns the points off (%r)" % (prop("natronSceneUVPoints"),))

        stretch = stretch_button()
        check(stretch is not None and stretch.isEnabled(), "the Stretch button is enabled in UV mode")
        check(stretch_menu_texts() == ["Off", "Area", "Angle"], "the Stretch menu lists Off, Area, Angle (%r)" % (stretch_menu_texts(),))
        check(prop("natronSceneUVStretchMode") == "off", "Stretch starts off (%r)" % (prop("natronSceneUVStretchMode"),))
        checker = checker_button()
        check(checker is not None and checker.isCheckable() and checker.isEnabled(), "the Checker button is enabled in UV mode")
        param(project2, "projection").setValue(POLAR_PROJECTION)
        param(project2, "translate").set(0., 0., POLAR_OFFSET_Z)
        ok = yield ("until", lambda: prop("natronSceneUVPending") is False, POLL_TIMEOUT_S)
        yield ("sleep", QUIET_MS)
        key(Qt.Key_F)
        yield settle()
        base_chroma = chromatic_pixels()
        check(base_chroma < MIN_CHROMATIC_PIXELS, "with Stretch off the faces are not coloured (%d pixels)" % base_chroma)
        pick_stretch("Area")
        yield settle()
        check(prop("natronSceneUVStretchMode") == "area", "Stretch Area sets the mode (%r)" % (prop("natronSceneUVStretchMode"),))
        area_chroma = chromatic_pixels()
        check(area_chroma >= MIN_CHROMATIC_PIXELS and area_chroma > base_chroma + MIN_CHROMATIC_PIXELS,
              "Stretch Area colours the stretched layout (%d vs %d pixels)" % (area_chroma, base_chroma))
        shot("m735-uv-stretch-area.png")
        pick_stretch("Angle")
        yield settle()
        check(prop("natronSceneUVStretchMode") == "angle", "Stretch Angle sets the mode (%r)" % (prop("natronSceneUVStretchMode"),))
        angle_chroma = chromatic_pixels()
        check(angle_chroma > base_chroma + MIN_CHROMATIC_PIXELS, "Stretch Angle colours the stretched layout (%d vs %d pixels)" % (angle_chroma, base_chroma))
        shot("m735-uv-stretch-angle.png")
        pick_stretch("Off")
        yield settle()
        check(prop("natronSceneUVStretchMode") == "off", "Stretch Off sets the mode (%r)" % (prop("natronSceneUVStretchMode"),))
        check(chromatic_pixels() < MIN_CHROMATIC_PIXELS, "Stretch Off clears the colours again")
        param(project2, "projection").setValue(0)
        param(project2, "translate").set(0., 0., 0.)
        ok = yield ("until", lambda: prop("natronSceneUVPending") is False, POLL_TIMEOUT_S)
        yield ("sleep", QUIET_MS)

        button = texture_button()
        check(button is not None and button.isEnabled(), "the UV Texture button is enabled in UV mode")
        texts = texture_menu_texts()
        check(texts is not None and "None" in texts and str(TEXTURE_INPUT) in texts,
              "the UV Texture menu lists None and the viewer inputs (%r)" % (texts,))
        opacity_boxes = [w for w in widgets_of("QDoubleSpinBox") if w.objectName() == UV_TEXTURE_OPACITY]
        check(len(opacity_boxes) == 1, "the UV Texture menu has an opacity box (%d)" % len(opacity_boxes))
        check(texture_width() == 0 and str(prop("natronSceneUVTextureSource", "")) == "",
              "no UV texture is fetched before one is chosen (%r)" % (prop("natronSceneUVTextureSource"),))
        require(viewer.connectInput(TEXTURE_INPUT - 1, red), "connect the Constant to viewer input %d" % TEXTURE_INPUT)
        # Connecting an input makes it the viewer's A side; the UV view needs the scene on A.
        py_viewer = hold(app.getViewer(viewer.getScriptName()))
        require(py_viewer is not None, "the Viewer has a Python viewer")
        py_viewer.setAInput(0)
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        check(ok, "the uv layout shows again with the scene on A (%r, %r)" % (py_viewer.getAInput(), prop("natronSceneViewMode")))
        require(ok, "the uv view is back")
        yield settle()
        pick_uv_texture(str(TEXTURE_INPUT))
        ok = yield ("until", lambda: texture_width() > 0, POLL_TIMEOUT_S)
        check(ok, "the UV texture is fetched (width %r)" % (prop("natronSceneUVTextureWidth"),))
        check(str(prop("natronSceneUVTextureSource", "")) == red.getScriptName(),
              "the UV texture source is the Constant (%r)" % (prop("natronSceneUVTextureSource"),))
        check(int(prop("natronSceneUVTextureInput", 0)) == TEXTURE_INPUT, "the UV texture input is %d" % TEXTURE_INPUT)
        yield settle()
        colour = tile_mean_colour(PROBE_U, PROBE_V)
        check(is_red(colour), "the texture shows red inside tile 1001 (%r)" % (colour,))
        shot("m735-uv-texture.png")
        opacity_boxes[0].setValue(0.0)
        QApplication.processEvents()
        yield settle()
        colour = tile_mean_colour(PROBE_U, PROBE_V)
        check(not is_red(colour) and prop("natronSceneUVTextureOpacity") == 0.,
              "opacity 0 hides the texture (%r)" % (colour,))
        opacity_boxes[0].setValue(1.0)
        QApplication.processEvents()
        yield settle()
        check(is_red(tile_mean_colour(PROBE_U, PROBE_V)), "opacity 1 shows the texture again")
        pick_uv_texture("None")
        ok = yield ("until", lambda: texture_width() == 0, POLL_TIMEOUT_S)
        check(ok, "None drops the UV texture (width %r)" % (prop("natronSceneUVTextureWidth"),))
        check(str(prop("natronSceneUVTextureSource", "")) == "", "no UV texture source with None (%r)" % (prop("natronSceneUVTextureSource"),))
        yield settle()
        colour = tile_mean_colour(PROBE_U, PROBE_V)
        check(not is_red(colour), "with None the tile is not red (%r)" % (colour,))

        zoom(view(), -120)
        yield settle()
        zoomed = uv_view()
        check(zoomed is not None and framed is not None and not same_view(framed, zoomed),
              "zooming changes the view (%r, %r)" % (framed, zoomed))
        key(Qt.Key_F)
        yield settle()
        check(same_view(framed, uv_view()), "F frames the tiles again (%r, %r)" % (framed, uv_view()))
        zoom(view(), 120)
        yield settle()
        QMetaObject.invokeMethod(view(), "frameUVTiles")
        QApplication.processEvents()
        yield settle()
        check(same_view(framed, uv_view()), "frameUVTiles frames the tiles (%r, %r)" % (framed, uv_view()))

        before_leave = render_count()
        pick("Free Camera")
        ok = yield ("until", lambda: prop("natronSceneUVMode") is False and prop("natronSceneViewMode") != "uv", POLL_TIMEOUT_S)
        check(ok, "Free Camera leaves UV mode (%r)" % (prop("natronSceneViewMode"),))
        ok = yield ("until", lambda: render_count() > before_leave, POLL_TIMEOUT_S)
        check(ok, "3D renders again after leaving UV mode (%d, %d)" % (before_leave, render_count()))
        button = uv_button()
        check(button is not None and not button.isEnabled(), "the UV Attribute button is disabled again in 3D")

        check(prop("natronSceneDrawMode") == "shaded", "the 3D view draws shaded (%r)" % (prop("natronSceneDrawMode"),))
        stretch = stretch_button()
        check(stretch is not None and stretch.isEnabled(), "the Stretch button is enabled in 3D")
        param(project2, "projection").setValue(POLAR_PROJECTION)
        param(project2, "translate").set(0., 0., POLAR_OFFSET_Z)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield ("sleep", QUIET_MS)
        key(Qt.Key_F)
        yield ("sleep", QUIET_MS)
        off_colour = centre_colour()
        check(override_prims() == 0, "with Stretch off no display overrides are shown in 3D (%d)" % override_prims())
        shot("m735-3d-stretch-off.png")
        pick_stretch("Area")
        ok = yield ("until", lambda: override_prims() > 0, POLL_TIMEOUT_S)
        check(ok, "Stretch Area shows display overrides in 3D (%d)" % override_prims())
        ok = yield ("until", lambda: colour_distance(centre_colour(), off_colour) > CHROMA_MARGIN, POLL_TIMEOUT_S)
        area_colour = centre_colour()
        check(ok and chroma(area_colour) > chroma(off_colour),
              "Stretch Area colours the mesh at the view's centre in 3D (%r vs %r)" % (area_colour, off_colour))
        shot("m735-3d-stretch-area.png")
        pick_stretch("Off")
        ok = yield ("until", lambda: override_prims() == 0, POLL_TIMEOUT_S)
        check(ok, "Stretch Off drops the display overrides in 3D (%d)" % override_prims())
        ok = yield ("until", lambda: colour_distance(centre_colour(), off_colour) <= RESTORE_TOLERANCE, POLL_TIMEOUT_S)
        check(ok, "Stretch Off restores the centre's colour in 3D (%r vs %r)" % (centre_colour(), off_colour))
        param(project2, "projection").setValue(0)
        param(project2, "translate").set(0., 0., 0.)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield ("sleep", QUIET_MS)

        checker = checker_button()
        check(checker is not None and checker.isEnabled(), "the Checker button is enabled in 3D")
        check(prop("natronSceneUVChecker") is False, "Checker starts off (%r)" % (prop("natronSceneUVChecker"),))
        off_colour = centre_colour()
        off_edges = luma_edges(centre_row_luma())
        off_rows = checker_rows()
        check(striped_rows(off_rows) == 0,
              "with Checker off no row of the view alternates between two levels (%r)" % (off_rows,))
        check(override_prims() == 0, "with Checker off no display overrides are shown in 3D (%d)" % override_prims())
        require(checker is not None, "the Checker button exists")
        checker.click()
        QApplication.processEvents()
        check(prop("natronSceneUVChecker") is True, "the Checker button turns the checker on (%r)" % (prop("natronSceneUVChecker"),))
        ok = yield ("until", lambda: override_prims() > 0, POLL_TIMEOUT_S)
        check(ok, "Checker shows display overrides in 3D (%d)" % override_prims())
        # The floor grid alone already gives the centre row edges, so the wait is for the checker's
        # own edges to arrive in a drawn frame.
        checker_edges = len(off_edges) + MIN_CHECKER_EDGES - 1
        ok = yield ("until", lambda: len(luma_edges(centre_row_luma())) >= checker_edges and checker_shown(),
                    CHECKER_TIMEOUT_S)
        yield settle()
        check(ok,
              "Checker puts edges across the centre row (%d edges on, %d off)" % (len(luma_edges(centre_row_luma())), len(off_edges)))
        shot("m735-3d-checker.png")
        on_rows = checker_rows()
        check(2 * striped_rows(on_rows) >= CHECKER_ROWS,
              "Checker makes at least half the rows alternate %d+ times between levels over %d apart (%r)"
              % (MIN_CHECKER_ALTERNATIONS, CHECKER_LEVEL_GAP, on_rows))
        check(len(luma_edges(centre_row_luma())) >= checker_edges,
              "the checker adds edges to the centre row (%d vs %d)" % (len(luma_edges(centre_row_luma())), len(off_edges)))
        full_spread = centre_row_spread()
        check(full_spread > CHECKER_LEVEL_GAP,
              "at opacity 1 the checker shows its pattern across the card in 3D (spread %.1f)" % full_spread)
        check(set_checker_opacity(0.), "the Checker menu has an opacity box in 3D")
        ok = yield ("until", lambda: centre_row_spread() < GREY_MAX_SPREAD, CHECKER_TIMEOUT_S)
        yield settle()
        grey_spread = centre_row_spread()
        shot("m735-3d-checker-grey.png")
        check(ok and grey_spread < GREY_MAX_SPREAD,
              "at opacity 0 the checker fades to a near-uniform grey on the card in 3D (spread %.1f)" % grey_spread)
        set_checker_opacity(1.)
        ok = yield ("until", lambda: centre_row_spread() > CHECKER_LEVEL_GAP, CHECKER_TIMEOUT_S)
        check(ok, "raising the opacity brings the pattern back in 3D (spread %.1f)" % centre_row_spread())
        set_checker_opacity(DEFAULT_CHECKER_OPACITY)
        checker.click()
        QApplication.processEvents()
        check(prop("natronSceneUVChecker") is False, "the Checker button turns the checker off (%r)" % (prop("natronSceneUVChecker"),))
        ok = yield ("until", lambda: override_prims() == 0, POLL_TIMEOUT_S)
        check(ok, "Checker off drops the display overrides in 3D (%d)" % override_prims())
        ok = yield ("until", lambda: colour_distance(centre_colour(), off_colour) <= RESTORE_TOLERANCE, POLL_TIMEOUT_S)
        check(ok, "Checker off restores the centre's colour in 3D (%r vs %r)" % (centre_colour(), off_colour))
        restored_rows = checker_rows()
        check(striped_rows(restored_rows) == 0,
              "with Checker off again no row alternates between two levels (%r)" % (restored_rows,))
        QMetaObject.invokeMethod(view(), "setUVChecker", Q_ARG(bool, True))
        QApplication.processEvents()
        check(prop("natronSceneUVChecker") is True and checker.isChecked(),
              "setUVChecker turns the checker on and the button follows (%r, %r)" % (prop("natronSceneUVChecker"), checker.isChecked()))
        QMetaObject.invokeMethod(view(), "setUVChecker", Q_ARG(bool, False))
        QApplication.processEvents()
        check(prop("natronSceneUVChecker") is False and not checker.isChecked(), "setUVChecker turns the checker off again")
        ok = yield ("until", lambda: override_prims() == 0, POLL_TIMEOUT_S)
        check(ok, "setUVChecker off drops the display overrides (%d)" % override_prims())

        pick("UV View")
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        require(ok, "the card shows in UV mode again (%r)" % (prop("natronSceneViewMode"),))
        key(Qt.Key_F)
        yield settle()
        check(checker.isEnabled(), "the Checker button is enabled in UV mode")
        checker.click()
        QApplication.processEvents()
        ok = yield ("until", lambda: [int(t) for t in prop("natronSceneUVCheckerTiles", [])] == [1001]
                    and int(prop("natronSceneUVCheckerDrawn", 0)) == 1, CHECKER_TIMEOUT_S)
        check(ok, "the checker draws one image for the one tile in use (%r, %r)"
              % (prop("natronSceneUVCheckerTiles"), prop("natronSceneUVCheckerDrawn")))
        texture = str(prop("natronSceneUVCheckerTexture", ""))
        check(texture.endswith(".<UDIM>.png"), "the 3D checker reads the tiles through a <UDIM> path (%r)" % (texture,))
        check(os.path.isfile(texture.replace("<UDIM>", "1001")), "tile 1001's image is written to the cache")
        shot("m735-uv-checker.png")
        check(abs(float(prop("natronSceneUVCheckerOpacity", -1.)) - DEFAULT_CHECKER_OPACITY) < 1e-6,
              "the checker starts at opacity %.2f (%r)" % (DEFAULT_CHECKER_OPACITY, prop("natronSceneUVCheckerOpacity")))
        check(checker.contextMenuPolicy() == Qt.CustomContextMenu and checker.menu() is not None,
              "the Checker button opens its menu on right-click")
        checker_opacity = [w for w in widgets_of("QDoubleSpinBox") if w.objectName() == UV_CHECKER_OPACITY]
        check(len(checker_opacity) == 1, "the Checker menu has an opacity box (%d)" % len(checker_opacity))
        if checker_opacity:
            box = hold(checker_opacity[0])
            check(abs(box.value() - DEFAULT_CHECKER_OPACITY) < 1e-6, "the opacity box shows the default (%r)" % box.value())
            probes = {}
            for opacity in (1.0, LOW_CHECKER_OPACITY, 0.0):
                box.setValue(opacity)
                QApplication.processEvents()
                yield settle()
                probes[opacity] = tile_mean_colour(CHECKER_PROBE_U, CHECKER_PROBE_V)
            check(abs(float(prop("natronSceneUVCheckerOpacity", -1.))) < 1e-6,
                  "the opacity box sets the view's checker opacity (%r)" % (prop("natronSceneUVCheckerOpacity"),))
            full = colour_distance(probes[1.0], probes[0.0])
            low = colour_distance(probes[LOW_CHECKER_OPACITY], probes[0.0])
            check(full > MIN_CHECKER_CONTRAST,
                  "at opacity 1 the checker differs from the background (%r vs %r)" % (probes[1.0], probes[0.0]))
            check(0.15 * full < low < 0.65 * full,
                  "at opacity %.1f the checker blends toward the background (%.1f of %.1f; %r)"
                  % (LOW_CHECKER_OPACITY, low, full, probes))
            box.setValue(DEFAULT_CHECKER_OPACITY)
            QApplication.processEvents()
            yield settle()
        param(project2, "translate").set(1., 0., 0.)
        # Tiles 1001 to 1100 are the only ones the 3D view's <UDIM> lookup reaches.
        def udim_tiles():
            return [t for t in tiles() if 1001 <= t <= 1100]
        ok = yield ("until", lambda: [int(t) for t in prop("natronSceneUVCheckerTiles", [])] == udim_tiles()
                    and int(prop("natronSceneUVCheckerDrawn", 0)) == len(udim_tiles()), CHECKER_TIMEOUT_S)
        check(ok, "moving the uvs to other tiles draws an image for each tile in use (%r for %r)"
              % (prop("natronSceneUVCheckerTiles"), tiles()))
        moved = str(prop("natronSceneUVCheckerTexture", ""))
        check(moved != texture or [int(t) for t in prop("natronSceneUVCheckerTiles", [])] == [1001],
              "another tile set reads another <UDIM> path (%r)" % (moved,))
        param(project2, "translate").set(0., 0., 0.)
        ok = yield ("until", lambda: [int(t) for t in prop("natronSceneUVCheckerTiles", [])] == [1001], CHECKER_TIMEOUT_S)
        check(ok, "the checker follows the uvs back to tile 1001 (%r)" % (prop("natronSceneUVCheckerTiles"),))
        checker.click()
        QApplication.processEvents()
        ok = yield ("until", lambda: int(prop("natronSceneUVCheckerDrawn", 0)) == 0, POLL_TIMEOUT_S)
        check(ok and prop("natronSceneUVChecker") is False, "Checker off draws no checker in the UV view")

        view().setProperty("natronGeoPublishLabels", True)

        def uv_labels(kind):
            return [dict(entry) for entry in prop("natronSceneUVLabelList", []) if dict(entry).get("kind") == kind]

        for marker in ("pointNumbers", "vertexNumbers", "primitiveNumbers", "pointUVs"):
            viewer.getParam(marker).setValue(True)
            view().update()
            ok = yield ("until", lambda: len(uv_labels(marker)) > 0, POLL_TIMEOUT_S)
            got = uv_labels(marker)
            check(ok, "%s labels the UV view (%r)" % (marker, dict(prop("natronSceneUVLabelKinds", {}))))
            inside = all(-0.01 <= float(e["u"]) <= 1.01 and -0.01 <= float(e["v"]) <= 1.01 for e in got)
            check(inside, "the %s labels sit on the card's uvs in tile 1001" % marker)
            if marker == "primitiveNumbers":
                texts = set(str(e["text"]) for e in got)
                check(len(texts) == len(got) and len(got) <= GRID_FACES * GRID_FACES,
                      "one primitive number per face (%d labels, %d numbers)" % (len(got), len(texts)))
            if marker == "vertexNumbers":
                corners = set((round(float(e["u"]) * GRID_FACES, 3), round(float(e["v"]) * GRID_FACES, 3)) for e in got)
                on_lattice = sum(1 for cu, cv in corners if cu == round(cu) and cv == round(cv))
                check(on_lattice == 0, "vertex numbers are nudged off the corners toward their faces (%d on corners)" % on_lattice)
            shot("m735-uv-labels-%s.png" % marker)
            viewer.getParam(marker).setValue(False)
            ok = yield ("until", lambda: len(uv_labels(marker)) == 0, POLL_TIMEOUT_S)
            check(ok, "%s off clears its UV labels" % marker)
        view().setProperty("natronGeoPublishLabels", False)

        pick("Free Camera")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the USD scene is drawn (%r)" % (prop("natronSceneError"),))
        if not prop("natronSceneUVMode"):
            pick("UV View")
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        check(ok, "the USD scene shows in UV mode, not pending (%r)" % (prop("natronSceneViewMode"),))
        yield settle()
        meshes = prop("natronSceneUVMeshes", [])
        check(len(meshes) >= 1, "the USD mesh with st is a uv mesh (%r)" % (meshes,))
        check(len(tiles()) > 0 and 1001 in tiles(), "the USD mesh occupies tile 1001 (%r)" % (tiles(),))
        check(int(prop("natronSceneUVSegments", 0)) > 0, "the USD mesh has wireframe segments")
        yield settle()
        key(Qt.Key_F)
        yield settle()
        probe_wireframe("usd")
        shot("m735-uv-usd.png")

        viewer.disconnectInput(0)
        require(viewer.connectInput(0, scatter), "connect the Viewer to the GeoScatter")
        ok = yield ("until", lambda: prop("natronSceneUVPending") is False and len(prop("natronSceneUVMeshes", [])) == 0,
                    POLL_TIMEOUT_S)
        check(ok, "the point cloud's uv read finishes with no uv mesh (%r, %r, %r)"
              % (prop("natronSceneUVPending"), prop("natronSceneUVMeshes"), prop("natronSceneError")))
        yield ("sleep", QUIET_MS)
        check(view() is not None, "the scene view is alive on geometry without uv")
        check(len(tiles()) == 0, "geometry without uv has no occupied tiles (%r)" % (tiles(),))
        check(int(prop("natronSceneUVSegments", 0)) == 0, "geometry without uv has no segments (%r)" % (prop("natronSceneUVSegments"),))
        check(len(prop("natronSceneUVMeshes", [])) == 0, "geometry without uv has no uv meshes (%r)" % (prop("natronSceneUVMeshes"),))
        check(prop("natronSceneUVMode") is True, "the view stays in UV mode on geometry without uv (%r)" % (prop("natronSceneViewMode"),))
        shot("m735-uv-none.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
