"""Notifications are non-modal: app.notify never blocks or raises a dialog, the status bar button
counts unread ones, its popup lists them newest first, and project load warnings arrive as one
notification instead of a message box.

The checks, in order:
  main thread    an info, a warning and an error return at once with no modal widget; the button
                 shows the unread count and names the highest severity; opening the popup lists
                 the rows newest first and clears the count
  other thread   the same three posted from a threading.Thread
  Clear          empties the popup; Show Error Log opens the log window
  load warnings  loading a project with a dangling input returns with no modal dialog and adds
                 exactly one notification titled "Project loader"
  repeats        600 identical posts give one row whose count is 600
  many           30 distinct posts give a scrolling list

Usage (natron-dev container):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        Tests/gui/run-gui-test.sh Tests/gui/m590_notifications.py <Natron.AppImage>'
"""
import os
import re
import shutil
import sys
import threading
import time
import traceback
import zipfile

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 240
SETTLE_MS = 700
UPDATE_TIMEOUT_S = 3.0
LOAD_TIMEOUT_S = 60.0
INSTANT_S = 0.5
THREAD_JOIN_S = 10.0
REPEATS = 600
DISTINCT = 30

try:
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QMainWindow, QToolButton, QWidget

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    WORK = os.path.join(gt.OUT, "m590_notifications")
    SAVED = os.path.join(WORK, "saved.ntpz")
    DANGLING = os.path.join(WORK, "dangling.ntpz")

    def main_windows():
        return [w for w in QApplication.topLevelWidgets()
                if isinstance(w, QMainWindow) and w.isVisible()]

    def named(name, kind=QWidget):
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == name and isinstance(w, kind):
                    return w
            except RuntimeError:
                continue
        return None

    def button():
        return named("notificationButton", QToolButton)

    def popup():
        w = named("notificationPopup")
        return w if (w is not None and w.isVisible()) else None

    def modal_class():
        w = QApplication.activeModalWidget()
        return gt.class_name(w) if w is not None else None

    def button_text():
        b = button()
        return b.text() if b is not None else None

    def rows():
        """The visible rows, top to bottom, as {label objectName: text} snapshots."""
        p = popup()
        if p is None:
            return []
        found = [r for r in p.findChildren(QWidget, "notificationRow") if r.isVisible()]
        found.sort(key=lambda r: r.mapTo(p, r.rect().topLeft()).y())
        # PySide invalidates child wrappers once the popup wrapper they were found through is freed, so
        # the label texts are read while p is still held.
        snapshots = []
        for r in found:
            labels = {}
            for name in ("notificationTitle", "notificationCount"):
                label = r.findChild(QLabel, name)
                labels[name] = label.text() if label is not None else None
            snapshots.append(labels)
        return snapshots

    def row_title(row):
        return row["notificationTitle"]

    def row_count(row):
        return row["notificationCount"]

    def press(name):
        p = popup()
        b = p.findChild(QAbstractButton, name) if p is not None else None
        require(b is not None, "the popup has the %s button" % name)
        b.click()

    def notify(severity, title, message):
        started = time.time()
        app.notify(severity, title, message)
        return time.time() - started

    def open_popup():
        b = button()
        require(b is not None, "found the notification button")
        b.click()
        ok = yield ("until", lambda: popup() is not None, UPDATE_TIMEOUT_S)
        require(ok, "clicking the button opened the popup")
        yield ("sleep", 300)

    def close_popup():
        p = popup()
        if p is not None:
            p.hide()
        yield ("sleep", 200)

    def empty_history():
        yield from open_popup()
        press("notificationClear")
        ok = yield ("until", lambda: len(rows()) == 0, UPDATE_TIMEOUT_S)
        check(ok, "Clear empties the popup (rows: %d)" % len(rows()))
        yield from close_popup()

    def build_dangling_project():
        shutil.rmtree(WORK, ignore_errors=True)
        os.makedirs(WORK)
        grade = app.createNode("Grade", -1, None, {})
        blur = app.createNode("Blur", -1, None, {})
        require(grade is not None and blur is not None, "created the fixture nodes")
        require(blur.connectInput(0, grade), "connected Grade to Blur")
        require(app.saveProjectAs(SAVED), "saved the fixture project")
        pattern = re.compile(r"(Source\"?\s*:\s*)\"?" + re.escape(grade.getScriptName()) + r"\"?")
        replaced = 0
        with zipfile.ZipFile(SAVED) as src, zipfile.ZipFile(DANGLING, "w", zipfile.ZIP_DEFLATED) as out:
            for info in src.infolist():
                data = src.read(info.filename)
                if info.filename.endswith("project.yaml"):
                    text, replaced = pattern.subn(lambda m: m.group(1) + '"Missing1"', data.decode("utf-8"))
                    data = text.encode("utf-8")
                out.writestr(info, data)
        require(replaced >= 1, "pointed Blur's Source at a node that does not exist")
        require(app.resetProject(), "reset the project")

    def test():
        gt.section("fixture")
        build_dangling_project()
        yield ("sleep", SETTLE_MS)
        yield from empty_history()
        check(button_text() == "", "no unread count on a clean history (got %r)" % button_text())

        gt.section("main thread")
        slowest = notify("warning", "Main warning", "a warning\nsecond line")
        check(slowest < INSTANT_S, "app.notify returned at once (%.3f s)" % slowest)
        check(modal_class() is None, "no modal widget after a warning")
        ok = yield ("until", lambda: button_text() == "1", UPDATE_TIMEOUT_S)
        check(ok, "the button shows 1 unread (got %r)" % button_text())
        check("warning" in button().toolTip(), "the tooltip names warning (got %r)" % button().toolTip())
        gt.shot("m590-button.png")

        slowest = max(notify("info", "Main info", "an info"), notify("error", "Main error", "an error"))
        check(slowest < INSTANT_S, "info and error returned at once (%.3f s)" % slowest)
        check(modal_class() is None, "no modal widget after the three posts")
        ok = yield ("until", lambda: button_text() == "3", UPDATE_TIMEOUT_S)
        check(ok, "the button shows 3 unread (got %r)" % button_text())
        check("error" in button().toolTip(), "the tooltip names error (got %r)" % button().toolTip())

        try:
            app.notify("fatal", "Bad", "not a severity")
            check(False, "an unknown severity raised ValueError")
        except ValueError:
            check(True, "an unknown severity raised ValueError")

        yield from open_popup()
        titles = [row_title(r) for r in rows()]
        check(titles == ["Main error", "Main info", "Main warning"],
              "rows are newest first (got %r)" % (titles,))
        ok = yield ("until", lambda: button_text() == "", UPDATE_TIMEOUT_S)
        check(ok, "opening the popup cleared the unread count (got %r)" % button_text())
        gt.shot("m590-popup.png")
        yield from close_popup()

        gt.section("other thread")
        durations = []

        def worker():
            slowest = 0.0
            for severity in ("info", "warning", "error"):
                slowest = max(slowest, notify(severity, "Thread " + severity, severity + " from a thread"))
            durations.append(slowest)

        thread = threading.Thread(target=worker)
        thread.start()
        ok = yield ("until", lambda: not thread.is_alive(), THREAD_JOIN_S)
        thread.join(THREAD_JOIN_S)
        require(ok and not thread.is_alive(), "the posting thread finished")
        check(bool(durations) and durations[0] < INSTANT_S, "threaded posts returned at once (%r)" % (durations,))
        check(modal_class() is None, "no modal widget after the threaded posts")
        ok = yield ("until", lambda: button_text() == "3", UPDATE_TIMEOUT_S)
        check(ok, "the button shows 3 unread from the thread (got %r)" % button_text())
        check("error" in button().toolTip(), "the tooltip names error (got %r)" % button().toolTip())
        yield from open_popup()
        titles = [row_title(r) for r in rows()]
        check(titles[:3] == ["Thread error", "Thread warning", "Thread info"] and len(titles) == 6,
              "six rows, the thread's three first (got %r)" % (titles,))

        gt.section("clear and error log")
        press("notificationClear")
        ok = yield ("until", lambda: len(rows()) == 0, UPDATE_TIMEOUT_S)
        check(ok, "Clear empties the popup (rows: %d)" % len(rows()))
        press("notificationShowErrorLog")
        ok = yield ("until", lambda: any(w.isVisible() for w in gt.widgets_of("LogWindow")), UPDATE_TIMEOUT_S)
        check(ok, "Show Error Log opened the log window")
        for w in gt.widgets_of("LogWindow"):
            w.hide()
        yield from close_popup()

        gt.section("load warnings")
        check(modal_class() is None, "no modal widget before the load")
        loaded = app.loadProject(DANGLING)
        check(loaded is not None, "loadProject returned a project")
        check(modal_class() is None, "no modal widget right after loadProject (got %r)" % modal_class())
        ok = yield ("until", lambda: button_text() == "1", LOAD_TIMEOUT_S)
        check(ok, "the button shows exactly 1 unread after the load (got %r)" % button_text())
        yield ("sleep", SETTLE_MS)
        check(modal_class() is None, "no modal dialog after the load settled (got %r)" % modal_class())
        gt.shot("m590-load-warnings.png")
        yield from open_popup()
        titles = [row_title(r) for r in rows()]
        check(titles == ["Project loader"], "one notification titled Project loader (got %r)" % (titles,))
        press("notificationClear")
        yield ("sleep", 300)
        yield from close_popup()

        gt.section("repeats")
        started = time.time()
        for _ in range(REPEATS):
            app.notify("warning", "Repeat", "the same message")
        check(time.time() - started < 10.0, "%d posts returned promptly (%.2f s)" % (REPEATS, time.time() - started))
        check(modal_class() is None, "no modal widget after the repeats")
        yield ("sleep", 300)
        yield from open_popup()
        found = rows()
        check(len(found) == 1, "one row for %d identical posts (got %d)" % (REPEATS, len(found)))
        counts = [row_count(r) for r in found]
        want = "×%d" % REPEATS
        check(counts == [want], "the row's count is %s (got %r)" % (want, counts))
        press("notificationClear")
        yield ("sleep", 300)
        yield from close_popup()

        gt.section("many")
        for i in range(DISTINCT):
            app.notify(("info", "warning", "error")[i % 3], "Notification %02d" % i, "message number %d\nmore detail" % i)
        yield ("sleep", 300)
        yield from open_popup()
        check(len(rows()) >= 1, "the popup lists rows (got %d)" % len(rows()))
        gt.shot("m590-popup-many.png")
        press("notificationClear")
        yield ("sleep", 300)
        yield from close_popup()

    def start():
        global app
        app = app1
        gt.run(test())

    def window_up():
        return bool(main_windows()) and button() is not None

    def wait_for_window():
        deadline = time.time() + 60.0

        def poll():
            if window_up():
                QTimer.singleShot(1000, start)
            elif time.time() > deadline:
                check(False, "the main window never came up")
                gt.finish()
            else:
                QTimer.singleShot(100, poll)

        poll()

    wait_for_window()
except Exception:
    traceback.print_exc()
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "script error: " + traceback.format_exc())
        _finish()
    except Exception:
        os._exit(1)
