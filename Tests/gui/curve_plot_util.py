"""Helpers the curve operator GUI scripts share: showing a node's curves in the curve editor,
reading a plot off the editor's pixels against expected values, opening a node's panel inside a
curve network, connecting curve ports, and checking the window fits a 1920x1080 screen.

A plot is read off the pixels of the curve editor, so values agree to a few pixels, not exactly.
Scene items are never walked up with parentItem().
"""
from PySide6.QtCore import QEvent, QMetaObject, QPoint, QRect, Qt, Q_ARG, Q_RETURN_ARG
from PySide6.QtGui import QColor, QGuiApplication, QKeyEvent
from PySide6.QtWidgets import QApplication, QWidget

import guitest as gt
import shader_graph_util as sgu
from curve_editor_rows import network_of, select_row, selected_curve_names, view as view_node

WAIT_S = 20.0
TOLERANCE_PX = 3
HUE_TOLERANCE = 12
SCREEN_W, SCREEN_H = 1920, 1080
FRAMES = (3, 5, 7, 9, 11, 14, 16, 19, 21, 23)

# A child wrapper dies with its parent's, so the editor's wrapper is held while its children are used.
_editor_keepalive = []


def make_curve_editor_current():
    editors = gt.widgets_of("CurveEditor")
    pane = editors[0] if editors else None
    while pane is not None and gt.class_name(pane) != "TabWidget":
        pane = pane.parentWidget()
    if pane is None:
        return False
    for bar in pane.findChildren(QWidget):
        if gt.class_name(bar) != "TabBar":
            continue
        for i in range(bar.count()):
            if "curve" in bar.tabText(i).lower():
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                return True
    return False


def curve_widget():
    editors = gt.widgets_of("CurveEditor")
    found = [w for w in editors[0].findChildren(QWidget) if gt.class_name(w) == "CurveWidget"] if editors else []
    if found:
        _editor_keepalive[:] = [editors[0]]
    return found[0] if found else None


def grab_plot():
    widget = curve_widget()
    QApplication.processEvents()
    if widget is None:
        return QGuiApplication.primaryScreen().grabWindow(0, 0, 0, 1, 1).toImage()
    origin = widget.mapToGlobal(QPoint(0, 0))
    return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(), widget.height()).toImage()


def press_frame_selected():
    widget = curve_widget()
    if widget is None:
        return
    widget.setFocus()
    for kind in (QEvent.KeyPress, QEvent.KeyRelease):
        QApplication.sendEvent(widget, QKeyEvent(kind, Qt.Key_F, Qt.NoModifier))
    QApplication.processEvents()


class View:
    """What framing a plot with these bounds shows."""

    def __init__(self, first, last, low, high):
        self.left = first - 0.1 * (last - first)
        self.right = last + 0.11 * (last - first)
        self.bottom = low - 0.1 * (high - low)
        self.top = high + 0.11 * (high - low)

    def pixel(self, image, frame, value):
        x = (frame - self.left) / (self.right - self.left) * image.width()
        y = (self.top - value) / (self.top - self.bottom) * image.height()
        return x, y


def sample_view(value_at, first, last):
    values = [value_at(f) for f in range(first, last + 1)]
    return View(first, last, min(values), max(values))


def hue_at(image, x, y):
    if not (0 <= x < image.width() and 0 <= y < image.height()):
        return None
    colour = QColor(image.pixel(int(x), int(y)))
    # Curve colours share one OKLCH lightness, so the palest hues have an HSV saturation
    # near 85, less where antialiased or dimmed; the grid and background are grey.
    if colour.saturation() < 60 or colour.value() < 45:
        return None
    return colour.hue()


def same_hue(a, b):
    return a is not None and abs((a - b + 180) % 360 - 180) <= HUE_TOLERANCE


def plot_colours():
    """{curve name: QColor} of the curves the editor draws, in the colour each is drawn in now."""
    widget = curve_widget()
    if widget is None:
        return {}
    pairs = QMetaObject.invokeMethod(widget, "drawnPlotColours", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"))
    return {name: QColor(colour) for name, colour in (str(p).split("=", 1) for p in (pairs or []))}


def _spans(image, columns):
    return columns >= image.width() / 4 / 3


def plot_hue(image):
    """The hue of the plot a check reads. A network draws every curve of the node it views, so
    with one curve row selected that is the hue of its colour, None unless image shows it across
    the plot. Otherwise it is the hue found in the most columns: a plot spans the image, a marker
    only a few columns."""
    names = selected_curve_names()
    colour = plot_colours().get(names[0]) if len(names) == 1 else None
    if colour is not None:
        hue = colour.hue()
        columns = sum(1 for x in range(0, image.width(), 4)
                      if any(same_hue(hue_at(image, x, y), hue) for y in range(image.height())))
        return hue if _spans(image, columns) else None
    columns = {}
    for x in range(0, image.width(), 4):
        seen = set()
        for y in range(image.height()):
            hue = hue_at(image, x, y)
            if hue is not None:
                seen.add(hue // 10)
        for bucket in seen:
            columns[bucket] = columns.get(bucket, 0) + 1
    if not columns:
        return None
    best = max(columns, key=columns.get)
    return best * 10 + 5 if _spans(image, columns[best]) else None


def misses(image, view, hue, value_at, frames=FRAMES, dx_px=1):
    if hue is None:
        return list(frames)
    missed = []
    for frame in frames:
        x, y = view.pixel(image, frame, value_at(frame))
        if not any(same_hue(hue_at(image, round(x) + dx, round(y) + dy), hue)
                   for dx in range(-dx_px, dx_px + 1) for dy in range(-TOLERANCE_PX, TOLERANCE_PX + 1)):
            missed.append(frame)
    return missed


def draws(view, value_at, frames=FRAMES):
    image = grab_plot()
    return not misses(image, view, plot_hue(image), value_at, frames)


def show(node, row, value_at, first, last, frames=FRAMES):
    """Frames row's plot and waits for it to be drawn at value_at at each of frames; a node inside
    a curve network is viewed first. A generator for gt.run(); returns (drawn, whether a plot
    shifted by a tenth of the height is told apart, the frames missed)."""
    if network_of(node) is not None:
        view_node(node)
    selected = yield ("until", lambda: select_row(node, row), WAIT_S)
    view = sample_view(value_at, first, last)

    def framed():
        press_frame_selected()
        return draws(view, value_at, frames)

    ok = yield ("until", framed, WAIT_S)
    image = grab_plot()
    hue = plot_hue(image)
    shift = 0.1 * (view.top - view.bottom)
    control = bool(misses(image, view, hue, lambda f: value_at(f) + shift, frames))
    missed = misses(image, view, hue, value_at, frames)
    return selected and ok, control, missed


def open_panel(app, group, node, only=True):
    """Opens node's settings panel from the graph of group, as the graph's Edit Settings does."""
    graph = sgu.graph_of(group)
    if graph is None:
        return False
    if only:
        gt.close_all_panels()
    app.selectNode(node, True)
    QApplication.processEvents()
    QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
    QApplication.processEvents()
    return True


def visible_panels():
    found = []
    for panel in gt.widgets_of("NodeSettingsPanel"):
        try:
            if panel.isVisible():
                found.append(panel)
        except RuntimeError:
            continue
    return found


def fit_problems():
    """What of the main window and the open panels does not fit a 1920x1080 screen at scale 1."""
    screen = QRect(0, 0, SCREEN_W, SCREEN_H)
    problems = []
    if QGuiApplication.primaryScreen().devicePixelRatio() != 1.0:
        problems.append("device pixel ratio %r" % QGuiApplication.primaryScreen().devicePixelRatio())
    widgets = [("main window", sgu.main_window())] + [("panel", p) for p in visible_panels()]
    for name, widget in widgets:
        if widget is None:
            problems.append(name + " not found")
            continue
        rect = QRect(widget.mapToGlobal(QPoint(0, 0)), widget.size())
        if not screen.contains(rect):
            problems.append("%s at %d,%d %dx%d" % (name, rect.x(), rect.y(), rect.width(), rect.height()))
        hint = widget.minimumSizeHint()
        if hint.width() > SCREEN_W or hint.height() > SCREEN_H:
            problems.append("%s needs at least %dx%d" % (name, hint.width(), hint.height()))
    return problems


def check_fits(state):
    problems = fit_problems()
    gt.check(not problems, "%s: the window and the panels fit 1920x1080 at scale 1 (%s)" % (state, "; ".join(problems)))


def connect(source, dest, port):
    """Connects source's curves to dest's port, which must be shown. Returns whether it is."""
    index = sgu.input_index(dest, port)
    if index < 0:
        return False
    return bool(dest.connectInput(index, source)) and sgu.input_source(dest, port) == source.getScriptName()


def start(app, first, last, fps):
    """Waits for the main window, makes it active and sets the project's rate and range. A
    generator for gt.run()."""
    ok = yield ("until", lambda: sgu.root_graph() is not None, 60.0)
    gt.require(ok, "the node graph is up")
    win = sgu.main_window()
    gt.require(win is not None, "found the main window")
    win.activateWindow()
    win.raise_()
    ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
    gt.require(ok, "the main window is active")
    gt.close_all_panels()
    sgu.park_viewer(app)
    app.getProjectParam("frameRate").setValue(fps)
    app.getProjectParam("frameRange").set(first, last)
