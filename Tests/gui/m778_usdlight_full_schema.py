"""M778 - USDLight Full Schema: every light type shows only its own knobs, and the viewer draws a
portal outline and a spotlight's cone.

Graph: a ground card and eight USDLights chained through USDMerge into Viewer1, drawn by Storm at
1920x1080: Distant, Sphere, Rect, Disk, Cylinder, Dome and Portal lights, and a second Sphere with
Enable Shaping on (Shaping Cone Angle 50, Shaping Cone Softness 0.3) pointing down at the card.

Checks:
  - the view renders with Storm;
  - the panel has the Controls and Shaping And Shadow tabs, in that order, and the Shape, Color
    Temperature, Transform, Shaping and Shadow groups start open and Contribution closed;
  - for each type, the knobs of the other types are hidden and its own are shown, the Shape, Color
    Temperature, Contribution, Transform and Shadow groups are shown, and the Shaping group is hidden
    for Distant, Dome and Portal and shown for the other four; Color Temperature shows once Enable
    Color Temperature is on;
  - a Sphere's Controls tab fits the panel without scrolling, its groups in their starting state, and
    so does the shaped sphere's Shaping And Shadow tab; a panel made short does report a scroll
    range, so the measure can fail;
  - closing Contribution hides Visible In Render and opening it shows it;
  - the viewer draws a "portalLight" guide for the portal whose four edges and four inward ticks are
    guide-coloured and whose middle is not;
  - the spotlight's cone: the four lines joining its origin to the cone circle are guide-coloured,
    the circle is, and the dashed softness circle has coloured dashes with uncoloured gaps between
    them (read from the pixels drawn, where the drawn view places each world point).

Screenshots for sign-off, each a full screen plus the panel crop (_panel) or a view crop (_view):
m778_panel_distant, m778_panel_sphere, m778_panel_rect, m778_panel_disk, m778_panel_cylinder,
m778_panel_dome, m778_panel_portal (the Controls tab of each, its groups as they start, so Shape
shows that type's inputs), m778_panel_dome_contribution (the dome's Controls tab with Contribution
open too, for Visible In Render), m778_panel_dome_shaping_and_shadow (the dome's second tab, Shadow
alone), m778_panel_sphere_controls (the shaped sphere's Controls tab with every group open) and
m778_panel_sphere_shaping_and_shadow (its Shaping And Shadow tab), m778_guides (the whole scene
view), m778_guide_portal and m778_guide_cone (the portal and the cone, cropped and enlarged).

Mouse and key events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and
results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every
check passed.
"""
import math
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
PANEL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
VIEWER_NAVIGATION_PRESET = 0
STORM_ID = "HdStormRendererPlugin"
GUIDE_SIZE = 1.0
SEARCH_RADIUS = 2
ZOOM = 3

DISTANT, SPHERE, RECT, DISK, CYLINDER, DOME, PORTAL = range(7)
TYPE_NAMES = ["distant", "sphere", "rect", "disk", "cylinder", "dome", "portal"]

SHAPED_ANGLE = 50.0
SHAPED_SOFTNESS = 0.3
PORTAL_WIDTH = 1.2
PORTAL_HEIGHT = 0.8
LIGHT_HEIGHT = 1.5
# The cone is read at a larger guide size, from higher up so its circles stay above the ground, for
# its softness circle's gaps to span enough pixels to tell from its dashes.
CONE_GUIDE_SIZE = 2.5
SPOT_HEIGHT = 3.0

# The knobs only some types have, and the types that show each.
TYPE_KNOBS = {
    "angle": [DISTANT],
    "radius": [SPHERE, DISK, CYLINDER],
    "length": [CYLINDER],
    "treatAsPoint": [SPHERE],
    "treatAsLine": [CYLINDER],
    "width": [RECT, PORTAL],
    "height": [RECT, PORTAL],
    "textureFile": [RECT, DOME],
    "textureFormat": [DOME],
    "guideRadius": [DOME],
    "poleAxis": [DOME],
    "portals": [DOME],
}
EVERY_TYPE_KNOBS = ["color", "intensity", "exposure", "normalize", "lightGroup", "diffuse", "specular", "enableColorTemperature",
                    "visibleInRender", "caustics", "shapeGroup", "colorTemperatureGroup", "contributionGroup", "transformGroup",
                    "shadow", "filters"]
TABS = ("Controls", "Shaping And Shadow")
OPEN_GROUPS = ("shapeGroup", "colorTemperatureGroup", "transformGroup", "shaping", "shadow")
CLOSED_GROUPS = ("contributionGroup",)
SHAPEABLE = [SPHERE, RECT, DISK, CYLINDER]

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, QPoint, QRect, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QScrollArea, QTabWidget

    import guitest as gt
    from guitest import check, plugin_problem, report, require, run

    held = []

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(VIEWER_NAVIGATION_PRESET)
    guide_size = NatronEngine.natron.getSettings().getParam("viewer3DGuideSize")
    require(guide_size is not None, "Preferences have a viewer3DGuideSize parameter")
    original_guide_size = guide_size.getValue()
    guide_size.setValue(GUIDE_SIZE)

    def make(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def set_vec(node, name, *values):
        p = param(node, name)
        p.set(*values[:p.getNumDimensions()])

    def make_light(label, light_type, x, y, rotate_x=None):
        node = make("USDLight", 200 * len(lights), 0)
        node.setScriptName(label)
        param(node, "primPath").setValue("/lights/" + label)
        param(node, "lightType").setValue(light_type)
        set_vec(node, "translate", x, y, 0.0)
        if rotate_x is not None:
            set_vec(node, "rotate", rotate_x, 0.0, 0.0)
        lights.append(node)
        return node

    lights = []
    ground = make("USDCard", 0, 150)
    param(ground, "primPath").setValue("/ground")
    set_vec(ground, "rotate", -90.0, 0.0, 0.0)
    set_vec(ground, "scale", 18.0, 18.0, 1.0)

    spacing = 2.0
    first_x = -3.5 * spacing
    distant = make_light("distant", DISTANT, first_x, LIGHT_HEIGHT)
    sphere = make_light("sphere", SPHERE, first_x + spacing, LIGHT_HEIGHT)
    param(sphere, "radius").setValue(0.3)
    rect = make_light("rect", RECT, first_x + 2 * spacing, LIGHT_HEIGHT, -90.0)
    disk = make_light("disk", DISK, first_x + 3 * spacing, LIGHT_HEIGHT, -90.0)
    cylinder = make_light("cylinder", CYLINDER, first_x + 4 * spacing, LIGHT_HEIGHT)
    dome = make_light("dome", DOME, first_x + 5 * spacing, LIGHT_HEIGHT)
    param(dome, "guideRadius").setValue(1.0)
    portal = make_light("portal", PORTAL, first_x + 6 * spacing, LIGHT_HEIGHT)
    param(portal, "width").setValue(PORTAL_WIDTH)
    param(portal, "height").setValue(PORTAL_HEIGHT)
    spot = make_light("spot", SPHERE, first_x + 7 * spacing, SPOT_HEIGHT, -90.0)
    param(spot, "radius").setValue(0.2)
    param(spot, "enableShaping").setValue(True)
    param(spot, "shapingConeAngle").setValue(SHAPED_ANGLE)
    param(spot, "shapingConeSoftness").setValue(SHAPED_SOFTNESS)

    previous = ground
    for i, light in enumerate(lights):
        merge = make("USDMerge", 200 * i, 300)
        require(merge.connectInput(0, previous), "connect the scene so far into merge %d" % (i + 1))
        require(merge.connectInput(1, light), "connect %s into merge %d" % (light.getScriptName(), i + 1))
        previous = merge
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 450)
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, previous), "connect the Viewer to the merged scene")

    def view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return views[0]

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def guides():
        v = view()
        found = {}
        for entry in (v.property("natronSceneGuides") if v is not None else None) or []:
            found[str(entry[0])] = str(entry[1])
        return found

    def project(point):
        """Where the drawn view puts the world point, in widget pixels, or None."""
        v = view()
        drawn = [float(n) for n in ((v.property("natronSceneDrawnView") if v is not None else None) or [])]
        if len(drawn) != 19:
            return None
        m, width, height, dpr = drawn[:16], drawn[16], drawn[17], drawn[18]
        p = tuple(point) + (1.0,)
        clip = [sum(p[r] * m[r * 4 + c] for r in range(4)) for c in range(4)]
        if clip[3] <= 0.0:
            return None
        return QPoint(int(round((clip[0] / clip[3] + 1.0) * 0.5 * width / dpr)),
                      int(round((1.0 - clip[1] / clip[3]) * 0.5 * height / dpr)))

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def save_image(image, name):
        path = os.path.join(gt.OUT, name + ".png")
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def is_guide_colour(c):
        """The colour lights' guides are drawn in."""
        return c.red() > 200 and c.green() > 190 and 90 < c.blue() < 190

    def guide_near(image, point, radius=SEARCH_RADIUS):
        if image is None or point is None:
            return False
        for dy in range(-radius, radius + 1):
            for dx in range(-radius, radius + 1):
                x, y = point.x() + dx, point.y() + dy
                if 0 <= x < image.width() and 0 <= y < image.height() and is_guide_colour(image.pixelColor(x, y)):
                    return True
        return False

    def lerp(a, b, t):
        return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))

    def count_guide_points(image, points, radius=SEARCH_RADIUS):
        return sum(1 for p in points if guide_near(image, project(p), radius))

    def zoomed(image, points, name):
        pixels = [project(p) for p in points]
        pixels = [p for p in pixels if p is not None]
        if image is None or not pixels:
            return
        margin = 50
        left = max(min(p.x() for p in pixels) - margin, 0)
        top = max(min(p.y() for p in pixels) - margin, 0)
        right = min(max(p.x() for p in pixels) + margin, image.width())
        bottom = min(max(p.y() for p in pixels) + margin, image.height())
        part = image.copy(QRect(left, top, right - left, bottom - top))
        save_image(part.scaled(part.width() * ZOOM, part.height() * ZOOM, Qt.IgnoreAspectRatio, Qt.FastTransformation),
                   name)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                held.append(w)
                return w
        return None

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        held.append(panel)
                        return panel
                except RuntimeError:
                    continue
        return None

    def open_panel(node):
        """Steps that open node's panel; retries once. showSelectedNodeSettingsPanel does nothing
        unless the node is the only selected node."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            win = main_window()
            if win is not None:
                win.activateWindow()
                win.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            graph = graph_view()
            if graph is not None:
                QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: panel_of(node) is not None, PANEL_TIMEOUT_S)
            if ok:
                return True
            report("NOTE the %s panel did not open (attempt %d)" % (node.getLabel(), attempt + 1))
        return False

    def tab_widget(panel):
        tabs = [t for t in panel.findChildren(QTabWidget) if t.count() > 0]
        return tabs[0] if tabs else None

    def tab_names(panel):
        tabs = tab_widget(panel)
        if tabs is None:
            return []
        return [tabs.tabText(i).replace("&", "") for i in range(tabs.count())]

    def show_tab(panel, name):
        tabs = tab_widget(panel)
        if tabs is None:
            return False
        for i in range(tabs.count()):
            if tabs.tabText(i).replace("&", "") == name:
                tabs.setCurrentIndex(i)
                QApplication.processEvents()
                return True
        return False

    def enclosing_scroll_area(panel):
        # Node panels build plain tab pages: the scrolling belongs to the area holding the panel.
        w = panel.parentWidget()
        while w is not None:
            if isinstance(w, QScrollArea):
                held.append(w)
                return w
            w = w.parentWidget()
        return None

    def scroll_range(panel):
        area = enclosing_scroll_area(panel)
        if area is None or not area.isVisible():
            return None
        return area.verticalScrollBar().maximum()

    def label_shown(panel, text):
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible() and w.width() > 0 and text in w.text():
                    return True
            except RuntimeError:
                continue
        return False

    def panel_shot(node, name):
        """A full-screen shot and a crop of node's panel, scrolled to its top."""
        panel = panel_of(node)
        require(panel is not None, "%s's panel is open for %s" % (node.getLabel(), name))
        area = enclosing_scroll_area(panel)
        if area is not None:
            area.verticalScrollBar().setValue(0)
        QApplication.processEvents()
        gt.shot(name + ".png")
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(panel.mapToGlobal(panel.rect().topLeft()), panel.size())
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        save_image(screen.copy(rect).toImage(), name + "_panel")

    def check_type_knobs(node, light_type):
        name = TYPE_NAMES[light_type]
        for knob in EVERY_TYPE_KNOBS:
            check(param(node, knob).getIsVisible(), "%s light: %s is shown" % (name, knob))
        for knob, types in TYPE_KNOBS.items():
            want = light_type in types
            check(param(node, knob).getIsVisible() == want,
                  "%s light: %s is %s" % (name, knob, "shown" if want else "hidden"))
        want = light_type in SHAPEABLE
        check(param(node, "shaping").getIsVisible() == want,
              "%s light: the Shaping group is %s" % (name, "shown" if want else "hidden"))
        check(not param(node, "colorTemperature").getIsVisible(),
              "%s light: Color Temperature is hidden while Enable Color Temperature is off" % name)

    def steps():
        gt.section("scene")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        report("NOTE scene view %dx%d" % (v.width(), v.height()))
        screen = QGuiApplication.primaryScreen().size()
        check((screen.width(), screen.height()) == (1920, 1080), "the screen is 1920x1080 (%dx%d)"
              % (screen.width(), screen.height()))
        check(v.property("natronSceneRenderer") == STORM_ID, "the scene view renders with Storm (%r)"
              % (v.property("natronSceneRenderer"),))
        check(not v.property("natronSceneRendererError"), "no renderer error (%r)" % (v.property("natronSceneRendererError"),))

        gt.section("panels")
        for group in OPEN_GROUPS:
            check(param(sphere, group).getIsOpened(), "%s starts open" % group)
        for group in CLOSED_GROUPS:
            check(not param(sphere, group).getIsOpened(), "%s starts closed" % group)

        for node, light_type in [(distant, DISTANT), (sphere, SPHERE), (rect, RECT), (disk, DISK),
                                 (cylinder, CYLINDER), (dome, DOME), (portal, PORTAL)]:
            check_type_knobs(node, light_type)
            ok = yield from open_panel(node)
            require(ok, "open the %s light's panel" % TYPE_NAMES[light_type])
            panel = panel_of(node)
            ok = yield ("until", lambda: tab_widget(panel) is not None and "Controls" in tab_names(panel), PANEL_TIMEOUT_S)
            require(ok, "the %s light's panel shows its tabs" % TYPE_NAMES[light_type])
            require(show_tab(panel, "Controls"), "switch to the Controls tab")
            yield ("sleep", SETTLE_MS)
            if light_type == SPHERE:
                names = tab_names(panel)
                indexes = [names.index(n) if n in names else -1 for n in TABS]
                check(all(i >= 0 for i in indexes) and indexes == sorted(indexes),
                      "the tabs %r are present in order (panel tabs %r)" % (TABS, names))
                ok = yield ("until", lambda: scroll_range(panel) == 0, PANEL_TIMEOUT_S)
                check(ok, "a Sphere's Controls tab fits without scrolling (scroll range %r)" % scroll_range(panel))

                # Control: the fit measure must report overflow once the content no longer fits.
                area = enclosing_scroll_area(panel)
                require(area is not None, "the panel sits in a scroll area")
                full_height = area.maximumHeight()
                area.setMaximumHeight(150)
                ok = yield ("until", lambda: (scroll_range(panel) or 0) > 0, PANEL_TIMEOUT_S)
                check(ok, "a short panel reports a scroll range (got %r)" % scroll_range(panel))
                area.setMaximumHeight(full_height)
                ok = yield ("until", lambda: scroll_range(panel) == 0, PANEL_TIMEOUT_S)
                check(ok, "the Controls tab fits again once restored (scroll range %r)" % scroll_range(panel))

                check(not label_shown(panel, "Visible In Render"), "the closed Contribution group hides Visible In Render")
                param(node, "contributionGroup").setOpened(True)
                ok = yield ("until", lambda: label_shown(panel, "Visible In Render"), PANEL_TIMEOUT_S)
                check(ok, "opening Contribution shows Visible In Render")
                param(node, "contributionGroup").setOpened(False)
                ok = yield ("until", lambda: not label_shown(panel, "Visible In Render"), PANEL_TIMEOUT_S)
                check(ok, "closing Contribution hides Visible In Render again")
                yield ("sleep", SETTLE_MS)
            panel_shot(node, "m778_panel_" + TYPE_NAMES[light_type])
            if light_type == DOME:
                param(node, "contributionGroup").setOpened(True)
                yield ("sleep", SETTLE_MS)
                panel_shot(node, "m778_panel_dome_contribution")
                param(node, "contributionGroup").setOpened(False)
                require(show_tab(panel, "Shaping And Shadow"), "switch the dome's panel to the Shaping And Shadow tab")
                yield ("sleep", SETTLE_MS)
                panel_shot(node, "m778_panel_dome_shaping_and_shadow")

        ok = yield from open_panel(spot)
        require(ok, "open the shaped sphere's panel")
        panel = panel_of(spot)
        ok = yield ("until", lambda: tab_widget(panel) is not None and "Controls" in tab_names(panel), PANEL_TIMEOUT_S)
        require(ok, "the shaped sphere's panel shows its tabs")
        check(param(spot, "enableShaping").getValue() is True, "the shaped sphere has Enable Shaping on")
        check_type_knobs(spot, SPHERE)
        require(show_tab(panel, "Controls"), "switch to the Controls tab")
        param(spot, "contributionGroup").setOpened(True)
        param(spot, "enableColorTemperature").setValue(True)
        yield ("sleep", SETTLE_MS)
        check(param(spot, "colorTemperature").getIsVisible(), "Color Temperature shows once Enable Color Temperature is on")
        panel_shot(spot, "m778_panel_sphere_controls")
        param(spot, "enableColorTemperature").setValue(False)
        param(spot, "contributionGroup").setOpened(False)
        require(show_tab(panel, "Shaping And Shadow"), "switch to the Shaping And Shadow tab")
        ok = yield ("until", lambda: scroll_range(panel) == 0, PANEL_TIMEOUT_S)
        check(ok, "the shaped sphere's Shaping And Shadow tab fits without scrolling (scroll range %r)" % scroll_range(panel))
        yield ("sleep", SETTLE_MS)
        panel_shot(spot, "m778_panel_sphere_shaping_and_shadow")
        gt.close_all_panels()

        gt.section("guides")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene again")
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A)
        QApplication.processEvents()
        ok = yield ("until", lambda: "/lights/portal" in guides() and "/lights/spot" in guides(), POLL_TIMEOUT_S)
        report("NOTE guides %r" % (guides(),))
        check(ok, "the view draws guides for the portal and the spotlight")
        check(guides().get("/lights/portal") == "portalLight", "the portal's guide is a portalLight guide (%r)"
              % (guides().get("/lights/portal"),))
        yield ("sleep", SETTLE_MS)
        length = float(v.property("natronSceneGuideSize") or 0.0)
        check(abs(length - GUIDE_SIZE) < 1e-6, "the guide size is %g (%r)" % (GUIDE_SIZE, length))
        image = crop()
        save_image(image, "m778_guides")
        gt.shot("m778_guides_screen.png")

        # Portal: its rectangle, local XY about its origin.
        px, py, pz = first_x + 6 * spacing, LIGHT_HEIGHT, 0.0
        hw, hh = PORTAL_WIDTH * 0.5, PORTAL_HEIGHT * 0.5
        edges = [((px - hw, py - hh, pz), (px + hw, py - hh, pz)), ((px + hw, py - hh, pz), (px + hw, py + hh, pz)),
                 ((px + hw, py + hh, pz), (px - hw, py + hh, pz)), ((px - hw, py + hh, pz), (px - hw, py - hh, pz))]
        edge_hits = count_guide_points(image, [lerp(a, b, 0.5) for a, b in edges])
        check(edge_hits >= 3, "the portal outline is drawn: %d of 4 edge midpoints are guide-coloured" % edge_hits)
        tick = min(hw, hh) * 0.4
        ticks = [(px, py - hh + tick * 0.5, pz), (px, py + hh - tick * 0.5, pz),
                 (px - hw + tick * 0.5, py, pz), (px + hw - tick * 0.5, py, pz)]
        tick_hits = count_guide_points(image, ticks)
        check(tick_hits >= 3, "the portal's inward ticks are drawn: %d of 4 are guide-coloured" % tick_hits)
        middle = project((px, py, pz))
        check(middle is not None and not guide_near(image, middle),
              "the portal's middle is open (no diagonals)")
        zoomed(image, [e[0] for e in edges], "m778_guide_portal")

        # Spotlight: points down -Y from its origin, local X along world X, local Y along world -Z.
        guide_size.setValue(CONE_GUIDE_SIZE)
        ok = yield ("until", lambda: abs(float(v.property("natronSceneGuideSize") or 0.0) - CONE_GUIDE_SIZE) < 1e-6,
                    POLL_TIMEOUT_S)
        require(ok, "the view takes guide size %g for the cone" % CONE_GUIDE_SIZE)
        yield ("sleep", SETTLE_MS)
        length = CONE_GUIDE_SIZE
        image = crop()
        sx, sy, sz = first_x + 7 * spacing, SPOT_HEIGHT, 0.0
        centre = (sx, sy - length, sz)
        outer = length * math.tan(math.radians(SHAPED_ANGLE))
        inner = length * math.tan(math.radians(SHAPED_ANGLE * (1.0 - SHAPED_SOFTNESS)))

        def on_circle(radius, angle):
            return (centre[0] + radius * math.cos(angle), centre[1], centre[2] - radius * math.sin(angle))

        line_hits = 0
        for i in range(4):
            rim = on_circle(outer, i * math.pi * 0.5)
            line_hits += count_guide_points(image, [lerp((sx, sy, sz), rim, t) for t in (0.4, 0.55, 0.7)]) >= 2
        check(line_hits >= 3, "the cone's lines are drawn: %d of 4 are guide-coloured along their length" % line_hits)
        samples = [on_circle(outer, 2.0 * math.pi * i / 48.0) for i in range(48)]
        rim_hits = count_guide_points(image, samples)
        check(rim_hits >= 40, "the cone's circle is drawn: %d of 48 points on it are guide-coloured" % rim_hits)
        step = 2.0 * math.pi / 8.0
        dash_hits = count_guide_points(image, [on_circle(inner, i * step + step * 0.25) for i in range(8)])
        check(dash_hits >= 6, "the softness circle's dashes are drawn: %d of 8 are guide-coloured" % dash_hits)

        def pixel_distance(p, a, b):
            ax, ay, bx, by = a.x(), a.y(), b.x(), b.y()
            dx, dy = bx - ax, by - ay
            span = dx * dx + dy * dy
            t = 0.0 if span == 0 else min(max(((p.x() - ax) * dx + (p.y() - ay) * dy) / float(span), 0.0), 1.0)
            return math.hypot(p.x() - (ax + t * dx), p.y() - (ay + t * dy))

        # The cone is a few tens of pixels wide, so a gap foreshortened at the ellipse's ends, or one a
        # cone line crosses on screen, is too close to drawn pixels to read; only the clear gaps are judged.
        apex = project((sx, sy, sz))
        cone_lines = [(apex, project(on_circle(outer, k * math.pi * 0.5))) for k in range(4)]
        clear_gaps = []
        for i in range(8):
            gap = project(on_circle(inner, i * step + step * 0.75))
            ends = [project(on_circle(inner, i * step + step * f)) for f in (0.5, 1.0)]
            clearance = min([math.hypot(gap.x() - e.x(), gap.y() - e.y()) for e in ends]
                            + [pixel_distance(gap, a, b) for a, b in cone_lines])
            if clearance >= 3.0:
                clear_gaps.append(gap)
        gap_hits = sum(1 for g in clear_gaps if guide_near(image, g, 1))
        check(len(clear_gaps) >= 3, "the softness circle has gaps clear of other lines to judge (%d of 8)" % len(clear_gaps))
        check(gap_hits <= 1, "the softness circle is dashed: %d of %d clear gap midpoints are guide-coloured"
              % (gap_hits, len(clear_gaps)))
        zoomed(image, samples + [(sx, sy, sz)], "m778_guide_cone")

        navigation.setValue(original_navigation)
        guide_size.setValue(original_guide_size)

    run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
