# M590 - Non-Modal Notifications

A message/notification system that presents important information without modal dialogs: load warnings, failed saves, missing plug-ins and similar results are shown in a non-blocking place (a notification button in the status bar with a count, a history list and a link to the error log) instead of a pop-up that blocks the GUI and scripts.

Origin: user, 2026-11-24, while fixing M373 - In-Panel Knob Editor's GUI test that hung on the project load-warnings summary dialog from M16 - Project File Format Redesign. Decision: keep that dialog modal for now; this milestone replaces it and the other modal informational dialogs.

How it works today: engine code calls `Dialogs::errorDialog / warningDialog / informationDialog` (`Engine/AppManager.h` ~923-930, defined ~4306-4380), which go to `AppInstance` virtuals (`Engine/AppInstance.h` ~283-288; the base prints to stdout, background mode) and `GuiAppInstance::errorDialog ...` (`Gui/GuiAppInstance.cpp` ~832-940) and `Gui::errorDialog ...` (`Gui/Gui30.cpp` ~69-290), which from a non-GUI thread wait on `_uiUsingMainThreadCond` until the user closes a `QMessageBox` (`Gui::onDoDialog`, ~361-436). A render or load thread that reports an error therefore stalls until someone clicks. About 190 call sites use the informational calls (CurveWidget 15, NodeGraph40 10, MultiInstancePanel 9, AppManager 8, NodeSettingsPanel 7, AddKnobDialog 7, ...). The load-warnings dialog is `Project::reportLoadWarnings` (`Engine/Project.cpp` ~1306): it lists up to 20 warnings in one `Dialogs::warningDialog`; every warning was already written to the error log by `Project::addLoadWarning` (~1196). The error log window is `LogWindow` (`Gui/LogWindow.cpp`), opened by `Gui::showErrorLog` (`Gui/Gui50.cpp` ~146); entries are written with `AppManager::writeToErrorLog_mt_safe` (`Engine/AppManager.cpp` ~3406). The main window already has a status bar (`GuiAppInstance::showStatusMessage`, `Gui/GuiAppInstance.cpp` ~1469).

## Scope

**In:**
- An engine-side, thread-safe notification centre: severity (info, warning, error), title, message (plain or HTML), time, a repeat count for identical consecutive notifications, read/unread; non-blocking from any thread; history kept for the session (bounded at 500, oldest dropped; the error log keeps everything).
- A `Notifications` API next to `Dialogs` (`Engine/AppManager.h`): `Notifications::error / warning / info(title, message, useHtml = false)`.
- GUI: a button in the main window's status bar showing the unread count, tinted by the highest unread severity, that opens a non-modal popup with the history (newest first: severity icon, time, title, message, repeat count), "Mark All Read", "Clear" and "Show Error Log" (opens `LogWindow`); the newest notification also shows for a few seconds in the status bar text. Nothing grabs focus; no event loop is blocked.
- Moving the informational modal dialogs (error, warning, information) onto the centre, in batches, starting with `Project::reportLoadWarnings`: `app.loadProject` returns without user interaction.
- A guard test that lists the remaining modal informational call sites against an allowlist, so new ones need a reason.

**Out:**
- Confirmations that need an answer (`questionDialog` and its callers, `AiModelsPage` confirms, the file dialog's overwrite question): stay modal.
- The Python script API `NatronGui.errorDialog / warningDialog / informationDialog` (`Gui/PyGlobalGui.h` ~86-101): a script that asks for a dialog gets one; they keep using `Dialogs::`.
- Dialogs raised from inside another modal dialog (`AddKnobDialog`, `ExportGroupTemplateDialog`, `ManageUserParamsDialog`, `SequenceFileDialog` warnings, startup `QMessageBox::critical` in `Gui/GuiApplicationManager10.cpp` ~367 before the main window exists): a notification behind a modal dialog is not seen; they stay modal and go on the allowlist.
- Background (command-line) mode: unchanged; messages still print to the console.
- "Do not ask again" check boxes (the `stopAsking` overloads): a notification has none; the overloads post a notification and set `*stopAsking = false`.

**Edge cases:**
- Posting from a render, load or Python thread: returns at once; the GUI side receives it through a queued connection.
- A burst (a project load with thousands of warnings): one notification summarises it (the load-warnings one says "N problems while loading", with the first 5 listed and a pointer to the error log, which keeps all); a flood of identical notifications collapses into one entry with a count.
- Posting before the main window exists (startup) or after the GUI starts closing: kept in the centre; the GUI shows the backlog when it appears; nothing is shown when closing (as `Gui::errorDialog` returns when `_aboutToClose`).
- Several projects/windows: one centre per application, shown in each window's status bar; marking read in one clears the count in all.
- Long HTML messages: the popup scrolls; its size is capped at 640x420 so the layout fits 1920x1080 at scale 1.
- Notifications must not appear in a headless test run as hung dialogs: no `QMessageBox` for these paths anywhere.

**Assumptions:**
- The error log keeps being the durable record; the centre is the transient, visible one. Every notification is also written to the error log (context = title) unless the poster says it already did (`Project::addLoadWarning` does).
- Epic E10 - UI Polish is the suggested home.

## Decisions

- 2026-12-22 (user) — Messages panel approved (b05f71b37d, gate 50943321164).

- 2026-12-22 (user) — Floating toasts approved; past warnings must stay reachable in a log/errors panel (P2.T5).

- 2026-11-24 (user) — The project load-warnings dialog from M16 stays modal until this milestone replaces it; this milestone replaces it and the other modal informational dialogs.
- 2026-11-24 (user) — Confirmations that need an answer are out of scope unless the user says otherwise.
- 2026-12-04 — Python-script dialogs stay modal: a script that explicitly asks for a dialog blocks on purpose; engine-originated messages never block.
- 2026-12-04 — Scripts get `App.notify(...)` as the non-blocking counterpart of the modal Python dialogs; it also serves the GUI test.
- 2026-12-04 — The migration is per call site through a new `Notifications` API rather than a global switch inside `Dialogs::`, so batches land independently and each can be checked against the GUI tests that expected a dialog.

## Phase 590.1: Notification centre in the engine

- [x] M590.P1.T1 — Thread-safe notification centre and the Notifications API
  - files: `Engine/NotificationCenter.{h,cpp}` (new; add to `Engine/CMakeLists.txt` as the neighbouring Engine sources are), `Engine/AppManager.{h,cpp}` (`Notifications::` namespace beside `Dialogs::` ~923; the centre owned by `AppManager`, accessor `getNotificationCenter()`), `Tests/NotificationCenter_Test.cpp` (new)
  - approach: `struct Notification { quint64 id; Severity severity; QString title; QString message; bool isHtml; QDateTime time; int count; bool read; }`. `NotificationCenter : QObject` with `post(severity, title, message, isHtml, writeToErrorLog)` safe from any thread (mutex-protected deque, bounded at 500; a post identical in severity, title and message to the newest merges into it, incrementing `count` and clearing `read`), `entries()`, `unreadCount()`, `highestUnreadSeverity()`, `markAllRead()`, `clear()`, and Qt signals `posted(quint64 id)` and `changed()`. `post` writes the error log with `AppManager::writeToErrorLog_mt_safe` when asked. With no GUI attached (background mode) the `Notifications::` calls also print `ERROR:` / `WARNING:` / `INFO:` lines to stdout like the `AppInstance` base does (~2021). Never blocks and never touches a widget. Identifiers must not be named `slots`, `signals` or `emit`.
  - verify: gtest: posts from 8 threads (1000 each) end with at most 500 entries and no crash; identical consecutive posts merge with the right count; `markAllRead` zeroes `unreadCount`; `highestUnreadSeverity` follows posts; a post with `writeToErrorLog` adds one error-log entry and one without adds none; `post` returns within 50 ms with no event loop running. Bundled gtest is old: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M

- [x] M590.P1.T2 — Route the project load warnings through the centre
  - files: `Engine/Project.cpp` (`reportLoadWarnings` ~1306), `Tests/` (an engine test beside the existing project load tests; find with `git grep -ln addLoadWarning Tests`)
  - approach: replace `Dialogs::warningDialog` with one `Notifications::warning(tr("Project loader"), summary)`: the summary is "The project was loaded, but N problems were found" plus the first 5 warnings and "see the error log for all of them" when N > 5. Pass `writeToErrorLog = false` (each warning is already in the error log via `addLoadWarning`). Keep the background-mode stderr path as it is.
  - verify: a test loads a project fixture that produces warnings (reuse the fixtures of the existing load-warning tests) and asserts the centre holds exactly one warning with the right count text, `entries()` has no dialog involvement, the error log holds all N warnings once each, and the load call returned without a GUI.
  - size: M

**Verification gate:** build; `ctest -R "NotificationCenter|Project"` green.

## Phase 590.2: Status bar button and history popup

- [x] M590.P2.T1 — Notification button and popup in the main window
  - files: `Gui/NotificationButton.{h,cpp}` and `Gui/NotificationPopup.{h,cpp}` (new; add to `Gui/CMakeLists.txt`), `Gui/Gui.cpp` / `Gui/Gui05.cpp` (status bar setup; `Gui::showErrorLog` is `Gui/Gui50.cpp` ~146), `Gui/GuiAppInstance.cpp`, `Engine/PyAppInstance.h`, `Engine/typesystem_engine.xml`
  - approach: `QStatusBar::addPermanentWidget` a flat `NotificationButton` (object name `notificationButton`) showing a bell icon from the themed icons (`Gui/ThemedIcon.h`) and the unread count, tinted by `highestUnreadSeverity()`, hidden-count when zero. Clicking it toggles `NotificationPopup` (object name `notificationPopup`; a `Qt::Popup`-free `Qt::Tool` frame anchored above the button, at most 640x420, scrolling list, rows: icon, time, title, message with repeat count; buttons "Mark All Read", "Clear", "Show Error Log" -> `Gui::showErrorLog()`); opening it marks the visible rows read. Connect `posted` (queued) to show `title: first line` for 8 s via `statusBar()->showMessage`. The popup never takes modal focus, and a new post while open adds its row live. Build the widgets when the main window builds its status bar and show the backlog if posts happened earlier. Do not call `exec()` anywhere. Also add a script method `App.notify(severity, title, message)` (severity "info", "warning" or "error") to the Python `App` class (`Engine/PyAppInstance.h` and, if the method needs wrapping rules, `Engine/typesystem_engine.xml`) that calls `Notifications::`, so scripts can report without blocking.
  - verify: build; the GUI script of the next task.
  - size: L

- [x] M590.P2.T2 — GUI script with screenshots and the no-stall check
  - files: `Tests/gui/m590_notifications.py` (new; model on `Tests/gui/m16_open_errors.py` and `Tests/gui/guitest.py` `shot()`)
  - approach: under Xvfb 1920x1080: post an info, a warning and an error from the main thread and from a `threading.Thread` (through the `App.notify(severity, title, message)` script method added in M590.P2.T1) and assert each returns at once and that `QApplication.activeModalWidget()` is None throughout; the button's text shows the unread count and the tooltip names the highest severity; clicking opens the popup with the rows newest first and read state cleared; "Clear" empties it; "Show Error Log" opens the `LogWindow`; `app.loadProject` of a warnings fixture returns with no modal dialog and one notification; 600 identical posts leave one row with a count. Screenshots, one file each: `m590-button.png` (unread warning), `m590-popup.png` (three severities), `m590-load-warnings.png` (after loading the warnings fixture), `m590-popup-many.png` (scrolling list).
  - verify: the script passes under Xvfb 1920x1080 via `Tests/gui/run-gui-test.sh`; the four screenshots go to the user one per file for approval; no UI task is checked off until the user OKs them.
  - size: M

**Verification gate:** build; `ctest -R "NotificationCenter|Project"`; `Tests/gui/m590_notifications.py` under Xvfb; screenshots approved by the user.

- [x] M590.P2.T3 — Notification cards
  - files: `Gui/NotificationButton.{h,cpp}` (or the popup's file), `Engine/Notifications*` if the API needs actions, `Tests/gui/m590_notifications.py`
  - approach: replace the popup's rows with individual cards ("bubbles"), newest first: severity icon, title and text, a close button in the card's top-right corner that dismisses that notification, and an optional row of follow-up action buttons along the card's bottom. Extend the notification API so a poster can attach actions (label + callback run on the main thread; e.g. "Show Log", "Open File", "Retry"); a card without actions shows none. Give the existing posters an action where one is obvious (load warnings → open the file/log), and none otherwise. Cards fit the popup width at 1920x1080 and the list scrolls.
  - verify: the GUI script posts notifications with and without actions, closes one card with its close button, triggers an action and checks its callback ran; screenshots of the cards (with and without actions, and many cards scrolled).
  - size: L

- [x] M590.P2.T4 — Floating toasts instead of a popup window
  - files: `Gui/NotificationPopup.{h,cpp}` (replaced; rename to `Gui/NotificationToasts.{h,cpp}`), `Gui/NotificationButton.{h,cpp}`, `Gui/Resources/Stylesheets/mainstyle.qss`, `Gui/CMakeLists.txt`, `Tests/gui/m590_notifications.py`, any GUI script that finds the popup by object name
  - approach: there is no containing window, frame, background or scroll box. Every notification is its own card floating over the main window's bottom-right corner above the status bar, newest at the bottom, with a visible gap between cards through which the application shows and stays clickable. A card slides/fades in by itself when a notification is posted; info and warning cards fade out after 6 s and 10 s, errors stay until closed; hovering a card holds it. At most 4 toasts show, older ones wait in the history. A card is about 360 px wide with rounded corners, a soft shadow, a severity-coloured accent, icon, title, wrapped text, relative time, a close button in its top-right corner and its action buttons along the bottom. Clicking the bell shows the history as the same free-floating cards (newest nearest the bell, as many as fit the window height, wheel to go further) plus a small floating row for Clear All and Show Error Log; clicking the bell again, or Escape, hides them. Nothing takes focus or blocks. Identical posts still merge into one card with a count.
  - verify: the GUI script checks that a post shows a card without opening anything, that no widget paints or takes clicks between two cards, the timeouts, the hover hold, errors staying, the 4-card limit, close and actions, and the bell history; screenshots of single, stacked, action, history and load-warnings states go to the user.
  - size: L

- [x] M590.P2.T5 — Messages panel for past notifications
  - files: new `Gui/MessagesPanel.{h,cpp}`, `Gui/CMakeLists.txt`, `Engine/NotificationCenter.{h,cpp}`, `Gui/NotificationToasts.cpp` (history pill), the pane/tab registration that the Curve Editor and Dope Sheet use (`Gui/Gui*.cpp`, `Gui/TabWidget.cpp`, the layout menu), `Gui/Resources/Stylesheets/mainstyle.qss`, `Tests/gui/m590_notifications.py`, `Tests/gui/notification_common.py`
  - approach: a dockable "Messages" panel, opened like the other panels (pane "+" menu / Layout menu) and placeable in any pane, that lists every notification of the session from the centre: newest first, one row per entry with severity icon, time, title, wrapped message and repeat count, a severity filter (All / Warnings and errors / Errors), a text filter, "Clear" and "Show Error Log" (the full error log). The bell's Clear All only empties the floating history; the panel keeps the entries (only its own Clear drops them). The history pill gets a "Messages" button that opens or raises the panel, keeping "Show Error Log". Rows update live as notifications are posted from any thread. Fits 1920x1080 at scale 1.
  - verify: the GUI script opens the panel, checks rows for info, warning and error posts (including after the bell's Clear All), both filters, live update from a thread post, and the pill's Messages button; screenshot `m590-messages-panel.png` goes to the user.
  - size: L

## Phase 590.3: Move the informational dialogs, in batches

Each task: inventory its files with `git grep -nE "Dialogs::(errorDialog|warningDialog|informationDialog)" -- <paths>`; for each site decide, in the task's report, notification or stays modal (stays modal when raised from inside another modal dialog, or when the code depends on the user having read it before continuing, such as an unsaved-data warning right before an exit); switch the rest to `Notifications::` with the same title and text; for the `stopAsking` overloads drop the check box and treat as `*stopAsking = false`. Every GUI test that expected a modal dialog from a switched site (`git grep -ln "activeModalWidget\|QMessageBox" Tests/gui`: `m16_open_errors.py`, `m204_ai_models.py`, `m245_path_variables.py`, `m322_exit_behaviour.py`, `m336_reopen_teardown.py`, `m76_write.py`, `m92_linked_nodes.py`, `m55_node_graph.py`, `m615_geofile.py`, `m70_rfv.py`, `scene_bake_to_node.py`, `scene_draw_save.py` and others) is updated to assert the notification instead of driving a dialog. Wording rule: no other application is named in any message.

- [x] M590.P3.T1 — Engine call sites
  - files: `Engine/AppManager.cpp`, `Engine/AppInstance.cpp` (~710, ~1046, ~1199, ~1538, ~1564, ~1652, ~1680, ~2425, ~2917), `Engine/Project.cpp`, `Engine/Node.cpp` (~7447-7455), `Engine/Settings.cpp`, `Engine/PrecompNode.cpp`, `Engine/OfxHost.cpp` (~532, ~1194), `Engine/OutputEffectInstance.cpp` (~230), `Gui/GuiAppInstance.cpp` (~561, an invalid-file refusal), the GUI tests that drove those dialogs (`Tests/gui/m16_open_errors.py` first)
  - approach: as in the phase intro. The missing-plug-in and failed-save paths (`AppInstance.cpp` plugin and project loader errors, `Project` save errors) go to `Notifications::error`; an error dialog on a render or load thread no longer waits.
  - verify: `ctest -R "Project|Node|Settings"`; `Tests/gui/m16_open_errors.py` updated to expect notifications (refusal gives exactly one notification, no modal widget) and passing; a render-thread error post returns immediately (test in the same engine test file as P1.T1's, with a worker thread that reports and finishes while no event loop runs).
  - size: L

- [x] M590.P3.T2 — Node graph, panels, knobs and viewer call sites
  - files: `Gui/NodeGraph40.cpp`, `Gui/NodeGraph15.cpp`, `Gui/NodeGraph45.cpp`, `Gui/NodeSettingsPanel.cpp`, `Gui/MultiInstancePanel.cpp`, `Gui/KnobEditMode.cpp`, `Gui/KnobUndoCommand.cpp`, `Gui/KnobGui*.cpp`, `Gui/KnobWidgetDnD.cpp`, `Gui/DockablePanel.cpp`, `Gui/Gui*.cpp`, `Gui/ViewerTab40.cpp`, `Gui/TrackerPanel.cpp`, `Gui/RotoPanel.cpp`, `Gui/TabWidget.cpp`, `Gui/DopeSheet.cpp`, `Gui/ScriptEditor.cpp`, and the GUI tests they affect
  - approach: as in the phase intro; this batch has the most sites, so split by directory halves if the diff exceeds about 40 sites.
  - verify: `ctest -R "KnobGui|NodeGraph|Roto"`; the GUI scripts that drove these dialogs pass under Xvfb (list them in the task report).
  - size: L

- [x] M590.P3.T3 — Remaining sites and the allowlist guard
  - files: `Gui/CurveWidget.cpp` (15 sites), `Gui/AddKnobDialog.cpp`, `Gui/ExportGroupTemplateDialog.cpp`, `Gui/ManageUserParamsDialog.cpp`, `Gui/PreferencesPanel.cpp`, `Gui/PyGlobalGui.h`, `Tests/ModalDialogSites_Test.cpp` (new), `Tests/ModalDialogSites.allowlist` (new)
  - approach: switch `CurveWidget` and the other free-standing sites; leave the in-modal-dialog sites and the Python API. The guard test scans the sources (path given by a compile definition, like other source-scanning tests; `git grep -ln "CMAKE_SOURCE_DIR" Tests/CMakeLists.txt` for the pattern) for `Dialogs::(error|warning|information)Dialog` and fails on any call site not in `Tests/ModalDialogSites.allowlist` (`file: reason`), and on an allowlist line with no matching call.
  - verify: `ctest -R "ModalDialogSites"` green; adding a stray `Dialogs::errorDialog` to an Engine file makes it fail.
  - size: M

**Verification gate:** release build; `ctest -R "NotificationCenter|ModalDialogSites|Project|Node|Settings"`; `Tests/gui/m590_notifications.py` plus every GUI script updated in Phase 590.3 pass under Xvfb at 1920x1080; `app.loadProject` of a warnings project returns without interaction; PR CI green; the user has approved the Phase 590.2 screenshots.
- 2026-12-19 — background mode keeps its stderr path for load warnings (Scope Out), so engine tests cannot load into the centre: P1.T2 unit-tests an extracted summary function, and the end-to-end "loadProject posts one notification, no dialog" check rests on the P2.T2 GUI script (PM).
- 2026-12-19 — P3.T1 (code 6cfb0580bc): 37 engine sites moved to notifications; stay modal: `AppManager.cpp` instance-teardown errors (the instance is removed right after, a notification would be lost) and the render-start error in `GuiAppInstance.cpp` (shown over the modal render dialog). The File > Open refusal lives in `Gui/Gui20.cpp` (`Gui::openProjectInternal`) and moved with this batch because `m16_open_errors.py` drives it. Background-mode notifications print to stdout where `Dialogs::` errors went to stderr (PM).
- 2026-12-19 — P3.T2: 81 GUI sites move to notifications; stay modal: the plug-in help in `DockablePanel` (the dialog is what the user asked for) and the `KnobGui` message also called from inside `ManageUserParamsDialog` (one call site serves both); `m247_project_user_params.py` now expects a notification (PM).
- 2026-12-19 — P3.T3: CurveWidget (14), PreferencesPanel (3, a plain non-modal window) and 12 unlisted free-standing sites (NodeGraphPrivate10, NodeGui rename, RenderDialog, and Engine out-of-memory / render-process / tracker sites) move to notifications. Allowlisted as modal (43 calls, 14 files, per-file counts): forwarders in AppManager/GuiAppInstance, the teardown and render-start errors, in-modal dialogs (AddKnob, ExportGroupTemplate, ManageUserParams, NewLayer, EditScript help, SequenceFileDialog), startup before the main window, KnobGui (also reached from ManageUserParams), DockablePanel help, the Python API, ForegroundTaskDialog (the user waited behind an application-modal dialog), and the Windows-only FileTypeMainWindow_win.cpp. The guard also counts `QMessageBox::critical/warning/information`; a hand-built `QMessageBox` (Gui20 "Live Session") is outside it (PM).
- 2026-12-19 — Release gate on 521dcd01cb green: ctest 1456/1456, GUI m590_notifications (55), m16_open_errors (127), m247_project_user_params (135). Draft PR #724; Codex review round 1 (PM).
- 2026-12-19 — Codex review round 1 (3 minor) fixed in 19dcfa5755: guard matches unqualified calls and checks counts per dialog kind; the button uses Lucide's bell icon per P2.T1 (PM).
- 2026-12-20 — Screenshot review: the popup list becomes individual notification cards ("bubbles"), each with a close button in its top-right corner and optional follow-up action buttons along its bottom (e.g. the action a message offers, such as opening the log or retrying). Rows-in-a-list is replaced, not kept as an option (user).
- 2026-12-20 — Cards in 7a81109fa3 (+ script fixes cbb1854fa5, e8d0e7715e): actions are label + callback run on the main thread, `app.notify(severity, title, message, [(label, callable)])` from Python; only the project-load warnings poster got an action (Show Error Log). Release gate: ctest 1462/1462; GUI m590_notifications (90), m16_open_errors (127), m247_project_user_params (135). Card screenshots sent (PM).
- 2026-12-21 — Cards not accepted: they still sit inside a little popup window. The user wants individual cards, in a more modern notification style (user).
