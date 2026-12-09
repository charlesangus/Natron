"""A GUI test of the in-panel knob editor on the Project Settings panel: edit mode adds an Int
"Shot Number" (script name shotNumber) from the palette on a user page, the project and a Blur's
expression `root.shotNumber.get()` follow it, one Ctrl+Z removes an add, and a name clashing with a
built-in project parameter shows the editor's inline error. The Variables tab is an ordinary user page
in edit mode: with nothing selected an add declares a variable in the Variables group, an add next to
a variable joins the group, a Button goes on the page below the group, and a drop below the group
lands on the page. Renaming a path variable through the editor's name field rewrites a Write's file,
and one Ctrl+Z restores the variable's name and the Write's file together.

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

from PySide6.QtCore import QMetaObject, QPoint, QRect
from PySide6.QtWidgets import QAbstractButton, QApplication, QFrame, QLabel, QLineEdit, QTabWidget
import shiboken6

PROJ = "project"
USER_PAGE = "userNatron"
VARIABLES_TAB = "Variables"
USER_TAB = "User"
VARIABLES_PAGE = "rfvPage"
VARIABLES_GROUP = "rfvVariables"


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


def variables_frame():
    p = project_panel()
    if p is None:
        return None
    frames = [f for f in p.findChildren(QFrame, "RFVGroupFrame") if shiboken6.isValid(f) and f.isVisible()]
    return frames[0] if len(frames) == 1 else None


def row_of(frame, knob):
    """The rectangle, in the frame's parent's coordinates, of the row showing knob's label."""
    k = project_param(PROJ, knob)
    host = frame.parentWidget()
    if k is None or host is None:
        return None
    text = k.getLabel()
    for w in host.findChildren(QLabel) + host.findChildren(QAbstractButton):
        if shiboken6.isValid(w) and w.isVisible() and cm.plain_text(w.text()) == text:
            row = w.parentWidget() if w.parentWidget() is not host else w
            return QRect(row.mapTo(host, QPoint(0, 0)), row.size())
    return None


def has_tab(text):
    p = project_panel()
    if p is None:
        return False
    return any(cm.plain_text(t.tabText(i)) == text for t in p.findChildren(QTabWidget) for i in range(t.count()))


def expression_of(p):
    e = p.getExpression(0)
    return e[0] if isinstance(e, (tuple, list)) else (e or "")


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
    check(not cm.select(PROJ, VARIABLES_GROUP), "the Variables group itself cannot be selected")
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
    check(parent_of("button1") == VARIABLES_PAGE,
          "a Button goes on the page, not in the group (parent %r)" % parent_of("button1"))
    gt.require(cm.select(PROJ, "button1"), "button1 is selected")
    cm.add(PROJ, "Bool")
    ok = yield ("until", lambda: project_param(PROJ, "bool1") is not None, 5.0)
    gt.require(ok, "a Bool was added next to the page-level button")
    check(parent_of("bool1") == VARIABLES_PAGE,
          "an add next to a page-level knob is an ordinary knob (parent %r)" % parent_of("bool1"))
    page_children = cm.child_names(PROJ, VARIABLES_PAGE)
    check(page_children[:1] == [VARIABLES_GROUP], "the Variables group stays first on its page (%r)" % page_children)
    check(cm.child_names(PROJ, VARIABLES_GROUP) == ["string1", "float1"],
          "the group holds the two variables (%r)" % cm.child_names(PROJ, VARIABLES_GROUP))
    yield ("sleep", 300)
    frame = variables_frame()
    check(frame is not None, "the Variables group is drawn as one framed section")
    if frame is not None:
        inside = row_of(frame, "string1")
        check(inside is not None and frame.geometry().contains(inside.center()) and
              frame.geometry().top() <= inside.top() and inside.bottom() <= frame.geometry().bottom(),
              "the variable's row lies inside the frame (%r in %r)" % (inside, frame.geometry()))
        for knob in ("button1", "bool1"):
            outside = row_of(frame, knob)
            check(outside is not None and not frame.geometry().intersects(outside),
                  "the ordinary knob %s lies outside the frame (%r, frame %r)" % (knob, outside, frame.geometry()))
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
    check(accepted, "a palette drop below the Variables group is accepted")
    ok = yield ("until", lambda: project_param(PROJ, "float1") is not None, 5.0)
    gt.require(ok, "the drop added float1")
    check(parent_of("float1") == VARIABLES_PAGE,
          "a drop below the group is an ordinary knob on the page (parent %r)" % parent_of("float1"))
    check(cm.child_names(PROJ, VARIABLES_PAGE)[:1] == [VARIABLES_GROUP], "the Variables group stays first")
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
    check(parent_of("shots") == VARIABLES_GROUP, "shots is in the Variables group")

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

    gt.require(cm.set_editing(PROJ, False), "the pencil is available")
    ok = yield ("until", lambda: not cm.is_editing(PROJ), 5.0)
    check(ok, "edit mode ends")
    check(not any(w.isVisible() for w in project_panel().findChildren(QLineEdit, "KnobEditPropertiesName")),
          "no property form remains")

cm.start(steps())
