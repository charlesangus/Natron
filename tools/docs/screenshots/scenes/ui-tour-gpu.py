"""Docs screenshot: GPU placement in the node graph, with the Show GPU Regions overlay on, the whole
window with the Node Graph pane enlarged.

CheckerBoard -> Blur -> Grade -> TimeBlur -> Blur -> Saturation -> Viewer. TimeBlur has no GPU
path, so the chain splits into a region above it and one below it, with the exit and entry marked
on its pipes and a device badge on each node. The first Blur's size is then changed, so the
CheckerBoard above it is served from the cache and drawn faded, while the Blur and Grade below the
edit still weigh enough to stay a GPU region.

The Node Graph pane gets GRAPH_SHARE of the height and no more: the viewer renders at the mipmap
level its zoom calls for, and a viewer squeezed much smaller renders fewer pixels than the cost
model's floor for a GPU region, so every node stays on the CPU.

The overlay draws regions only when GPU compute came up. On a host without a hardware Vulkan
device run capture.sh with NATRON_GPU=force NATRON_GPU_DEVICE=llvmpipe. Without any device the
scene fails, unless DOCS_SHOTS_ALLOW_NO_GPU=1 is set: then it keeps the graph with no regions and
says so in results.txt.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

PREF_NAME = "showGPURegions"
GPU_READY = "GPU compute ready on "
GPU_UNAVAILABLE = "GPU compute is unavailable: "
GPU_STATE_TIMEOUT_S = 60.0
REGION_TIMEOUT_S = 60.0
FADE_TIMEOUT_S = 30.0
ALLOW_NO_GPU = os.environ.get("DOCS_SHOTS_ALLOW_NO_GPU") == "1"
GRAPH_SHARE = 0.55
ROW = 90
CHAIN = (
    ("Blur", {"size": (8.0, 8.0)}),
    ("Grade", {"multiply": (0.7, 0.8, 1.0, 1.0)}),
    ("TimeBlur", {}),
    ("Blur", {"size": (4.0, 4.0)}),
    ("Saturation", {"saturation": (1.3,)}),
)
EDITED_INDEX = 0
EDITED_SIZE = (14.0, 14.0)

try:
    import NatronEngine

    import _docshot as ds
    import guitest as gt

    _held = []

    def outline_item():
        view = ds.root_graph()
        if view is None:
            return None
        try:
            for item in view.items():
                obj = item.toGraphicsObject()
                if obj is not None and obj.objectName() == "GpuRegionOutlineItem":
                    _held.append(obj)
                    return obj
        except RuntimeError:
            return None
        return None

    def overlay_count(name):
        item = outline_item()
        value = item.property(name) if item is not None else None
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

    def build(app):
        pref = NatronEngine.natron.getSettings().getParam(PREF_NAME)
        gt.require(pref is not None, "the preferences have %s" % PREF_NAME)
        pref.setValue(True)

        previous = ds.create(app, "CheckerBoard", 0, 0)
        nodes = []
        for i, (plugin, values) in enumerate(CHAIN):
            node = ds.create(app, plugin, 0, (i + 1) * ROW)
            ds.connect(node, 0, previous)
            for name, value in values.items():
                ds.set_values(node, name, *value)
            nodes.append(node)
            previous = node
        last = previous
        viewer = ds.viewer(app, last)
        viewer.setPosition(0, (len(CHAIN) + 1) * ROW)

        gt.require(ds.enlarge(ds.root_graph(), GRAPH_SHARE), "the Node Graph pane sits in a vertical splitter")
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()
        yield ("until", lambda: gpu_state() is not None, GPU_STATE_TIMEOUT_S)
        state = gpu_state()
        if state is not None and state[0] == "ready":
            ok = yield ("until", lambda: overlay_count("regionCount") > 0, REGION_TIMEOUT_S)
            gt.require(ok, "the overlay outlines at least one GPU region (%s)" % state[1])
            ds.set_values(nodes[EDITED_INDEX], "size", *EDITED_SIZE)
            yield from ds.wait_for_viewer()
            yield ("until", lambda: overlay_count("fadedCount") > 0, FADE_TIMEOUT_S)
            gt.report("NOTE %d GPU region(s), %d faded node(s); %s"
                      % (overlay_count("regionCount"), overlay_count("fadedCount"), state[1]))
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
