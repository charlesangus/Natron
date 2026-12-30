"""Docs screenshot: a graph of GPU-capable native nodes with the node graph's GPU region overlay on,
the whole window.

A CheckerBoard and a ColorWheel through Blur, Grade, Glow, Defocus and Sharpen, merged, then a
TimeBlur (which has no GPU path) and a Blur and Saturation below it, into the Viewer. The Show GPU
Regions preference outlines each group of nodes placed on the GPU and marks where the chain leaves
and re-enters it.

The overlay draws regions only when GPU compute came up. Under Auto that needs a hardware Vulkan
device; on a host without one run capture.sh with NATRON_GPU=force NATRON_GPU_DEVICE=llvmpipe so
that the software device (lavapipe) is used. Without any device the scene fails, unless
DOCS_SHOTS_ALLOW_NO_GPU=1 is set: then it keeps the graph with no regions and says so in
results.txt.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

PREF_NAME = "showGPURegions"
GPU_READY = "GPU compute ready on "
GPU_UNAVAILABLE = "GPU compute is unavailable: "
GPU_STATE_TIMEOUT_S = 60.0
REGION_TIMEOUT_S = 60.0
ALLOW_NO_GPU = os.environ.get("DOCS_SHOTS_ALLOW_NO_GPU") == "1"
ROW = 90
COLUMN = 170

try:
    import NatronEngine

    import _docshot as ds
    import guitest as gt

    _held = []

    def overlay_item(name="GpuRegionOutlineItem"):
        view = ds.root_graph()
        if view is None:
            return None
        try:
            for item in view.items():
                obj = item.toGraphicsObject()
                if obj is not None and obj.objectName() == name:
                    _held.append(obj)
                    return obj
        except RuntimeError:
            return None
        return None

    def region_count():
        item = overlay_item()
        value = item.property("regionCount") if item is not None else None
        return int(value) if value is not None else 0

    def gpu_state():
        path = os.path.join(gt.OUT, "natron.log")
        if not os.path.isfile(path):
            return None
        with open(path, errors="replace") as f:
            for line in f:
                if GPU_READY in line:
                    return ("ready", line.strip())
                if GPU_UNAVAILABLE in line:
                    return ("unavailable", line.strip())
        return None

    def chain(app, x, y, nodes, source):
        """Creates nodes (plugin id, {param: values}) one under the other below source."""
        previous = source
        for i, (plugin, values) in enumerate(nodes):
            node = ds.create(app, plugin, x, y + i * ROW)
            ds.connect(node, 0, previous)
            for name, value in values.items():
                ds.set_values(node, name, *value)
            previous = node
        return previous

    def build(app):
        pref = NatronEngine.natron.getSettings().getParam(PREF_NAME)
        gt.require(pref is not None, "the preferences have %s" % PREF_NAME)
        pref.setValue(True)

        checker = ds.create(app, "CheckerBoard", 0, 0)
        wheel = ds.create(app, "ColorWheel", 2 * COLUMN, 0)
        left = chain(app, 0, ROW, (
            ("Blur", {"size": (8.0, 8.0)}),
            ("Grade", {"multiply": (0.6, 0.7, 0.9, 1.0)}),
        ), checker)
        right = chain(app, 2 * COLUMN, ROW, (
            ("Glow", {"size": (30.0,)}),
            ("Defocus", {"size": (6.0,)}),
            ("Sharpen", {}),
        ), wheel)
        merge = ds.create(app, "Merge", COLUMN, 4 * ROW)
        ds.connect(merge, ds.MERGE_INPUT_B, left)
        ds.connect(merge, ds.MERGE_INPUT_A, right)
        last = chain(app, COLUMN, 5 * ROW, (
            ("TimeBlur", {}),
            ("Blur", {"size": (6.0, 6.0)}),
            ("Saturation", {"saturation": (1.3,)}),
        ), merge)
        viewer = ds.viewer(app, last)
        viewer.setPosition(COLUMN, 8 * ROW)

        ds.fit_graph(app)
        yield from ds.wait_for_viewer()
        yield ("until", lambda: gpu_state() is not None, GPU_STATE_TIMEOUT_S)
        state = gpu_state()
        if state is not None and state[0] == "ready":
            ok = yield ("until", lambda: region_count() > 0, REGION_TIMEOUT_S)
            gt.require(ok, "the overlay outlines at least one GPU region (%s)" % state[1])
            gt.report("NOTE %d GPU region(s); %s" % (region_count(), state[1]))
        else:
            reason = state[1] if state else "natron.log has no GPU start-up line"
            gt.require(ALLOW_NO_GPU, "GPU compute is up, so the overlay has regions to draw",
                       reason + "; set DOCS_SHOTS_ALLOW_NO_GPU=1 to capture without them")
            gt.report("NOTE no GPU compute, so the overlay has no region to draw (%s)" % reason)
        ds.fit_graph(app)

    ds.run(app, build)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
