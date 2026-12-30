"""A new Read sees the file on disk as it is now, while a live Read keeps showing what it loaded
until its Reload.

Sections (the EXR is a 1920x1080 frame whose centre box holds one pure primary, rewritten in place
with a new modification time each time):
  - new-read: a Read shows the red file; the Read is deleted and the file rewritten blue; a new Read
    shows blue with no error on the node or in the viewer;
  - reset: the file is rewritten green, the project reset, and a Read of it shows green;
  - live-read: the file is rewritten red under the green Read; the viewer keeps green until the
    Read's Reload, then shows red with no error.
Screenshot: fresh-file-stamps.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/fresh_file_stamps.py
"""
import os
import struct
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
HOLD_MS = 2000
WATCHDOG_S = 300
FORMAT_W, FORMAT_H = 1920, 1080
BOX = 60
DOMINANT_MARGIN = 60
COLOURS = {"red": (1.0, 0.0, 0.0), "green": (0.0, 1.0, 0.0), "blue": (0.0, 0.0, 1.0)}

try:
    import faulthandler

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    folder = os.path.join(gt.OUT, "fresh-file-stamps")
    os.makedirs(folder, exist_ok=True)
    image_path = os.path.join(folder, "primary.exr")
    # A rewrite keeps the size, and may keep the inode and land in the same clock tick, so each
    # one sets a modification time of its own.
    mtimes = [1000000]

    def attribute(name, kind, value):
        return name.encode() + b"\0" + kind.encode() + b"\0" + struct.pack("<i", len(value)) + value

    def write_exr(rgb):
        """Writes an uncompressed scanline float RGBA EXR, black but for a box at the frame centre."""
        x0, x1 = FORMAT_W // 2 - BOX, FORMAT_W // 2 + BOX - 1
        y0, y1 = FORMAT_H // 2 - BOX, FORMAT_H // 2 + BOX - 1
        width = x1 - x0 + 1
        names = ("A", "B", "G", "R")
        values = {"A": 1.0, "B": rgb[2], "G": rgb[1], "R": rgb[0]}
        channels = b"".join(n.encode() + b"\0" + struct.pack("<iB3xii", 2, 0, 1, 1) for n in names) + b"\0"
        header = b"\x76\x2f\x31\x01" + struct.pack("<i", 2)
        header += attribute("channels", "chlist", channels)
        header += attribute("compression", "compression", b"\0")
        header += attribute("dataWindow", "box2i", struct.pack("<iiii", x0, y0, x1, y1))
        header += attribute("displayWindow", "box2i", struct.pack("<iiii", 0, 0, FORMAT_W - 1, FORMAT_H - 1))
        header += attribute("lineOrder", "lineOrder", b"\0")
        header += attribute("pixelAspectRatio", "float", struct.pack("<f", 1.0))
        header += attribute("screenWindowCenter", "v2f", struct.pack("<ff", 0.0, 0.0))
        header += attribute("screenWindowWidth", "float", struct.pack("<f", 1.0))
        header += b"\0"
        line = b"".join(struct.pack("<%df" % width, *([values[n]] * width)) for n in names)
        lines = y1 - y0 + 1
        block = 8 + len(line)
        first = len(header) + 8 * lines
        offsets = struct.pack("<%dQ" % lines, *[first + i * block for i in range(lines)])
        body = b"".join(struct.pack("<ii", y, len(line)) + line for y in range(y0, y1 + 1))
        with open(image_path, "wb") as f:
            f.write(header + offsets + body)
        mtimes[0] += 1000
        os.utime(image_path, (mtimes[0], mtimes[0]))

    _viewer = []

    def viewer_node():
        if not _viewer:
            _viewer.append(app.getNode("Viewer1") or app.createNode("Viewer"))
            require(_viewer[0] is not None, "the project has a Viewer")
        return _viewer[0]

    def show(node):
        viewer = viewer_node()
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getLabel())

    def dominant(c, name):
        if c is None:
            return False
        index = ("red", "green", "blue").index(name)
        others = [c[i] for i in range(3) if i != index]
        return c[index] >= max(others) + DOMINANT_MARGIN

    def new_read(x):
        read = app.createNode("Read")
        require(read is not None, "create a Read", gt.plugin_problem("Read"))
        read.setPosition(x, 0)
        file_param = read.getParam("filename")
        require(file_param is not None, "the Read has a filename parameter")
        file_param.setValue(image_path)
        return read

    def expect_shown(read, name, label):
        ok = yield ("until", lambda: dominant(gt.viewer_centre_colour(), name), POLL_TIMEOUT_S)
        check(ok, "%s: the viewer shows %s (%r)" % (label, name, gt.viewer_centre_colour()))
        check(gt.node_error(read) == "", "%s: the Read shows no error (%r)" % (label, gt.node_error(read)))
        check(not gt.viewer_messages(), "%s: the viewer shows no message (%r)" % (label, gt.viewer_messages()))

    def reset_project(label):
        # A project with nodes that is not saved asks whether to save it, modally, before a reset.
        require(app.saveProjectAs(os.path.join(folder, "%s.ntpz" % label)), "%s: save, so the reset does not ask to save" % label)
        require(app.resetProject(), "%s: reset the project" % label)
        del _viewer[:]

    def section_new_read():
        gt.section("new-read")
        write_exr(COLOURS["red"])
        first = new_read(0)
        show(first)
        yield from expect_shown(first, "red", "new-read: the first Read")
        first.destroy()
        yield ("sleep", SETTLE_MS)
        write_exr(COLOURS["blue"])
        second = new_read(200)
        show(second)
        yield from expect_shown(second, "blue", "new-read: the Read made after the rewrite")

    def section_reset():
        gt.section("reset")
        write_exr(COLOURS["green"])
        reset_project("reset")
        ok = yield ("until", lambda: any(w.isVisible() for w in gt.widgets_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "reset: the node graph is up after the reset")
        viewer_node()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "reset: the viewer is up after the reset")
        read = new_read(0)
        show(read)
        yield from expect_shown(read, "green", "reset: the Read made after the reset")
        return read

    def section_live_read(read):
        gt.section("live-read")
        write_exr(COLOURS["red"])
        yield ("sleep", HOLD_MS)
        colour = gt.viewer_centre_colour()
        check(dominant(colour, "green"), "live-read: the live Read still shows green before its Reload (%r)" % (colour,))
        reload_button = read.getParam("reload")
        require(reload_button is not None, "live-read: the Read has a Reload button")
        reload_button.trigger()
        yield from expect_shown(read, "red", "live-read: the Read after its Reload")
        gt.shot("fresh-file-stamps.png")

    def steps():
        ok = yield ("until", lambda: any(w.isVisible() for w in gt.widgets_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        viewer_node()
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        yield from section_new_read()
        read = yield from section_reset()
        yield from section_live_read(read)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
