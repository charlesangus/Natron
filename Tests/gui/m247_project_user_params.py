"""A GUI test of the in-panel knob editor on the Project Settings panel: edit mode adds an Int
"Shot Number" (script name shotNumber) from the palette on a user page, the project and a Blur's
expression `root.shotNumber.get()` follow it, one Ctrl+Z removes an add, and a name clashing with a
built-in project parameter shows the editor's inline error. The Variables tab shows the Reverse-Flow
Variables header, a divider and the Project Variables header, in that order: with nothing selected an
add declares a reverse-flow variable, a Button aimed at that group lands in Project Variables, an add
next to a Project Variables knob joins that group, and a drop at the bottom of the page lands in
Project Variables. Renaming a path variable through the editor's name field rewrites a Write's file,
and one Ctrl+Z restores the variable's name and the Write's file together. An Int and a Choice made
in the editor, in either group, expand inside a Write's path ([shot]/[choiceName].exr): the render
writes the file the values name, the Choice as its selected item.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m247-project-user-params/out GUI_TEST_TIMEOUT=240 \\
        Tests/gui/run-gui-test.sh Tests/gui/m247_project_user_params.py <AppImage or build/fast/App/Natron>'
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

import guitest as gt
from guitest import check
import knob_edit_common as cm

from PySide6.QtCore import QEvent, QMetaObject, QPoint, Qt
from PySide6.QtGui import QFocusEvent
from PySide6.QtWidgets import QAbstractButton, QApplication, QFrame, QLineEdit, QPlainTextEdit, QTabWidget
import shiboken6

PROJ = "project"
USER_PAGE = "userNatron"
VARIABLES_TAB = "Variables"
USER_TAB = "User"
VARIABLES_PAGE = "rfvPage"
VARIABLES_GROUP = "rfvVariables"
VARIABLES_DIVIDER = "variablesDivider"
PROJECT_VARIABLES_GROUP = "projectVariables"
VARIABLES_HEADER = "Reverse-Flow Variables"
PROJECT_VARIABLES_HEADER = "Project Variables"


def project_panel():
    for p in gt.widgets_of("DockablePanel"):
        if not shiboken6.isValid(p) or not p.isVisible():
            continue
        if p.findChild(QAbstractButton, "DockablePanelEditButton") is None:
            continue
        for t in p.findChildren(QTabWidget):
            if any(cm.plain_text(t.tabText(i)) == VARIABLES_TAB for i in range(t.count())):
                cm._panel_wrappers[PROJ] = p
                return p
    return None


def project_param(name, knob):
    return cm.natron_app().getProjectParam(knob)


def current_tab(panel):
    for t in panel.findChildren(QTabWidget):
        if t.isVisible() and t.count() > 0:
            return cm.plain_text(t.tabText(t.currentIndex()))
    return ""


def show_tab(text):
    p = project_panel()
    if p is None:
        return False
    for t in p.findChildren(QTabWidget):
        if not t.isVisible():
            continue
        for i in range(t.count()):
            if cm.plain_text(t.tabText(i)) == text:
                t.tabBar().setCurrentIndex(i)
                t.tabBar().tabBarClicked.emit(i)
                QApplication.processEvents()
                return True
    return False


def show_first_tab():
    p = project_panel()
    if p is None:
        return False
    for t in p.findChildren(QTabWidget):
        if t.isVisible() and t.count() > 0:
            t.tabBar().setCurrentIndex(0)
            QApplication.processEvents()
            return True
    return False


def parent_of(knob):
    k = project_param(PROJ, knob)
    parent = k.getParent() if k is not None else None
    return parent.getScriptName() if parent is not None else None


def python_app():
    # natron.getInstance() wraps the app in a new App each call; the project's parameters are
    # declared as attributes of the app<N> object in the main module only.
    import __main__
    return getattr(__main__, "app%d" % (cm.natron_app().getAppID() + 1), None)


def is_python_attribute(knob):
    app = python_app()
    return app is not None and getattr(app, knob, None) is not None


def global_top(widget):
    return widget.mapToGlobal(QPoint(0, 0)).y()


def divider_between(upper, lower):
    """The visible horizontal line of the project panel lying between the two header widgets."""
    p = project_panel()
    if p is None or upper is None or lower is None:
        return None
    for f in p.findChildren(QFrame):
        if shiboken6.isValid(f) and f.isVisible() and f.frameShape() == QFrame.HLine and \
                global_top(upper) < global_top(f) < global_top(lower):
            return f
    return None


def check_variables_rows_in_model_order(rfv_header, pv_header):
    """Each group's rows are drawn below its header and above the next divider or header, in the
    order of the group's children."""
    divider = divider_between(rfv_header, pv_header)
    rows = [(VARIABLES_HEADER, rfv_header)]
    for name in cm.child_names(PROJ, VARIABLES_GROUP):
        knob = project_param(PROJ, name)
        label = knob.getLabel() if knob is not None else name
        rows.append((label, cm.label_widget(PROJ, label)))
    rows.append(("the divider", divider))
    rows.append((PROJECT_VARIABLES_HEADER, pv_header))
    for name in cm.child_names(PROJ, PROJECT_VARIABLES_GROUP):
        knob = project_param(PROJ, name)
        label = knob.getLabel() if knob is not None else name
        rows.append((label, cm.label_widget(PROJ, label)))
    for label, widget in rows:
        check(widget is not None, "the %s row is shown on the Variables tab" % label)
    shown = [(label, global_top(widget)) for label, widget in rows if widget is not None]
    for (upper, upper_top), (lower, lower_top) in zip(shown, shown[1:]):
        check(upper_top < lower_top, "the %s row (y %d) is drawn above the %s row (y %d)" %
              (upper, upper_top, lower, lower_top))


def has_tab(text):
    p = project_panel()
    if p is None:
        return False
    return any(cm.plain_text(t.tabText(i)) == text for t in p.findChildren(QTabWidget) for i in range(t.count()))


def expression_of(p):
    e = p.getExpression(0)
    return e[0] if isinstance(e, (tuple, list)) else (e or "")


def name_new_knob(made, name, items=None):
    """Gives the knob the editor just made, which must be selected, the script name name and, for a
    Choice, the menu items items, through the property form as a user types them."""
    gt.require(cm.select(PROJ, made), "%s is selected" % made)
    ok = yield ("until", lambda: cm.visible_child(PROJ, QLineEdit, "KnobEditPropertiesName") is not None, 3.0)
    gt.require(ok, "the property form of %s is shown" % made)
    gt.require(cm.commit_line(PROJ, "KnobEditPropertiesName", name), "typed %s into the script name" % name)
    ok = yield ("until", lambda: project_param(PROJ, name) is not None, 5.0)
    gt.require(ok, "%s is now %s" % (made, name))
    if items is None:
        return
    yield ("sleep", 300)
    ok = yield ("until", lambda: cm.visible_child(PROJ, QPlainTextEdit, "KnobEditPropertiesMenuItems") is not None, 3.0)
    gt.require(ok, "the property form of %s shows its menu items" % name)
    edit = cm.visible_child(PROJ, QPlainTextEdit, "KnobEditPropertiesMenuItems")
    edit.setPlainText("\n".join(items))
    QApplication.sendEvent(edit, QFocusEvent(QEvent.FocusOut, Qt.OtherFocusReason))
    QApplication.processEvents()
    ok = yield ("until", lambda: list(project_param(PROJ, name).getOptions()) == list(items), 5.0)
    gt.require(ok, "%s offers %r (%r)" % (name, items, list(project_param(PROJ, name).getOptions())))


def render_write(write, path):
    """Renders frame 1 of write and waits for path, the file the expanded path names."""
    if os.path.exists(path):
        os.remove(path)
    write.getParam("frameRange").setValue(2)
    write.getParam("firstFrame").setValue(1)
    write.getParam("lastFrame").setValue(1)
    cm.natron_app().render(write, 1, 1)
    state = {"size": -1}

    def stable():
        if not os.path.exists(path):
            return False
        size = os.path.getsize(path)
        same = size > 0 and size == state["size"]
        state["size"] = size
        return same

    ok = yield ("until", stable, 60.0)
    check(ok, "the render wrote %s (file %r, message %r)" % (
        path, write.getParam("filename").getValue(), write.getPersistentMessage()))


def steps():
    cm.panel_of = lambda name: project_panel() if name == PROJ else None
    cm.param = project_param

    yield from cm.wait_for_graph()
    gui = cm.main_window()
    gt.require(gui is not None, "the main window is up")
    QMetaObject.invokeMethod(gui, "setVisibleProjectSettingsPanel")
    ok = yield ("until", lambda: project_panel() is not None, 20.0)
    gt.require(ok, "the project settings panel is open")

    gt.section("edit mode")
    gt.require(cm.set_editing(PROJ, True), "the pencil of the project settings is enabled")
    ok = yield ("until", lambda: cm.is_editing(PROJ), 5.0)
    gt.require(ok, "the project settings panel is in edit mode")
    check(cm.palette_button(PROJ, "Int") is not None and cm.palette_button(PROJ, "Int").isVisible(),
          "the palette is shown on the project settings")
    gt.shot("m247_project_edit_mode.png")

    gt.section("variables page")
    gt.require(python_app() is not None, "the app object is a global of the main module")
    check(not is_python_attribute("string1"), "app.string1 is not declared before the add")
    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is shown")
    yield ("sleep", 300)
    check(cm.overlay(PROJ) is not None, "the Variables page is editable in edit mode")
    check(not cm.select(PROJ, VARIABLES_PAGE), "the Variables page itself cannot be selected")
    check(not cm.select(PROJ, VARIABLES_GROUP), "the Reverse-Flow Variables group itself cannot be selected")
    check(not cm.select(PROJ, PROJECT_VARIABLES_GROUP), "the Project Variables group itself cannot be selected")
    check(not cm.select(PROJ, VARIABLES_DIVIDER), "the divider cannot be selected")
    check(not cm.selected(PROJ), "nothing is selected (%r)" % cm.selected(PROJ))
    gt.shot("m247_project_variables_edit_mode.png")

    gt.require(cm.palette_button(PROJ, "String") is not None, "the String palette entry exists")
    cm.palette_button(PROJ, "String").click()
    QApplication.processEvents()
    ok = yield ("until", lambda: project_param(PROJ, "string1") is not None, 5.0)
    gt.require(ok, "the palette added string1 on the Variables tab")
    check(parent_of("string1") == VARIABLES_GROUP,
          "with nothing selected the add declares a variable (parent %r)" % parent_of("string1"))
    check(is_python_attribute("string1"), "the variable is app.string1 in Python")

    gt.require(cm.select(PROJ, "string1"), "string1 is selected")
    cm.add(PROJ, "Float")
    ok = yield ("until", lambda: project_param(PROJ, "float1") is not None, 5.0)
    gt.require(ok, "a Float was added next to string1")
    check(parent_of("float1") == VARIABLES_GROUP,
          "an add next to a variable joins the group (parent %r)" % parent_of("float1"))

    cm.add(PROJ, "Button")
    ok = yield ("until", lambda: project_param(PROJ, "button1") is not None, 5.0)
    gt.require(ok, "a Button was added next to a variable")
    check(parent_of("button1") == PROJECT_VARIABLES_GROUP,
          "a Button aimed at the Reverse-Flow Variables group lands in Project Variables (parent %r)" %
          parent_of("button1"))
    gt.require(cm.select(PROJ, "button1"), "button1 is selected")
    cm.add(PROJ, "Bool")
    ok = yield ("until", lambda: project_param(PROJ, "bool1") is not None, 5.0)
    gt.require(ok, "a Bool was added next to button1")
    check(parent_of("bool1") == PROJECT_VARIABLES_GROUP,
          "an add next to a Project Variables knob joins that group (parent %r)" % parent_of("bool1"))
    page_children = cm.child_names(PROJ, VARIABLES_PAGE)
    check(page_children == [VARIABLES_GROUP, VARIABLES_DIVIDER, PROJECT_VARIABLES_GROUP],
          "the page holds the two groups with the divider between and nothing else (%r)" % page_children)
    check(cm.child_names(PROJ, VARIABLES_GROUP) == ["string1", "float1"],
          "the Reverse-Flow Variables group holds the two variables (%r)" % cm.child_names(PROJ, VARIABLES_GROUP))
    check(cm.child_names(PROJ, PROJECT_VARIABLES_GROUP) == ["button1", "bool1"],
          "the Project Variables group holds button1 then bool1 (%r)" %
          cm.child_names(PROJ, PROJECT_VARIABLES_GROUP))
    yield ("sleep", 300)
    rfv_header = cm.label_widget(PROJ, VARIABLES_HEADER)
    pv_header = cm.label_widget(PROJ, PROJECT_VARIABLES_HEADER)
    check(rfv_header is not None, "the Reverse-Flow Variables header is shown")
    check(pv_header is not None, "the Project Variables header is shown")
    if rfv_header is not None and pv_header is not None:
        check(global_top(rfv_header) < global_top(pv_header),
              "the Reverse-Flow Variables header is above the Project Variables header")
        check(divider_between(rfv_header, pv_header) is not None, "a divider is drawn between the two headers")
        check_variables_rows_in_model_order(rfv_header, pv_header)
    gt.shot("m247_project_variables_page.png")

    for knob in ("bool1", "button1", "float1", "string1"):
        gt.require(cm.undo(), "undo")
        ok = yield ("until", lambda: project_param(PROJ, knob) is None, 5.0)
        check(ok, "one Ctrl+Z removed %s" % knob)
    check(not is_python_attribute("string1"), "app.string1 is gone after the undo")
    gt.require(show_first_tab(), "the first tab is shown")
    yield ("sleep", 300)
    check(not cm.selected(PROJ), "nothing is selected before the add (%r)" % cm.selected(PROJ))

    gt.section("add")
    gt.require(cm.palette_button(PROJ, "Int") is not None, "the Int palette entry exists")
    cm.palette_button(PROJ, "Int").click()
    QApplication.processEvents()
    ok = yield ("until", lambda: project_param(PROJ, "int1") is not None and cm.selected(PROJ) == "int1", 5.0)
    gt.require(ok, "the palette added int1 and selected it (selected %r)" % cm.selected(PROJ))
    parent = project_param(PROJ, "int1").getParent()
    check(parent is not None and parent.getScriptName() == USER_PAGE,
          "the new knob is on the user page, not the Variables page (%r)" % (parent.getScriptName() if parent else None))
    check(has_tab(USER_TAB), "a User page tab exists")
    check(current_tab(project_panel()) == USER_TAB, "the User page is shown (%r)" % current_tab(project_panel()))
    gt.shot("m247_project_added.png")

    gt.section("undo")
    gt.require(cm.undo(), "undo")
    ok = yield ("until", lambda: project_param(PROJ, "int1") is None, 5.0)
    check(ok, "one Ctrl+Z removed the added knob")
    redo = cm.edit_menu_action("redo")
    gt.require(redo is not None and redo.isEnabled(), "an enabled Redo action is in the Edit menu")
    redo.trigger()
    QApplication.processEvents()
    ok = yield ("until", lambda: project_param(PROJ, "int1") is not None, 5.0)
    gt.require(ok, "redo brought the knob back")
    yield ("sleep", 300)
    gt.require(cm.select(PROJ, "int1"), "int1 is selected again")
    ok = yield ("until", lambda: cm.visible_child(PROJ, QLineEdit, "KnobEditPropertiesName") is not None, 3.0)
    gt.require(ok, "the property form of int1 is shown")

    gt.section("name errors")
    gt.require(cm.commit_line(PROJ, "KnobEditPropertiesName", "projectPath"), "typed projectPath into the script name")
    ok = yield ("until", lambda: bool(cm.property_error(PROJ)), 3.0)
    check(ok, "a name of a built-in project parameter shows an inline error (%r)" % cm.property_error(PROJ))
    check(project_param(PROJ, "int1") is not None, "nothing was renamed")
    gt.shot("m247_project_name_error.png")

    gt.section("rename")
    gt.require(cm.commit_line(PROJ, "KnobEditPropertiesName", "shotNumber"), "typed shotNumber into the script name")
    ok = yield ("until", lambda: project_param(PROJ, "shotNumber") is not None, 5.0)
    gt.require(ok, "the project knob is now shotNumber")
    yield ("sleep", 300)
    gt.require(cm.commit_line(PROJ, "KnobEditPropertiesLabel", "Shot Number"), "typed a label")
    ok = yield ("until", lambda: project_param(PROJ, "shotNumber").getLabel() == "Shot Number", 5.0)
    check(ok, "the label is Shot Number")
    gt.require(show_tab(USER_TAB), "the User tab is shown")
    yield ("sleep", 300)
    check(cm.label_widget(PROJ, "Shot Number") is not None, "Shot Number is shown on the page")

    gt.section("value and expression")
    shot = project_param(PROJ, "shotNumber")
    shot.set(7)
    check(shot.getValue(0) == 7, "the project knob is set to 7")
    app = cm.natron_app()
    blur = app.createNode("Blur")
    gt.require(blur is not None, "create Blur", gt.plugin_problem("Blur"))
    size = blur.getParam("size")
    gt.require(size is not None and size.setExpression("root.shotNumber.get()", False, 0),
               "the Blur size expresses on root.shotNumber")
    ok = yield ("until", lambda: size.getValue(0) == 7, 5.0)
    check(ok, "the Blur size follows the project knob (%r)" % size.getValue(0))
    project_param(PROJ, "shotNumber").set(12)
    ok = yield ("until", lambda: size.getValue(0) == 12, 5.0)
    check(ok, "the Blur size follows a change to 12 (%r)" % size.getValue(0))
    check("root.shotNumber" in expression_of(size), "the expression reads root.shotNumber")
    gt.shot("m247_project_shot_number.png")

    gt.section("undo after use")
    cm.add(PROJ, "Int")
    ok = yield ("until", lambda: project_param(PROJ, "int1") is not None, 5.0)
    gt.require(ok, "a second Int was added as int1")
    gt.require(cm.undo(), "undo")
    ok = yield ("until", lambda: project_param(PROJ, "int1") is None, 5.0)
    check(ok, "one Ctrl+Z removed the second Int")
    check(project_param(PROJ, "shotNumber") is not None and project_param(PROJ, "shotNumber").getValue(0) == 12,
          "shotNumber is still there with its value")

    gt.section("drop below the variables")
    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is shown")
    yield ("sleep", 300)
    ov = cm.overlay(PROJ)
    gt.require(ov is not None, "the Variables page has an edit overlay")
    accepted = cm.send_drop(ov, QPoint(ov.width() // 2, ov.height() - 4),
                            cm.mime_of(cm.EDITOR_MIME, cm.editor_payload(PROJ, "new", "Float")))
    check(accepted, "a palette drop at the bottom of the Variables page is accepted")
    ok = yield ("until", lambda: project_param(PROJ, "float1") is not None, 5.0)
    gt.require(ok, "the drop added float1")
    check(parent_of("float1") == PROJECT_VARIABLES_GROUP,
          "a drop at the bottom of the page lands in Project Variables (parent %r)" % parent_of("float1"))
    check(cm.child_names(PROJ, VARIABLES_PAGE) == [VARIABLES_GROUP, VARIABLES_DIVIDER, PROJECT_VARIABLES_GROUP],
          "the page keeps its two groups and the divider (%r)" % cm.child_names(PROJ, VARIABLES_PAGE))
    gt.require(cm.undo(), "undo")
    ok = yield ("until", lambda: project_param(PROJ, "float1") is None, 5.0)
    check(ok, "one Ctrl+Z removed the dropped knob")

    gt.section("variable rename is one undo step")
    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is clicked")
    check(not cm.selected(PROJ), "clicking the Variables tab selects nothing (%r)" % cm.selected(PROJ))
    cm.palette_button(PROJ, "String").click()
    QApplication.processEvents()
    ok = yield ("until", lambda: project_param(PROJ, "string1") is not None and cm.selected(PROJ) == "string1", 5.0)
    gt.require(ok, "a String was declared as a variable and selected (selected %r)" % cm.selected(PROJ))
    ok = yield ("until", lambda: cm.visible_child(PROJ, QLineEdit, "KnobEditPropertiesName") is not None, 3.0)
    gt.require(ok, "the property form of string1 is shown")
    gt.require(cm.commit_line(PROJ, "KnobEditPropertiesName", "shots"), "typed shots into the script name")
    ok = yield ("until", lambda: project_param(PROJ, "shots") is not None, 5.0)
    gt.require(ok, "the variable is now shots")
    check(parent_of("shots") == VARIABLES_GROUP, "shots is in the Reverse-Flow Variables group")

    shots = project_param(PROJ, "shots")
    shots.set("/tmp/m247_shots")
    app = cm.natron_app()
    write = app.createNode("Write")
    gt.require(write is not None, "create Write", gt.plugin_problem("Write"))
    filename = write.getParam("filename")
    filename.set("[shots]/plate.####.exr")
    ok = yield ("until", lambda: filename.getValue() == "[shots]/plate.####.exr", 5.0)
    gt.require(ok, "the Write's file spells the variable (%r)" % filename.getValue())

    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is shown again")
    yield ("sleep", 300)
    gt.require(cm.select(PROJ, "shots"), "shots is selected")
    ok = yield ("until", lambda: cm.visible_child(PROJ, QLineEdit, "KnobEditPropertiesName") is not None, 3.0)
    gt.require(ok, "the property form of shots is shown")
    gt.require(cm.commit_line(PROJ, "KnobEditPropertiesName", "footage"), "typed footage into the script name")
    ok = yield ("until", lambda: filename.getValue() == "[footage]/plate.####.exr", 5.0)
    check(ok, "the Write's file follows the rename (%r)" % filename.getValue())
    check(project_param(PROJ, "footage") is not None and project_param(PROJ, "shots") is None,
          "the variable is now footage")
    gt.shot("m247_project_variable_renamed.png")

    gt.require(cm.undo(), "undo")
    ok = yield ("until", lambda: project_param(PROJ, "shots") is not None, 5.0)
    check(ok, "one Ctrl+Z brought the variable name back")
    check(project_param(PROJ, "footage") is None, "footage is gone after the one undo")
    ok = yield ("until", lambda: filename.getValue() == "[shots]/plate.####.exr", 5.0)
    check(ok, "the same undo restored the Write's file (%r)" % filename.getValue())

    gt.section("[name] inside a Write path, either group")
    out_dir = os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "/tmp"), "m247_expand")
    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is shown")
    yield ("sleep", 300)
    gt.require(cm.select(PROJ, "shots"), "shots is selected")
    cm.add(PROJ, "Int")
    ok = yield ("until", lambda: project_param(PROJ, "int1") is not None, 5.0)
    gt.require(ok, "an Int was added next to shots")
    yield from name_new_knob("int1", "shot")
    cm.add(PROJ, "Choice")
    ok = yield ("until", lambda: project_param(PROJ, "choice1") is not None, 5.0)
    gt.require(ok, "a Choice was added next to shot")
    yield from name_new_knob("choice1", "choiceName", ["alpha", "beta"])
    check(parent_of("shot") == VARIABLES_GROUP and parent_of("choiceName") == VARIABLES_GROUP,
          "shot and choiceName are Reverse-Flow Variables (%r, %r)" % (parent_of("shot"), parent_of("choiceName")))

    for kind in ("Int", "Choice"):
        ov = cm.overlay(PROJ)
        gt.require(ov is not None, "the Variables page has an edit overlay")
        accepted = cm.send_drop(ov, QPoint(ov.width() // 2, ov.height() - 4),
                                cm.mime_of(cm.EDITOR_MIME, cm.editor_payload(PROJ, "new", kind)))
        check(accepted, "a %s dropped at the bottom of the Variables page is accepted" % kind)
        made = kind.lower() + "1"
        ok = yield ("until", lambda: project_param(PROJ, made) is not None, 5.0)
        gt.require(ok, "the drop added %s" % made)
        yield ("sleep", 300)
        if kind == "Int":
            yield from name_new_knob(made, "shotB")
        else:
            yield from name_new_knob(made, "choiceB", ["gamma", "delta"])
    check(parent_of("shotB") == PROJECT_VARIABLES_GROUP and parent_of("choiceB") == PROJECT_VARIABLES_GROUP,
          "shotB and choiceB are Project Variables (%r, %r)" % (parent_of("shotB"), parent_of("choiceB")))

    project_param(PROJ, "shot").set(12)
    project_param(PROJ, "choiceName").set(1)
    project_param(PROJ, "shotB").set(3)
    project_param(PROJ, "choiceB").set(1)
    app = cm.natron_app()
    constant = app.createNode("Constant")
    gt.require(constant is not None, "create Constant", gt.plugin_problem("Constant"))
    for spelled, expected in (("[shot]/[choiceName].exr", "12/beta.exr"),
                              ("[shotB]/[choiceB].exr", "3/delta.exr")):
        out = app.createNode("Write")
        gt.require(out is not None, "create Write", gt.plugin_problem("Write"))
        out.connectInput(0, constant)
        out.getParam("filename").set(os.path.join(out_dir, spelled))
        check(out.getParam("filename").getValue() == os.path.join(out_dir, spelled),
              "the Write's file is kept as typed (%r)" % out.getParam("filename").getValue())
        yield from render_write(out, os.path.join(out_dir, expected))
    gt.shot("m247_project_variables_in_write_path.png")

    gt.require(cm.set_editing(PROJ, False), "the pencil is available")
    ok = yield ("until", lambda: not cm.is_editing(PROJ), 5.0)
    check(ok, "edit mode ends")
    check(not any(w.isVisible() for w in project_panel().findChildren(QLineEdit, "KnobEditPropertiesName")),
          "no property form remains")

cm.start(steps())
