"""Helpers the 3D viewer GUI scripts share to read what a view draws: a grab of a widget from the screen, the
median colour of a patch, and how far the view's centre is from its background in a bottom-left corner.
"""
from PySide6.QtGui import QGuiApplication
from PySide6.QtWidgets import QApplication

PATCH_RADIUS = 4
CORNER_INSET = 6


def grab(widget):
    QApplication.processEvents()
    top_left = widget.mapToGlobal(widget.rect().topLeft())
    image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
    return image.copy(top_left.x(), top_left.y(), widget.width(), widget.height())


def median(image, cx, cy):
    """The per-channel median (r, g, b) of the square of half side PATCH_RADIUS around (cx, cy); a line or two
    drawn through the patch does not move it."""
    samples = []
    for y in range(cy - PATCH_RADIUS, cy + PATCH_RADIUS + 1):
        for x in range(cx - PATCH_RADIUS, cx + PATCH_RADIUS + 1):
            c = image.pixelColor(x, y)
            samples.append((c.red(), c.green(), c.blue()))
    return tuple(sorted(s[i] for s in samples)[len(samples) // 2] for i in range(3))


def centre_against_background(image):
    """(centre, background, difference): the medians at the image's centre and in its bottom-left corner, and the
    largest difference between them in any channel."""
    background = median(image, CORNER_INSET + PATCH_RADIUS, image.height() - CORNER_INSET - PATCH_RADIUS)
    centre = median(image, image.width() // 2, image.height() // 2)
    return centre, background, max(abs(a - b) for a, b in zip(centre, background))
