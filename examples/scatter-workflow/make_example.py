"""Builds the scatter-workflow example project and saves it.

    Natron -t examples/scatter-workflow/make_example.py [out.ntpz]
    NatronRenderer -t examples/scatter-workflow/make_example.py [out.ntpz]

The output defaults to scatter-workflow.ntpz beside this script (or $NATRON_EXAMPLE_OUT). Node names are
the defaults (GeoPrimitive1, GeoMountain1, ...); the backdrops are headed by their Label text. Strokes
cannot be painted from Python, so GeoPaintSurface1 opens empty and GeoMaskByCurve1 warns until an area
is painted; Tests/gui/m1116_scatter_workflow.py builds this graph, paints an area through the Viewer and
is the variant the GUI gate runs. See README.md.
"""
import os
import sys

SHAPE_CARD = 0
SHAPE_GRID = 1
SHAPE_CUBE = 2
SHAPE_SPHERE = 3
SHAPE_CYLINDER = 4
GENERATE_ON_PROJECTION_PLANE = 3
MASK_MULTIPLY = 3
PROTOTYPE_FROM_INDEX_ATTRIBUTE = 1
TERRAIN_SIZE = 20.0
TERRAIN_DIVISIONS = 60
# The points on the terrain's far corner beyond this, in x and z, are the ones GeoPeak1 lifts.
CORNER = 6.0
CLUSTER_ROWS = 3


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
        here = os.path.join(os.getcwd(), "examples", "scatter-workflow")
    return os.path.join(here, "scatter-workflow.ntpz")


def build(app):
    """Creates the graph in app and returns {role: node}. Raises RuntimeError on a missing plugin or knob."""

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        if node is None:
            raise RuntimeError("cannot create " + plugin_id)
        node.setPosition(x, y)
        return node

    def knob(node, name):
        k = node.getParam(name)
        if k is None:
            raise RuntimeError("%s has no knob %s" % (node.getScriptName(), name))
        return k

    def connect(node, index, upstream):
        if not node.connectInput(index, upstream):
            raise RuntimeError("cannot connect %s to input %d of %s" % (upstream.getScriptName(), index,
                                                                      node.getScriptName()))

    def backdrop(label, x, y, w, h):
        b = make("Backdrop", x, y)
        knob(b, "Label").setValue(label)
        b.setSize(w, h)
        return b

    backdrop("1. Terrain", -60, -60, 300, 560)
    backdrop("2. Area and points", 280, -60, 560, 260)
    backdrop("3. Masks", 280, 240, 560, 260)
    backdrop("4. Variation", 880, -60, 340, 560)
    backdrop("5. Shapes", 1260, -60, 700, 260)
    backdrop("6. Copies", 1260, 240, 700, 260)

    # Terrain: a grid, raised into hills, with a corner that can be lifted on its own.
    grid = make("GeoPrimitive", 0, 0)
    knob(grid, "type").setValue(SHAPE_GRID)
    knob(grid, "gridSize").set(TERRAIN_SIZE, TERRAIN_SIZE)
    knob(grid, "gridRows").setValue(TERRAIN_DIVISIONS)
    knob(grid, "gridColumns").setValue(TERRAIN_DIVISIONS)
    mountain = make("GeoMountain", 0, 110)
    knob(mountain, "height").setValue(2.0)
    knob(mountain, "elementSize").setValue(6.0)
    corner = make("GeoPeak", 0, 220)
    knob(corner, "group").setValue("@P.x>%g ^@P.z<%g" % (CORNER, CORNER))
    knob(corner, "distance").setValue(0.0)
    normals = make("GeoNormals", 0, 330)

    # Area and points: the painted area, and points dropped from a plane above onto the terrain.
    area = make("GeoPaintSurface", 320, 0)
    knob(area, "radius").setValue(1.5)
    scatter = make("GeoScatter", 560, 0)
    knob(scatter, "generate").setValue(GENERATE_ON_PROJECTION_PLANE)
    knob(scatter, "densityScale").setValue(3.0)
    knob(scatter, "planeTranslate").set(0.0, 5.0, 0.0)
    knob(scatter, "planeScale").set(4.0, 1.0, 4.0)
    knob(scatter, "useOutputIDAttribute").setValue(True)
    knob(scatter, "pointAttributes").setValue("N")
    knob(scatter, "vertexAttributes").setValue("N")

    # Masks: noise patches, times flat ground, times the painted area; GeoPrune thins by the result.
    noise = make("GeoMaskBuilder", 320, 300)
    knob(noise, "scale").set(3.0, 3.0, 3.0)
    slope = make("GeoMaskByFeature", 480, 300)
    knob(slope, "slopeOperation").setValue(MASK_MULTIPLY)
    knob(slope, "slopeInputMin").setValue(0.8)
    knob(slope, "slopeInputMax").setValue(0.95)
    painted = make("GeoMaskByCurve", 640, 300)
    knob(painted, "operation").setValue(MASK_MULTIPLY)
    knob(painted, "radius").setValue(0.5)
    prune = make("GeoPrune", 640, 410)

    # Variation: turn and size each point, clump the three shapes, and pick a shape per clump.
    transform = make("GeoPointTransform", 920, 0)
    knob(transform, "rotationVariance").set(0.0, 360.0, 0.0)
    knob(transform, "scaleVariance").setValue(0.6)
    cluster = make("GeoCluster", 920, 110)
    knob(cluster, "probabilities").setValue(CLUSTER_ROWS)
    knob(cluster, "size").setValue(3.0)
    prototypes = make("GeoPrototypes", 920, 220)
    knob(prototypes, "group1PrototypeIndex").setValue(PROTOTYPE_FROM_INDEX_ATTRIBUTE)
    camera = make("USDCamera", 1100, 300)
    knob(camera, "translate").set(0.0, 14.0, 20.0)
    knob(camera, "rotate").set(-40.0, 0.0, 0.0)
    knob(camera, "focalLength").setValue(18.0)
    cull = make("GeoFrustumCull", 920, 330)
    knob(cull, "padding").setValue(0.1)

    # Shapes: each packed into one primitive by copying it onto a single point, so GeoPrototypes
    # numbers them 0, 1 and 2.
    dot = make("GeoPrimitive", 1300, 0)
    knob(dot, "type").setValue(SHAPE_CARD)
    knob(dot, "cardSize").set(0.001, 0.001)
    one_point = make("GeoScatter", 1300, 110)
    knob(one_point, "forceTotalCount").setValue(True)
    knob(one_point, "totalCount").setValue(1)
    shapes = []
    for i, (shape, size_knob, size) in enumerate(((SHAPE_CUBE, "cubeSize", (0.3, 0.3, 0.3)),
                                                  (SHAPE_SPHERE, "sphereRadius", (0.2,)),
                                                  (SHAPE_CYLINDER, "cylinderRadius", (0.08,)))):
        primitive = make("GeoPrimitive", 1450 + 160 * i, 0)
        knob(primitive, "type").setValue(shape)
        if len(size) == 1:
            knob(primitive, size_knob).setValue(size[0])
        else:
            knob(primitive, size_knob).set(*size)
        if shape == SHAPE_CYLINDER:
            knob(primitive, "cylinderHeight").setValue(0.6)
        packed = make("GeoCopyToPoints", 1450 + 160 * i, 110)
        knob(packed, "packAndInstance").setValue(True)
        connect(packed, 0, primitive)
        connect(packed, 1, one_point)
        shapes.append(packed)
    library = make("GeoMerge", 1610, 190)

    # Copies: each point gets the shape GeoPrototypes picked.
    copies = make("GeoCopyToPoints", 1450, 330)
    knob(copies, "usePieceAttribute").setValue(True)
    knob(copies, "pieceAttribute").setValue("index")
    knob(copies, "packAndInstance").setValue(True)
    scene = make("GeoMerge", 1450, 430)

    links = ((mountain, 0, grid), (corner, 0, mountain), (normals, 0, corner), (scatter, 0, normals),
             (noise, 0, scatter), (slope, 0, noise), (painted, 0, slope), (painted, 1, area), (prune, 0, painted),
             (transform, 0, prune), (cluster, 0, transform), (prototypes, 0, cluster), (prototypes, 1, library),
             (cull, 0, prototypes), (cull, 1, camera), (copies, 0, library), (copies, 1, cull),
             (scene, 0, normals), (scene, 1, copies), (one_point, 0, dot))
    for node, index, upstream in links:
        connect(node, index, upstream)
    for i, packed in enumerate(shapes):
        connect(library, i, packed)

    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    if viewer is not None:
        viewer.setPosition(1450, 560)
        viewer.connectInput(0, scene)
        view3d = viewer.getParam("view3D")
        if view3d is not None:
            view3d.setValue(True)
    return {"grid": grid, "mountain": mountain, "corner": corner, "normals": normals, "area": area,
            "scatter": scatter, "noise": noise, "slope": slope, "painted": painted, "prune": prune,
            "transform": transform, "cluster": cluster, "prototypes": prototypes, "camera": camera, "cull": cull,
            "library": library, "copies": copies, "scene": scene, "viewer": viewer}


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
        print("NOTE no Viewer was created (background mode); open the project and connect one to GeoMerge2")
    if not app.saveProjectAs(out):
        raise RuntimeError("cannot save " + out)
    print("saved " + out)


if not os.environ.get("NATRON_EXAMPLE_NO_RUN"):
    main()
