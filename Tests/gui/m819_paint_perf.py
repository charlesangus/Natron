"""Paint-stroke cost in the Viewer's 3D view: how long the view takes to settle after each stroke, and what it holds.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint and into Viewer1, USDTexturePaint's panel open
so the view paints into it. Paint Model is Direct, Tile Resolution 4K (UDIM 1001), Viewer 3D Navigation
preset 0. PAINT_PERF_STROKES (default 40) short Solid strokes are dragged across the quad, one after the
other. After each pen-up the script waits until the view is settled: the scene synced, the node's hidden
paintIdle knob set, no open-stroke overlay and no "Updating scene" cue.

One JSON object per line goes to $NATRON_GUI_TEST_OUT/m819_paint_perf.jsonl: a header with the scene, texture
and GL renderer, then one object per stroke with settle_ms (pen-up to settled), cue_ms (how long the stale
cue was seen, sampled at the 50 ms poll), the process's VmRSS and RssShmem in kB, shm_bytes (everything under
/dev/shm) and the view's natronSceneSyncCount, natronLastSyncMs, natronLiveTextureBytes,
natronLiveTextureVersions, natronPaintPagesBytes, natronLivePrepareCount and natronLastDabDisplayMs
properties, null where the view does not set one. Timings and memory never fail the run; a stroke that does
not settle within SETTLE_TIMEOUT_S, or a setup failure, does.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Timings are meaningful only on a real GPU display.
"""
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STROKES = int(os.environ.get("PAINT_PERF_STROKES", "40"))
POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 60.0
CTRL_TUMBLE_PRESET = 0
DIRECT = 1
TILE_4K = 2
GROWTH_FROM_STROKE = 5
STALE_CUE = "Updating scene"
PROPERTIES = ("natronSceneSyncCount", "natronLastSyncMs", "natronLiveTextureBytes", "natronLiveTextureVersions",
              "natronPaintPagesBytes", "natronLivePrepareCount", "natronLastDabDisplayMs")

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    from guitest import (FIXTURES, OUT, check, plugin_problem, report, require, run, section, viewer_up,
                         widgets_of)

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
    jsonl_path = os.path.join(OUT, "m819_paint_perf.jsonl")

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()

    import guitest
    end_run = guitest.finish

    def finish_restoring_navigation():
        navigation.setValue(original_navigation)
        end_run()

    # finish() exits the process at once, a failed require() included, so a try/finally in steps() would not run.
    guitest.finish = finish_restoring_navigation
    navigation.setValue(CTRL_TUMBLE_PRESET)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("filename").setValue(scene_path)
    paint = app.createNode("USDTexturePaint")
    require(paint is not None, "create USDTexturePaint", plugin_problem("USDTexturePaint"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    paint.setPosition(0, 100)
    viewer.setPosition(0, 200)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def paint_idle():
        knob = paint.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def cue_text():
        return str(prop("natronSceneStaleCueText") or "")

    def settled():
        return (scene_drawn() and paint_idle() and not int(prop("natronScenePaintOverlayCount") or 0)
                and STALE_CUE not in cue_text())

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              Qt.NoModifier))

    def drag(v, start, delta, steps=12):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + delta * (i / float(steps)), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton)

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def status_kb(field):
        try:
            with open("/proc/self/status") as f:
                for line in f:
                    if line.startswith(field + ":"):
                        return int(line.split()[1])
        except (OSError, ValueError, IndexError):
            pass
        return None

    def shm_bytes():
        total = 0
        for root, _, files in os.walk("/dev/shm"):
            for name in files:
                try:
                    total += os.lstat(os.path.join(root, name)).st_size
                except OSError:
                    continue
        return total

    def jsonable(value):
        if value is None or isinstance(value, (bool, int, float, str)):
            return value
        try:
            return int(value)
        except (TypeError, ValueError):
            return str(value)

    def gl_renderer():
        try:
            import ctypes
            import ctypes.util
            from PySide6.QtGui import QOffscreenSurface, QOpenGLContext

            context = QOpenGLContext()
            surface = QOffscreenSurface()
            surface.create()
            if context.create() and context.makeCurrent(surface):
                libgl = ctypes.CDLL(ctypes.util.find_library("GL") or "libGL.so.1")
                libgl.glGetString.restype = ctypes.c_char_p
                libgl.glGetString.argtypes = [ctypes.c_uint]
                raw = libgl.glGetString(0x1F01)
                context.doneCurrent()
                return raw.decode("utf-8", "replace") if raw else None
        except Exception:
            pass
        return None

    def percentile(values, q):
        ordered = sorted(values)
        return ordered[min(len(ordered) - 1, int(round(q * (len(ordered) - 1))))]

    def steps():
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        colour = paint.getParam("strokeColorButton")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)
        paint.getParam("tileResolution").setValue(TILE_4K)
        paint.getParam("paintModel").setValue(DIRECT)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the quad (%r)" % (v.property("natronSceneError") if v else None,))
        ok = yield ("until", settled, SETTLE_TIMEOUT_S)
        require(ok, "the view settles before the first stroke")

        out = open(jsonl_path, "w")
        out.write(json.dumps({
            "header": True, "scene": os.path.basename(scene_path), "udim": 1001, "tile_px": 4096,
            "paint_model": "Direct", "strokes": STROKES, "gl_renderer": gl_renderer(),
            "view_px": [v.width(), v.height()], "display": os.environ.get("DISPLAY"),
            "properties_present": [n for n in PROPERTIES if v.property(n) is not None],
        }) + "\n")
        out.flush()

        v.activateWindow()
        v.setFocus()
        width = v.width()
        height = v.height()
        rows = []
        for n in range(STROKES):
            # Strokes cycle over rows of the middle of the view so each one lands on fresh texels.
            y = int(height * (0.3 + 0.4 * ((n % 8) / 7.)))
            start = QPoint(int(width * 0.4), y)
            delta = QPoint(int(width * 0.2), 0)
            drag(v, start, delta)
            released = time.time()
            QApplication.processEvents()
            cue_seen_s = [0.]
            last_poll = [released]

            def done():
                now = time.time()
                if STALE_CUE in cue_text():
                    cue_seen_s[0] += now - last_poll[0]
                last_poll[0] = now
                return settled()

            ok = yield ("until", done, SETTLE_TIMEOUT_S)
            settle_ms = (time.time() - released) * 1000.
            require(ok, "stroke %d settles within %d s" % (n, SETTLE_TIMEOUT_S))
            row = {"stroke": n, "settle_ms": round(settle_ms, 1), "cue_ms": round(cue_seen_s[0] * 1000., 1),
                   "vm_rss_kb": status_kb("VmRSS"), "rss_shmem_kb": status_kb("RssShmem"),
                   "shm_bytes": shm_bytes()}
            for name in PROPERTIES:
                row[name] = jsonable(v.property(name))
            rows.append(row)
            out.write(json.dumps(row) + "\n")
            out.flush()
        out.close()

        section("Summary")
        settles = [r["settle_ms"] for r in rows]
        late = [r["vm_rss_kb"] for r in rows[GROWTH_FROM_STROKE - 1:] if r["vm_rss_kb"] is not None]
        growth_mb = (late[-1] - late[0]) / 1024. if len(late) > 1 else 0.
        versions = [r["natronLiveTextureVersions"] for r in rows if isinstance(r["natronLiveTextureVersions"], int)]
        report("NOTE m819 %d strokes: pen-up to settled p50 %.0f ms, p95 %.0f ms, max %.0f ms" % (
            len(settles), percentile(settles, 0.5), percentile(settles, 0.95), max(settles)))
        report("NOTE m819 VmRSS growth over strokes %d..%d: %.1f MB; max live texture versions: %s; jsonl: %s" % (
            GROWTH_FROM_STROKE, len(rows), growth_mb, max(versions) if versions else "n/a", jsonl_path))
        print("m819 p50 %.0f ms p95 %.0f ms rss growth %.1f MB max versions %s -> %s" % (
            percentile(settles, 0.5), percentile(settles, 0.95), growth_mb, max(versions) if versions else "n/a",
            jsonl_path))
        check(len(rows) == STROKES, "every stroke settled and was recorded (%d of %d)" % (len(rows), STROKES))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
