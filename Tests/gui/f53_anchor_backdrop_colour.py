"""A GUI test of the colour Create Anchor offers: an anchor whose place lies in a coloured Backdrop
takes the Backdrop's exact colour, whether its source sits inside the Backdrop, overlaps its edge,
or sits just outside it with the anchor placed inside; an anchor placed outside every Backdrop does
not.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/f53-colour/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/f53_anchor_backdrop_colour.py <AppImage or build/fast/App/Natron>'

Shots: f53_backdrop_colour.png.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

from PySide6.QtCore import QMetaObject
from PySide6.QtWidgets import QApplication, QDialogButtonBox

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

# Whole 8-bit steps, so the dialog's colour button holds it exactly.
BACKDROP_COLOUR = (51 / 255.0, 153 / 255.0, 229 / 255.0)
BACKDROP_POS = (0, 0)
BACKDROP_SIZE = (900, 700)
COLOUR_SLACK = 1.5 / 255.0


def same_colour(a, b):
    return a is not None and b is not None and all(abs(x - y) <= COLOUR_SLACK for x, y in zip(a, b))


def steps():
    app = fa.natron_app()
    yield from fa.wait_for_graph()

    gt.section("setup")
    backdrop = fa.create("Backdrop", *BACKDROP_POS)
    backdrop.setSize(*BACKDROP_SIZE)
    backdrop.setColor(*BACKDROP_COLOUR)
    width, height = fa.create("Constant", 5000, 5000).getSize()
    report("NOTE a Constant is %r x %r" % (width, height))

    # (name, source top-left, whether the anchor should take the Backdrop's colour)
    cases = (
        ("Inside", (300, 200), True),
        # Most of the source hangs past the left edge, but its centre and the anchor's are inside.
        ("Overlapping", (-width / 2.0 + 10, 350), True),
        # The source ends just above the top edge; the anchor goes below it, into the Backdrop.
        ("AboveTheTop", (600, -height - 5), True),
        ("Outside", (2500, 2500), False),
    )
    sources = {}
    for name, pos, _ in cases:
        sources[name] = fa.create("Constant", *pos)
    gt.close_all_panels()
    fa.frame_graph()
    yield ("sleep", fa.SETTLE_MS)

    for name, _, inside in cases:
        gt.section(name)
        fa.select(sources[name])
        yield from fa.activate()
        QMetaObject.invokeMethod(fa.root_graph(), "createAnchor")
        ok = yield ("until", lambda: fa.find_dialog("Create Anchor") is not None, 5.0)
        require(ok, "the 'Create Anchor' dialog opens")
        fa.dialog_field("Create Anchor").setText(name)
        QApplication.processEvents()
        fa.dialog_press("Create Anchor", QDialogButtonBox.Ok)
        ok = yield ("until", lambda: app.getNode(name) is not None, fa.POLL_TIMEOUT_S)
        require(ok, "the anchor %s exists" % name)
        anchor = app.getNode(name)
        colour = anchor.getColor()
        rect = fa.node_rect(anchor)
        report("NOTE %s: source at %r, anchor rect %r, colour %r" % (name, sources[name].getPosition(), rect, colour))
        if inside:
            check(same_colour(colour, BACKDROP_COLOUR),
                  "the %s anchor takes the Backdrop's exact colour (got %r)" % (name, colour))
        else:
            check(not same_colour(colour, BACKDROP_COLOUR),
                  "the %s anchor does not take the Backdrop's colour (got %r)" % (name, colour))

    fa.frame_graph()
    yield ("sleep", fa.SETTLE_MS)
    gt.shot("f53_backdrop_colour.png")


fa.start(steps())
