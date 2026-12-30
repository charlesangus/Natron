"""Shared steps for the docs screenshot scenes, which tools/docs/screenshots/capture.sh runs.

A scene calls run(app, build, region, overlays): build(app) is a generator that makes the graph
(it may yield guitest steps), region() returns the global rectangle to keep, or None for the whole
1920x1080 window, and overlays() returns the floating top-level windows to paint over the grab
(see floating_windows), or overlays is None for none. The picture is written to $DOCS_SHOT_PATH once it has stopped changing, as a
full-colour PNG when that fits under $DOCS_SHOT_MAX_BYTES, else reduced to a 256-colour palette.
The process exits 0 only if the PNG was written, is not one flat colour and fits the limit.
"""
import collections
import faulthandler
import os
import sys
import time

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

import NatronEngine
from PySide6.QtCore import QBuffer, QByteArray, QIODevice, QMetaObject, QPoint, QPointF, QRect, Qt, QTimer
from PySide6.QtGui import QGuiApplication, QImage, QPainter, QWheelEvent
from PySide6.QtWidgets import QApplication, QMainWindow, QSplitter

import guitest as gt

SCREEN_W, SCREEN_H = 1920, 1080
STARTUP_TIMEOUT_S = 90.0
POLL_TIMEOUT_S = 60.0
SETTLE_MS = 1000
SETTLE_TIMEOUT_S = 90.0
SETTLE_SAMPLE_STEP = 7
SETTLE_TOLERANCE = 0.001
VIEWER_GRID = 12
VIEWER_MIN_COLOURS = 4
PALETTE_SIZE = 256
PALETTE_BUCKET_SHIFT = 3
PALETTE_SAMPLE_STEP = 3
OUT_PATH = os.environ.get("DOCS_SHOT_PATH", os.path.join(gt.OUT, "shot.png"))
MAX_BYTES = int(os.environ.get("DOCS_SHOT_MAX_BYTES", str(300 * 1024)))
MERGE_INPUT_B = 0
MERGE_INPUT_A = 1
WHEEL_NOTCH = 120
WATCHDOG_S = float(os.environ.get("DOCS_SHOT_WATCHDOG_S", "240"))
WATCHDOG_BLOCKED_GRACE_S = 20.0

_held = []


def main_window():
    for w in QApplication.topLevelWidgets():
        if isinstance(w, QMainWindow) and w.isVisible():
            return w
    return None


def root_graph():
    graphs = [w for w in gt.widgets_of("NodeGraph") if not w.objectName() and w.isVisible()]
    return graphs[0] if graphs else None


def create(app, plugin_id, x, y, name=None, panel=False):
    props = {
        "CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel),
        "CreateNodeArgsPropAutoConnect": NatronEngine.BoolNodeCreationProperty(False),
    }
    node = app.createNode(plugin_id, -1, None, props)
    gt.require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
    if name:
        node.setScriptName(name)
    node.setPosition(x, y)
    return node


def param(node, name):
    p = node.getParam(name)
    gt.require(p is not None, "%s has a parameter %r" % (node.getScriptName(), name))
    return p


def set_values(node, name, *values):
    p = param(node, name)
    for dim, value in enumerate(values[:p.getNumDimensions()]):
        p.setValue(value, dim)


def choose(node, name, label):
    """Sets the choice parameter name of node to the option labelled label."""
    p = param(node, name)
    for i in range(p.getNumOptions()):
        if p.getOption(i) == label:
            p.setValue(i)
            return
    gt.require(False, "%s's %s has the option %r" % (node.getScriptName(), name, label))


def connect(node, index, source):
    gt.require(node.connectInput(index, source),
               "connect %s to input %d of %s" % (source.getScriptName(), index, node.getScriptName()))


def viewer(app, source):
    node = app.getNode("Viewer1") or app.createNode("Viewer")
    gt.require(node is not None, "a Viewer exists")
    connect(node, 0, source)
    return node


def enlarge(widget, share):
    """Gives widget's branch share of the height of the vertical splitter it sits in."""
    child = widget
    parent = child.parentWidget() if child is not None else None
    while parent is not None:
        if isinstance(parent, QSplitter) and parent.orientation() == Qt.Vertical:
            _held.extend((parent, child))
            index = parent.indexOf(child)
            sizes = parent.sizes()
            total = sum(sizes)
            rest = len(sizes) - 1
            new = [int(total * (1.0 - share) / rest)] * len(sizes)
            new[index] = total - rest * new[0]
            parent.setSizes(new)
            return True
        child, parent = parent, parent.parentWidget()
    return False


def wheel(widget, notches):
    """Scrolls the mouse wheel over the centre of widget, forward for positive notches and back
    for negative ones."""
    centre = QPointF(widget.rect().center())
    step = WHEEL_NOTCH if notches > 0 else -WHEEL_NOTCH
    for _ in range(abs(notches)):
        event = QWheelEvent(centre, QPointF(widget.mapToGlobal(centre.toPoint())), QPoint(0, 0), QPoint(0, step),
                            Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False)
        QApplication.sendEvent(widget, event)
        QApplication.processEvents()


def fit_graph(app):
    """Frame every node: centerOnAllNodes frames only the selection when there is one, and a node
    just created is selected."""
    app.clearSelection()
    graph = root_graph()
    gt.require(graph is not None, "the node graph is visible")
    QMetaObject.invokeMethod(graph, "centerOnAllNodes")
    QApplication.processEvents()


def open_panel():
    for w in gt.widgets_of("NodeSettingsPanel"):
        try:
            if w.isVisible():
                return w
        except RuntimeError:
            continue
    return None


def panel_region():
    """The on-screen part of the one open node panel, in global coordinates."""
    panel = open_panel()
    if panel is None:
        return None
    visible = panel.visibleRegion().boundingRect()
    return QRect(panel.mapToGlobal(visible.topLeft()), visible.size())


def floating_windows():
    """The visible frameless, input-transparent top-level windows: the Edit Mode reveal and the
    hint block that follows the pointer."""
    wanted = Qt.FramelessWindowHint | Qt.WindowTransparentForInput
    out = []
    for w in QApplication.topLevelWidgets():
        try:
            if w.isVisible() and (w.windowFlags() & wanted) == wanted:
                out.append(w)
        except RuntimeError:
            continue
    _held.extend(out)
    return out


def grab_screen(region=None, overlays=None):
    """A grab of the root window rather than of a widget: a widget grab of the GL viewer can
    come out blank under llvmpipe.

    Each overlay window is lowered out of the root grab and painted from its own widget grab
    instead: Xvfb runs no window manager, so a stay-on-top window ends up under the main window
    once that is raised, and with no compositor a translucent window would show a black box."""
    QApplication.processEvents()
    for w in overlays or ():
        w.lower()
    QApplication.processEvents()
    pixmap = QGuiApplication.primaryScreen().grabWindow(0)
    image = pixmap.toImage().convertToFormat(QImage.Format_RGB32)
    if overlays:
        painter = QPainter(image)
        for w in overlays:
            painter.drawPixmap(w.mapToGlobal(QPoint(0, 0)), w.grab())
        painter.end()
    if region is not None:
        image = image.copy(region)
    return image


def _pixels(image):
    image = image.convertToFormat(QImage.Format_RGB32)
    return bytes(image.constBits())[:image.sizeInBytes()]


def distinct_colours(image, limit=2):
    data = _pixels(image)
    seen = set()
    for i in range(0, len(data) - 3, 4):
        seen.add(data[i:i + 3])
        if len(seen) >= limit:
            break
    return len(seen)


def viewer_has_image():
    """Whether the viewer has drawn a picture: an unrendered viewer is one flat colour plus at most
    the format frame."""
    visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
    if not visible:
        return False
    w = visible[0]
    origin = w.mapToGlobal(w.rect().topLeft())
    image = grab_screen()
    colours = set()
    for j in range(VIEWER_GRID):
        for i in range(VIEWER_GRID):
            x = origin.x() + int(w.width() * (0.2 + 0.6 * i / (VIEWER_GRID - 1)))
            y = origin.y() + int(w.height() * (0.2 + 0.6 * j / (VIEWER_GRID - 1)))
            colours.add(image.pixel(x, y))
    return len(colours) >= VIEWER_MIN_COLOURS


def wait_for_viewer():
    ok = yield ("until", viewer_has_image, POLL_TIMEOUT_S)
    gt.require(ok, "the viewer shows a rendered image within %gs" % POLL_TIMEOUT_S)


def _sample(image):
    return _pixels(image)[::4 * SETTLE_SAMPLE_STEP]


def settled_grab(region, overlays=None):
    """The grab once two in a row SETTLE_MS apart agree, as renders, previews and the cache line
    finish at their own pace."""
    deadline = time.time() + SETTLE_TIMEOUT_S
    previous = None
    image = None
    while time.time() < deadline:
        yield ("sleep", SETTLE_MS)
        rect = region() if region is not None else None
        windows = None
        if overlays is not None:
            windows = overlays()
            gt.require(len(windows) > 0, "the floating overlay is up at the grab")
        image = grab_screen(rect, windows)
        now = _sample(image)
        if previous is not None and len(previous) == len(now):
            differ = sum(1 for a, b in zip(previous, now) if a != b)
            if differ <= SETTLE_TOLERANCE * len(now):
                return image
        previous = now
    gt.report("NOTE the picture still changed after %gs; keeping the last grab" % SETTLE_TIMEOUT_S)
    return image


def _qrgb(r, g, b):
    return 0xFF000000 | (r << 16) | (g << 8) | b


def palette(image):
    """The PALETTE_SIZE most-covered colour buckets of image, each as the mean of its colours, so
    flat interface greys keep their exact values and gradients get colours by area."""
    data = _pixels(image)
    stride = 4 * PALETTE_SAMPLE_STEP
    counts = collections.Counter(zip(data[2::stride], data[1::stride], data[0::stride]))
    buckets = {}
    for (r, g, b), n in counts.items():
        key = (r >> PALETTE_BUCKET_SHIFT, g >> PALETTE_BUCKET_SHIFT, b >> PALETTE_BUCKET_SHIFT)
        acc = buckets.setdefault(key, [0, 0, 0, 0])
        acc[0] += n
        acc[1] += r * n
        acc[2] += g * n
        acc[3] += b * n
    chosen = sorted(buckets.values(), key=lambda acc: -acc[0])[:PALETTE_SIZE]
    return [_qrgb(acc[1] // acc[0], acc[2] // acc[0], acc[3] // acc[0]) for acc in chosen]


def encode_png(image):
    data = QByteArray()
    buffer = QBuffer(data)
    buffer.open(QIODevice.WriteOnly)
    ok = image.save(buffer, "PNG", 0)
    buffer.close()
    return bytes(data) if ok else None


def write_png(image):
    gt.require(not image.isNull() and image.width() > 0 and image.height() > 0, "the grab is not empty")
    gt.require(distinct_colours(image) > 1, "the grab is not one flat colour")
    png = encode_png(image)
    gt.require(png is not None, "encode the grab as a PNG")
    kind = "full colour"
    if len(png) > MAX_BYTES:
        indexed = image.convertToFormat(QImage.Format_Indexed8, palette(image), Qt.ThresholdDither)
        png = encode_png(indexed)
        gt.require(png is not None, "encode the %d-colour grab as a PNG" % PALETTE_SIZE)
        kind = "%d colours" % PALETTE_SIZE
    gt.require(len(png) <= MAX_BYTES, "the PNG fits in %d bytes" % MAX_BYTES, "%d bytes at %s" % (len(png), kind))
    with open(OUT_PATH, "wb") as f:
        f.write(png)
    gt.check(True, "wrote %s (%dx%d, %s, %d bytes)" % (OUT_PATH, image.width(), image.height(), kind, len(png)))


def fill_screen():
    screen = QGuiApplication.primaryScreen().geometry()
    gt.require(screen.width() == SCREEN_W and screen.height() == SCREEN_H,
               "the screen is %dx%d" % (SCREEN_W, SCREEN_H), "%dx%d" % (screen.width(), screen.height()))
    win = main_window()
    if win.geometry() != screen:
        win.setGeometry(screen)
    ok = yield ("until", lambda: main_window().geometry() == screen, POLL_TIMEOUT_S)
    gt.require(ok, "the main window fills the screen")


def activate():
    win = main_window()
    win.activateWindow()
    win.raise_()
    ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), POLL_TIMEOUT_S)
    gt.require(ok, "the main window is active")


def _steps(app, build, region, overlays, reactivate):
    ok = yield ("until", lambda: root_graph() is not None and main_window() is not None, STARTUP_TIMEOUT_S)
    gt.require(ok, "the main window and node graph are up")
    yield from fill_screen()
    yield from activate()
    gt.close_all_panels()
    yield from build(app)
    if reactivate:
        yield from activate()
    image = yield from settled_grab(region, overlays)
    gt.require(image is not None, "grabbed the screen")
    write_png(image)


def _describe_blockers():
    parts = []
    modal = QApplication.activeModalWidget()
    if modal is not None:
        parts.append("modal %s %r" % (gt.class_name(modal), modal.windowTitle()))
    popup = QApplication.activePopupWidget()
    if popup is not None:
        parts.append("popup %s %r" % (gt.class_name(popup), popup.objectName()))
    return ", ".join(parts) or "no modal widget or popup is up"


def _watchdog_fired():
    try:
        what = _describe_blockers()
    except Exception as e:
        what = "blockers unknown: %s" % e
    gt.check(False, "the scene finishes within %gs (%s)" % (WATCHDOG_S, what))
    gt.finish()


def _arm_watchdog():
    """A Qt timer still fires inside a modal dialog's or menu's own event loop, so a step stuck
    behind one fails with what is up; the faulthandler deadline catches a main thread that runs
    no event loop at all, and leaves its Python stacks in watchdog.txt."""
    timer = QTimer()
    timer.setSingleShot(True)
    timer.timeout.connect(_watchdog_fired)
    timer.start(int(WATCHDOG_S * 1000))
    _held.append(timer)
    stacks = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    _held.append(stacks)
    faulthandler.dump_traceback_later(WATCHDOG_S + WATCHDOG_BLOCKED_GRACE_S, exit=True, file=stacks)


def run(app, build, region=None, overlays=None, reactivate=True):
    """reactivate=False keeps the window build left active, for a popup that closes when the main
    window takes the activation back."""
    if os.path.exists(OUT_PATH):
        os.remove(OUT_PATH)
    _arm_watchdog()
    gt.run(_steps(app, build, region, overlays, reactivate))
