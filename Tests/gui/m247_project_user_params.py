"""A GUI test of the in-panel knob editor on the Project Settings panel: edit mode adds an Int
"Shot Number" (script name shotNumber) from the palette on a user page, the project and a Blur's
expression `root.shotNumber.get()` follow it, one Ctrl+Z removes an add, a name clashing with a
built-in project parameter shows the editor's inline error, and the Variables page offers no
edit-mode control (no selection, no drop, no palette target). With edit mode off, renaming a path
variable through the Variables page's Edit dialog rewrites a Write's file, and one Ctrl+Z restores
the variable's name and the Write's file together.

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

from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, Qt, QTimer
from PySide6.QtGui import QMouseEvent
from PySide6.QtWidgets import QAbstractButton, QApplication, QLineEdit, QTabWidget, QTreeWidget, QWidget
import shiboken6

PROJ = "project"
USER_PAGE = "userNatron"
VARIABLES_TAB = "Variables"
USER_TAB = "User"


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
                QApplication.processEvents()
                return True
    return False


def has_tab(text):
    p = project_panel()
    if p is None:
        return False
    return any(cm.plain_text(t.tabText(i)) == text for t in p.findChildren(QTabWidget) for i in range(t.count()))


def expression_of(p):
    e = p.getExpression(0)
    return e[0] if isinstance(e, (tuple, list)) else (e or "")


TYPE_TEXT = 11  # AddKnobDialog::eParamDataTypeTextInput
DIALOG_TIMEOUT_S = 20.0
_held = []


def modal():
    w = QApplication.activeModalWidget()
    if w is not None and not any(w is h for h in _held):
        _held.append(w)
    return w


def modal_class():
    w = modal()
    return gt.class_name(w) if w is not None else None


def click_later(dialog_class, *texts):
    def fire():
        dialog = modal()
        if dialog is None or gt.class_name(dialog) != dialog_class:
            check(False, "%s is the modal dialog to click %r in (modal is %r)" % (dialog_class, texts, modal_class()))
            return
        for b in dialog.findChildren(QAbstractButton):
            if b.text().replace("&", "") in texts:
                b.click()
                return
        check(False, "%s has a %r button" % (dialog_class, texts))
    QTimer.singleShot(0, fire)


def by_tooltip(dialog, cls, needle):
    for w in dialog.findChildren(cls):
        if needle in w.toolTip():
            return w
    return None


def fill_add_knob_dialog(name, label, type_index=None):
    dialog = modal()
    name_edit = by_tooltip(dialog, QLineEdit, "used in Python scripts")
    label_edit = by_tooltip(dialog, QLineEdit, "displayed on the graphical user interface")
    gt.require(name_edit is not None and label_edit is not None, "found the name and label fields")
    name_edit.setText(name)
    label_edit.setText(label)
    if type_index is not None:
        for w in dialog.findChildren(QWidget):
            if gt.class_name(w) == "ComboBox" and "data type of the parameter" in w.toolTip():
                QMetaObject.invokeMethod(w, "setCurrentIndex", Q_ARG(int, type_index))
    QApplication.processEvents()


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
    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is shown")
    yield ("sleep", 300)
    ov = cm.overlay(PROJ)
    check(ov is not None, "the Variables page is covered by an overlay that blocks its buttons")
    check(not cm.select(PROJ, "editVariables"), "the Variables page's Edit button cannot be selected")
    check(not cm.select(PROJ, "rfvPage"), "the Variables page cannot be selected")
    if ov is not None:
        accepted = cm.send_drop(ov, QPoint(ov.width() // 2, ov.height() // 2),
                                cm.mime_of(cm.EDITOR_MIME, cm.editor_payload(PROJ, "new", "Int")))
        check(not accepted, "a palette drop on the Variables page is refused")
        centre = ov.rect().center()
        QApplication.sendEvent(ov, QMouseEvent(QEvent.MouseButtonPress, centre, ov.mapToGlobal(centre), Qt.LeftButton,
                                               Qt.LeftButton, Qt.NoModifier))
        QApplication.processEvents()
    check(not cm.selected(PROJ), "clicking the Variables page selects nothing (selected %r)" % cm.selected(PROJ))
    check(cm.visible_child(PROJ, QLineEdit, "KnobEditPropertiesName") is None,
          "no property form is offered for the Variables page")
    check(project_param(PROJ, "int1") is None, "nothing was added by the refused drop")
    gt.shot("m247_project_variables_page.png")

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

    gt.section("variables page after edits")
    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is shown")
    yield ("sleep", 300)
    ov = cm.overlay(PROJ)
    if ov is not None:
        accepted = cm.send_drop(ov, QPoint(ov.width() // 2, ov.height() // 2),
                                cm.mime_of(cm.EDITOR_MIME, cm.editor_payload(PROJ, "new", "Float")))
        check(not accepted, "a palette drop on the Variables page is still refused")
    check(project_param(PROJ, "float1") is None, "no knob landed on the Variables page")
    gt.require(cm.set_editing(PROJ, False), "the pencil is available")
    ok = yield ("until", lambda: not cm.is_editing(PROJ), 5.0)
    check(ok, "edit mode ends")
    check(not any(w.isVisible() for w in project_panel().findChildren(QLineEdit, "KnobEditPropertiesName")),
          "no property form remains")

    gt.section("variable rename is one undo step")
    gt.require(show_tab(VARIABLES_TAB), "the Variables tab is shown")
    yield ("sleep", 300)

    def edit_variables_button():
        for b in project_panel().findChildren(QAbstractButton):
            if b.text().replace("&", "") == "Edit variables..." and b.isVisible():
                return b
        return None

    button = edit_variables_button()
    gt.require(button is not None, "the Variables page has its own Edit variables... button")
    button.click()
    ok = yield ("until", lambda: modal_class() == "ManageUserParamsDialog", DIALOG_TIMEOUT_S)
    gt.require(ok, "Edit variables... opened the variables dialog (modal is %r)" % modal_class())
    click_later("ManageUserParamsDialog", "Add...")
    ok = yield ("until", lambda: modal_class() == "AddKnobDialog", DIALOG_TIMEOUT_S)
    gt.require(ok, "the add dialog opened (modal is %r)" % modal_class())
    fill_add_knob_dialog("shots", "Shots", TYPE_TEXT)
    click_later("AddKnobDialog", "OK", "Ok")
    ok = yield ("until", lambda: modal_class() == "ManageUserParamsDialog", DIALOG_TIMEOUT_S)
    gt.require(ok, "the variables dialog is back after adding shots (modal is %r)" % modal_class())
    click_later("ManageUserParamsDialog", "Close")
    ok = yield ("until", lambda: modal() is None, DIALOG_TIMEOUT_S)
    gt.require(ok, "closed the variables dialog")

    shots = project_param(PROJ, "shots")
    gt.require(shots is not None, "shots is a project variable")
    shots.set("/tmp/m247_shots")
    app = cm.natron_app()
    write = app.createNode("Write")
    gt.require(write is not None, "create Write", gt.plugin_problem("Write"))
    filename = write.getParam("filename")
    filename.set("[shots]/plate.####.exr")
    ok = yield ("until", lambda: filename.getValue() == "[shots]/plate.####.exr", 5.0)
    gt.require(ok, "the Write's file spells the variable (%r)" % filename.getValue())

    button = edit_variables_button()
    gt.require(button is not None, "the Edit variables... button is still there")
    button.click()
    ok = yield ("until", lambda: modal_class() == "ManageUserParamsDialog", DIALOG_TIMEOUT_S)
    gt.require(ok, "the variables dialog reopened (modal is %r)" % modal_class())
    tree = modal().findChildren(QTreeWidget)[0]
    found = tree.findItems("shots", Qt.MatchExactly | Qt.MatchRecursive, 0)
    gt.require(len(found) == 1, "the dialog lists shots")
    tree.setCurrentItem(found[0])
    QApplication.processEvents()
    click_later("ManageUserParamsDialog", "Edit...")
    ok = yield ("until", lambda: modal_class() == "AddKnobDialog", DIALOG_TIMEOUT_S)
    gt.require(ok, "the edit dialog opened (modal is %r)" % modal_class())
    fill_add_knob_dialog("footage", "Footage")
    click_later("AddKnobDialog", "OK", "Ok")
    ok = yield ("until", lambda: modal_class() == "ManageUserParamsDialog", DIALOG_TIMEOUT_S)
    gt.require(ok, "the variables dialog is back after the rename (modal is %r)" % modal_class())
    click_later("ManageUserParamsDialog", "Close")
    ok = yield ("until", lambda: modal() is None, DIALOG_TIMEOUT_S)
    gt.require(ok, "closed the variables dialog")

    ok = yield ("until", lambda: filename.getValue() == "[footage]/plate.####.exr", 5.0)
    check(ok, "the Write's file follows the rename (%r)" % filename.getValue())
    check(project_param(PROJ, "footage") is not None and project_param(PROJ, "shots") is None,
          "the variable is now footage")

    gt.require(cm.undo(), "undo")
    ok = yield ("until", lambda: project_param(PROJ, "shots") is not None, 5.0)
    check(ok, "one Ctrl+Z brought the variable name back")
    check(project_param(PROJ, "footage") is None, "footage is gone after the one undo")
    ok = yield ("until", lambda: filename.getValue() == "[shots]/plate.####.exr", 5.0)
    check(ok, "the same undo restored the Write's file (%r)" % filename.getValue())


cm.start(steps())
