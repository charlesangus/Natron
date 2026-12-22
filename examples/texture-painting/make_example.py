"""Builds the texture-painting example project and saves it.

    Natron -t examples/texture-painting/make_example.py [out.ntpz]
    NatronRenderer -t examples/texture-painting/make_example.py [out.ntpz]

The output defaults to texture-painting.ntpz beside this script (or $NATRON_EXAMPLE_OUT). Node names are
the defaults (CheckerBoard1, USDSphere1, ...); each node's label says what it is for. Strokes cannot be
authored from Python, so the project opens unpainted; Tests/gui/f11_texture_painting_example.py paints a first
session through the Viewer and is the variant the GUI gate runs. See README.md.
"""
import os
import sys

BG2_PROJECTION_CAMERA = 1
TILE_RESOLUTION_1K = 0
FRAME_RANGE_MANUAL = 1
BAKE_SIZE = 1024
PAINT_PATH = "[Project]/textures/usdTexturePaint_output.<UDIM>.exr"
BAKE_PATH = "[Project]/textures/bake/<channel>.<UDIM>.exr"


def default_output():
    for arg in sys.argv[1:]:
        if arg.endswith((".ntp", ".ntpz")):
            return os.path.abspath(arg)
    env = os.environ.get("NATRON_EXAMPLE_OUT")
    if env:
        return os.path.abspath(env)
    try:
        here = os.path.dirname(os.path.abspath(__file__))
    except NameError:
        here = os.path.join(os.getcwd(), "examples", "texture-painting")
    return os.path.join(here, "texture-painting.ntpz")


def build(app):
    """Creates the graph in app and returns {role: node}. Raises RuntimeError on a missing plugin or knob."""

    def make(plugin_id, label, x, y):
        node = app.createNode(plugin_id)
        if node is None:
            raise RuntimeError("cannot create " + plugin_id)
        node.setLabel(label)
        node.setPosition(x, y)
        return node

    def knob(node, name):
        k = node.getParam(name)
        if k is None:
            raise RuntimeError("%s has no knob %s" % (node.getScriptName(), name))
        return k

    def checker(node, box, colours):
        knob(node, "boxSize").set(box, box)
        for name, c in zip(("color0", "color1", "color2", "color3"), colours * 2):
            knob(node, name).set(c[0], c[1], c[2], 1.0)
        knob(node, "lineWidth").set(0.0)
        centreline = node.getParam("centerlineWidth")
        if centreline is not None:
            centreline.set(0.0)

    def backdrop(label, x, y, w, h):
        b = make("Backdrop", label, x, y)
        b.setSize(w, h)
        return b

    backdrop("1. Texture", -60, -60, 900, 260)
    backdrop("2. Projection", -60, 280, 900, 260)
    backdrop("3. Paint", 1180, -60, 340, 260)
    backdrop("4. Bake", 1180, 280, 340, 260)

    # Texture: CheckerBoard1 -> USDPreviewSurface1 (Diffuse Color input) -> USDSphere1 (Material input).
    base = make("CheckerBoard", "Base texture", 0, 60)
    checker(base, 64.0, ((0.9, 0.85, 0.7), (0.35, 0.2, 0.1)))
    surface = make("USDPreviewSurface", "Material", 300, 60)
    sphere = make("USDSphere", "Sphere (has UVs)", 600, 60)
    # Projection: the camera is part of the scene so Bg2 can project through it.
    camera = make("USDCamera", "Projection camera", 300, 400)
    knob(camera, "translate").set(0.0, 0.0, 3.0)
    source = make("CheckerBoard", "Projection source", 600, 400)
    checker(source, 270.0, ((0.1, 0.7, 0.9), (0.95, 0.8, 0.1)))
    merge = make("USDMerge", "Scene + camera", 950, 60)
    # Paint
    paint = make("USDTexturePaint", "Paint", 1260, 60)
    knob(paint, "tileResolution").setValue(TILE_RESOLUTION_1K)
    knob(paint, "bakeOutputPath").setValue(PAINT_PATH)
    knob(paint, "bg2Projection").setValue(BG2_PROJECTION_CAMERA)
    knob(paint, "bg2CameraPath").setValue("/" + camera.getScriptName())
    colour = knob(paint, "strokeColor")
    for dim, value in enumerate((0.9, 0.1, 0.1)):
        colour.setValue(value, dim)
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    if viewer is not None:
        viewer.setPosition(1600, 60)
    # Bake: the base material alone, to files under the project folder.
    bake = make("USDBakeTextures", "Bake textures", 1260, 400)
    knob(bake, "filename").setValue(BAKE_PATH)
    knob(bake, "resolution").setValue(BAKE_SIZE)
    knob(bake, "frameRange").setValue(FRAME_RANGE_MANUAL)
    knob(bake, "firstFrame").setValue(1)
    knob(bake, "lastFrame").setValue(1)

    links = ((surface, 0, base), (sphere, 0, surface), (merge, 0, sphere), (merge, 1, camera), (paint, 0, merge),
             (paint, 1, source), (bake, 0, merge))
    for node, index, upstream in links:
        if not node.connectInput(index, upstream):
            raise RuntimeError("cannot connect %s to input %d of %s" % (upstream.getScriptName(), index,
                                                                      node.getScriptName()))
    if viewer is not None:
        viewer.connectInput(0, paint)
        view3d = viewer.getParam("view3D")
        if view3d is not None:
            view3d.setValue(True)
    return {"base": base, "surface": surface, "sphere": sphere, "camera": camera, "source": source,
            "merge": merge, "paint": paint, "viewer": viewer, "bake": bake}


def main():
    global app
    try:
        app
    except NameError:
        import NatronEngine
        app = NatronEngine.natron.getInstance(0)
    out = default_output()
    nodes = build(app)
    if nodes["viewer"] is None:
        print("NOTE no Viewer was created (background mode); open the project and connect one to Paint")
    if not app.saveProjectAs(out):
        raise RuntimeError("cannot save " + out)
    print("saved " + out)


if not os.environ.get("NATRON_EXAMPLE_NO_RUN"):
    main()
