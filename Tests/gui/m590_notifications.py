"""Notifications are non-modal: app.notify never blocks, raises a dialog or takes the focus. Each one
appears by itself as a card floating over the bottom right corner of the main window, and the status
bar button counts the unread ones and shows the history as the same cards.

The checks, in order:
  toasts         a post shows a card with nothing clicked, the focus stays in the text field it was
                 in, and the unread count and highest severity show on the button; three cards stack
                 newest at the bottom and the window beneath is reachable between them
  time out       info and warning leave after a while, still unread, and errors stay; hovering holds
                 a card; a long message is cut until Show More is clicked
  limit          never more than 4 toasts; one that times out makes room before an error does
  other thread   posts from a threading.Thread return at once and show cards
  history        the button shows and hides it, Escape hides it, opening it clears the unread count,
                 a new post joins it; Clear All and Show Error Log work
  actions        a card shows a button per action and none without; malformed actions raise
                 TypeError and post nothing; a card's close button removes it from the history;
                 an action button runs its callback, and a callback that raises posts an error
  load warnings  loading a project with a dangling input returns with no modal dialog and adds
                 exactly one notification titled "Project loader", whose Show Error Log action
                 opens the log window
  repeats        600 identical posts give one card whose count is 600
  many           30 distinct posts give a history that the mouse wheel moves through
  messages       the history's Messages button opens the Messages panel, which still lists what Clear
                 All took from the history; its Clear empties it; info, warning and error posts show
                 as rows newest first with their repeat count, and stay after Clear All; the
                 severity and text filters narrow the rows; a post from a thread shows at once; its
                 Show Error Log opens the log window; the panel fits inside the window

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
MAX_TOASTS = 4
# Long enough that no toast leaves during a check that is not about time outs.
HELD_MS = 120000
SHORT_MS = 1500

try:
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication, QLineEdit
    import shiboken6

    import guitest as gt
    from guitest import check, require
    import notification_common as nc

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    WORK = os.path.join(gt.OUT, "m590_notifications")
    SAVED = os.path.join(WORK, "saved.ntpz")
    DANGLING = os.path.join(WORK, "dangling.ntpz")

    def modal_class():
        w = QApplication.activeModalWidget()
        return gt.class_name(w) if w is not None else None

    def notify(severity, title, message, actions=None):
        started = time.time()
        if actions is None:
            app.notify(severity, title, message)
        else:
            app.notify(severity, title, message, actions)
        return time.time() - started

    def log_window_shown():
        return any(w.isVisible() for w in gt.widgets_of("LogWindow"))

    def hide_log_windows():
        for w in gt.widgets_of("LogWindow"):
            w.hide()

    def shows(*wanted):
        """Waits for the cards on screen to be exactly those titled wanted, top to bottom."""
        ok = yield ("until", lambda: nc.titles() == list(wanted), UPDATE_TIMEOUT_S)
        return ok

    def unread(wanted):
        ok = yield ("until", lambda: nc.unread_text() == wanted, UPDATE_TIMEOUT_S)
        return ok

    def focus_a_text_field():
        """Puts the focus in a text field of the main window and returns its address."""
        window = nc.main_window()
        for edit in window.findChildren(QLineEdit):
            if edit.isVisible() and edit.isEnabled():
                edit.setFocus()
                if focused_address() == shiboken6.getCppPointer(edit)[0]:
                    return focused_address()
        return None

    def focused_address():
        window = nc.main_window()
        w = window.focusWidget()
        return shiboken6.getCppPointer(w)[0] if w is not None else None

    def notification_ui_in_gaps():
        """Per gap between two stacked cards, the notification widget found there, or None."""
        window = nc.main_window()
        rects = [c["rect"] for c in nc.cards()]
        found = []
        for above, below in zip(rects, rects[1:]):
            point = above.center()
            point.setY((above.bottom() + below.top()) // 2)
            hit = None
            w = window.childAt(point)
            while w is not None and w is not window:
                if w.objectName().startswith("notification"):
                    hit = w.objectName()
                w = w.parentWidget()
            found.append(hit)
        return found

    def empty_history():
        yield from nc.clear_history()
        check(nc.cards() == [], "no card is left (got %r)" % nc.titles())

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
        check(nc.unread_text() == "", "no unread count on a clean history (got %r)" % nc.unread_text())
        nc.set_timeouts(HELD_MS, HELD_MS)

        gt.section("toasts")
        focused = focus_a_text_field()
        require(focused is not None, "a text field of the main window has the focus")
        slowest = notify("info", "Main info", "an info")
        check(slowest < INSTANT_S, "app.notify returned at once (%.3f s)" % slowest)
        check(modal_class() is None, "no modal widget after an info")
        ok = yield from shows("Main info")
        check(ok, "the card appeared with nothing clicked (got %r)" % nc.titles())
        check(not nc.history_shown(), "the history stays closed")
        yield ("sleep", SETTLE_MS)
        check(focused_address() == focused, "the focus stayed in the text field")
        ok = yield from unread("1")
        check(ok, "the button shows 1 unread (got %r)" % nc.unread_text())
        check("information" in nc.button_tooltip(), "the tooltip names information (got %r)" % nc.button_tooltip())
        gt.shot("m590-toast-single.png")

        slowest = max(notify("warning", "Main warning", "a warning\nsecond line"),
                      notify("error", "Main error", "an error"))
        check(slowest < INSTANT_S, "warning and error returned at once (%.3f s)" % slowest)
        check(modal_class() is None, "no modal widget after the three posts")
        ok = yield from shows("Main info", "Main warning", "Main error")
        check(ok, "three cards, newest at the bottom (got %r)" % nc.titles())
        ok = yield from unread("3")
        check(ok, "the button shows 3 unread (got %r)" % nc.unread_text())
        check("error" in nc.button_tooltip(), "the tooltip names error (got %r)" % nc.button_tooltip())
        yield ("sleep", SETTLE_MS)
        check(focused_address() == focused, "the focus is still in the text field")
        check(all(c["close"] and c["actions"] == [] for c in nc.cards()),
              "each card has a close button and no action buttons")
        rects = [c["rect"] for c in nc.cards()]
        check(all(a.bottom() < b.top() for a, b in zip(rects, rects[1:])), "the cards do not touch (%r)" % (rects,))
        gaps = notification_ui_in_gaps()
        check(gaps == [None, None], "the window is reachable between the cards (got %r)" % (gaps,))
        gt.shot("m590-toast-stack.png")

        try:
            app.notify("fatal", "Bad", "not a severity")
            check(False, "an unknown severity raised ValueError")
        except ValueError:
            check(True, "an unknown severity raised ValueError")
        yield from empty_history()

        gt.section("time out")
        nc.set_timeouts(SHORT_MS, SHORT_MS)
        notify("error", "Stays", "an error")
        notify("info", "Leaves first", "an info")
        notify("warning", "Leaves too", "a warning")
        ok = yield from shows("Stays", "Leaves first", "Leaves too")
        check(ok, "the three cards are shown (got %r)" % nc.titles())
        ok = yield ("until", lambda: nc.titles() == ["Stays"], SHORT_MS / 1000.0 + UPDATE_TIMEOUT_S)
        check(ok, "info and warning left and the error stayed (got %r)" % nc.titles())
        yield ("sleep", SHORT_MS)
        check(nc.titles() == ["Stays"], "the error is still there later (got %r)" % nc.titles())
        check(nc.unread_text() == "3", "the cards that left are still unread (got %r)" % nc.unread_text())

        notify("info", "Hovered", "held by the mouse")
        ok = yield ("until", lambda: "Hovered" in nc.titles(), UPDATE_TIMEOUT_S)
        require(ok, "the card to hover is shown")
        require(nc.hover("Hovered", True), "the mouse entered the card")
        yield ("sleep", 2 * SHORT_MS)
        check("Hovered" in nc.titles(), "a hovered card stays past its time (got %r)" % nc.titles())
        require(nc.hover("Hovered", False), "the mouse left the card")
        yield ("sleep", SHORT_MS // 3)
        check("Hovered" in nc.titles(), "its time starts again when the mouse leaves (got %r)" % nc.titles())
        ok = yield ("until", lambda: "Hovered" not in nc.titles(), SHORT_MS / 1000.0 + UPDATE_TIMEOUT_S)
        check(ok, "it leaves after that (got %r)" % nc.titles())
        yield from empty_history()
        nc.set_timeouts(HELD_MS, HELD_MS)

        notify("info", "Long", "\n".join("line %d" % i for i in range(20)))
        ok = yield from shows("Long")
        require(ok, "the long message is shown")
        yield ("sleep", SETTLE_MS)
        cut = nc.cards()[0]["rect"].height()
        check(nc.press_in_card("Long", "notificationToastMore"), "clicked Show More")
        yield ("sleep", SETTLE_MS)
        full = nc.cards()[0]["rect"].height()
        check(full > 1.5 * cut, "Show More shows the whole message (height %d -> %d)" % (cut, full))
        check(nc.press_in_card("Long", "notificationToastMore"), "clicked Show Less")
        yield ("sleep", SETTLE_MS)
        check(nc.cards()[0]["rect"].height() == cut, "Show Less cuts it again")
        yield from empty_history()

        gt.section("limit")
        steps = [("error", "E1", ["E1"]),
                 ("info", "I1", ["E1", "I1"]),
                 ("warning", "W1", ["E1", "I1", "W1"]),
                 ("error", "E2", ["E1", "I1", "W1", "E2"]),
                 ("error", "E3", ["E1", "W1", "E2", "E3"]),
                 ("error", "E4", ["E1", "E2", "E3", "E4"]),
                 ("error", "E5", ["E2", "E3", "E4", "E5"])]
        most = 0
        for severity, title, wanted in steps:
            notify(severity, title, "message of " + title)
            for _ in range(4):
                yield ("sleep", 40)
                most = max(most, len(nc.cards()))
            ok = yield from shows(*wanted)
            check(ok, "after %s the toasts are %r (got %r)" % (title, wanted, nc.titles()))
        check(most <= MAX_TOASTS, "never more than %d toasts (saw %d)" % (MAX_TOASTS, most))
        yield from nc.open_history()
        check(nc.titles() == [title for _, title, _ in steps],
              "the ones pushed out are in the history (got %r)" % nc.titles())
        yield from empty_history()

        notify("info", "Held", "kept by the mouse at the limit")
        ok = yield from shows("Held")
        require(ok, "the card to hover is shown")
        require(nc.hover("Held", True), "the mouse entered the card")
        for title in ("H1", "H2", "H3", "H4"):
            notify("error", title, "message of " + title)
        ok = yield from shows("Held", "H2", "H3", "H4")
        check(ok, "a full stack keeps the hovered card and drops the oldest other one (got %r)" % nc.titles())
        require(nc.hover("Held", False), "the mouse left the card")
        yield from empty_history()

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
        ok = yield from shows("Thread info", "Thread warning", "Thread error")
        check(ok, "the thread's three cards appeared (got %r)" % nc.titles())
        ok = yield from unread("3")
        check(ok, "the button shows 3 unread from the thread (got %r)" % nc.unread_text())

        gt.section("history")
        yield from nc.open_history()
        check(nc.titles() == ["Thread info", "Thread warning", "Thread error"],
              "the history lists them newest at the bottom (got %r)" % nc.titles())
        ok = yield from unread("")
        check(ok, "opening the history cleared the unread count (got %r)" % nc.unread_text())
        notify("info", "Joins", "posted while the history is open")
        ok = yield from shows("Thread info", "Thread warning", "Thread error", "Joins")
        check(ok, "a new post joins the open history (got %r)" % nc.titles())
        yield ("sleep", SETTLE_MS)
        gt.shot("m590-history.png")
        yield from nc.close_history()
        check(nc.cards() == [], "hiding the history takes its cards away (got %r)" % nc.titles())
        yield from nc.open_history()
        check(len(nc.cards()) == 4, "it lists them again (got %r)" % nc.titles())
        nc.press_escape()
        ok = yield ("until", lambda: not nc.history_shown() and nc.cards() == [], UPDATE_TIMEOUT_S)
        check(ok, "Escape hides the history")
        yield from nc.open_history()
        check(nc.press_history_button("notificationHistoryClear"), "clicked Clear All")
        ok = yield ("until", lambda: nc.cards() == [] and nc.empty_card_shown(), UPDATE_TIMEOUT_S)
        check(ok, "Clear All leaves only the No Notifications card (cards: %r)" % nc.titles())
        check(nc.press_history_button("notificationHistoryLog"), "clicked Show Error Log")
        ok = yield ("until", log_window_shown, UPDATE_TIMEOUT_S)
        check(ok, "Show Error Log opened the log window")
        hide_log_windows()
        yield from nc.close_history()
        check(not nc.empty_card_shown(), "the No Notifications card goes with the history")

        gt.section("actions")
        ran = []

        def retry():
            ran.append("retry")

        def broken():
            raise RuntimeError("broken action")

        slowest = notify("warning", "With actions", "a notification with two follow-up actions",
                         [("Retry", retry), ("Broken", broken)])
        slowest = max(slowest, notify("info", "Without actions", "a notification with none"))
        slowest = max(slowest, notify("error", "To dismiss", "closed with its close button", []))
        check(slowest < INSTANT_S, "posts with and without actions returned at once (%.3f s)" % slowest)
        check(modal_class() is None, "no modal widget after the posts with actions")
        for bad in ("not a list", [("Only a label",)], [(1, retry)], [("Label", "not callable")], ["not a tuple"]):
            try:
                app.notify("info", "Bad actions", "malformed", bad)
                check(False, "malformed actions %r raised TypeError" % (bad,))
            except TypeError:
                check(True, "malformed actions %r raised TypeError" % (bad,))
        ok = yield from unread("3")
        check(ok, "the malformed posts added nothing (unread %r)" % nc.unread_text())
        ok = yield from shows("With actions", "Without actions", "To dismiss")
        check(ok, "three cards, none from the malformed posts (got %r)" % nc.titles())
        found = dict((c["notificationTitle"], c) for c in nc.cards())
        got = found.get("With actions", {}).get("actions")
        check(got == ["Retry", "Broken"], "the card with actions shows Retry and Broken (got %r)" % (got,))
        got = [found.get(t, {}).get("actions") for t in ("Without actions", "To dismiss")]
        check(got == [[], []], "the cards without actions show no action buttons (got %r)" % (got,))
        yield ("sleep", SETTLE_MS)
        gt.shot("m590-toast-actions.png")

        check(nc.press_in_card("To dismiss", "notificationToastClose"), "clicked the close button of To dismiss")
        ok = yield from shows("With actions", "Without actions")
        check(ok, "the dismissed card left and the others stay (got %r)" % nc.titles())
        yield from nc.open_history()
        check(nc.titles() == ["With actions", "Without actions"],
              "the dismissal is gone from the history, not just hidden (got %r)" % nc.titles())

        check(nc.press_in_card("With actions", "notificationAction", 0), "clicked Retry")
        ok = yield ("until", lambda: ran == ["retry"], UPDATE_TIMEOUT_S)
        check(ok, "the Retry callback ran once (got %r)" % (ran,))
        check(modal_class() is None, "no modal widget after an action")
        check(nc.press_in_card("With actions", "notificationAction", 1), "clicked Broken")
        ok = yield ("until", lambda: "Notification action" in nc.titles(), UPDATE_TIMEOUT_S)
        check(ok, "a callback that raises posts an error notification (got %r)" % nc.titles())
        check(ran == ["retry"], "Broken did not run Retry (got %r)" % (ran,))
        check(modal_class() is None, "no modal widget after a failing action")
        yield from empty_history()

        gt.section("load warnings")
        check(modal_class() is None, "no modal widget before the load")
        loaded = app.loadProject(DANGLING)
        check(loaded is not None, "loadProject returned a project")
        check(modal_class() is None, "no modal widget right after loadProject (got %r)" % modal_class())
        ok = yield ("until", lambda: nc.unread_text() == "1", LOAD_TIMEOUT_S)
        check(ok, "the button shows exactly 1 unread after the load (got %r)" % nc.unread_text())
        yield ("sleep", SETTLE_MS)
        check(modal_class() is None, "no modal dialog after the load settled (got %r)" % modal_class())
        found = nc.cards()
        check(nc.titles() == ["Project loader"], "one card titled Project loader (got %r)" % nc.titles())
        got = found[0]["actions"] if found else None
        check(got == ["Show Error Log"], "the load warnings card offers Show Error Log (got %r)" % (got,))
        gt.shot("m590-load-warnings.png")
        hide_log_windows()
        check(nc.press_in_card("Project loader", "notificationAction", 0), "clicked the card's Show Error Log")
        ok = yield ("until", log_window_shown, UPDATE_TIMEOUT_S)
        check(ok, "the load warnings action opened the log window")
        hide_log_windows()
        yield from empty_history()

        gt.section("repeats")
        started = time.time()
        for _ in range(REPEATS):
            app.notify("warning", "Repeat", "the same message")
        check(time.time() - started < 10.0, "%d posts returned promptly (%.2f s)" % (REPEATS, time.time() - started))
        check(modal_class() is None, "no modal widget after the repeats")
        ok = yield from shows("Repeat")
        check(ok, "one card for %d identical posts (got %r)" % (REPEATS, nc.titles()))
        counts = [c["notificationCount"] for c in nc.cards()]
        want = "×%d" % REPEATS
        check(counts == [want], "the card's count is %s (got %r)" % (want, counts))
        yield from empty_history()

        gt.section("many")
        names = ["Notification %02d" % i for i in range(DISTINCT)]
        for i, name in enumerate(names):
            app.notify(("info", "warning", "error")[i % 3], name, "message number %d\nmore detail" % i)
        yield ("sleep", SETTLE_MS)
        check(len(nc.cards()) == MAX_TOASTS, "%d toasts for %d posts (got %r)" % (MAX_TOASTS, DISTINCT, nc.titles()))
        yield from nc.open_history()
        shown = nc.titles()
        check(0 < len(shown) < DISTINCT and shown == names[-len(shown):],
              "the history shows the newest that fit (got %r)" % (shown,))
        check(all(c["rect"].top() >= 0 for c in nc.cards()), "every card is inside the window")
        require(bool(shown), "there is a card to turn the wheel over")
        require(nc.wheel(shown[-1], 3), "turned the wheel over a card")
        yield ("sleep", 300)
        scrolled = nc.titles()
        check(scrolled[-1:] == names[-4:-3], "three notches move to older cards (got %r)" % (scrolled,))
        require(bool(scrolled) and nc.wheel(scrolled[0], -10), "turned the wheel back")
        yield ("sleep", 300)
        check(nc.titles() == shown, "and back to the newest (got %r)" % nc.titles())
        yield from empty_history()

        gt.section("messages")
        yield from nc.open_history()
        check(nc.press_history_button("notificationHistoryMessages"), "clicked Messages in the history")
        ok = yield ("until", lambda: nc.messages_panel_shown() and not nc.history_shown(), UPDATE_TIMEOUT_S)
        require(ok, "the Messages button opened the panel and hid the history")
        ok = yield ("until", lambda: names[-1] in nc.message_titles(), UPDATE_TIMEOUT_S)
        check(ok and "Repeat" in nc.message_titles(),
              "the panel keeps what Clear All took from the history (got %r)" % nc.message_titles()[:5])
        check(nc.press_messages_button("messagesClear"), "clicked the panel's Clear")
        ok = yield ("until", lambda: nc.message_rows() == [] and nc.messages_empty_shown(), UPDATE_TIMEOUT_S)
        check(ok, "Clear empties the panel (got %r)" % nc.message_titles()[:5])

        notify("info", "Panel info", "an info message")
        notify("warning", "Panel warning", "a warning\nwith a second line")
        notify("error", "Panel error", "an error message")
        wanted = ["Panel error", "Panel warning", "Panel info"]
        ok = yield ("until", lambda: nc.message_titles() == wanted, UPDATE_TIMEOUT_S)
        check(ok, "one row per post, newest first (got %r)" % nc.message_titles())
        rows = nc.message_rows()
        check([r["severity"] for r in rows] == ["error", "warning", "info"],
              "the rows carry their severities (got %r)" % [r["severity"] for r in rows])
        check([r["message"] for r in rows] == ["an error message", "a warning\nwith a second line", "an info message"],
              "the rows show their messages (got %r)" % [r["message"] for r in rows])
        check(all(r["time"] for r in rows), "every row shows its time")
        check(not nc.messages_empty_shown(), "the empty label goes when there are rows")

        notify("error", "Panel error", "an error message")
        notify("error", "Panel error", "an error message")
        ok = yield ("until", lambda: [r["count"] for r in nc.message_rows()] == ["×3", "", ""], UPDATE_TIMEOUT_S)
        check(ok, "a repeat counts on its row (got %r)" % [r["count"] for r in nc.message_rows()])
        check(nc.message_titles() == wanted, "a repeat adds no row (got %r)" % nc.message_titles())

        yield from nc.clear_history()
        yield ("sleep", SETTLE_MS)
        check(nc.message_titles() == wanted, "the rows stay after the history's Clear All (got %r)" % nc.message_titles())
        yield from nc.open_history()
        check(nc.cards() == [] and nc.empty_card_shown(), "while the history stays empty (cards %r)" % nc.titles())
        yield from nc.close_history()
        rect = nc.messages_panel_rect()
        window = nc.main_window()
        check(rect is not None and window.rect().contains(rect),
              "the panel fits inside the %dx%d window (%r)" % (window.width(), window.height(), rect))
        gt.shot("m590-messages-panel.png")

        require(nc.set_messages_severity(1), "picked Warnings and Errors")
        check(nc.message_titles() == ["Panel error", "Panel warning"],
              "Warnings and Errors hides the info (got %r)" % nc.message_titles())
        require(nc.set_messages_severity(2), "picked Errors")
        check(nc.message_titles() == ["Panel error"], "Errors lists only the error (got %r)" % nc.message_titles())
        require(nc.set_messages_severity(0), "picked All")
        check(nc.message_titles() == wanted, "All lists every row again (got %r)" % nc.message_titles())

        require(nc.set_messages_text("second line"), "typed in the text filter")
        check(nc.message_titles() == ["Panel warning"], "the text filter matches the message (got %r)" % nc.message_titles())
        nc.set_messages_text("PANEL info")
        check(nc.message_titles() == ["Panel info"],
              "it matches every word, ignoring case (got %r)" % nc.message_titles())
        nc.set_messages_text("no such words")
        check(nc.message_titles() == [] and nc.messages_empty_shown(),
              "no row and the empty label when nothing matches (got %r)" % nc.message_titles())
        nc.set_messages_text("error")
        nc.set_messages_severity(1)
        check(nc.message_titles() == ["Panel error"], "both filters apply together (got %r)" % nc.message_titles())
        nc.set_messages_text("")
        nc.set_messages_severity(0)
        check(nc.message_titles() == wanted, "clearing the filters lists every row (got %r)" % nc.message_titles())

        posted = []

        def panel_worker():
            posted.append(notify("warning", "Panel thread", "posted from a thread"))

        thread = threading.Thread(target=panel_worker)
        thread.start()
        ok = yield ("until", lambda: not thread.is_alive(), THREAD_JOIN_S)
        thread.join(THREAD_JOIN_S)
        require(ok and not thread.is_alive(), "the posting thread finished")
        ok = yield ("until", lambda: nc.message_titles()[:1] == ["Panel thread"], UPDATE_TIMEOUT_S)
        check(ok, "a post from a thread shows at the top at once (got %r)" % nc.message_titles())
        check(modal_class() is None, "no modal widget after the threaded post")

        hide_log_windows()
        check(nc.press_messages_button("messagesShowErrorLog"), "clicked the panel's Show Error Log")
        ok = yield ("until", log_window_shown, UPDATE_TIMEOUT_S)
        check(ok, "the panel's Show Error Log opened the log window")
        hide_log_windows()

        check(nc.press_messages_button("messagesClear"), "clicked the panel's Clear")
        ok = yield ("until", lambda: nc.message_rows() == [] and not nc.unread_text(), UPDATE_TIMEOUT_S)
        check(ok, "Clear empties the panel and the unread count (rows %r, button %r)"
              % (nc.message_titles(), nc.unread_text()))
        yield from nc.open_history()
        check(nc.cards() == [] and nc.empty_card_shown(), "and the history (cards %r)" % nc.titles())
        yield from nc.close_history()

    def start():
        global app
        app = app1
        gt.run(test())

    def window_up():
        return nc.main_window() is not None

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
