"""The 3D view keeps its last frame through edits, plays animated geometry smoothly and shows the stale cue.

Graph: GeoPrimitive (sphere) -> GeoTransform -> Viewer1, then GeoPrimitive -> GeoScatter -> Viewer1.

Checks:
  - drag: a burst of GeoTransform translate changes, 40 ms apart, never leaves the view without
    its scene, never paints the composing status, never shows a frame of one flat colour, and
    the view ends on the geometry of the last value (natronGeoBounds);
  - nudge: single steps of translate, some only a few milliseconds apart and some after the view
    settled, end on the geometry of the last value with no error;
  - stale cue: with the Subtle Outline style and no delay, the 3D view shows the cue while a slow
    scatter is evaluated (natronStaleCueVisible) and hides it once the view has caught up;
  - native windows: in the main window only the 3D view's own widgets have a window of their
    own; others would each be flushed, and swapped when holding a GL widget, on every repaint.
    The paints and window syncs of the first playback pass are reported;
  - playback: GeoScatter with seed = frame plays frames 1-24 twice; the per-frame time between
    shown frames is reported. On the second pass every frame is shown, none of them rebuilds a
    prim (each frame's points are edited in place), the frames past the first (which also waits
    for playback to start) come at the project rate on average (one frame plus the sampling
    interval), and none takes as long as two. A single frame over one frame's time is not a
    failure: the timeline keeps the rate and shows the next frame early to make up for it, and
    a late paint under Xvfb with software GL says nothing about the product.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
DRAG_STEP_MS = 40
DRAG_STEPS = 30
QUICK_NUDGE_MS = 5
SLOW_NUDGE_MS = 150
NUDGES = 10
NUDGE = 0.1
SAMPLE_MS = 4
FIRST = 1
FRAMES = 24
LAST = FIRST + FRAMES - 1
PLAY_TIMEOUT_S = 30.0
SCATTER_COUNT = 20000
SLOW_SCATTER_COUNT = 2000000
STYLE_SUBTLE_OUTLINE = 1
TOLERANCE = 1e-4

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QObject, QPoint, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, shot, viewer_up

    try:
        app.getProjectParam("frameRange").set(FIRST, LAST)
    except Exception:
        report("NOTE could not set the project frame range: " + traceback.format_exc().splitlines()[-1])

    sphere = app.createNode("GeoPrimitive")
    require(sphere is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    sphere.getParam("type").setValue(3)
    transform = app.createNode("GeoTransform")
    require(transform is not None, "create GeoTransform", plugin_problem("GeoTransform"))
    translate = transform.getParam("translate")
    require(translate is not None, "GeoTransform has a translate parameter")
    require(transform.connectInput(0, sphere), "connect the GeoTransform to the GeoPrimitive")

    source = app.createNode("GeoPrimitive")
    require(source is not None, "create the GeoScatter source")
    scatter = app.createNode("GeoScatter")
    require(scatter is not None, "create GeoScatter", plugin_problem("GeoScatter"))
    require(scatter.connectInput(0, source), "connect the GeoScatter to its source")
    scatter.getParam("relaxPoints").setValue(False)
    count = scatter.getParam("totalCount")
    seed = scatter.getParam("globalSeed")
    require(count is not None and seed is not None, "GeoScatter has totalCount and globalSeed parameters")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    sphere.setPosition(0, 0)
    transform.setPosition(0, 100)
    source.setPosition(300, 0)
    scatter.setPosition(300, 100)
    viewer.setPosition(150, 240)

    keep = {}

    def view():
        # findChildren searches in C++: walking every widget from Python would hold the main
        # thread longer than a played frame.
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def present_counters():
        """Swaps the view's window reported, composes held a full swap wait because a swap went
        unreported, composes refused while the window's thread copied a frame, and frames the window
        copied and swapped again for new overlays alone."""
        return {name: int(prop(name, 0) or 0) for name in
                ("natronSceneSwappedFrames", "natronSceneSwapWaitReleases", "natronSceneComposesRefused",
                 "natronScenePresentAgains")}

    def playback_timeline():
        """The view's newest swapped frames of the scatter, each a dict of when its stage edit landed
        and the stages after it, in ms after the edit."""
        return [dict(e) for e in (prop("natronScenePlaybackTimeline") or [])]

    def timeline_note(entries, legend):
        """One compact line: per frame f<n>, dt (ms since the edit before), render start-end,
        fence seen, compose start-end, handed over, blit start, swap start-end, each in ms after
        its stage edit, '-' when not known; then, while main-thread events are recorded, m<ms the
        main thread ran events from the edit to the compose start> and its longest events as
        [<start>+<ms>#<k>], k indexing legend, which this extends with the events' descriptions."""
        def ms(value):
            return "-" if value is None else "%.0f" % value
        parts = []
        previous = None
        for e in entries:
            edit = e.get("editAt")
            dt = "-" if edit is None or previous is None else "%.0f" % (edit - previous)
            previous = edit
            part = "f%s dt%s r%s-%s fs%s c%s-%s h%s b%s s%s-%s" % (
                e.get("frame"), dt, ms(e.get("renderStart")), ms(e.get("rendered")), ms(e.get("ready")),
                ms(e.get("composeStart")), ms(e.get("composeEnd")), ms(e.get("handed")), ms(e.get("blit")),
                ms(e.get("swapStart")), ms(e.get("swapped")))
            if e.get("mainBusy") is not None:
                spans = []
                for span in e.get("mainLongest") or []:
                    what = str(span.get("what"))
                    if what not in legend:
                        legend.append(what)
                    spans.append("%s+%s#%d" % (ms(span.get("at")), ms(span.get("ms")), legend.index(what)))
                part += " m%s[%s]" % (ms(e.get("mainBusy")), ",".join(spans))
            parts.append(part)
        return "; ".join(parts)

    def native_widgets(outside_view_only=False):
        """The visible widgets of the view's window that have a window of their own; each is
        flushed, and with a GL widget in it swapped, on its own. Only the view's own widgets
        (the present window's container and the widgets over it) should have one."""
        v = view()
        if v is None:
            return []
        top = v.window()
        found = [top] + [w for w in top.findChildren(QWidget) if w.isVisible() and w.internalWinId()]
        if outside_view_only:
            found = [w for w in found if w is not top and not v.isAncestorOf(w)]
        return ["%s'%s'" % (w.metaObject().className(), w.objectName()) for w in found]

    class PaintCensus(QObject):
        """Counts the paints of each widget and the backing-store syncs (UpdateRequest) of each
        window while installed on the application."""

        def __init__(self):
            QObject.__init__(self)
            self.paints = {}
            self.syncs = {}

        def eventFilter(self, obj, e):
            kind = e.type()
            if kind == QEvent.Paint or kind == QEvent.UpdateRequest:
                if isinstance(obj, QWidget):
                    name = "%s'%s'" % (obj.metaObject().className(), obj.objectName())
                    counts = self.paints if kind == QEvent.Paint else self.syncs
                    counts[name] = counts.get(name, 0) + 1
            return False

        def note(self, label):
            def listed(counts):
                return ", ".join("%s %d" % (n, c) for n, c in sorted(counts.items(), key=lambda kv: -kv[1])) or "none"
            report("NOTE %s paints: %s" % (label, listed(self.paints)))
            report("NOTE %s window syncs (UpdateRequest): %s" % (label, listed(self.syncs)))

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and not v.property("natronSceneComposing"))

    def centre():
        bounds = prop("natronGeoBounds")
        if not bounds or len(bounds) != 6:
            return None
        return [0.5 * (float(bounds[i]) + float(bounds[i + 3])) for i in range(3)]

    def centred_on(expected):
        c = centre()
        return c is not None and all(abs(c[i] - expected[i]) < TOLERANCE for i in range(3))

    def flat_frame():
        # Grey is the background with nothing on it: one colour over a coarse grid of the frame.
        # Read from the screen: the bundle has no QOpenGLWidget wrapper, and a widget grab of the
        # GL view can come out blank under llvmpipe.
        v = view()
        if v is None:
            return True
        QApplication.processEvents()
        origin = v.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), v.width(), v.height()).toImage()
        if image.isNull() or image.width() < 2 or image.height() < 2:
            return True
        colours = set()
        for j in range(1, 16):
            for i in range(1, 16):
                colours.add(image.pixel(i * image.width() // 16, j * image.height() // 16))
        return len(colours) <= 1

    def start_sampling(samples, started):
        def sample():
            v = view()
            if v is None:
                return
            frame = v.property("natronGeoFrame")
            samples.append((time.time() - started, app.timelineGetTime(), None if frame is None else int(frame),
                            bool(v.property("natronStaleCueVisible")), bool(v.property("natronSceneShown"))))

        timer = QTimer()
        timer.setInterval(SAMPLE_MS)
        timer.timeout.connect(sample)
        timer.start()
        keep["timer"] = timer

    def stop_sampling():
        timer = keep.pop("timer", None)
        if timer is not None:
            timer.stop()

    def pv():
        if "v" not in keep:
            keep["v"] = app.getViewer(viewer.getScriptName())
        return keep["v"]

    def diag(label):
        v = view()
        if v is None:
            report("NOTE diag %s: no view" % label)
            return
        report("NOTE diag %s: timeline=%r pv=%r geoFrame=%r refreshes=%r sceneShown=%r (no playing-state API)"
               % (label, app.timelineGetTime(), pv().getCurrentFrame(), v.property("natronGeoFrame"),
                  v.property("natronGeoRefreshes"), v.property("natronSceneShown")))

    def drag_and_nudge():
        require(viewer.connectInput(0, transform), "connect the Viewer to the GeoTransform")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the sphere (%r)" % (prop("natronSceneError"),))
        view().setProperty("natronGeoPublishBounds", True)
        view().update()
        ok = yield ("until", lambda: centre() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view publishes the bounds of the geometry it shows")
        yield ("sleep", SETTLE_MS)
        rest = centre()
        report("NOTE sphere centre at rest: %r" % (rest,))
        shot("m600-drag-before.png")

        composing = int(prop("natronSceneComposingPaints", 0) or 0)
        lost_scene = 0
        flat = 0
        for i in range(1, DRAG_STEPS + 1):
            translate.set(0.05 * i, 0.02 * i, 0.)
            yield ("sleep", DRAG_STEP_MS)
            v = view()
            if v is None or not bool(v.property("natronSceneShown")):
                lost_scene += 1
            if i % 5 == 0 and flat_frame():
                flat += 1
            if i == DRAG_STEPS // 2:
                shot("m600-drag-during.png")
        check(lost_scene == 0, "drag: the view keeps showing the scene (%d steps without it)" % lost_scene)
        check(flat == 0, "drag: no sampled frame is one flat colour (%d were)" % flat)
        check(int(prop("natronSceneComposingPaints", 0) or 0) == composing,
              "drag: no composing status is painted over the frame (%r, was %d)" % (prop("natronSceneComposingPaints"), composing))
        dragged = [rest[0] + 0.05 * DRAG_STEPS, rest[1] + 0.02 * DRAG_STEPS, rest[2]]
        ok = yield ("until", lambda: scene_drawn() and centred_on(dragged), POLL_TIMEOUT_S)
        check(ok, "drag: the view ends on the last value's geometry (centre %r, expected %r)" % (centre(), dragged))
        check(not flat_frame(), "drag: the settled frame is not one flat colour")
        shot("m600-drag-after.png")

        x = 0.05 * DRAG_STEPS
        lost_scene = 0
        for wait in (QUICK_NUDGE_MS, SLOW_NUDGE_MS):
            for _ in range(NUDGES):
                x += NUDGE
                translate.set(x, 0.02 * DRAG_STEPS, 0.)
                yield ("sleep", wait)
                v = view()
                if v is None or not bool(v.property("natronSceneShown")):
                    lost_scene += 1
            nudged = [rest[0] + x, rest[1] + 0.02 * DRAG_STEPS, rest[2]]
            ok = yield ("until", lambda: scene_drawn() and centred_on(nudged), POLL_TIMEOUT_S)
            check(ok, "nudges %d ms apart: the view ends on the last value's geometry (centre %r, expected %r, error %r)"
                  % (wait, centre(), nudged, prop("natronSceneError")))
            check(not flat_frame(), "nudges %d ms apart: the settled frame is not one flat colour" % wait)
        check(lost_scene == 0, "nudges: the view keeps showing the scene (%d nudges without it)" % lost_scene)
        check(int(prop("natronSceneComposingPaints", 0) or 0) == composing,
              "nudges: no composing status is painted (%r, was %d)" % (prop("natronSceneComposingPaints"), composing))
        shot("m600-nudge-after.png")

    def stale_cue():
        settings = NatronEngine.natron.getSettings()
        style = settings.getParam("staleCueStyle")
        delay = settings.getParam("staleCueDelay")
        require(style is not None and delay is not None, "Settings has staleCueStyle and staleCueDelay")
        saved = (style.getValue(), delay.getValue())
        style.setValue(STYLE_SUBTLE_OUTLINE)
        delay.setValue(0)
        try:
            count.setValue(SCATTER_COUNT)
            # connectInput refuses an input that is already connected.
            viewer.disconnectInput(0)
            previous = prop("natronGeoBounds")
            require(viewer.connectInput(0, scatter), "connect the Viewer to the GeoScatter")
            # scene_drawn is already true for the previous scene until the view notices the new input.
            ok = yield ("until", lambda: scene_drawn() and prop("natronGeoBounds") != previous, POLL_TIMEOUT_S)
            require(ok, "the 3D view shows the scatter (bounds %r, before the connect %r, error %r)"
                    % (prop("natronGeoBounds"), previous, prop("natronSceneError")))
            yield ("sleep", SETTLE_MS)
            check(not prop("natronStaleCueVisible", False), "stale cue: no cue on a settled view")
            samples = []
            start_sampling(samples, time.time())
            count.setValue(SLOW_SCATTER_COUNT)
            ok = yield ("until", lambda: any(s[3] for s in samples), POLL_TIMEOUT_S)
            check(ok, "stale cue: the 3D view shows the cue while the scatter is out of date")
            if ok:
                shot("m600-stale-cue.png")
            ok = yield ("until", lambda: scene_drawn() and not prop("natronStaleCueVisible", False), POLL_TIMEOUT_S)
            stop_sampling()
            check(ok, "stale cue: the cue goes once the view has caught up")
            check(all(s[4] for s in samples), "stale cue: the view keeps the last scatter up while out of date")
        finally:
            stop_sampling()
            style.setValue(saved[0])
            delay.setValue(saved[1])
            count.setValue(SCATTER_COUNT)

    def playback():
        require(seed.setExpression("frame", False, 0), "seed = frame")
        pv().seek(FIRST)
        ok = yield ("until", lambda: scene_drawn() and prop("natronGeoFrame") == FIRST, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows frame %d of the scatter (%r)" % (FIRST, prop("natronSceneError")))
        fps = float(app.getProjectParam("frameRate").getValue()) if app.getProjectParam("frameRate") else 24.
        period_ms = 1000. / fps
        budget_ms = period_ms + SAMPLE_MS
        stall_ms = 2. * period_ms
        # Unpaced cost of showing one frame on this machine: seek to each frame in turn and wait
        # for the view to draw it. Playback cannot beat this, so a slow runner must not be held to
        # the project rate. Playback frames skip the software-GL wait for the windows that seeks
        # take, so that wait is not part of the cost.
        costs = []
        for f in range(FIRST + 1, LAST + 1):
            t0 = time.time()
            pace_before = float(prop("natronScenePaceWaitMs", 0.) or 0.)
            pv().seek(f)
            ok = yield ("until", lambda f=f: scene_drawn() and prop("natronGeoFrame") == f, POLL_TIMEOUT_S)
            if ok:
                pace_ms = float(prop("natronScenePaceWaitMs", 0.) or 0.) - pace_before
                costs.append(max(0., 1000. * (time.time() - t0) - pace_ms))
        cost_ms = sum(costs) / len(costs) if costs else 0.
        keeps_up = cost_ms <= period_ms
        if not keeps_up:
            budget_ms = max(budget_ms, cost_ms * 1.15 + SAMPLE_MS)
            stall_ms = max(stall_ms, 2. * budget_ms)
        report("NOTE unpaced cost %.1f ms per frame against the %.1f ms frame interval (%s); budget %.0f ms, stall %.0f ms"
               % (cost_ms, period_ms, "keeps up" if keeps_up else "cannot keep up", budget_ms, stall_ms))
        pv().seek(FIRST)
        ok = yield ("until", lambda: scene_drawn() and prop("natronGeoFrame") == FIRST, POLL_TIMEOUT_S)
        require(ok, "the 3D view is back on frame %d after measuring the frame cost" % FIRST)
        report("NOTE native windows in the view's window: %s" % ", ".join(native_widgets()))
        outside = native_widgets(outside_view_only=True)
        check(not outside, "only the 3D view's own widgets have a native window in its window (also: %s)" % ", ".join(outside))
        # The timeline splits each frame's wait for its compose into the main-thread events in it.
        v = view()
        if v is not None:
            v.setProperty("natronSceneRecordPlayback", True)
            v.setProperty("natronSceneRecordMainEvents", True)
        for pass_index in range(2):
            diag("pass %d before seeks" % pass_index)
            # seek() returns early when the timeline is already on the frame, so leave it first to
            # make the seek to FIRST always render.
            other = FIRST + 11
            pv().seek(other)
            ok = yield ("until", lambda: prop("natronGeoFrame") == other, POLL_TIMEOUT_S)
            report("NOTE pass %d: view reached frame %d before seeking back: %r" % (pass_index, other, ok))
            pv().seek(FIRST)
            ok = yield ("until", lambda: scene_drawn() and prop("natronGeoFrame") == FIRST, POLL_TIMEOUT_S)
            diag("pass %d after seeks" % pass_index)
            check(ok, "pass %d: the view is on frame %d before playing" % (pass_index, FIRST))
            yield ("sleep", SETTLE_MS)
            rebuilds = int(prop("natronGeoRefreshRebuilds", 0) or 0)
            present_before = present_counters()
            main_wait_before = float(prop("natronSceneMainWaitMs", 0.) or 0.)
            timeline_before = max([int(e.get("serial", 0)) for e in playback_timeline()] or [0])
            samples = []
            # Only on the untimed pass: a Python filter sees every event and would slow playback.
            census = PaintCensus() if pass_index == 0 else None
            if census is not None:
                QApplication.instance().installEventFilter(census)
            started = time.time()
            start_sampling(samples, started)
            pv().startForward()
            diag("pass %d just after start" % pass_index)

            def at_end():
                shown = [s[2] for s in samples if s[2] is not None]
                wrapped = any(b < a for a, b in zip(shown, shown[1:]))
                return wrapped or (shown and shown[-1] >= LAST) or time.time() - started > PLAY_TIMEOUT_S

            yield ("until", at_end, PLAY_TIMEOUT_S + 5)
            pv().pause()
            stop_sampling()
            if census is not None:
                QApplication.instance().removeEventFilter(census)
                census.note("pass %d over playback" % pass_index)
            diag("pass %d just after pause" % pass_index)
            present_after = present_counters()
            report("NOTE pass %d present counters over playback: %s" % (pass_index, ", ".join(
                "%s +%d" % (name, present_after[name] - present_before[name]) for name in sorted(present_after))))
            # Time the main thread spent blocked on the stage lock or the render thread while playing.
            report("NOTE pass %d main thread waits over playback: %.1f ms total, longest ever %.1f ms"
                   % (pass_index, float(prop("natronSceneMainWaitMs", 0.) or 0.) - main_wait_before,
                      float(prop("natronSceneMainWaitMaxMs", 0.) or 0.)))
            legend = []
            report("NOTE pass %d timeline (ms after stage edit: f frame, dt edit gap, r render start-end, "
                   "fs fence seen, c compose start-end, h handed, b blit, s swap start-end, "
                   "m main-thread events before the compose [start+ms#event]): %s"
                   % (pass_index, timeline_note([e for e in playback_timeline() if int(e.get("serial", 0)) > timeline_before], legend)))
            report("NOTE pass %d main-thread events: %s" % (pass_index, "; ".join("#%d %s" % (k, w) for k, w in enumerate(legend))))
            if pass_index == 1:
                for k in range(0, len(samples), 5):
                    t, tl, gf, cue, shown = samples[k]
                    report("NOTE pass 1 sample %d: t=%.0f ms timeline=%r geoFrame=%r staleCue=%r sceneShown=%r"
                           % (k, 1000. * t, tl, gf, cue, shown))
            shown_at = []
            last = None
            for t, _, frame, _, _ in samples:
                if frame is not None and frame != last:
                    if last is not None and frame < last:
                        break
                    shown_at.append((t, frame))
                    last = frame
            per_frame = [(b[1], 1000. * (b[0] - a[0])) for a, b in zip(shown_at, shown_at[1:])]
            report("NOTE pass %d per-frame ms: %s" % (pass_index, ", ".join("%d:%.0f" % f for f in per_frame)))
            frames_shown = [f for _, f in shown_at]
            skipped = [f for f in range(FIRST, LAST + 1) if f not in frames_shown]
            report("NOTE pass %d: %d frames shown, skipped %r" % (pass_index, len(frames_shown), skipped))
            check(len(frames_shown) >= FRAMES // 2, "pass %d: playback shows the scatter's frames (%d)" % (pass_index, len(frames_shown)))
            # The first frame shown after the one playback starts on also waits for the start of
            # playback, which is not the rate frames come at.
            paced = per_frame[1:]
            mean_ms = sum(ms for _, ms in paced) / len(paced) if paced else 0.
            over = [(f, round(ms)) for f, ms in paced if ms > budget_ms]
            report("NOTE pass %d: mean %.1f ms per frame, over %.0f ms: %r" % (pass_index, mean_ms, budget_ms, over))
            if pass_index == 1:
                check(not skipped or not keeps_up,
                      "pass 1: no frame skipped when the machine keeps up (%r, cost %.1f ms)" % (skipped, cost_ms))
                check(int(prop("natronGeoRefreshRebuilds", 0) or 0) == rebuilds,
                      "pass 1: no frame rebuilds a prim (%r, was %d)" % (prop("natronGeoRefreshRebuilds"), rebuilds))
                check(paced and mean_ms <= budget_ms, "pass 1: frames come at the project rate, or the measured frame cost when the machine is slower (mean %.1f ms, budget %.0f ms)" % (mean_ms, budget_ms))
                stalls = [(f, round(ms)) for f, ms in paced if ms >= stall_ms]
                check(not stalls, "pass 1: no frame takes two frames' time, %.0f ms (%r)" % (stall_ms, stalls))
            yield ("sleep", SETTLE_MS)
        check(not prop("natronSceneError"), "no error after playback (%r)" % (prop("natronSceneError"),))

    def all_steps():
        yield from drag_and_nudge()
        yield from stale_cue()
        yield from playback()

    run(all_steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
