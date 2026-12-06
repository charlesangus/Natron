"""A GUI test that user knobs keep the properties the user-knob form does not show: per-dimension
increments and ranges of an Int, increments, decimals, a matrix display and per-dimension ranges of
a Double, per-dimension ranges of a Color, the prim path hint and custom HTML flag of a String, and
the curve value ranges of a Parametric. A user page holding one knob of each type, every such
property at a value other than its default, is pasted into a Blur in edit mode; each property is
checked there, after saving and reopening the project, and after copying the page to a second Blur
with Copy and Paste in edit mode. Driven by Tests/gui/run-gui-test.sh.

Screenshots: m637-user-knob-editor.png, the editor with the copied Double selected.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m637-user-knob-properties/out GUI_TEST_TIMEOUT=240 \\
        Tests/gui/run-gui-test.sh Tests/gui/m637_user_knob_properties.py <AppImage or build/fast/App/Natron>'
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

import guitest as gt
from guitest import check
import knob_edit_common as cm

from PySide6.QtCore import QMetaObject
from PySide6.QtWidgets import QApplication

PROJECT_NAME = "m637-user-knob-properties.ntpz"
PAGE = "m637Page"

PAGE_YAML = """m637Page:
  group: {label: "M637"}
  children:
    m637Steps:
      user:
        type: "Int"
        dimension: 2
        label: "Steps"
        newLine: true
        evaluates: true
        animates: true
        persistent: true
        range: [0, 100, 0, 50]
        increments: [5, 25]
        ranges: [[0, 100, 0, 50], [-8, 8, -4, 4]]
    m637Grid:
      user:
        type: "Double"
        dimension: 4
        label: "Grid"
        newLine: true
        evaluates: true
        animates: true
        persistent: true
        range: [-1, 1, -0.5, 0.5]
        noSlider: true
        increments: [0.25, 0.5, 0.75, 1]
        decimals: [3, 4, 5, 6]
        matrix: {rows: 2, columns: 2, rowLabels: ["top", "bottom"], columnLabels: ["left", "right"]}
        ranges: [[-1, 1, -0.5, 0.5], [-2, 2, -1.5, 1.5], [-3, 3, -2.5, 2.5], [-4, 4, -3.5, 3.5]]
    m637Tint:
      user:
        type: "Color"
        dimension: 3
        label: "Tint"
        newLine: true
        evaluates: true
        animates: true
        persistent: true
        range: [0, 1, 0, 1]
        ranges: [[0, 1, 0, 1], [0, 2, 0, 1.5], [0, 4, 0, 3]]
    m637Prims:
      user:
        type: "String"
        dimension: 1
        label: "Prims"
        newLine: true
        evaluates: true
        animates: false
        persistent: true
        text: {label: false, multiLine: true, richText: false}
        primPathHint: "pattern"
        customHtml: true
    m637Curves:
      user:
        type: "Parametric"
        dimension: 2
        label: "Curves"
        newLine: true
        evaluates: true
        animates: true
        persistent: true
        parametric: {labels: ["lift", "gain"], colors: [[1, 0, 0], [0, 0.5, 1]], range: [0, 1]}
        ranges: [[0, 1, 0, 1], [-2, 2, -1, 1.5]]
"""

# What copying each knob writes for each property, with the white space removed.
EXPECTED = {
    "m637Steps": {
        "increments": "[5,25]",
        "ranges": "[[0,100,0,50],[-8,8,-4,4]]",
    },
    "m637Grid": {
        "increments": "[0.25,0.5,0.75,1]",
        "decimals": "[3,4,5,6]",
        "matrix": '{rows:2,columns:2,rowLabels:["top","bottom"],columnLabels:["left","right"]}',
        "ranges": "[[-1,1,-0.5,0.5],[-2,2,-1.5,1.5],[-3,3,-2.5,2.5],[-4,4,-3.5,3.5]]",
    },
    "m637Tint": {
        "ranges": "[[0,1,0,1],[0,2,0,1.5],[0,4,0,3]]",
    },
    "m637Prims": {
        "primPathHint": '"pattern"',
        "customHtml": "true",
    },
    "m637Curves": {
        "ranges": "[[0,1,0,1],[-2,2,-1,1.5]]",
    },
}


def yaml_value(text, key):
    """The flow text of key's value in text, with the white space removed, or None without key."""
    m = re.search(r"(?<![A-Za-z])" + key + r": ", text)
    if m is None:
        return None
    out, depth = [], 0
    for c in text[m.end():]:
        if c in "[{":
            depth += 1
        elif c in "]}":
            if depth == 0:
                break
            depth -= 1
        elif c in ",\n" and depth == 0:
            break
        out.append(c)
    return "".join("".join(out).split())


def copied_text(name, knob):
    """What Copy in edit mode puts on the clipboard for that knob of node name."""
    QApplication.clipboard().setText("")
    if not cm.select(name, knob):
        return ""
    cm.invoke(name, "copySelection")
    return QApplication.clipboard().text()


def check_properties(name, stage):
    for knob, expected in EXPECTED.items():
        text = copied_text(name, knob)
        if not check(bool(text), "%s: copying %s.%s gives its definition" % (stage, name, knob)):
            continue
        for key, value in expected.items():
            got = yaml_value(text, key)
            check(got == value, "%s: %s.%s keeps %s %s (got %r)" % (stage, name, knob, key, value, got))
    grid = cm.param(name, "m637Grid")
    steps = cm.param(name, "m637Steps")
    tint = cm.param(name, "m637Tint")
    if check(grid is not None and steps is not None and tint is not None, "%s: %s has the pasted knobs" % (stage, name)):
        check(grid.getMinimum(3) == -4.0 and grid.getDisplayMaximum(3) == 3.5,
              "%s: Grid's last dimension has its own range (%r, %r)" % (stage, grid.getMinimum(3), grid.getDisplayMaximum(3)))
        check(steps.getMaximum(1) == 8 and steps.getDisplayMinimum(1) == -4,
              "%s: Steps' second dimension has its own range (%r, %r)" % (stage, steps.getMaximum(1), steps.getDisplayMinimum(1)))
        check(tint.getMaximum(2) == 4.0, "%s: Tint's blue has its own maximum (%r)" % (stage, tint.getMaximum(2)))


def paste_page(name):
    """Pastes PAGE_YAML into node name's panel in edit mode, as plain text on the clipboard."""
    QApplication.clipboard().setText(PAGE_YAML)
    cm.invoke(name, "pasteClipboard")
    ok = yield ("until", lambda: cm.param(name, "m637Curves") is not None, 10.0)
    gt.require(ok, "pasted the user page into %s" % name)


def open_existing(name):
    """Opens the settings panel of an existing node in edit mode."""
    import NatronGui
    app = cm.natron_app()
    NatronGui.natron.getGuiInstance(app.getAppID()).selectNode(app.getNode(name), True)
    graph = cm.root_graph()
    gt.require(graph is not None, "found the node graph")
    QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def panel_open():
        p = cm.panel_of(name)
        return p is not None and p.isVisible()

    ok = yield ("until", panel_open, 10.0)
    gt.require(ok, "opened %s's panel" % name)
    gt.require(cm.set_editing(name, True), "the pencil of %s is enabled" % name)
    ok = yield ("until", lambda: cm.is_editing(name), 5.0)
    gt.require(ok, "%s's panel is in edit mode" % name)


def steps():
    yield from cm.wait_for_graph()

    gt.section("pasted")
    source = yield from cm.open_blur(0, 0)
    yield from paste_page(source)
    yield ("sleep", 300)
    check_properties(source, "pasted")

    gt.section("saved and reopened")
    app = cm.natron_app()
    path = os.path.join(gt.OUT, PROJECT_NAME)
    gt.require(app.saveProjectAs(path), "saved the project to " + path)
    # Loading the file a window already has open only raises that window, so the project is closed first.
    gt.require(app.resetProject(), "closed the saved project")
    ok = yield ("until", lambda: not app.getChildren(), 10.0)
    gt.require(ok, "the closed project's nodes are gone")
    app.loadProject(path)
    ok = yield ("until", lambda: app.getNode(source) is not None, 20.0)
    gt.require(ok, "%s is back after reopening" % source)
    yield ("sleep", 1000)
    gt.close_all_panels()
    yield from open_existing(source)
    yield ("sleep", 300)
    check_properties(source, "reopened")

    gt.section("copied to another node")
    gt.require(cm.select(source, PAGE), "selected %s's user page" % source)
    QApplication.clipboard().setText("")
    cm.invoke(source, "copySelection")
    ok = yield ("until", lambda: "m637Curves" in QApplication.clipboard().text(), 5.0)
    gt.require(ok, "copied the user page")
    target = yield from cm.open_blur(400, 0)
    cm.invoke(target, "pasteClipboard")
    ok = yield ("until", lambda: cm.param(target, "m637Curves") is not None, 10.0)
    gt.require(ok, "pasted the user page into %s" % target)
    yield ("sleep", 300)
    check_properties(target, "copied")

    gt.require(cm.select(target, "m637Grid"), "selected %s's Grid in the editor" % target)
    yield ("sleep", 500)
    check(cm.properties(target) is not None, "the editor shows the properties of the copied Grid")
    gt.shot("m637-user-knob-editor.png")
    gt.finish()


cm.start(steps())
