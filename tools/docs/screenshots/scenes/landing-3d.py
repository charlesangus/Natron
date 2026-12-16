"""Docs screenshot: a USD scene built from in-app primitives and lights, drawn by Storm in the
Viewer's 3D view, the whole window.

A floor card, a sphere, a cube and a cylinder, each given a USDPreviewSurface by a
USDAssignMaterial, merged with a key, a fill and a dome light into the Viewer.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

STORM_ID = "HdStormRendererPlugin"
ROW = 90
COLUMN = 150
DOLLY_STEPS = 2
WHEEL_NOTCH = 120
LIGHT_DISTANT, LIGHT_SPHERE, LIGHT_DOME = 0, 1, 3

GEOMETRY = (
    ("USDCard", "/Floor", (0.0, 0.0, 0.0), (-90.0, 0.0, 0.0), 4.5, {}),
    ("USDSphere", "/Ball", (0.0, 1.0, 0.0), (0.0, 0.0, 0.0), 1.0, {"radius": 1.0, "rows": 48, "columns": 64}),
    ("USDCube", "/Box", (-2.4, 0.7, 0.8), (0.0, 30.0, 0.0), 1.0, {"size": 1.4}),
    ("USDCylinder", "/Pillar", (2.3, 1.1, -0.6), (0.0, 0.0, 0.0), 1.0, {"radius": 0.6, "height": 2.2, "columns": 48}),
)
MATERIALS = (
    ("/Looks/Floor", (0.55, 0.55, 0.58, 1.0), 0.0, 0.8),
    ("/Looks/Red", (0.75, 0.08, 0.06, 1.0), 0.0, 0.25),
    ("/Looks/Teal", (0.05, 0.45, 0.5, 1.0), 0.0, 0.5),
    ("/Looks/Gold", (0.9, 0.65, 0.2, 1.0), 0.0, 0.3),
)
HERO = "/Ball"
LIGHTS = (
    ("/Key", LIGHT_DISTANT, (1.0, 0.92, 0.8, 1.0), 2.5, (0.0, 0.0, 0.0), (-50.0, 35.0, 0.0)),
    ("/Fill", LIGHT_SPHERE, (0.6, 0.75, 1.0, 1.0), 30.0, (-4.0, 3.0, 4.0), (0.0, 0.0, 0.0)),
    ("/Sky", LIGHT_DOME, (0.35, 0.4, 0.5, 1.0), 0.6, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0)),
)

try:
    from PySide6.QtCore import QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QWheelEvent
    from PySide6.QtWidgets import QApplication

    import _docshot as ds
    import guitest as gt

    def scene_view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def framed():
        v = scene_view()
        return v is not None and v.property("natronSceneFramedBounds") is not None

    def dolly_in(v, steps):
        centre = QPointF(v.rect().center())
        for _ in range(steps):
            event = QWheelEvent(centre, QPointF(v.mapToGlobal(centre.toPoint())), QPoint(0, 0), QPoint(0, WHEEL_NOTCH),
                                Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False)
            QApplication.sendEvent(v, event)
            QApplication.processEvents()

    def build(app):
        geo_merge = ds.create(app, "USDMerge", 2 * COLUMN, 3 * ROW)
        for i, ((plugin, path, translate, rotate, scale, extra), material) in enumerate(zip(GEOMETRY, MATERIALS)):
            look, colour, metallic, roughness = material
            x = 2 * i * COLUMN
            node = ds.create(app, plugin, x, 0)
            ds.param(node, "primPath").set(path)
            ds.param(node, "translate").set(*translate)
            ds.param(node, "rotate").set(*rotate)
            ds.param(node, "uniformScale").setValue(scale)
            for name, value in extra.items():
                ds.param(node, name).setValue(value)
            surface = ds.create(app, "USDPreviewSurface", x + COLUMN, ROW, panel=path == HERO)
            ds.param(surface, "primPath").set(look)
            ds.param(surface, "diffuseColor").set(*colour)
            ds.param(surface, "metallic").setValue(metallic)
            ds.param(surface, "roughness").setValue(roughness)
            assign = ds.create(app, "USDAssignMaterial", x, 2 * ROW)
            ds.param(assign, "primPattern").set(path)
            ds.connect(assign, 0, node)
            ds.connect(assign, 1, surface)
            ds.connect(geo_merge, i, assign)

        scene = ds.create(app, "USDMerge", 2 * COLUMN, 4 * ROW)
        ds.connect(scene, 0, geo_merge)
        for i, (path, kind, colour, intensity, translate, rotate) in enumerate(LIGHTS):
            light = ds.create(app, "USDLight", (4 + i) * COLUMN, 3 * ROW)
            ds.param(light, "primPath").set(path)
            ds.param(light, "lightType").setValue(kind)
            ds.param(light, "color").set(*colour)
            ds.param(light, "intensity").setValue(intensity)
            ds.param(light, "translate").set(*translate)
            ds.param(light, "rotate").set(*rotate)
            ds.connect(scene, i + 1, light)

        viewer = ds.viewer(app, scene)
        viewer.setPosition(2 * COLUMN, 5 * ROW)
        ds.fit_graph(app)
        ok = yield ("until", scene_drawn, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view draws the scene (%r)" % (scene_view().property("natronSceneError") if scene_view() else None,))
        renderer = scene_view().property("natronSceneRenderer")
        gt.require(renderer == STORM_ID, "the 3D view draws with Storm", "renderer %r" % (renderer,))
        QMetaObject.invokeMethod(scene_view(), "frameScene")
        QApplication.processEvents()
        ok = yield ("until", framed, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view frames the scene")
        dolly_in(scene_view(), DOLLY_STEPS)
        ok = yield ("until", scene_drawn, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view redraws the framed scene")
        ds.fit_graph(app)

    ds.run(app, build)
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
