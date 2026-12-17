"""USDEditPrim shows a pattern knob and a mode knob for each relationship of the chosen schema.

Graph: USDLight1 (a SphereLight) and USDCube1 -> USDMerge1 -> USDEditPrim1 -> Viewer1.
 1. Choosing CollectionAPI with Instance Name lightLink builds collection_includes and
    collection_excludes, each with its toggle and a mode knob defaulting to Set; the Unsupported
    Attributes label lists neither.
 2. Setting the includes pattern and mode Append from Python renders without an error, and the
    3D view shows a solid patch of the cube clearly brighter than the background.
 3. The knobs, their values and the toggle survive saving and reopening the project.

The composed light link (membership of the collection) is checked by EditPrim3D_Test in ctest.

Screenshots: m562-relationship-knobs.png (the Attributes page of the node's panel and the lit cube).

Usage: Tests/gui/run-gui-test.sh Tests/gui/usd_editprim_relationships.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 60.0
PROJECT_NAME = "usd-editprim-relationships.ntpz"
# Up, in front of and left of the cube: with the default view (from +X, +Y, +Z) it lights the top
# and front faces.
LIGHT_TRANSLATE = (-1.5, 2.0, 2.0)
# Storm treats the sphere light as a point light with inverse-square falloff: at intensity 1 and
# about 3 units away it leaves the cube black, so 2^5 brings the lit faces to mid-grey or above.
LIGHT_EXPOSURE = 5.0
# The grid lines peak near 81 and the background sits near 34; a lit face is well above both.
MIN_LIT_LEVEL = 110
LIT_MARGIN = 60
# A lit face fills a solid block of this many sample cells across; the HUD text, the grid and the
# light's wire gizmo never do.
PATCH_CELLS = 5
PATCH_STEP = 4
RELATIONSHIPS = ("collection_includes", "collection_excludes")

try:
    import NatronEngine
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLineEdit, QTabWidget

    import guitest as gt
    from guitest import check, plugin_problem, require, run

    def make(plugin_id, x, y, props=None):
        node = app.createNode(plugin_id, -1, None, props) if props else app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def option_id(node, name):
        p = node.getParam(name)
        return p.getOption(p.get()) if p is not None else None

    def set_choice(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return True
        return False

    def connect_free(node, source):
        for i in range(node.getMaxInputCount()):
            if node.getInput(i) is None:
                return node.connectInput(i, source)
        return False

    def message(node):
        return node.getPersistentMessage() or ""

    def unsupported_text(node):
        p = node.getParam("unsupportedAttributes")
        return p.getValue() if p is not None else ""

    def relationship_knobs_built(node):
        return all(node.getParam(n) is not None and node.getParam(n + "Mode") is not None for n in RELATIONSHIPS)

    def scene_view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def grab_view():
        """A screen grab cropped to the 3D view: a widget grab of the GL view can come out blank under llvmpipe."""
        v = scene_view()
        if v is None:
            return None
        QApplication.processEvents()
        origin = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(origin.x(), origin.y(), v.width(), v.height())

    def lit_patch():
        """((x, y), level) of the first solid block of bright grey cells in the 3D view, where level is
        the block's dimmest channel, or (None, 0); and the view's median brightness, its background."""
        image = grab_view()
        if image is None:
            return (None, 0), 0
        levels = []
        bright = {}
        for y in range(0, image.height(), PATCH_STEP):
            for x in range(0, image.width(), PATCH_STEP):
                c = image.pixelColor(x, y)
                levels.append(max(c.red(), c.green(), c.blue()))
                low = min(c.red(), c.green(), c.blue())
                if low >= MIN_LIT_LEVEL:
                    bright[(x, y)] = low
        background = sorted(levels)[len(levels) // 2] if levels else 0
        for (x, y) in sorted(bright, key=lambda p: (p[1], p[0])):
            cells = [(x + i * PATCH_STEP, y + j * PATCH_STEP) for j in range(PATCH_CELLS) for i in range(PATCH_CELLS)]
            if all(p in bright for p in cells):
                return ((x, y), min(bright[p] for p in cells)), background
        return (None, 0), background

    def cube_lit():
        (where, level), background = lit_patch()
        return where is not None and level >= background + LIT_MARGIN

    def panel_of(node):
        label = node.getLabel()
        for p in gt.widgets_of("NodeSettingsPanel"):
            for le in p.findChildren(QLineEdit):
                if gt.class_name(le) == "LineEdit" and le.text() == label:
                    return p
        return None

    def show_page(node, page_label):
        """Looked up afresh each time: a schema change rebuilds the page widgets."""
        p = panel_of(node)
        if p is None:
            return False
        for tabs in p.findChildren(QTabWidget):
            for i in range(tabs.count()):
                if tabs.tabText(i).replace("&", "") == page_label:
                    tabs.setCurrentIndex(i)
                    QApplication.processEvents()
                    return True
        return False

    def steps():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "create the Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()

        light = make("USDLight", 0, 0)
        require(set_choice(param(light, "lightType"), "sphere"), "make the light a SphereLight")
        param(light, "translate").set(*LIGHT_TRANSLATE)
        param(light, "exposure").setValue(LIGHT_EXPOSURE)
        cube = make("USDCube", 200, 0)
        merge = make("USDMerge", 100, 150)
        require(connect_free(merge, light) and connect_free(merge, cube), "merge the light and the cube")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        edit = make("USDEditPrim", 100, 300, props)
        require(edit.connectInput(0, merge), "connect the merge to USDEditPrim")
        require(viewer.connectInput(0, edit), "view USDEditPrim")

        gt.section("relationship knobs")
        param(edit, "primPattern").setValue("//{isa:SphereLight}")
        require(set_choice(param(edit, "schema"), "CollectionAPI"), "choose CollectionAPI")
        param(edit, "instanceName").setValue("lightLink")
        ok = yield ("until", lambda: relationship_knobs_built(edit), POLL_TIMEOUT_S)
        require(ok, "CollectionAPI builds the includes and excludes knobs and their modes")
        for name in RELATIONSHIPS:
            check(edit.getParam(name + "Authored") is not None, "%s has its toggle" % name)
            check(option_id(edit, name + "Mode") == "set", "%s defaults to Set (got %r)" % (name, option_id(edit, name + "Mode")))
            check(edit.getParam(name).getValue() == "", "%s starts blank" % name)
        text = unsupported_text(edit)
        check("includes" not in text and "excludes" not in text, "the Unsupported label lists no relationship (%r)" % (text,))

        gt.section("authoring")
        param(edit, "collection_includeRoot").setValue(False)
        param(edit, "collection_includeRootAuthored").setValue(True)
        param(edit, "collection_includes").setValue("//{isa:Cube}")
        require(set_choice(param(edit, "collection_includesMode"), "append"), "choose Append")
        param(edit, "collection_includesAuthored").setValue(True)
        yield ("sleep", 2 * SETTLE_MS)
        check(message(edit) == "", "the edit renders without a message (%r)" % (message(edit),))
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the 3D view shows the scene")
        ok = yield ("until", cube_lit, POLL_TIMEOUT_S)
        check(ok, "the cube shows a solid lit patch well above the background ((patch, level), background: %r)" % (lit_patch(),))

        ok = yield ("until", lambda: show_page(edit, "Attributes"), POLL_TIMEOUT_S)
        check(ok, "the panel shows the Attributes page")
        yield ("sleep", SETTLE_MS)
        gt.shot("m562-relationship-knobs.png")

        gt.section("save and reopen")
        edit_name = edit.getScriptName()
        path = os.path.join(gt.OUT, PROJECT_NAME)
        require(app.saveProjectAs(path), "save the project to " + path)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        reloaded = app.loadProject(path)
        require(reloaded is not None, "reopen " + path)
        ok = yield ("until", lambda: reloaded.getNode(edit_name) is not None, POLL_TIMEOUT_S)
        require(ok, "the node is back after reopening")
        yield ("sleep", 2 * SETTLE_MS)
        back = reloaded.getNode(edit_name)
        check(relationship_knobs_built(back), "the relationship knobs are rebuilt on load")
        includes = back.getParam("collection_includes")
        check(includes is not None and includes.getValue() == "//{isa:Cube}", "the includes pattern survives the load")
        check(option_id(back, "collection_includesMode") == "append",
              "the includes mode survives the load (got %r)" % (option_id(back, "collection_includesMode"),))
        authored = back.getParam("collection_includesAuthored")
        check(authored is not None and authored.getValue(), "the includes toggle survives the load")
        excluded = back.getParam("collection_excludesAuthored")
        check(excluded is not None and not excluded.getValue(), "the untouched excludes toggle stays off")
        text = unsupported_text(back)
        check("includes" not in text and "excludes" not in text, "the reopened Unsupported label lists no relationship (%r)" % (text,))
        gt.finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
