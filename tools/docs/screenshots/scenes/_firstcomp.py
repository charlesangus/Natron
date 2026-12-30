"""The first-comp graph of the getting-started pages, built up to a given step.

A ColorWheel stands in for the Read so that the scenes need no image files:
  1. the source, in the Viewer;
  2. a Grade after it, its Gain warmed;
  3. a Merge putting the graded wheel over a CheckerBoard background;
  4. a Write after the Merge.
The node added at the step has its panel open; the Viewer shows the last image node.
"""
import _docshot as ds

WRITE_FILENAME = "renders/first_comp.####.exr"
GRADE_GAIN = (1.2, 1.0, 0.8, 1.0)
ROW = 110


def build(step, finish=None):
    """Steps building the graph up to `step`; `finish(app)`, a generator, runs once the Viewer shows."""
    def steps(app):
        source = ds.create(app, "ColorWheel", 0, 0, panel=step == 1)
        shown = source
        if step >= 2:
            grade = ds.create(app, "Grade", 0, ROW, panel=step == 2)
            ds.connect(grade, 0, source)
            ds.set_values(grade, "gain", *GRADE_GAIN)
            shown = grade
        if step >= 3:
            background = ds.create(app, "CheckerBoard", 300, 0, panel=False)
            merge = ds.create(app, "Merge", 0, 2 * ROW, panel=step == 3)
            ds.connect(merge, ds.MERGE_INPUT_B, background)
            ds.connect(merge, ds.MERGE_INPUT_A, grade)
            shown = merge
        if step >= 4:
            write = ds.create(app, "Write", 0, 3 * ROW, panel=True)
            ds.connect(write, 0, merge)
            ds.param(write, "filename").set(WRITE_FILENAME)
        viewer = ds.viewer(app, shown)
        if step >= 4:
            viewer.setPosition(300, 3 * ROW)
        else:
            viewer.setPosition(0, step * ROW)
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()
        ds.fit_graph(app)
        if finish is not None:
            yield from finish(app)
    return steps
