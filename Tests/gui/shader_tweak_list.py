"""A shader input picked from the incoming scene becomes a typed, animatable tweak row that saves and reloads.

Graph: USDRead(asset.usda, a box bound to a grey UsdPreviewSurface) into a USDShaderTweak into
Viewer1. With the USDShaderTweak panel open, Pick Input opens the picker, which lists the material
/Asset/Looks/Grey, its Surface shader and the shader's inputs with their types; picking
diffuseColor and confirming adds row 1 with a colour Value knob set to the grey, and fills a
blank Material Pattern with the material. The value is then set to red and animated (red at the
current frame, blue 20 frames on). A probe USDWrite flattens the scene for pxr to check the
authored time samples, and the box in the scene view turns from grey to red. The project is
saved, closed and reopened: the row is still there, typed and animated, and the scene and viewer
are the same. The reopened panel lays the row out one field per line under a "Tweak 1" header, with
every row label shown whole and the Shader and Input fields wide enough to read, and keeps the
Image knob of a swap row hidden on this Replace row. Removing the animated row and undoing from the
Edit menu brings it back, typed, with its values and keyframes, and the box red again.

Screenshots (full window, each 3D view one with a _viewer.png crop of the scene view):
shader_tweak_list_before.png, shader_tweak_list_picker.png (window only),
shader_tweak_list_tweaked.png, shader_tweak_list_reloaded.png, and shader_tweak_list_panel.png of
the USDShaderTweak panel.

The asset and project are written under $NATRON_GUI_TEST_OUT/work. Run through
Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default
build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
MATERIAL = "/Asset/Looks/Grey"
SURFACE = MATERIAL + "/Surface"
RED = (0.8, 0.1, 0.1)
BLUE = (0.1, 0.1, 0.8)
ANIMATION_FRAMES = 20

ASSET = """#usda 1.0
def Xform "Asset"
{
    def Cube "Box" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        double size = 2
        rel material:binding = </Asset/Looks/Grey>
    }
    def Scope "Looks"
    {
        def Material "Grey"
        {
            token outputs:surface.connect = </Asset/Looks/Grey/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
                float inputs:roughness = 0.6
                token outputs:surface
            }
        }
    }
}
"""

try:
    from PySide6.QtCore import QMetaObject, Q_ARG, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import (QApplication, QDialog, QDialogButtonBox, QLabel, QLineEdit, QMainWindow, QMessageBox,
                                   QScrollArea, QTreeWidget)
    from pxr import Usd, UsdShade

    from guitest import OUT, check, class_name, close_all_panels, finish, plugin_problem, report, require, run, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    asset_path = os.path.join(work_dir, "shader_tweak_asset.usda")
    with open(asset_path, "w") as f:
        f.write(ASSET)
    # saveProjectAs() appends .ntpz to any other name, so the reopen must name the .ntpz.
    project_path = os.path.join(work_dir, "shader_tweak_list.ntpz")
    if os.path.exists(project_path):
        os.remove(project_path)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    read = make("USDRead", 0, 0)
    read.getParam("initialDraw").setValue(3)
    read.getParam("filename").setValue(asset_path)
    tweak = make("USDShaderTweak", 0, 120)
    for name in ("materialPattern", "ignoreMissing", "addTweak", "pickInput"):
        check(tweak.getParam(name) is not None, "USDShaderTweak has a %s knob" % name)
    require(tweak.connectInput(0, read), "connect the USDRead to the tweak's Scene input")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 240)
    probe = make("USDWrite", 300, 240)
    probe.getParam("exportMode").setValue(2)  # flattened
    names = {"tweak": tweak.getScriptName(), "viewer": viewer.getScriptName(), "probe": probe.getScriptName()}
    counter = [0]
    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def grab_view():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def centre_colour():
        image = grab_view()
        if image is None:
            return None
        c = image.pixelColor(image.width() // 2, image.height() // 2)
        return (c.red(), c.green(), c.blue())

    def save_shots(name):
        shot(name + ".png")
        image = grab_view()
        path = os.path.join(OUT, name + "_viewer.png")
        if image is not None and image.save(path):
            report("SHOT " + path)

    def read_stage(first, last):
        """Flattens the tweak's scene over frames first..last to a fresh .usda under the work directory and
        opens it with pxr. The writer writes only the samples of the frames it renders."""
        counter[0] += 1
        path = os.path.join(work_dir, "shader_tweak_probe%d.usda" % counter[0])
        writer = app.getNode(names["probe"])
        source = app.getNode(names["tweak"])
        writer.disconnectInput(0)
        require(writer.connectInput(0, source), "connect the probe writer to the tweak")
        writer.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(writer, int(first), int(last))
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def diffuse(stage, frame):
        shader = UsdShade.Shader.Get(stage, SURFACE)
        if not shader:
            return None
        value = shader.GetInput("diffuseColor").Get(Usd.TimeCode(frame))
        return tuple(value) if value is not None else None

    def near(a, b, tolerance=1e-3):
        return a is not None and b is not None and len(a) == len(b) and all(abs(x - y) <= tolerance for x, y in zip(a, b))

    def reddish(c):
        return c is not None and c[0] > c[1] + 40 and c[0] > c[2] + 40

    def greyish(c):
        return c is not None and max(c) - min(c) <= 20 and max(c) > 20

    def picker():
        for w in QApplication.topLevelWidgets():
            if w.objectName() == "shaderTweakPicker" and w.isVisible():
                return hold(w)
        return None

    def node_graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def show_node_graph():
        """The probe renders raise the Progress panel over the node graph's tab; bring the graph back."""
        view_ = next(iter(widgets_of("NodeGraph")), None)
        if view_ is None:
            return
        tabs = view_.parentWidget()
        while tabs is not None and class_name(tabs) != "TabWidget":
            tabs = tabs.parentWidget()
        if tabs is None:
            return
        for index in range(8):
            if view_.isVisible():
                break
            QMetaObject.invokeMethod(tabs, "makeCurrentTab", Q_ARG(int, index))
            QApplication.processEvents()

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def panel_labels(node):
        panel = panel_of(node)
        if panel is None:
            return []
        # A separator's label is rich text, its title in bold.
        return [re.sub(r"<[^>]*>", "", w.text()).rstrip(":") for w in panel.findChildren(QLabel) if w.isVisible()]

    def open_panel(node):
        show_node_graph()
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        close_all_panels()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(node_graph_view(), "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open the %s settings panel" % node.getScriptName())
        panel = panel_of(node)
        for area in panel.findChildren(QScrollArea):
            content = area.widget()
            if content is not None:
                area.setMinimumHeight(min(content.sizeHint().height() + 4, 900))
        yield ("sleep", SETTLE_MS)

    def answering(answer_box, call, other_dialog=None):
        """Runs call() while a timer answers each modal question answer_box(box) recognises, and hands any
        other modal dialog to other_dialog(dialog)."""
        asked = []

        def answer_question():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox):
                text = box.text()
                if answer_box(box):
                    asked.append(text)
            elif isinstance(box, QDialog) and other_dialog is not None:
                other_dialog(box)

        timer = QTimer()
        timer.timeout.connect(answer_question)
        timer.start(200)
        try:
            result = call()
        finally:
            timer.stop()
            timer = None
        return result, asked

    def click(box, button):
        found = box.button(button)
        if found is None:
            return False
        found.click()
        return True

    def reopen():
        reset, asked = answering(lambda box: click(box, QMessageBox.StandardButton.Discard), app.resetProject)
        if asked:
            report("NOTE discarded the layout edits (%r)" % asked[0])
        require(reset, "reset the project (close it, keep the window)")
        del _held[:]
        yield ("sleep", SETTLE_MS)
        require(os.path.isfile(project_path), "the saved project is at " + project_path)
        refused = []

        def refuse(dialog):
            # An error the open reports; closing it keeps a failed open from hanging the run.
            refused.append(" ".join(w.text() for w in dialog.findChildren(QLabel) if w.text()) or class_name(dialog))
            dialog.done(0)

        reopened, asked = answering(lambda box: "auto-save" in box.text() and click(box, QMessageBox.StandardButton.No),
                                    lambda: app.loadProject(project_path), refuse)
        if asked:
            report("NOTE declined an auto-save of the closed project (%r)" % asked[0])
        require(reopened is not None, "reopen " + project_path, "; ".join(refused))

    def edit_menu_action(prefix):
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or class_name(win) != "Gui" or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = act.menu()
                if menu is None or not act.text().lower().startswith("edit"):
                    continue
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def check_row(node, frame, label):
        value = node.getParam("tweak1Value")
        require(value is not None, "%s: the row's tweak1Value knob exists" % label)
        check(type(value).__name__ == "ColorParam" and value.getNumDimensions() == 3,
              "%s: the Value knob is a 3-component colour (%s)" % (label, type(value).__name__))
        check(node.getParam("tweak1Shader").getValue() == "Surface", "%s: the row's shader is Surface (%r)"
              % (label, node.getParam("tweak1Shader").getValue()))
        check(node.getParam("tweak1Input").getValue() == "diffuseColor", "%s: the row's input is diffuseColor (%r)"
              % (label, node.getParam("tweak1Input").getValue()))
        check(node.getParam("materialPattern").getValue() == MATERIAL, "%s: the Material Pattern is %s (%r)"
              % (label, MATERIAL, node.getParam("materialPattern").getValue()))
        check(value.getIsAnimated(0), "%s: the Value is animated" % label)
        at_start = tuple(value.getValueAtTime(frame, d) for d in range(3))
        at_end = tuple(value.getValueAtTime(frame + ANIMATION_FRAMES, d) for d in range(3))
        check(near(at_start, RED), "%s: the Value is red at frame %g (%r)" % (label, frame, at_start))
        check(near(at_end, BLUE), "%s: the Value is blue at frame %g (%r)" % (label, frame + ANIMATION_FRAMES, at_end))

    def check_scene(frame, label):
        later = frame + ANIMATION_FRAMES
        stage = read_stage(frame, later)
        require(stage is not None, "%s: the probe writer flattened the tweaked scene" % label)
        check(near(diffuse(stage, frame), RED), "%s: diffuseColor is red at frame %g (%r)" % (label, frame, diffuse(stage, frame)))
        check(near(diffuse(stage, later), BLUE), "%s: diffuseColor is blue at frame %g (%r)" % (label, later, diffuse(stage, later)))
        roughness = UsdShade.Shader.Get(stage, SURFACE).GetInput("roughness").Get()
        check(roughness is not None and abs(roughness - 0.6) < 1e-6, "%s: roughness is untouched (%r)" % (label, roughness))

    def steps():
        frame = app.timelineGetTime()
        require(viewer.connectInput(0, tweak), "connect the Viewer to the tweak")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the untweaked scene", repr(view().property("natronSceneError")) if view() else "no scene view")
        yield ("sleep", SETTLE_MS)
        before = centre_colour()
        check(greyish(before), "the box is grey before any tweak (%r)" % (before,))
        save_shots("shader_tweak_list_before")

        yield from open_panel(tweak)
        tweak.getParam("pickInput").trigger()
        ok = yield ("until", lambda: picker() is not None, POLL_TIMEOUT_S)
        require(ok, "Pick Input opens the picker")
        ok = yield ("until", lambda: picker() is not None and bool(picker().property("natronPickerSynced")), POLL_TIMEOUT_S)
        require(ok, "the picker reads the incoming scene")
        dialog = picker()
        status = dialog.findChild(QLabel, "shaderTweakPickerStatus")
        report("NOTE picker status %r" % (status.text() if status is not None else None))
        check(dialog.property("natronPickerInputCount") == 2, "the picker lists the two Surface inputs (%r)"
              % dialog.property("natronPickerInputCount"))
        tree = hold(dialog.findChild(QTreeWidget, "shaderTweakPickerTree"))
        require(tree is not None, "the picker has its tree")
        require(tree.topLevelItemCount() == 1, "the picker lists one material (%d)" % tree.topLevelItemCount())
        material_item = tree.topLevelItem(0)
        check(material_item.text(0) == MATERIAL, "the material is %s (%r)" % (MATERIAL, material_item.text(0)))
        require(material_item.childCount() == 1, "the material lists one shader (%d)" % material_item.childCount())
        shader_item = material_item.child(0)
        check(shader_item.text(0) == "Surface" and shader_item.text(1) == "UsdPreviewSurface",
              "the shader is Surface, a UsdPreviewSurface (%r, %r)" % (shader_item.text(0), shader_item.text(1)))
        inputs = dict((shader_item.child(i).text(0), shader_item.child(i)) for i in range(shader_item.childCount()))
        check(sorted(inputs) == ["diffuseColor", "roughness"], "the shader lists its inputs (%r)" % sorted(inputs))
        require("diffuseColor" in inputs, "the picker lists diffuseColor")
        item = inputs["diffuseColor"]
        check(item.text(1) == "color3f", "diffuseColor is typed color3f (%r)" % item.text(1))
        tree.setCurrentItem(item)
        item.setSelected(True)
        QApplication.processEvents()
        shot("shader_tweak_list_picker.png")
        buttons = dialog.findChild(QDialogButtonBox, "shaderTweakPickerButtons")
        ok_button = buttons.button(QDialogButtonBox.StandardButton.Ok)
        require(ok_button.isEnabled(), "the picker's OK is enabled on an input")
        ok_button.click()
        ok = yield ("until", lambda: picker() is None, POLL_TIMEOUT_S)
        check(ok, "the picker closes on OK")
        ok = yield ("until", lambda: tweak.getParam("tweak1Value") is not None, POLL_TIMEOUT_S)
        require(ok, "picking adds row 1 with a tweak1Value knob")
        value = tweak.getParam("tweak1Value")
        picked = tuple(value.getValue(d) for d in range(3))
        check(near(picked, (0.5, 0.5, 0.5)), "the new row starts at the picked input's grey (%r)" % (picked,))
        ok = yield ("until", lambda: "Tweak 1 Value" in panel_labels(tweak), POLL_TIMEOUT_S)
        check(ok, "the open panel shows Tweak 1 Value (%r)" % panel_labels(tweak))

        value.set(RED[0], RED[1], RED[2], 1.0)
        value.set(RED[0], RED[1], RED[2], 1.0, frame)
        value.set(BLUE[0], BLUE[1], BLUE[2], 1.0, frame + ANIMATION_FRAMES)
        check_row(tweak, frame, "edited")
        ok = yield ("until", lambda: scene_drawn() and reddish(centre_colour()), POLL_TIMEOUT_S)
        check(ok, "the box turns red in the scene view (%r)" % (centre_colour(),))
        yield ("sleep", SETTLE_MS)
        check_scene(frame, "edited")
        save_shots("shader_tweak_list_tweaked")

        require(app.saveProjectAs(project_path), "save the project to " + project_path)
        yield from reopen()
        reloaded = app.getNode(names["tweak"])
        require(reloaded is not None, "the reopened project has " + names["tweak"])
        check_row(reloaded, frame, "reloaded")
        ok = yield ("until", lambda: scene_drawn() and reddish(centre_colour()), STARTUP_TIMEOUT_S)
        check(ok, "the reopened scene view shows the red box (%r)" % (centre_colour(),))
        yield ("sleep", SETTLE_MS)
        check_scene(frame, "reloaded")
        save_shots("shader_tweak_list_reloaded")

        yield from open_panel(reloaded)
        labels = panel_labels(reloaded)
        report("NOTE panel labels %r" % labels)
        for label in ("Material Pattern", "Ignore Missing", "Tweak 1", "Tweak 1 Enabled", "Tweak 1 Shader",
                      "Tweak 1 Input", "Tweak 1 Mode", "Tweak 1 Value"):
            check(label in labels, "the reopened panel shows %s" % label)
        check("Tweak 1 Image" not in labels, "a Replace row hides its Image knob (%r)" % labels)
        panel = panel_of(reloaded)
        require(panel is not None, "the reopened panel is open")
        for w in panel.findChildren(QLabel):
            text = w.text().rstrip(":")
            if not w.isVisible() or not text.startswith("Tweak 1"):
                continue
            needed = w.fontMetrics().horizontalAdvance(w.text())
            check(w.width() >= needed, "the label %r is shown whole (%d of %d px)" % (text, w.width(), needed))
        for field, expected in (("Shader", "Surface"), ("Input", "diffuseColor")):
            edits = [w for w in panel.findChildren(QLineEdit) if w.isVisible() and w.text() == expected]
            check(len(edits) == 1, "the panel has one Tweak 1 %s field reading %s (%d)" % (field, expected, len(edits)))
            if edits:
                check(edits[0].width() >= 250, "the Tweak 1 %s field is wide enough to read (%d px)" % (field, edits[0].width()))
        shot("shader_tweak_list_panel.png")

        reloaded.getParam("tweak1Remove").trigger()
        ok = yield ("until", lambda: reloaded.getParam("tweak1Value") is None, POLL_TIMEOUT_S)
        require(ok, "Remove deletes row 1")
        ok = yield ("until", lambda: scene_drawn() and greyish(centre_colour()), POLL_TIMEOUT_S)
        check(ok, "the box is grey again without the row (%r)" % (centre_colour(),))
        undo = edit_menu_action("undo")
        require(undo is not None and undo.isEnabled(), "the Edit menu has an enabled Undo after the removal")
        check("remove tweak 1" in undo.text().lower(), "the Undo step is the removal (%r)" % undo.text())
        undo.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: reloaded.getParam("tweak1Value") is not None, POLL_TIMEOUT_S)
        require(ok, "Undo brings row 1 back")
        check_row(reloaded, frame, "undone")
        ok = yield ("until", lambda: scene_drawn() and reddish(centre_colour()), POLL_TIMEOUT_S)
        check(ok, "the box is red again after the undo (%r)" % (centre_colour(),))
        yield ("sleep", SETTLE_MS)
        check_scene(frame, "undone")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
