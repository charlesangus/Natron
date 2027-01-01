"""The viewers correct for the monitor's ICC profile, live, and say so in the info row.

Graph: a Constant into Viewer1, and a USDRead of an empty stage the script writes for the 3D
viewport. The script sets and removes the _ICC_PROFILE property of the Xvfb root window through
ctypes and libX11 (the test image has no xprop), with profiles it writes itself: a matrix/TRC
display profile and a display profile made of colour tables, which the viewers bake into a cube.
It checks:
  - with no property the info row's monitor status (the label named monitorStatus) says there is
    no profile;
  - the matrix profile changes the pixel the 3D viewport draws, and the status, without a restart;
  - it changes the 2D viewer's pixel too, and the status names the profile;
  - while the colour-table profile bakes, no tick of a 10 ms timer on the UI thread comes more than
    100 ms late, and once it is ready the 2D pixel differs from the uncorrected one;
  - with the Monitor Profile preference at None the status says the correction is off and the 2D
    viewer shows exactly the picture it showed with no profile;
  - with A and B shown in a wipe, every label of each info row, the monitor status included, lies
    inside its row at 1920x1080 and scale 1.

Screenshots for sign-off: monitor-profile-none, monitor-profile-3d, monitor-profile-2d,
monitor-profile-lut, monitor-profile-off, monitor-profile-wipe.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import ctypes
import ctypes.util
import os
import struct
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 800
STALL_LIMIT_S = 0.1
TICK_MS = 10
MATRIX_NAME = "Test Wide Monitor"
LUT_NAME = "Test Table Monitor"
MODE_AUTOMATIC = 0
MODE_NONE = 2
XA_CARDINAL = 6
PROP_MODE_REPLACE = 0
BLOCK_HALF_WIDTH = 64
BLOCK_HALF_HEIGHT = 32
MEAN_TOLERANCE = 0.05

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)

def Xform "World"
{
}
"""

# Adobe RGB (1998) primaries adapted to D50, the profile connection space's white.
WIDE_TO_XYZ = ((0.6097559, 0.2052401, 0.1492240),
               (0.3111242, 0.6256560, 0.0632197),
               (0.0194811, 0.0608902, 0.7448387))
D50 = (0.9642, 1.0, 0.8249)


def inverse3(m):
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return ((( e * i - f * h) / det, -(b * i - c * h) / det, ( b * f - c * e) / det),
            (-(d * i - f * g) / det, ( a * i - c * g) / det, -(a * f - c * d) / det),
            (( d * h - e * g) / det, -(a * h - b * g) / det, ( a * e - b * d) / det))


def times(m, v):
    return tuple(m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2] for r in range(3))


def s15f16(v):
    return struct.pack(">i", int(round(v * 65536.0)))


def xyz_tag(xyz):
    return b"XYZ " + b"\0" * 4 + b"".join(s15f16(v) for v in xyz)


def desc_tag(text):
    ascii_text = text.encode("ascii") + b"\0"
    return (b"desc" + b"\0" * 4 + struct.pack(">I", len(ascii_text)) + ascii_text + struct.pack(">II", 0, 0)
            + struct.pack(">HB", 0, 0) + b"\0" * 67)


def text_tag(text):
    return b"text" + b"\0" * 4 + text.encode("ascii") + b"\0"


def curve_tag(gamma):
    return b"curv" + b"\0" * 4 + struct.pack(">IH", 1, int(round(gamma * 256.0))) + b"\0\0"


def clamp(v, lo=0.0, hi=1.0):
    return min(max(v, lo), hi)


def lut16_tag(grid, sample):
    """A lut16Type of three channels in and out with straight curves; sample maps a grid point,
    each coordinate in 0-1, to three outputs in 0-1."""
    out = [b"mft2", b"\0" * 4, struct.pack(">BBBB", 3, 3, grid, 0)]
    for r in range(3):
        for c in range(3):
            out.append(s15f16(1.0 if r == c else 0.0))
    out.append(struct.pack(">HH", 2, 2))
    out.append(struct.pack(">6H", 0, 65535, 0, 65535, 0, 65535))
    last = float(grid - 1)
    values = []
    for i in range(grid):
        for j in range(grid):
            for k in range(grid):
                for v in sample(i / last, j / last, k / last):
                    values.append(int(round(clamp(v) * 65535.0)))
    out.append(struct.pack(">%dH" % len(values), *values))
    out.append(struct.pack(">6H", 0, 65535, 0, 65535, 0, 65535))
    return b"".join(out)


def icc_profile(name, tags):
    """A version 2.1 display profile of RGB with an XYZ connection space. tags is a list of
    (signatures, data); the signatures of one entry share its data."""
    count = sum(len(sigs) for sigs, _ in tags)
    offset = 128 + 4 + 12 * count
    table = []
    blobs = []
    for sigs, data in tags:
        for sig in sigs:
            table.append(struct.pack(">4sII", sig, offset, len(data)))
        padded = data + b"\0" * ((4 - len(data) % 4) % 4)
        blobs.append(padded)
        offset += len(padded)
    body = struct.pack(">I", count) + b"".join(table) + b"".join(blobs)
    size = 128 + len(body)
    header = (struct.pack(">I", size) + b"\0" * 4 + struct.pack(">I", 0x02100000) + b"mntrRGB XYZ " + b"\0" * 12
              + b"acsp" + b"\0" * 24 + struct.pack(">I", 0) + b"".join(s15f16(v) for v in D50))
    header += b"\0" * (128 - len(header))
    return header + body


def matrix_profile(name, gamma):
    xyz = [tuple(WIDE_TO_XYZ[r][c] for r in range(3)) for c in range(3)]
    return icc_profile(name, [
        ((b"desc",), desc_tag(name)),
        ((b"cprt",), text_tag("No copyright, test data")),
        ((b"wtpt",), xyz_tag(D50)),
        ((b"rXYZ",), xyz_tag(xyz[0])),
        ((b"gXYZ",), xyz_tag(xyz[1])),
        ((b"bXYZ",), xyz_tag(xyz[2])),
        ((b"rTRC", b"gTRC", b"bTRC"), curve_tag(gamma)),
    ])


def table_profile(name, gamma):
    to_rgb = inverse3(WIDE_TO_XYZ)
    # A 1.0 in the tables' XYZ encoding is 0x8000 of 0xffff.
    xyz_scale = 65535.0 / 32768.0

    def to_pcs(r, g, b):
        return tuple(v / xyz_scale for v in times(WIDE_TO_XYZ, (r ** gamma, g ** gamma, b ** gamma)))

    def to_device(x, y, z):
        rgb = times(to_rgb, (x * xyz_scale, y * xyz_scale, z * xyz_scale))
        return tuple(clamp(v) ** (1.0 / gamma) for v in rgb)

    a2b = lut16_tag(9, to_pcs)
    b2a = lut16_tag(33, to_device)
    return icc_profile(name, [
        ((b"desc",), desc_tag(name)),
        ((b"cprt",), text_tag("No copyright, test data")),
        ((b"wtpt",), xyz_tag(D50)),
        ((b"A2B0", b"A2B1"), a2b),
        ((b"B2A0", b"B2A1"), b2a),
    ])


class RootProperty(object):
    """The _ICC_PROFILE property of the default screen's root window, through its own X
    connection."""

    def __init__(self):
        self.error = None
        self.x11 = None
        self.dpy = None
        try:
            x11 = ctypes.CDLL(ctypes.util.find_library("X11") or "libX11.so.6")
        except OSError as e:
            self.error = "no libX11 (%s)" % e
            return
        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XDefaultRootWindow.restype = ctypes.c_ulong
        x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
        x11.XInternAtom.restype = ctypes.c_ulong
        x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
        x11.XChangeProperty.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_int,
                                        ctypes.c_int, ctypes.c_char_p, ctypes.c_int]
        x11.XDeleteProperty.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong]
        x11.XFlush.argtypes = [ctypes.c_void_p]
        dpy = x11.XOpenDisplay(None)
        if not dpy:
            self.error = "cannot open the display"
            return
        self.x11 = x11
        self.dpy = dpy
        self.root = x11.XDefaultRootWindow(dpy)
        self.atom = x11.XInternAtom(dpy, b"_ICC_PROFILE", 0)

    def set(self, data):
        self.x11.XChangeProperty(self.dpy, self.root, self.atom, XA_CARDINAL, 8, PROP_MODE_REPLACE, data, len(data))
        self.x11.XFlush(self.dpy)

    def delete(self):
        self.x11.XDeleteProperty(self.dpy, self.root, self.atom)
        self.x11.XFlush(self.dpy)


try:
    import NatronEngine
    from PySide6.QtCore import Qt, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import (OUT, check, class_name, finish, plugin_problem, report, require, run, section, shot,
                         viewer_centre_colour, viewer_up, widgets_of)

    if not os.path.isdir(OUT):
        os.makedirs(OUT)
    scene_path = os.path.join(OUT, "monitor-profile.usda")
    with open(scene_path, "w") as f:
        f.write(STAGE)

    prop = RootProperty()
    require(prop.error is None, "libX11 sets root window properties", prop.error or "")
    prop.delete()

    settings = NatronEngine.natron.getSettings()
    mode = settings.getParam("monitorProfile")
    require(mode is not None, "Preferences have a monitorProfile parameter")
    original_mode = mode.getValue()

    import guitest
    end_run = guitest.finish

    def finish_restoring_desktop():
        try:
            prop.delete()
            mode.setValue(original_mode)
        except Exception:
            traceback.print_exc()
        end_run()

    # Every end of the run, a failed require() included, goes through finish(), which exits the
    # process at once, so no try/finally in steps() would run on it. The Xvfb root and the
    # preferences outlive this process.
    guitest.finish = finish_restoring_desktop
    finish = finish_restoring_desktop
    mode.setValue(MODE_AUTOMATIC)

    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    constant = make("Constant", 0, 0)
    constant.getParam("color").set(0.6, 0.15, 0.05, 1.0)
    second = make("Constant", 150, 0)
    second.getParam("color").set(0.1, 0.3, 0.6, 1.0)
    usd = make("USDRead", 300, 0)
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(75, 200)

    def status_labels():
        found = []
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "monitorStatus" and w.isVisible():
                    found.append(hold(w))
            except RuntimeError:
                continue
        return found

    def status():
        labels = status_labels()
        return labels[0].text() if labels else None

    def status_tip():
        labels = status_labels()
        return labels[0].toolTip() if labels else ""

    def scene_view():
        views = [hold(w) for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def scene_pixel():
        v = scene_view()
        if v is None:
            return None
        QApplication.processEvents()
        point = v.mapToGlobal(v.rect().center())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        c = image.pixelColor(point.x() - v.width() // 4, point.y())
        return (c.red(), c.green(), c.blue())

    def centre_block_mean():
        # The 8-bit viewer dithers each row from a random start, so a pixel of a constant, and even
        # one row's mean, moves by a fraction of a code value from render to render. The mean over a
        # block stays within a hundredth of one, so comparing it pins the displayed value exactly.
        visible = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        if not visible:
            return None
        w = visible[0]
        centre = w.mapToGlobal(w.rect().center())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        total = [0, 0, 0]
        count = 0
        for dy in range(-BLOCK_HALF_HEIGHT, BLOCK_HALF_HEIGHT + 1):
            for dx in range(-BLOCK_HALF_WIDTH, BLOCK_HALF_WIDTH + 1):
                c = image.pixelColor(centre.x() + dx, centre.y() + dy)
                total[0] += c.red()
                total[1] += c.green()
                total[2] += c.blue()
                count += 1
        return tuple(round(t / float(count), 3) for t in total)

    def same_mean(a, b):
        return a is not None and b is not None and all(abs(x - y) < MEAN_TOLERANCE for x, y in zip(a, b))

    def difference(a, b):
        if a is None or b is None:
            return -1
        return sum(abs(x - y) for x, y in zip(a, b))

    def wait_status(predicate, label):
        ok = yield ("until", lambda: status() is not None and predicate(status()), POLL_TIMEOUT_S)
        check(ok, "%s (status %r, tooltip %r)" % (label, status(), status_tip()))
        yield ("sleep", SETTLE_MS)
        return ok

    def constant_shown():
        # The Constant is never black, while the viewer is black until its first render lands.
        return viewer_up() and (viewer_centre_colour() or (0, 0, 0)) != (0, 0, 0)

    def show_2d():
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, constant), "connect the Constant into the Viewer")
        ok = yield ("until", constant_shown, STARTUP_TIMEOUT_S)
        require(ok, "the 2D viewer is up and shows the Constant (centre %r)" % (viewer_centre_colour(),))
        yield ("sleep", SETTLE_MS)

    def key(v, k, modifiers=Qt.NoModifier):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def row_fits(tag):
        rows = []
        for bar in widgets_of("InfoViewerWidget"):
            if bar.isVisible():
                rows.append(hold(bar))
        check(len(rows) >= 2, "%s: two info rows are shown (%d)" % (tag, len(rows)))
        for bar in rows:
            labels = [hold(w) for w in bar.findChildren(QWidget) if class_name(w) == "Label" and w.isVisible()]
            # ClippingRow has no Q_OBJECT, so its class name reads QWidget: it is found as the
            # parent of the content widget the labels are laid out in.
            content = labels[0].parentWidget() if labels else None
            row = hold(content.parentWidget()) if content is not None else None
            require(row is not None and content.width() >= row.width(),
                    "%s: the info row clips its labels in a ClippingRow" % tag)
            right = 0
            names = []
            for w in labels:
                edge = w.mapTo(row, w.rect().topRight()).x()
                right = max(right, edge)
                names.append("%s@%d" % (w.objectName() or w.text()[:12], edge))
            report("NOTE %s: row %d wide, labels end at %d: %s" % (tag, row.width(), right, ", ".join(names)))
            check(right < row.width(), "%s: every label lies inside its row (%d < %d)" % (tag, right, row.width()))
            check(any(w.objectName() == "monitorStatus" for w in labels), "%s: the row shows the monitor status" % tag)

    def steps():
        gui = [hold(w) for w in widgets_of("Gui") if w.isVisible()]
        if gui:
            gui[0].resize(1920, 1080)

        section("no profile")
        yield from show_2d()
        yield from wait_status(lambda s: s == "Monitor: none", "with no property the status says there is no profile")
        check("_ICC_PROFILE" in status_tip(), "the tooltip says neither source has a profile (%r)" % status_tip())
        plain_2d = viewer_centre_colour()
        plain_mean = centre_block_mean()
        report("NOTE 2D pixel without a profile %r, block mean %r" % (plain_2d, plain_mean))
        shot("monitor-profile-none.png")

        section("3D viewport")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, usd), "connect the USDRead into the Viewer")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the 3D viewport shows the stage")
        v = scene_view()
        key(v, Qt.Key_G, Qt.ControlModifier | Qt.ShiftModifier)
        key(v, Qt.Key_G, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS)
        plain_3d = scene_pixel()
        prop.set(matrix_profile(MATRIX_NAME, 2.2))
        ok = yield ("until", lambda: difference(scene_pixel(), plain_3d) > 6, POLL_TIMEOUT_S)
        check(ok, "the matrix profile changes the 3D viewport's background (%r to %r)" % (plain_3d, scene_pixel()))
        yield from wait_status(lambda s: s != "Monitor: none", "the status changes in the 3D viewer")
        shot("monitor-profile-3d.png")

        section("2D viewer")
        yield from show_2d()
        yield from wait_status(lambda s: s.startswith("Monitor: Test"), "the status names the profile")
        check(MATRIX_NAME in status_tip(), "the tooltip names the profile (%r)" % status_tip())
        ok = yield ("until", lambda: difference(viewer_centre_colour(), plain_2d) > 6, POLL_TIMEOUT_S)
        corrected_2d = viewer_centre_colour()
        check(ok, "the matrix profile changes the 2D pixel (%r to %r)" % (plain_2d, corrected_2d))
        shot("monitor-profile-2d.png")

        section("colour-table profile")
        # Sampling the tables in Python takes over half a second on the UI thread this script runs
        # on, so the profile is made before the timer starts.
        table_bytes = table_profile(LUT_NAME, 1.8)
        ticks = {"last": time.monotonic(), "worst": 0.0}

        def tick():
            now = time.monotonic()
            ticks["worst"] = max(ticks["worst"], now - ticks["last"])
            ticks["last"] = now

        timer = QTimer()
        timer.setInterval(TICK_MS)
        timer.timeout.connect(tick)
        _held.append(timer)
        ticks["last"] = time.monotonic()
        timer.start()
        prop.set(table_bytes)
        ok = yield ("until", lambda: LUT_NAME in status_tip() and "preparing" not in (status() or ""), POLL_TIMEOUT_S)
        timer.stop()
        check(ok, "the colour-table profile is ready (status %r, tooltip %r)" % (status(), status_tip()))
        late = ticks["worst"] - TICK_MS / 1000.0
        report("NOTE worst UI tick gap while the profile baked: %.1f ms" % (ticks["worst"] * 1000.0))
        check(late < STALL_LIMIT_S, "the UI thread never stalls over 100 ms while the profile bakes (%.1f ms late)" % (late * 1000.0))
        ok = yield ("until", lambda: difference(viewer_centre_colour(), plain_2d) > 6
                    and difference(viewer_centre_colour(), corrected_2d) > 6, POLL_TIMEOUT_S)
        table_2d = viewer_centre_colour()
        check(ok, "the colour-table profile changes the 2D pixel from both the plain and the matrix one (%r to %r, matrix %r)"
              % (plain_2d, table_2d, corrected_2d))
        shot("monitor-profile-lut.png")

        section("None")
        mode.setValue(MODE_NONE)
        yield from wait_status(lambda s: s == "Monitor: off", "with None the status says the correction is off")
        ok = yield ("until", lambda: same_mean(centre_block_mean(), plain_mean), POLL_TIMEOUT_S)
        check(ok, "None restores the first picture exactly (block mean %r, first %r)" % (centre_block_mean(), plain_mean))
        shot("monitor-profile-off.png")

        section("fit")
        mode.setValue(MODE_AUTOMATIC)
        require(viewer.connectInput(1, second), "connect the second Constant into Viewer input 2")
        viewer.getParam("aInput").setValue(0)
        viewer.getParam("bInput").setValue(1)
        viewer.getParam("operation").set(1)
        yield ("sleep", SETTLE_MS * 2)
        row_fits("wipe")
        shot("monitor-profile-wipe.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
