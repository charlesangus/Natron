"""Paint-stroke cost in the Viewer's 3D view: how long the view takes to settle after each stroke, and what it holds.

Graph: USDRead(texture-paint-quad.usda; a textured copy of it for Clone and RevealBase) into USDTexturePaint, USDTexturePaint's panel open so the view paints
into it. PAINT_PERF_WIRING picks what Viewer1 shows: "paint" (default) views USDTexturePaint in 3D, as a
user painting does, so the scene display puts the paint on the meshes as natron:// live textures;
"upstream" views the USDRead instead. Paint Model is Direct, Tile Resolution 4K (UDIM 1001), Viewer 3D
Navigation preset 0. PAINT_PERF_STROKES (default 40) short strokes of the brush PAINT_PERF_BRUSH names (default Solid; Eraser, Clone,
ClonePaint, Reveal, RevealBase, Blur, Sharpen, Smear, Dodge or Burn) are dragged across the quad, one
after the other. After each pen-up the script waits until the view is settled (the scene synced, the node's
hidden paintIdle knob set, no open-stroke overlay and no "Updating scene" cue) and the stroke landed (the
hidden bakeGeneration knob advanced). It then waits for the hidden paintSynced knob, set once the
stroke's pages are read back and written into the stored textures, before reading the row, so the
file-backed counters hold the stroke; settle_ms leaves that wait out. A stroke that settles without
landing fails a check and the run goes on. Before the first stroke the cursor hovers over the quad and the
script waits for the hidden paintPrepared knob, set once the paint a pen-down there starts is readied, and then
for the view to be settled; builds without the knob skip both waits.

One JSON object per line goes to $NATRON_GUI_TEST_OUT/m819_paint_perf.jsonl: a header with the scene, texture,
wiring and GL renderer, a baseline row (stroke -1) read before the hover, a second baseline row with "prepared"
read once the hover readied the paint, against which stroke 0's delta is taken, then one object per stroke
with settle_ms (pen-up to settled), cue_ms (how long the stale cue was seen, sampled at the 50 ms poll),
landed, bake_generation, the process's VmRSS and RssShmem in kB, shm_bytes (everything under /dev/shm) and
the view's properties in PROPERTIES, null where the view does not set one. Strokes cycle over VIEW_ROWS rows of
the view: view_row is the stroke's row and fresh_row whether it is the first stroke on that row. The drag is paced in real time (30
moves, 16 ms apart) so frames draw mid-stroke. Six properties time a stroke's phases: natronStrokePaintDirectInStrokeMs
and natronStrokePaintDirectAfterPenUpMs (time inside paintDirect before and after pen-up), natronStrokePenUpSyncMs
(bringing the frozen textures up to date at pen-up), natronStrokeCommitMs (commitStroke), natronPenDownToFirstFrameMs (pen-down to the
first frame carrying a live patch) and natronPenUpToFinalFrameMs (pen-up to the last such frame).
natronPenUpToFinalDeviceFrameMs and natronPenUpToHostFrameMs split that last frame by how its paint came,
composed on the device or in host memory; natronPenUpToIdleMs is pen-up to the paintIdle knob being set,
which the summary gates on, settle_ms standing in for it on builds without it. The natronStrokeFirstPaint*,
natronStrokeFinalPaint*, natronStrokeSync* and natronStrokeTrim* moments are ms after pen-down (first paint)
or pen-up (the rest), null when that stroke had none; natronStrokeFinal*Ms split the final paint, and
natronStrokeFirstHandOff says how the first paint reached the viewports (composed, deferred or lagging).
natronStrokeMoveToFrameMs is the list of every move's wait for the next patch frame, in move order.
natronStrokeMoveTimeline is, alongside it, a dict per move of ms after the move: notice (the first live paint
delivery notice the main thread took after it), and of the frame that showed it start (asked of the render thread),
rendered (its render back on the main thread), ready (the GPU found done with it) and shown (drawn), null where
not known.
natronPenUpFinalDeliverySeq numbers the stroke's last delivery; natronPenUpFinalDeliveryWrittenMs and
natronPenUpFinalDeliveryFrameMs are when the view wrote it and drew the first frame showing it, ms after pen-up,
null when that delivery was not the one written. natronPenUpNonFinalHandOffMs and natronPenUpCatchUpPaintMs are
the last device hand-off other than a stroke's last, and the last catch-up paint request, ms after pen-up. The
natronStrokeFirstPaintDabs, *DabMisses, *DabsWithoutPages and *EmptyBatches count the first paint's dabs, those
whose ray missed the surface, those that reached no page, and its device batches that laid no page.
natronStrokeFinalWorkEndedMs and natronStrokeFinalCompletionMs are when the bake work that painted the stroke's
last paint returned and when its completion began on the main thread; natronPenUpLastArrivalTakenMs is when the
main thread last took a live paint delivery's notice, and natronPenUpLastArrivalStartedFrame whether a frame
started from it, ms after pen-up; natronStrokeFinalCompletionEndedMs is when that completion returned, and
natronPenUpHandlerMs what the node's pen-up handler took. natronStrokeFirst{Evaluate,LayHost,LayDevice,SyncHeld,
Compose}Ms split the first paint as the final ones split the last. natronStrokeMain* and natronPenUpMain* time
the main thread's events from pen-down to pen-up and in the 300 ms after pen-up: how many, the busy ms, and the
three longest as {at, ms, what}, at in ms since pen-down or pen-up (negative for the event running at pen-up),
what the event type and receiver. natronStrokePaints, natronStrokePaintMaxMs, natronPenUpPaints,
natronPenUpPaintMaxMs and natronPenUpPaintTotalMs count and time the view's paints in the stroke and after
pen-up. settle_poll_max_ms and settle_poll_total_ms are what the script's own settle checks took on the main
thread after pen-up; the header's widget_walk_ms is one walk of every widget, which the checks avoid by keeping
the view they found. Before each row the script calls
the view's refreshPaintCounters(), since the view publishes its counters only on syncs; natronCountersAgeMs
is how old the counters were before that call. Every row but the first baseline has "delta", the change of each
numeric field since the row before, and attributed_bytes, the sum of the ATTRIBUTED properties: what the
live textures, paint pages, coverage, image cache and allocator's free lists hold, plus Storm's textures on
a software GL renderer, where they live in process memory. Bytes are bytes, *_kb fields kB, *_ms fields ms.

PAINT_PERF_ANIMATED=1 sets Texture Mode to Animated before the strokes, which then live on frame 1 alone, and
after the summary steps the timeline across STEP_FRAMES, frames that draw no stroke and so share one texture
version. Once the first of them settled, stepping to the others must leave STEP_COUNTERS as they were: no new
texture version and no tile rendered (natronLiveTexturesRendered). natronLivePrepareCount is reported, not checked,
since the view hands every synced frame to prepare(), which finds its textures already there. The steps are
"step" rows in the jsonl.

PAINT_PERF_TRIM_EVERY=N (default 0) has the view measure VmRSS before and after malloc_trim(0) after every
Nth stroke, as rss_before_trim_kb and rss_after_trim_kb; it is always measured after the last stroke, once
that row's other fields are read. Trimming returns freed memory, so it changes the RSS of later strokes.

Clone copies the background, a texture with nothing painted on it, and ClonePaint the foreground, painted
beforehand; both from a source set with a Shift+Ctrl click CLONE_SOURCE_OFFSET of the view away from the first
press. Reveal paints a CheckerBoard on the Bg2 input, its Source when the tool is picked, and RevealBase the
background, the texture under the paint.

Brushes whose result depends on paint already on the texture (Eraser, ClonePaint, Reveal, RevealBase, Blur, Sharpen,
Smear, Dodge, Burn) change little or no texel on a fresh texture, so no stroke frame would arrive. For those the script first lays
PREPAINT_STROKES vertical Solid strokes in varied colours across the stroke area, then switches to the measured
brush; they are not in the measured rows, and the header's "prepaint" lists their colours (null for Solid).

Visible check (wiring "paint"): the first stroke, the middle one of the fresh-row strokes and the last of them
(strokes on a repeat row repaint what the same brush left, so they cannot be asked to change pixels) are
grabbed from the screen before and after, in a band VISIBLE_BAND of the view's height around the stroke's row,
as wide as the stroke. The grabs run with the pointer parked off the quad, between the timed windows: the
before grab after the previous row was read, the after grab once the stroke's row was read. A pixel counts
when a channel moved by more than CHANGED_LEVELS levels, and at least VISIBLE_PIXELS of them, for every
brush, are required; the count is the row's visible_px (null on strokes not grabbed). What each brush
changes there, under the set-up above: Solid and the pre-paint's strips, Eraser the strips it wipes, Clone
the textured background copied onto the blank texture, ClonePaint the strips copied from beside the
stroke, Reveal the CheckerBoard over the strips, RevealBase the textured background over them, and
Blur, Sharpen, Smear, Dodge and Burn the strips' edges and colours under the stroke.

Timings and memory never fail the run; a stroke that does not settle within SETTLE_TIMEOUT_S, a stroke that
produces no patch frame (wiring "paint"), strokes that leave the view looking as it did before them (wiring
"paint"), a sampled stroke that changes fewer than VISIBLE_PIXELS pixels of its footprint (see below),
a run with no stroke rows, a Natron that exits before the stroke loop
finishes, or a setup failure, does.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Timings are meaningful only on a real GPU display.
"""
import atexit
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STROKES = int(os.environ.get("PAINT_PERF_STROKES", "40"))
WIRING = os.environ.get("PAINT_PERF_WIRING", "paint")
TRIM_EVERY = int(os.environ.get("PAINT_PERF_TRIM_EVERY", "0"))
BRUSH = os.environ.get("PAINT_PERF_BRUSH", "Solid")
ANIMATED = os.environ.get("PAINT_PERF_ANIMATED", "0") not in ("", "0")
ANIMATED_MODE = 1
STEP_FRAMES = (3, 4, 5, 6, 4, 3)
STEP_COUNTERS = ("natronLiveTextureVersions", "natronLiveTexturesRendered")
# Brush name to the viewer-toolbar tool id of the paint node's tool knobs.
BRUSH_TOOLS = {"Solid": "PaintSolidTool", "Eraser": "EraserTool", "Clone": "CloneTool",
               "ClonePaint": "CloneTool", "Reveal": "RevealTool", "RevealBase": "RevealTool", "Blur": "BlurTool",
               "Sharpen": "SharpenTool", "Smear": "SmearTool", "Dodge": "DodgeTool", "Burn": "BurnTool"}
PAINT_DEPENDENT = ("Eraser", "ClonePaint", "Reveal", "RevealBase", "Blur", "Sharpen", "Smear", "Dodge", "Burn")
# Brush name to the entry of the Source menu it paints from: 0 foreground, 1 background, 2 the Bg2 input.
BRUSH_SOURCES = {"Clone": 1, "ClonePaint": 0, "Reveal": 2, "RevealBase": 1}
BG2_INPUT = 1
TEXTURED = ("Clone", "RevealBase")
TEXTURE_PX = 1024
# Of the view's size, so that every stroke's source lies on the quad and off the pre-paint's spacing.
CLONE_SOURCE_OFFSET = (-0.025, 0.1)
# The part of the view the strokes cover, as left, top, right and bottom fractions of its size.
STROKE_AREA = (0.41, 0.24, 0.62, 0.66)
# Over this many 8-bit levels in a channel a pixel counts as changed, and this many such pixels as painted.
CHANGED_LEVELS = 4
CHANGED_PIXELS = 50
VISIBLE_PIXELS = 50
VISIBLE_BAND = 0.03
PREPAINT_COLOURS = ((1., 0., 0.), (0., 1., 0.), (0., 0., 1.), (1., 1., 0.))
PREPAINT_X = (0.42, 0.47, 0.52, 0.57)
VIEW_ROWS = 16
POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 60.0
CTRL_TUMBLE_PRESET = 0
DIRECT = 1
TILE_4K = 2
GROWTH_FROM_STROKE = 5
SETTLE_LOOK_MS = 1000
STALE_CUE = "Updating scene"
DRAG_STEPS = 30
DRAG_STEP_MS = 16
PROPERTIES = ("natronSceneSyncCount", "natronLastSyncMs", "natronLiveTextureBytes", "natronLiveTextureVersions",
              "natronLiveTextureMaxVersionsPerKey", "natronPaintPagesBytes", "natronPaintPagesLimitBytes",
              "natronLivePrepareCount", "natronLiveTexturesRendered", "natronLivePaintRung", "natronLivePatchReadbacks",
              "natronStrokeFrames", "natronStrokeMoves",
              "natronStrokeFrameIntervalP50Ms", "natronStrokeFrameIntervalP95Ms", "natronStrokeFrameIntervalMaxMs",
              "natronStrokeMoveToFrameP50Ms", "natronStrokeMoveToFrameP95Ms", "natronStrokeMoveToFrameMaxMs",
              "natronStrokeMoveToFrameMs", "natronStrokeMoveTimeline",
              "natronStrokePaintDirectInStrokeMs", "natronStrokePaintDirectAfterPenUpMs", "natronStrokePenUpSyncMs",
              "natronStrokeCommitMs", "natronPenUpToFinalFrameMs", "natronPenDownToFirstFrameMs",
              "natronPaintNodes", "natronPaintRenderCount", "natronPaintTileBuildCount", "natronPaintStrokeCommits",
              "natronDirectReplayCount", "natronDirectPrivateReplayCount", "natronDirectLiveRestartCount", "natronDirectDabsLaidCount",
              "natronDirectPaints", "natronDirectPublishCount", "natronDirectBusy", "natronDirectJournalBytes",
              "natronDirectJournalBudgetBytes", "natronDirectBaseResidentBytes", "natronDirectBelowResidentBytes",
              "natronDirectPagesResidentBytes", "natronDirectPagesSpilledBytes", "natronDirectCoverageBytes",
              "natronTileReadCount", "natronTileReadBytes", "natronTileWriteCount", "natronTileWriteBytes",
              "natronImageCacheBytes", "natronStormTextureBytes", "natronMallocArenaBytes", "natronMallocMmapBytes",
              "natronMallocInUseBytes", "natronMallocFreeBytes",
              "natronLiveAdoptCount", "natronLiveAdoptRefusedNoFinalPaint", "natronLiveAdoptRefusedNotFrozen",
              "natronLiveAdoptRefusedUnpatched", "natronLiveAdoptRefusedNonPaintInvalid",
              "natronLiveAdoptRefusedVaryingAtFreeze", "natronLiveAdoptRefusedVaryingNow",
              "natronLiveAdoptRefusedNonPaintChanged", "natronLiveAdoptRefusedIncompletePatch",
              "natronLiveAdoptRefusedNotFrameKeyed", "natronLiveFrameVersionsRetired",
              "natronLiveAdoptGuardBrokenNonPaint", "natronLiveAdoptGuardBrokenStrokes", "natronLiveAdoptLastChange",
              "natronLargeBufferMappedBytes", "natronLargeBufferMaps", "natronPaintBandBytes",
              "natronGpuDabStrokes", "natronGpuDabFallbacks", "natronGpuDabMs", "natronGpuDabDeviceMs",
              "natronGpuDabHostMs", "natronGpuDabSubmits", "natronGpuDabLays", "natronDabsWalked", "natronPaintBandDecodes", "natronGpuDabPagesRead",
              "natronGpuDabPagesUploaded", "natronGpuDabPagesReadBack", "natronGpuDabSurfaceChunks",
              "natronGpuComposeRingPagesRead", "natronGpuPagesFromResident",
              "natronGpuClonePrefetchedPages", "natronGpuClonePrefetchHits", "natronGpuCloneSourcePagesRead",
              "natronPenUpToFinalDeviceFrameMs", "natronPenUpToHostFrameMs", "natronPenUpToIdleMs",
              "natronStrokeRefreshOverlaysMs", "natronStrokeFirstPaintQueuedMs", "natronStrokeFirstPaintStartedMs",
              "natronStrokeFirstPaintSubmittedMs", "natronStrokeFirstHandOff", "natronStrokeFinalPaintQueuedMs",
              "natronStrokeFinalPaintStartedMs", "natronStrokeFinalPaintEndedMs", "natronStrokeFinalEvaluateMs",
              "natronStrokeFinalLayHostMs", "natronStrokeFinalLayDeviceMs", "natronStrokeFinalSyncHeldMs",
              "natronStrokeFinalComposeMs", "natronStrokeSyncStartMs", "natronStrokeSyncLandedMs",
              "natronStrokeSyncRewrittenMs", "natronStrokeSyncPublishHostMs", "natronStrokeBalanceMs",
              "natronStrokeBalanceEvictedPages", "natronStrokeTrimStartMs", "natronStrokeTrimEndMs",
              "natronStrokeFinalHandOff", "natronStrokeFinalDeliveryPublishedMs", "natronStrokeFinalDeliveryWrittenMs",
              "natronPenUpHostTexelsChanged", "natronPenUpToChangedHostFrameMs", "natronPenUpToFinalPixelsFrameMs",
              "natronPaintPreparedResidentBytes", "natronPaintPrepareOutcomes", "natronPaintPrepareAdoptions",
              "natronPenUpFinalDeliverySeq", "natronPenUpFinalDeliveryWrittenMs", "natronPenUpFinalDeliveryFrameMs",
              "natronPenUpNonFinalHandOffMs", "natronPenUpCatchUpPaintMs", "natronStrokeFirstPaintDabs",
              "natronStrokeFirstPaintDabMisses", "natronStrokeFirstPaintDabsWithoutPages",
              "natronStrokeFirstPaintEmptyBatches", "natronStrokeFirstPaintSubmits", "natronStrokeFinalWorkEndedMs", "natronStrokeFinalCompletionMs",
              "natronPenUpLastArrivalTakenMs", "natronPenUpLastArrivalStartedFrame",
              "natronStrokeFinalCompletionEndedMs", "natronPenUpHandlerMs", "natronStrokeFirstEvaluateMs",
              "natronStrokeFirstLayHostMs", "natronStrokeFirstLayDeviceMs", "natronStrokeFirstSyncHeldMs",
              "natronStrokeFirstComposeMs", "natronStrokeMainEvents", "natronStrokeMainBusyMs", "natronStrokeMainLongest",
              "natronPenUpMainEvents", "natronPenUpMainBusyMs", "natronPenUpMainLongest", "natronStrokePaints",
              "natronStrokePaintMaxMs", "natronPenUpPaints", "natronPenUpPaintMaxMs", "natronPenUpPaintTotalMs",
              "natronPenDownPressToHandlerMs", "natronPenDownHandlerReturnedMs", "natronPenUpSyncShownHoldMs",
              "natronStrokeArrivalsStarted", "natronStrokeArrivalsRunning", "natronStrokeArrivalsInFlight",
              "natronStrokeArrivalsReady", "natronStrokeArrivalsRefused", "natronPenDownFrames",
              "natronPaintPrepareWarmMs", "natronPaintPrepareExecuteMs")
# Strokes whose rows keep natronPenDownFrames, the per-frame timers from the press to the first painted frame.
PEN_DOWN_FRAME_STROKES = (0, 1)
# Strokes after which the view writes malloc_info() XML next to the jsonl, as m819_malloc_<stroke>.xml.
MALLOC_INFO_STROKES = (0, 5)
# natronPaintPagesBytes covers every resident paint page, the journals' included, so the per-role page
# counters and natronDirectJournalBytes are left out of the sum.
ATTRIBUTED = ("natronLiveTextureBytes", "natronPaintPagesBytes", "natronDirectCoverageBytes", "natronImageCacheBytes",
              "natronMallocFreeBytes", "natronPaintBandBytes")
SOFTWARE_GL = ("llvmpipe", "softpipe", "lavapipe", "swrast")

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QWidget

    from guitest import (FIXTURES, OUT, check, plugin_problem, report, require, run, section, viewer_up,
                         widgets_of)

    def write_textured_quad(path):
        """Writes the quad of the scene at path with a texture on it into OUT. The new scene's path."""
        image = QImage(TEXTURE_PX, TEXTURE_PX, QImage.Format_RGB32)
        for y in range(TEXTURE_PX):
            for x in range(TEXTURE_PX):
                image.setPixel(x, y, 0xff000000 | (x * 255 // TEXTURE_PX) << 16 | (y * 255 // TEXTURE_PX) << 8
                               | (192 if (x // 32 + y // 32) % 2 else 32))
        directory = os.path.abspath(OUT)
        require(image.save(os.path.join(directory, "m819_quad.png")), "write the quad's texture")
        with open(path) as f:
            text = f.read()
        before, mesh, after = text.partition('    def Mesh "Quad"\n    {\n')
        require(bool(mesh), "the fixture holds the quad")
        textured = os.path.join(directory, "m819_textured_quad.usda")
        with open(textured, "w") as f:
            f.write(before)
            f.write('    def Material "Look"\n    {\n'
                    '        token outputs:surface.connect = </World/Look/Surface.outputs:surface>\n'
                    '        def Shader "Surface"\n        {\n'
                    '            uniform token info:id = "UsdPreviewSurface"\n'
                    '            color3f inputs:diffuseColor.connect = </World/Look/Texture.outputs:rgb>\n'
                    '            token outputs:surface\n        }\n'
                    '        def Shader "Texture"\n        {\n'
                    '            uniform token info:id = "UsdUVTexture"\n'
                    '            asset inputs:file = @./m819_quad.png@\n'
                    '            float2 inputs:st.connect = </World/Look/Reader.outputs:result>\n'
                    '            float3 outputs:rgb\n        }\n'
                    '        def Shader "Reader"\n        {\n'
                    '            uniform token info:id = "UsdPrimvarReader_float2"\n'
                    '            string inputs:varname = "st"\n'
                    '            float2 outputs:result\n        }\n    }\n')
            f.write('    def Mesh "Quad" (\n        prepend apiSchemas = ["MaterialBindingAPI"]\n    )\n    {\n'
                    '        rel material:binding = </World/Look>\n')
            f.write(after)
        return textured

    require(WIRING in ("paint", "upstream"), "PAINT_PERF_WIRING is paint or upstream (%r)" % (WIRING,))
    require(BRUSH in BRUSH_TOOLS, "PAINT_PERF_BRUSH is one of %s (%r)" % (", ".join(sorted(BRUSH_TOOLS)), BRUSH))
    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
    if BRUSH in TEXTURED:
        scene_path = write_textured_quad(scene_path)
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
    checker = app.createNode("CheckerBoard") if BRUSH == "Reveal" else None
    require(checker is not None or BRUSH != "Reveal", "create CheckerBoard", plugin_problem("CheckerBoard"))
    usd.setPosition(0, 0)
    paint.setPosition(0, 100)
    viewer.setPosition(0, 200)
    if checker is not None:
        checker.setPosition(200, 0)

    found_view = [None]

    def view():
        # Walking every widget takes tens of ms on the main thread with the panels open, so a settle
        # check that did it would hold back the very completion and frame it waits for.
        cached = found_view[0]
        if cached is not None:
            try:
                if cached.isVisible():
                    return cached
            except RuntimeError:
                pass
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        found_view[0] = views[0] if views else None
        return found_view[0]

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def paint_idle():
        knob = paint.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def has_paint_synced():
        # Builds before the background page sync have no paintSynced knob; the wait is skipped on them.
        return paint.getParam("paintSynced") is not None

    def paint_synced():
        knob = paint.getParam("paintSynced")
        return knob is None or bool(knob.getValue())

    def has_paint_prepared():
        # Builds before hover preparation have no paintPrepared knob; the hover wait is skipped on them.
        return paint.getParam("paintPrepared") is not None

    def paint_prepared():
        knob = paint.getParam("paintPrepared")
        return knob is None or bool(knob.getValue())

    def cue_text():
        return str(prop("natronSceneStaleCueText") or "")

    def settled():
        return (scene_drawn() and paint_idle() and not int(prop("natronScenePaintOverlayCount") or 0)
                and STALE_CUE not in cue_text())

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              modifiers))

    def drag(v, start, delta, steps=DRAG_STEPS):
        # The event loop runs between moves, as it does under a real pen, so frames draw mid-stroke.
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            yield ("sleep", DRAG_STEP_MS)
            mouse(v, QEvent.MouseMove, start + delta * (i / float(steps)), Qt.NoButton, Qt.LeftButton)
        yield ("sleep", DRAG_STEP_MS)
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton)

    held = []

    def switch_button():
        for tab in widgets_of("ViewerTab"):
            if tab.isVisible():
                held.append(tab)
                button = tab.findChild(QWidget, "viewer3DButton")
                if button is not None:
                    held.append(button)
                return button
        return None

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
        if isinstance(value, (list, tuple)):
            return [jsonable(item) for item in value]
        if isinstance(value, dict):
            return {str(key): jsonable(item) for key, item in value.items()}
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

    def refresh_counters(v):
        """Publishes the view's counters now; how old the ones it held were, in ms, or None."""
        published = v.property("natronCountersPublishedMs")
        age = None
        if published is not None:
            age = int(time.time() * 1000.) - int(published)
        QMetaObject.invokeMethod(v, "refreshPaintCounters")
        return age

    def measure_trim(v):
        QMetaObject.invokeMethod(v, "measureMallocTrim")
        return jsonable(v.property("natronRssBeforeTrimKb")), jsonable(v.property("natronRssAfterTrimKb"))

    def dump_malloc_info(v, stroke):
        path = os.path.join(OUT, "m819_malloc_%d.xml" % stroke)
        QMetaObject.invokeMethod(v, "dumpMallocInfo", Q_ARG("QString", path))
        return path if os.path.isfile(path) else None

    def read_row(v, row):
        row["natronCountersAgeMs"] = refresh_counters(v)
        row["vm_rss_kb"] = status_kb("VmRSS")
        row["rss_shmem_kb"] = status_kb("RssShmem")
        row["shm_bytes"] = shm_bytes()
        for name in PROPERTIES:
            row[name] = jsonable(v.property(name))
        if row.get("stroke") not in PEN_DOWN_FRAME_STROKES:
            row.pop("natronPenDownFrames", None)
        return row

    def attributed_bytes(row, software_gl):
        names = ATTRIBUTED + (("natronStormTextureBytes",) if software_gl else ())
        return sum(row[n] for n in names if isinstance(row.get(n), int) and not isinstance(row.get(n), bool))

    def deltas(row, previous):
        out = {}
        for name, value in row.items():
            before = previous.get(name)
            if (isinstance(value, (int, float)) and not isinstance(value, bool) and isinstance(before, (int, float))
                    and not isinstance(before, bool)):
                out[name] = value - before
        return out

    def percentile(values, q):
        ordered = sorted(values)
        return ordered[min(len(ordered) - 1, int(round(q * (len(ordered) - 1))))]

    def pick_brush(brush):
        """Picks brush in the viewer toolbar's tool menus."""
        tool_id = BRUSH_TOOLS[brush]
        for button in widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                for act in button.actions():
                    data = act.data()
                    if data and len(data) > 1 and data[1] == tool_id:
                        held.append(act)
                        act.trigger()
                        QApplication.processEvents()
                        return
            except RuntimeError:
                continue
        require(False, "the viewer toolbar offers the %s brush (%s)" % (brush, tool_id))

    def use_brush(brush):
        """Picks brush, its Source and, for Clone, the point it copies from."""
        pick_brush(brush)
        if brush in BRUSH_SOURCES:
            source = paint.getParam("strokeSource")
            require(source is not None, "USDTexturePaint has the Source menu")
            source.setValue(BRUSH_SOURCES[brush])
            QApplication.processEvents()
        v = view()
        v.activateWindow()
        v.setFocus()
        if BRUSH_TOOLS[brush] == "CloneTool":
            at = QPoint(int(v.width() * (0.415 + CLONE_SOURCE_OFFSET[0])),
                        int(v.height() * (0.25 + CLONE_SOURCE_OFFSET[1])))
            modifiers = Qt.ShiftModifier | Qt.ControlModifier
            mouse(v, QEvent.MouseButtonPress, at, Qt.LeftButton, Qt.LeftButton, modifiers)
            mouse(v, QEvent.MouseButtonRelease, at, Qt.LeftButton, Qt.NoButton, modifiers)
            ok = yield ("until", lambda: len(list(prop("natronScenePaintCloneSource") or [])) >= 2, POLL_TIMEOUT_S)
            require(ok, "the Shift+Ctrl click sets the clone source")

    def stroke_area(area=STROKE_AREA):
        """The part of the view that area (left, top, right, bottom fractions) covers, as it is on screen."""
        v = view()
        QApplication.processEvents()
        left, top, right, bottom = area
        at = v.mapToGlobal(QPoint(int(v.width() * left), int(v.height() * top)))
        return QGuiApplication.primaryScreen().grabWindow(
            0, at.x(), at.y(), int(v.width() * (right - left)), int(v.height() * (bottom - top))).toImage()

    def save_look(image, name):
        path = os.path.join(OUT, name)
        report("NOTE m819 stroke area saved to %s: %r" % (path, image.save(path)))

    def changed_pixels(a, b):
        """How many pixels differ between the images a and b; None where they cannot be compared."""
        if a.isNull() or a.size() != b.size():
            return None
        count = 0
        for y in range(a.height()):
            for x in range(a.width()):
                p = a.pixel(x, y)
                q = b.pixel(x, y)
                count += p != q and any(abs(((p >> shift) & 255) - ((q >> shift) & 255)) > CHANGED_LEVELS
                                        for shift in (0, 8, 16))
        return count

    def park_pointer(v):
        """Rests the pointer off the quad, so no brush ring or source preview lies in a grabbed band."""
        mouse(v, QEvent.MouseMove, QPoint(int(v.width() * 0.9), int(v.height() * 0.9)), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_LOOK_MS)

    def footprint(y_fraction):
        top = y_fraction - VISIBLE_BAND / 2
        return stroke_area((0.415, top, 0.615, top + VISIBLE_BAND))

    def visible_samples():
        """The strokes grabbed: the first, the middle and the last of those on a row no earlier stroke used."""
        fresh_count = min(STROKES, VIEW_ROWS)
        return sorted(set((0, fresh_count // 2, fresh_count - 1))) if fresh_count > 0 else []

    def steps():
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        if checker is not None:
            require(paint.connectInput(BG2_INPUT, checker), "connect the CheckerBoard to USDTexturePaint's Bg2 input")
        if WIRING == "paint":
            view3d = viewer.getParam("view3D")
            require(view3d is not None, "the Viewer has a view3D parameter")
            view3d.setValue(True)
            require(viewer.connectInput(0, paint), "connect the Viewer to USDTexturePaint")
        else:
            require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        colour = paint.getParam("strokeColor")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)
        paint.getParam("tileResolution").setValue(TILE_4K)
        paint.getParam("paintModel").setValue(DIRECT)
        if ANIMATED:
            paint.getParam("textureMode").setValue(ANIMATED_MODE)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        if WIRING == "paint":
            ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
            if not ok:
                button = switch_button()
                require(button is not None and button.isEnabled(), "the toolbar's 3D button is enabled")
                if not button.isChecked():
                    button.click()
                ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
            require(ok, "the Viewer shows USDTexturePaint in 3D")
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
        synced_available = has_paint_synced()
        if synced_available:
            ok = yield ("until", paint_synced, SETTLE_TIMEOUT_S)
            require(ok, "the painted pages are synced before the first stroke")
        else:
            report("paintSynced knob unavailable on this build; the page-sync wait is skipped")

        renderer = gl_renderer()
        software_gl = any(name in (renderer or "").lower() for name in SOFTWARE_GL)
        walk_started = time.time()
        widgets_of("SceneViewport")
        widget_walk_ms = (time.time() - walk_started) * 1000.
        out = open(jsonl_path, "w")
        prepaint_colours = [list(c) for c in PREPAINT_COLOURS] if BRUSH in PAINT_DEPENDENT else None
        out.write(json.dumps({
            "header": True, "scene": os.path.basename(scene_path), "udim": 1001, "tile_px": 4096,
            "paint_model": "Direct", "wiring": WIRING, "brush": BRUSH, "strokes": STROKES, "trim_every": TRIM_EVERY,
            "animated": ANIMATED, "step_frames": list(STEP_FRAMES) if ANIMATED else None,
            "prepaint": prepaint_colours, "visible_min_px": VISIBLE_PIXELS,
            "gl_renderer": renderer, "software_gl": software_gl,
            "attributed": list(ATTRIBUTED) + (["natronStormTextureBytes"] if software_gl else []),
            "view_px": [v.width(), v.height()], "display": os.environ.get("DISPLAY"),
            "gl_swap_interval": v.property("natronGlSwapInterval"),
            "paint_synced_available": synced_available, "widget_walk_ms": round(widget_walk_ms, 2),
            "properties_present": [n for n in PROPERTIES if v.property(n) is not None],
        }) + "\n")
        out.flush()

        v.activateWindow()
        v.setFocus()
        width = v.width()
        height = v.height()
        if prepaint_colours:
            landed_count = 0
            for i, rgb in enumerate(prepaint_colours):
                for dim, value in enumerate(rgb):
                    colour.setValue(value, dim)
                generation = bake_generation()
                start = QPoint(int(width * PREPAINT_X[i]), int(height * 0.25))
                yield from drag(v, start, QPoint(0, int(height * 0.5)))
                QApplication.processEvents()
                ok = yield ("until", lambda: settled() and bake_generation() > generation, SETTLE_TIMEOUT_S)
                landed_count += bool(ok)
                check(ok, "pre-paint stroke %d (Solid, colour %r) landed within %d s" % (i, rgb, SETTLE_TIMEOUT_S))
            for dim, value in enumerate((1., 0., 0.)):
                colour.setValue(value, dim)
            out.write(json.dumps({"header": True, "prepaint_landed": landed_count}) + "\n")
            out.flush()
            ok = yield ("until", settled, SETTLE_TIMEOUT_S)
            require(ok, "the view settles after the pre-paint")
            ok = yield ("until", paint_synced, SETTLE_TIMEOUT_S)  # true at once without the knob
            require(ok, "the pre-paint's pages sync within %d s" % SETTLE_TIMEOUT_S)
        # The Solid brush draws no preview of its source, so both looks are taken with it picked.
        looked_before = None
        if WIRING == "paint":
            # The pointer rests where it does for the after look, so its ring cannot count as a change.
            mouse(v, QEvent.MouseMove, QPoint(int(width * 0.9), int(height * 0.9)), Qt.NoButton, Qt.NoButton)
            yield ("sleep", SETTLE_LOOK_MS)
            looked_before = stroke_area()
            save_look(looked_before, "m819_before.png")
        if BRUSH != "Solid":
            yield from use_brush(BRUSH)

        baseline = read_row(v, {"stroke": -1, "baseline": True, "bake_generation": bake_generation()})
        baseline["attributed_bytes"] = attributed_bytes(baseline, software_gl)
        out.write(json.dumps(baseline) + "\n")
        out.flush()
        # A user moves over the quad before the first pen-down, which readies the paint under it.
        prepared_available = has_paint_prepared()
        # Builds before the changed-texel count lack the method; it is left uninvoked there.
        if v.metaObject().indexOfMethod("countHostTexelsChanged(bool)") >= 0:
            QMetaObject.invokeMethod(v, "countHostTexelsChanged", Q_ARG(bool, True))
        mouse(v, QEvent.MouseMove, QPoint(int(width * 0.4), int(height * 0.5)), Qt.NoButton, Qt.NoButton)
        if prepared_available:
            ok = yield ("until", paint_prepared, SETTLE_TIMEOUT_S)
            require(ok, "hovering with the brush readies the paint before the first stroke")
            # The prepare's scene sync draws its frames after the knob is set on builds that set it early.
            ok = yield ("until", settled, SETTLE_TIMEOUT_S)
            require(ok, "the view settles after the hover readied the paint")
            refresh_counters(v)
            resident = v.property("natronPaintPreparedResidentBytes")
            report("NOTE m819 prepare outcomes %r, resident bytes %r" % (
                jsonable(v.property("natronPaintPrepareOutcomes")), jsonable(resident)))
            # Builds before the prepare outcomes do not publish the resident bytes.
            # A run without a GPU that paints records why rather than laying tiles resident.
            outcomes = dict(v.property("natronPaintPrepareOutcomes") or {})
            if resident is not None and not set(outcomes) & {"no device", "no resident upload"}:
                require(int(resident) > 0, "hovering laid the base tiles resident on the GPU (%r bytes)" % resident)
        else:
            report("paintPrepared knob unavailable on this build; the hover wait is skipped")
        rows = []
        previous = baseline
        if prepared_available:
            # Stroke 0's delta then holds the pen-down's work alone, not the prepare's.
            prepared = read_row(v, {"stroke": -1, "baseline": True, "prepared": True})
            prepared["attributed_bytes"] = attributed_bytes(prepared, software_gl)
            prepared["delta"] = deltas(prepared, baseline)
            out.write(json.dumps(prepared) + "\n")
            out.flush()
            previous = prepared
        loop_done = [False]

        def exited_early():
            if not loop_done[0]:
                check(False, "Natron exited before the stroke loop finished (%d of %d strokes recorded)" % (
                    len(rows), STROKES))
        atexit.register(exited_early)
        before_strokes = previous
        touched_rows = set()
        for n in range(STROKES):
            generation = bake_generation()
            # Strokes cycle over rows of the middle of the view, so the first VIEW_ROWS each touch a fresh row and
            # later ones repaint a row. Every press and move lies on the quad under the default camera, so the
            # first paint lays the press dab.
            view_row = n % VIEW_ROWS
            fresh_row = view_row not in touched_rows
            touched_rows.add(view_row)
            row_fraction = 0.25 + 0.4 * (view_row / float(VIEW_ROWS - 1))
            y = int(height * row_fraction)
            start = QPoint(int(width * 0.415), y)
            sampled = WIRING == "paint" and fresh_row and n in visible_samples()
            if sampled:
                yield from park_pointer(v)
                band_before = footprint(row_fraction)
                mouse(v, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
                ok = yield ("until", settled, SETTLE_TIMEOUT_S)
                require(ok, "the view settles with the pointer back on stroke %d's start" % n)
            delta = QPoint(int(width * 0.2), 0)
            yield from drag(v, start, delta)
            released = time.time()
            QApplication.processEvents()
            cue_seen_s = [0.]
            last_poll = [released]
            poll_ms = []

            def done():
                now = time.time()
                if STALE_CUE in cue_text():
                    cue_seen_s[0] += now - last_poll[0]
                last_poll[0] = now
                return settled()

            def done_and_landed():
                started = time.time()
                try:
                    return done() and bake_generation() > generation
                finally:
                    poll_ms.append((time.time() - started) * 1000.)

            ok = yield ("until", done_and_landed, SETTLE_TIMEOUT_S)
            settle_ms = (time.time() - released) * 1000.
            require(ok or settled(), "stroke %d settles within %d s" % (n, SETTLE_TIMEOUT_S))
            # The file-backed counters hold the stroke only once its pages are synced, which settle_ms leaves out.
            ok = yield ("until", paint_synced, SETTLE_TIMEOUT_S)  # true at once without the knob
            require(ok, "stroke %d's pages sync within %d s" % (n, SETTLE_TIMEOUT_S))
            row = read_row(v, {"stroke": n, "view_row": view_row, "fresh_row": fresh_row,
                               "settle_ms": round(settle_ms, 1),
                               "cue_ms": round(cue_seen_s[0] * 1000., 1), "bake_generation": bake_generation(),
                               "settle_poll_max_ms": round(max(poll_ms), 2) if poll_ms else None,
                               "settle_poll_total_ms": round(sum(poll_ms), 2)})
            published = row.get("natronDirectPublishCount")
            published_before = previous.get("natronDirectPublishCount")
            if published is None and published_before is None:
                # Builds without the publish counter: the bake generation alone says the stroke landed.
                row["landed"] = bool(row["bake_generation"] > generation)
            else:
                row["landed"] = bool(row["bake_generation"] > generation and isinstance(published, int)
                                     and isinstance(published_before, int) and published > published_before)
            row["paint_synced_available"] = synced_available
            row["paint_prepared_available"] = prepared_available
            if WIRING == "paint":
                check(isinstance(row.get("natronPenDownToFirstFrameMs"), (int, float)),
                      "stroke %d produced a patch frame (natronPenDownToFirstFrameMs %r)" % (
                          n, row.get("natronPenDownToFirstFrameMs")))
            check(row["landed"], "stroke %d landed (bakeGeneration %d, was %d; natronDirectPublishCount %r, was %r)" % (
                n, row["bake_generation"], generation, published, published_before))
            row["attributed_bytes"] = attributed_bytes(row, software_gl)
            row["delta"] = deltas(row, previous)
            row["rss_before_trim_kb"] = None
            row["rss_after_trim_kb"] = None
            row["malloc_info"] = None
            if n in MALLOC_INFO_STROKES or n == STROKES - 1:
                row["malloc_info"] = dump_malloc_info(v, n)
            if n == STROKES - 1 or (TRIM_EVERY > 0 and (n + 1) % TRIM_EVERY == 0):
                row["rss_before_trim_kb"], row["rss_after_trim_kb"] = measure_trim(v)
            row["visible_px"] = None
            if sampled:
                yield from park_pointer(v)
                band_after = footprint(row_fraction)
                save_look(band_before, "m819_stroke%d_before.png" % n)
                save_look(band_after, "m819_stroke%d_after.png" % n)
                visible = changed_pixels(band_before, band_after)
                row["visible_px"] = visible
                check(visible is not None and visible >= VISIBLE_PIXELS,
                      "%s stroke %d is visible in the view (%r pixels of its footprint changed, at least %d wanted)" % (
                          BRUSH, n, visible, VISIBLE_PIXELS))
            previous = row
            rows.append(row)
            out.write(json.dumps(row) + "\n")
            out.flush()
        out.close()
        loop_done[0] = True

        if looked_before is not None:
            pick_brush("Solid")
            mouse(v, QEvent.MouseMove, QPoint(int(width * 0.9), int(height * 0.9)), Qt.NoButton, Qt.NoButton)
            ok = yield ("until", settled, SETTLE_TIMEOUT_S)
            yield ("sleep", SETTLE_LOOK_MS)
            looked_after = stroke_area()
            save_look(looked_after, "m819_after.png")
            changed = changed_pixels(looked_before, looked_after)
            report("NOTE m819 pixels of the stroke area changed by the %s strokes: %r" % (BRUSH, changed))
            check(changed is not None and changed >= CHANGED_PIXELS,
                  "the %s strokes change the texture (%r pixels of the stroke area differ)" % (BRUSH, changed))

        section("Summary")
        if not rows:
            check(False, "the stroke loop recorded no stroke rows (PAINT_PERF_STROKES=%d)" % STROKES)
            guitest.finish()
        settles = [r["settle_ms"] for r in rows]
        late = [r["vm_rss_kb"] for r in rows[GROWTH_FROM_STROKE - 1:] if r["vm_rss_kb"] is not None]
        growth_mb = (late[-1] - late[0]) / 1024. if len(late) > 1 else 0.
        versions = [r["natronLiveTextureVersions"] for r in rows if isinstance(r["natronLiveTextureVersions"], int)]
        report("NOTE m819 %d strokes: pen-up to settled p50 %.0f ms, p95 %.0f ms, max %.0f ms" % (
            len(settles), percentile(settles, 0.5), percentile(settles, 0.95), max(settles)))
        report("NOTE m819 VmRSS growth over strokes %d..%d: %.1f MB; max live texture versions: %s; jsonl: %s" % (
            GROWTH_FROM_STROKE, len(rows), growth_mb, max(versions) if versions else "n/a", jsonl_path))
        def across(name):
            values = [r[name] for r in rows if isinstance(r.get(name), (int, float)) and not isinstance(r.get(name), bool)]
            return "p50 %.1f ms, p95 %.1f ms over %d strokes" % (percentile(values, 0.5), percentile(values, 0.95), len(values)) if values else "no strokes with patch frames"

        report("NOTE m819 per-stroke frame interval p50: %s" % across("natronStrokeFrameIntervalP50Ms"))
        report("NOTE m819 per-stroke frame interval p95: %s" % across("natronStrokeFrameIntervalP95Ms"))
        report("NOTE m819 per-stroke pen-move to frame p50: %s" % across("natronStrokeMoveToFrameP50Ms"))
        report("NOTE m819 per-stroke pen-move to frame p95: %s" % across("natronStrokeMoveToFrameP95Ms"))
        report("NOTE m819 pen-up to paint idle: %s" % across("natronPenUpToIdleMs"))
        report("NOTE m819 patch frames per stroke %s, pen moves per stroke %s" % (
            [r.get("natronStrokeFrames") for r in rows[:8]], [r.get("natronStrokeMoves") for r in rows[:8]]))
        print("m819 p50 %.0f ms p95 %.0f ms rss growth %.1f MB max versions %s -> %s" % (
            percentile(settles, 0.5), percentile(settles, 0.95), growth_mb, max(versions) if versions else "n/a",
            jsonl_path))
        rss_growth = ((rows[-1]["vm_rss_kb"] or 0) - (baseline["vm_rss_kb"] or 0)) * 1024
        attributed_growth = rows[-1]["attributed_bytes"] - baseline["attributed_bytes"]
        parts = ", ".join("%s %+.1f MB" % (n, ((rows[-1].get(n) or 0) - (baseline.get(n) or 0)) / 1048576.)
                          for n in ATTRIBUTED + ("natronStormTextureBytes", "natronDirectJournalBytes"))
        report("NOTE m819 wiring %s: VmRSS growth %.1f MB, attributed %.1f MB (%.0f%%): %s" % (
            WIRING, rss_growth / 1048576., attributed_growth / 1048576.,
            100. * attributed_growth / rss_growth if rss_growth > 0 else 0., parts))
        report("NOTE m819 live prepares %r, paint pages %r bytes, Direct replays %r, private replays %r, renders %r" % (
            rows[-1].get("natronLivePrepareCount"), rows[-1].get("natronPaintPagesBytes"),
            rows[-1].get("natronDirectReplayCount"), rows[-1].get("natronDirectPrivateReplayCount"),
            rows[-1].get("natronPaintRenderCount")))
        report("NOTE m819 after malloc_trim(0): VmRSS %r kB -> %r kB" % (rows[-1]["rss_before_trim_kb"],
                                                                     rows[-1]["rss_after_trim_kb"]))
        last = rows[-1] if rows else {}
        report("NOTE m819 live adoptions %r of %d strokes; refusals: %s; guard breaks: non-paint %r, strokes %r; "
               "last change: %r" % (
                   last.get("natronLiveAdoptCount"), len(rows),
                   ", ".join("%s %r" % (n[len("natronLiveAdoptRefused"):], last.get(n)) for n in PROPERTIES
                             if n.startswith("natronLiveAdoptRefused")),
                   last.get("natronLiveAdoptGuardBrokenNonPaint"), last.get("natronLiveAdoptGuardBrokenStrokes"),
                   last.get("natronLiveAdoptLastChange")))
        check(len(rows) == STROKES, "every stroke settled and was recorded (%d of %d)" % (len(rows), STROKES))
        if BRUSH == "Sharpen":
            gpu_strokes = last.get("natronGpuDabStrokes")
            # The view publishes both counters together; an empty map can read back as null.
            fallbacks = last.get("natronGpuDabFallbacks") or {}
            outcomes = last.get("natronPaintPrepareOutcomes") or {}
            if not isinstance(gpu_strokes, int):
                report("natronGpuDabStrokes unavailable on this build; the Sharpen GPU-path check is skipped")
            elif isinstance(outcomes, dict) and "no device" in outcomes:
                report("NOTE m819 no paint device on this display (%r); the Sharpen GPU-path check is skipped" % (outcomes,))
            else:
                # The counters are running totals that include the pre-paint's Solid strokes.
                gpu_before = before_strokes.get("natronGpuDabStrokes")
                gpu_before = gpu_before if isinstance(gpu_before, int) else 0
                fallbacks_before = before_strokes.get("natronGpuDabFallbacks")
                fallbacks_before = fallbacks_before if isinstance(fallbacks_before, dict) else {}
                landed = sum(1 for r in rows if r.get("landed"))
                new_fallbacks = dict((reason, count - (fallbacks_before.get(reason) or 0))
                                     for reason, count in fallbacks.items()
                                     if isinstance(count, int) and count > (fallbacks_before.get(reason) or 0))
                check(gpu_strokes - gpu_before >= landed,
                      "the Sharpen strokes lay on the GPU (natronGpuDabStrokes rose by %d, %d strokes landed; "
                      "fallbacks %r)" % (gpu_strokes - gpu_before, landed, fallbacks))
                check(not new_fallbacks,
                      "no Sharpen stroke falls back from the GPU (new fallbacks by reason: %r; totals %r)" % (
                          new_fallbacks, fallbacks))

        if ANIMATED:
            section("Animated stepping")
            py_viewer = app.getViewer(viewer.getScriptName())
            require(py_viewer is not None, "the Viewer has a Python handle to step frames with")
            steps_read = []
            out = open(jsonl_path, "a")
            for frame in STEP_FRAMES:
                py_viewer.seek(frame)
                # The seek's sync starts on a later event, so a settle check right away would find the
                # view as the last frame left it.
                yield ("sleep", SETTLE_LOOK_MS)
                ok = yield ("until", settled, SETTLE_TIMEOUT_S)
                check(ok, "the view settles at frame %d within %d s" % (frame, SETTLE_TIMEOUT_S))
                step = read_row(v, {"step": frame})
                out.write(json.dumps(step) + "\n")
                out.flush()
                steps_read.append(step)
            out.close()
            first = steps_read[0]
            report("NOTE m819 animated stepping over frames %s: versions %s, tiles rendered %s, prepares %s, "
                   "frame versions retired %r" % (
                       list(STEP_FRAMES), [r.get("natronLiveTextureVersions") for r in steps_read],
                       [r.get("natronLiveTexturesRendered") for r in steps_read],
                       [r.get("natronLivePrepareCount") for r in steps_read],
                       steps_read[-1].get("natronLiveFrameVersionsRetired")))
            for name in STEP_COUNTERS:
                check(first.get(name) is not None, "the view publishes %s" % name)
            for step in steps_read[1:]:
                for name in STEP_COUNTERS:
                    check(step.get(name) == first.get(name),
                          "stepping to frame %d, which draws what frame %d does, leaves %s at %r (now %r)" % (
                              step["step"], STEP_FRAMES[0], name, first.get(name), step.get(name)))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
