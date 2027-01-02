"""The lens browser's patent and reconstructed designs: the Patents and Reconstructions filter lists
only lenses tagged "(patent)" or "(reconstruction)" and the two database lenses that also go by a cine
lens's name, which carry no tag, and a vintage, a Zeiss and an anamorphic lens each
show their cross-section and the details that say where the design came from. A reconstruction's details
say it is not the manufacturer's prescription. OK writes the last lens into the node's lens knob.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m478_patent_lenses.py <Natron>

Shots: m478_patent_vintage.png, m478_patent_zeiss.png and m478_patent_anamorphic.png (the browser
filtered to patent designs with that lens selected).
Results and screenshots go where Tests/gui/run-gui-test.sh puts them; see guitest.py.
"""
import os
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 180
SETTLE_MS = 700
SCREEN = (1920, 1080)
PLUGIN_LENS = "ZDefocus"
MIN_PATENT_LENSES = 95
FILTER_YES = 1
TAGS = ("(patent)", "(reconstruction)")
RENAMED = {"Canon/Canon K35 24mm T1.5": "Canon K35 24mm T1.5", "Canon/Canon K35 50mm T1.3": "Canon K35 50mm T1.3"}
NOT_THE_MAKERS = "not the manufacturer's prescription"
LENSES = (
    ("vintage", "Voigtlander/petzval-portrait-100mm-f3.4", "(patent)", "likely", "No"),
    ("zeiss", "Zeiss/master-prime-50mm-t1.3", "(patent)", "likely", "No"),
    ("anamorphic", "Atlas/orion-40mm-t2", "(reconstruction)", "reconstructed", "Yes"),
)

try:
    import faulthandler
    import html
    import re

    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import (QApplication, QComboBox, QDialogButtonBox, QLabel, QTableView,
                                   QTabWidget, QWidget)

    import guitest as gt
    from guitest import check, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def browser():
        shown = [w for w in gt.widgets_of("LensBrowser") if w.isVisible()]
        return shown[0] if shown else None

    def child(dialog, kind, name):
        found = dialog.findChild(kind, name)
        require(found is not None, "the browser has its %s widget" % name)
        return found

    def listed(table, role):
        model = table.model()
        return [str(model.index(r, 0).data(role)) for r in range(model.rowCount())]

    def plain(rich):
        return " ".join(html.unescape(re.sub(r"<[^>]*>", " ", rich)).split())

    def steps():
        node = app.createNode(PLUGIN_LENS, -1, None, {})
        require(node is not None, "create " + PLUGIN_LENS, gt.plugin_problem(PLUGIN_LENS))
        lens = node.getParam("lens")
        node.getParam("lensModel").set("database")
        yield ("sleep", SETTLE_MS)

        gt.section("open")
        node.getParam("lensBrowse").trigger()
        ok = yield ("until", lambda: browser() is not None, POLL_TIMEOUT_S)
        require(ok, "the lens browser opens from the Browse button")
        dialog = browser()
        frame = dialog.frameGeometry()
        check(frame.width() <= SCREEN[0] and frame.height() <= SCREEN[1],
              "the browser fits %dx%d: %dx%d" % (SCREEN[0], SCREEN[1], frame.width(), frame.height()))
        table = child(dialog, QTableView, "lensTable")
        details = child(dialog, QLabel, "lensDetails")
        tabs = child(dialog, QTabWidget, "lensPreviews")
        diagram = child(dialog, QWidget, "lensDiagram")
        patents = child(dialog, QComboBox, "patentFilter")
        tabs.setCurrentWidget(diagram)
        total = table.model().rowCount()

        gt.section("filter")
        patents.setCurrentIndex(FILTER_YES)
        QApplication.processEvents()
        check(patents.currentText() == "Yes", "the patent filter is set to Yes: %r" % patents.currentText())
        names = listed(table, Qt.DisplayRole)
        ids = listed(table, Qt.UserRole)
        check(MIN_PATENT_LENSES <= len(ids) < total,
              "the filter leaves the patent designs: %d of %d lenses" % (len(ids), total))
        untagged = {i: n for i, n in zip(ids, names) if not n.endswith(TAGS)}
        check(untagged == RENAMED, "every listed lens but the renamed ones is tagged: %r" % sorted(untagged.values())[:5])

        drawn = {}
        for kind, lens_id, tag, confidence, anamorphic in LENSES:
            gt.section(kind)
            if not check(lens_id in ids, "the filtered browser lists %s" % lens_id):
                continue
            row = ids.index(lens_id)
            check(names[row].endswith(tag), "%s is tagged %s: %r" % (lens_id, tag, names[row]))
            table.selectRow(row)
            table.scrollTo(table.model().index(row, 0))
            yield ("sleep", SETTLE_MS)
            text = plain(details.text())
            check(lens_id in text, "the details describe %s" % lens_id)
            check("Error" not in text, "%s loads without an error" % lens_id)
            check("Confidence %s" % confidence in text, "%s shows its confidence, %s" % (lens_id, confidence))
            check("Anamorphic %s" % anamorphic in text, "%s shows Anamorphic %s" % (lens_id, anamorphic))
            check("Character" in text and "Sources" in text, "%s shows its character and sources" % lens_id)
            check((NOT_THE_MAKERS in text) == (tag == "(reconstruction)"),
                  "%s says it is not the maker's design only if it is a reconstruction" % lens_id)
            drawn[lens_id] = diagram.grab().toImage()
            check(not drawn[lens_id].isNull(), "%s draws its cross-section" % lens_id)
            gt.shot("m478_patent_%s.png" % kind)

        images = list(drawn.values())
        check(all(a != b for i, a in enumerate(images) for b in images[i + 1:]),
              "the lenses' cross-sections differ from each other")

        gt.section("confirm")
        chosen = LENSES[-1][1]
        buttons = dialog.findChild(QDialogButtonBox)
        require(buttons is not None, "the browser has OK and Cancel")
        buttons.button(QDialogButtonBox.Ok).click()
        ok = yield ("until", lambda: browser() is None, POLL_TIMEOUT_S)
        check(ok, "OK closes the browser")
        check(lens.get() == chosen, "the lens knob holds the chosen id: %r" % lens.get())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
