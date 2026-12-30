"""Checks the Output Recipes window.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/output_recipes.py

Asserts:
  - Edit > Output Recipes... opens the window, and it fits a 1920x1080 screen;
  - duplicating Lab Print (sRGB) makes "Lab Print (sRGB) copy" in Mine;
  - a synthetic paper ICC imports as the proof profile and its description shows;
  - a 12x18 in print at 300 ppi saves, and after closing and reopening the window the copy still
    has that size and that proof profile, and the shipped recipe is unchanged;
  - with the profile file deleted, the proof profile reads as missing, the proof is off, and the
    recipe can still be saved.

Shot: output_recipes.png (the window with the copy selected).
"""
import os
import struct
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
STORE_TIMEOUT_S = 15.0
SETTLE_MS = 300
WATCHDOG_S = 180

LAB_SRGB_ID = "7586d2ab-eef5-45d6-8da5-5132f2618249"
COPY_NAME = "Lab Print (sRGB) copy"
PAPER_FILE = "GuiTestLustre.icc"
PAPER_DESCRIPTION = "Gui Test Lustre"
ROLE_PROOF = 1


def s15(v):
    return struct.pack(">i", int(round(v * 65536.0)))


def xyz_tag(x, y, z):
    return b"XYZ " + b"\0" * 4 + s15(x) + s15(y) + s15(z)


def desc_tag(text):
    ascii_text = text.encode("ascii") + b"\0"
    return (b"desc" + b"\0" * 4 + struct.pack(">I", len(ascii_text)) + ascii_text +
            b"\0" * 8 + b"\0" * 3 + b"\0" * 67)


def synthetic_rgb_profile(description):
    """A version 2 RGB display profile: sRGB primaries adapted to D50 and gamma 2.2 curves."""
    gamma = b"curv" + b"\0" * 4 + struct.pack(">IH", 1, int(2.2 * 256)) + b"\0" * 2
    tags = [
        (b"desc", desc_tag(description)),
        (b"cprt", b"text" + b"\0" * 4 + b"No copyright, test data\0"),
        (b"wtpt", xyz_tag(0.9642, 1.0, 0.8249)),
        (b"rXYZ", xyz_tag(0.4361, 0.2225, 0.0139)),
        (b"gXYZ", xyz_tag(0.3851, 0.7169, 0.0971)),
        (b"bXYZ", xyz_tag(0.1431, 0.0606, 0.7141)),
        (b"rTRC", gamma),
        (b"gTRC", gamma),
        (b"bTRC", gamma),
    ]
    table_size = 4 + 12 * len(tags)
    offset = 128 + table_size
    table = struct.pack(">I", len(tags))
    data = b""
    for sig, body in tags:
        while len(body) % 4:
            body += b"\0"
        table += sig + struct.pack(">II", offset + len(data), len(body))
        data += body
    size = 128 + table_size + len(data)
    header = (struct.pack(">I", size) + b"\0" * 4 + struct.pack(">I", 0x02100000) + b"mntr" + b"RGB " +
              b"XYZ " + b"\0" * 12 + b"acsp" + b"\0" * 4 + b"\0" * 4 + b"\0" * 8 + b"\0" * 8 +
              struct.pack(">I", 0) + s15(0.9642) + s15(1.0) + s15(0.8249) + b"\0" * 4 + b"\0" * 16 +
              b"\0" * 28)
    assert len(header) == 128
    return header + table + data


try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import Q_ARG, QMetaObject, Qt
    from PySide6.QtGui import QAction, QGuiApplication
    from PySide6.QtWidgets import (QCheckBox, QComboBox, QDoubleSpinBox, QLabel, QLineEdit, QPushButton,
                                   QSpinBox)

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # PySide frees a child wrapper with its parent wrapper, so every widget the script looks up is
    # kept referenced while its window is open.
    _held = []

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def dialogs():
        return [w for w in gt.widgets_of("OutputRecipeDialog") if w.isVisible()]

    def idle(dlg):
        return not dlg.property("busy")

    def child(dlg, cls, name):
        w = dlg.findChild(cls, name)
        require(w is not None, "the window has %s" % name)
        _held.append(w)
        return w

    def open_dialog(action):
        action.trigger()
        ok = yield ("until", lambda: bool(dialogs()) and idle(dialogs()[0]), STORE_TIMEOUT_S)
        require(ok, "Output Recipes... opens the window and loads the recipes")
        dlg = dialogs()[0]
        _held.append(dlg)
        return dlg

    def call(dlg, method, *args):
        QMetaObject.invokeMethod(dlg, method, Qt.DirectConnection, *args)

    def steps():
        ok = yield ("until", lambda: bool(gui_widgets()), STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gui = gui_widgets()[0]
        _held.append(gui)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("Window")
        action = gui.findChild(QAction, "actionOutputRecipes")
        require(action is not None, "the Edit menu has Output Recipes...")
        _held.append(action)
        check(action.text() == "Output Recipes...", "the menu item reads Output Recipes... (%r)" % action.text())
        dlg = yield from open_dialog(action)
        frame = dlg.frameGeometry()
        check(frame.width() <= 1920 and frame.height() <= 1080,
              "the window fits 1920x1080 (%dx%d)" % (frame.width(), frame.height()))
        screen = QGuiApplication.primaryScreen().availableGeometry()
        report("NOTE screen %dx%d" % (screen.width(), screen.height()))

        gt.section("Duplicate")
        call(dlg, "selectRecipe", Q_ARG(str, LAB_SRGB_ID))
        check(dlg.property("currentRecipeId") == LAB_SRGB_ID, "Lab Print (sRGB) is selected")
        save = child(dlg, QPushButton, "saveButton")
        check(save.text() == "Save Copy", "a shipped recipe saves as a copy (%r)" % save.text())
        child(dlg, QPushButton, "duplicateButton").click()
        ok = yield ("until", lambda: idle(dlg), STORE_TIMEOUT_S)
        require(ok and not dlg.property("lastError"), "Duplicate finishes", dlg.property("lastError"))
        copy_id = dlg.property("currentRecipeId")
        check(copy_id and copy_id != LAB_SRGB_ID, "the copy is selected (%r)" % copy_id)
        name = child(dlg, QLineEdit, "name")
        check(name.text() == COPY_NAME, "the copy is named %r (%r)" % (COPY_NAME, name.text()))

        gt.section("Proof profile")
        icc_path = os.path.join(gt.OUT, PAPER_FILE)
        with open(icc_path, "wb") as f:
            f.write(synthetic_rgb_profile(PAPER_DESCRIPTION))
        call(dlg, "importProfileForRole", Q_ARG(str, icc_path), Q_ARG(int, ROLE_PROOF))
        ok = yield ("until", lambda: idle(dlg), STORE_TIMEOUT_S)
        require(ok and not dlg.property("lastError"), "the synthetic ICC imports", dlg.property("lastError"))
        proof = child(dlg, QComboBox, "proofProfile")
        check(PAPER_FILE in proof.currentText(), "the proof profile is the imported file (%r)" % proof.currentText())
        info = child(dlg, QLabel, "proofProfileInfo")
        check(PAPER_DESCRIPTION in info.text(), "the proof profile's description shows (%r)" % info.text())
        check("Paper white" in info.text(), "the proof profile's paper white shows")
        stored_path = proof.itemData(proof.currentIndex(), Qt.ToolTipRole)
        check(bool(stored_path) and os.path.isfile(stored_path), "the profile is kept in the store (%r)" % stored_path)

        gt.section("Print size")
        size_mode = child(dlg, QComboBox, "sizeMode")
        size_mode.setCurrentIndex(size_mode.findData(0))
        unit = child(dlg, QComboBox, "printUnit")
        unit.setCurrentIndex(unit.findData(0))
        child(dlg, QDoubleSpinBox, "printWidth").setValue(12.0)
        child(dlg, QDoubleSpinBox, "printHeight").setValue(18.0)
        child(dlg, QDoubleSpinBox, "ppi").setValue(300.0)
        check(save.isEnabled() and save.text() == "Save", "the copy saves in place (%r)" % save.text())
        save.click()
        ok = yield ("until", lambda: idle(dlg), STORE_TIMEOUT_S)
        require(ok and not dlg.property("lastError"), "Save finishes", dlg.property("lastError"))
        gt.shot("output_recipes.png")

        gt.section("Reopen")
        dlg.close()
        del _held[:]
        _held.extend([gui, action])
        yield ("until", lambda: not dialogs(), STORE_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        dlg = yield from open_dialog(action)
        call(dlg, "selectRecipe", Q_ARG(str, copy_id))
        require(dlg.property("currentRecipeId") == copy_id, "the copy is still listed after reopening")
        check(child(dlg, QLineEdit, "name").text() == COPY_NAME, "the copy keeps its name")
        check(child(dlg, QComboBox, "sizeMode").currentData() == 0, "the copy keeps Print Size")
        check(abs(child(dlg, QDoubleSpinBox, "printWidth").value() - 12.0) < 1e-6, "Print Width is 12")
        check(abs(child(dlg, QDoubleSpinBox, "printHeight").value() - 18.0) < 1e-6, "Print Height is 18")
        check(abs(child(dlg, QDoubleSpinBox, "ppi").value() - 300.0) < 1e-6, "PPI is 300")
        proof = child(dlg, QComboBox, "proofProfile")
        check(PAPER_FILE in proof.currentText(), "the copy keeps its proof profile (%r)" % proof.currentText())
        call(dlg, "selectRecipe", Q_ARG(str, LAB_SRGB_ID))
        check(child(dlg, QComboBox, "proofProfile").currentData() == "none",
              "the shipped recipe still has no proof profile")
        check(child(dlg, QLineEdit, "name").text() == "Lab Print (sRGB)", "the shipped recipe keeps its name")

        gt.section("Missing profile")
        os.remove(stored_path)
        call(dlg, "refresh")
        ok = yield ("until", lambda: idle(dlg), STORE_TIMEOUT_S)
        require(ok, "the window refreshes")
        call(dlg, "selectRecipe", Q_ARG(str, copy_id))
        info = child(dlg, QLabel, "proofProfileInfo")
        check("missing" in info.text() and PAPER_FILE in info.text(),
              "the proof profile reads as missing, by name (%r)" % info.text())
        status = child(dlg, QLabel, "status")
        check("proof is off" in status.text(), "the window says the proof is off (%r)" % status.text())
        check(child(dlg, QPushButton, "saveButton").isEnabled(), "a recipe with a missing proof profile can still be saved")

        dlg.close()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
