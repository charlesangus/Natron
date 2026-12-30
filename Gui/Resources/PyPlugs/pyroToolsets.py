# -*- coding: utf-8 -*-
"""The networks the Pyro toolsets build, shared by their PyPlugs.

A plume toolset builds emitter -> PyroSource -> VolumeRasterizeAttributes -> PyroSolver, its
microsolvers chained into the solver's Forces input, then GeoFileCache -> GeoToUSD ->
USDAssignMaterial with a USDVolumeMaterial on the assignment's Material input. The values are
starting points to tune from, not finished looks.
"""

ATTRIBUTE_DENSITY = 1
ATTRIBUTE_TEMPERATURE = 2
ATTRIBUTE_FLAME = 3
ATTRIBUTE_COLOR = 6
RANK_SCALAR = 0
RANK_VECTOR = 1
OPERATION_MAXIMUM = 5
DENSITY_OPERATION_MAXIMUM = 0
DENSITY_OPERATION_ADD = 1
EMISSION_GRID = 0
EMISSION_BLACKBODY = 2
SECOND_EMISSION_COLOR = 0
ADVECTION_REFLECTION_DISABLED = 0
SHAPE_CUBE = 2
SHAPE_SPHERE = 3
RADIUS_VOXELS = 0
SOURCING_INPUT = 0
COLLISION_INPUT = 1
FORCES_INPUT = 2
MATERIAL_INPUT = 1
EMITTER_RADIUS = 0.5
# Above a default emitter, so that the plume rising from it meets the collider.
COLLIDER_HEIGHT = 2.0

SOLVER_ID = "PyroSolver"


class Keys(object):
    """(frame, value) keyframes for a parameter, rather than one value."""

    def __init__(self, *keys):
        self.keys = keys


def _source_rows(rows):
    values = [("attributes", len(rows))]
    for i, (attribute, value) in enumerate(rows):
        n = i + 1
        values.append(("attribute%dAttribute" % n, attribute))
        if isinstance(value, tuple):
            values.append(("attribute%dDefaultVector" % n, value))
        else:
            values.append(("attribute%dDefaultValue" % n, value))
    return values


def _solver_sources(rows, activation=None):
    values = [("numberOfSources", len(rows))]
    for i, (field, rank, operation) in enumerate(rows):
        n = i + 1
        values += [("source%dActivation" % n, activation if activation is not None else True),
                   ("source%dOperation" % n, operation),
                   ("source%dSourceRank" % n, rank),
                   ("source%dSourceVolume" % n, field),
                   ("source%dTargetField" % n, field),
                   ("source%dSourceScale" % n, 1.0)]
    return values


def _exports(fields):
    values = [("fieldsToExport", len(fields))]
    for i, field in enumerate(fields):
        n = i + 1
        values += [("exportField%dField" % n, field), ("exportField%dExport" % n, True)]
    return values


def _rows(count_name, stem, rows, rate_stem="Rate"):
    values = [(count_name, len(rows))]
    for i, (field, rate) in enumerate(rows):
        n = i + 1
        values += [("%s%dField" % (stem, n), field), ("%s%d%s" % (stem, n, rate_stem), rate)]
    return values


_BLACKBODY = [("emissionMode", EMISSION_BLACKBODY), ("temperatureField", "temperature"),
              ("kelvinMin", 1000.0), ("kelvinMax", 2500.0), ("intensity", 0.2)]

_SMOKE_SOURCES = [("density", RANK_SCALAR, OPERATION_MAXIMUM), ("temperature", RANK_SCALAR, OPERATION_MAXIMUM)]
_FIRE_SOURCES = [("flame", RANK_SCALAR, OPERATION_MAXIMUM), ("temperature", RANK_SCALAR, OPERATION_MAXIMUM)]
_SMOKE_DISSIPATE = _rows("fieldsToDissipate", "dissipate", [("density", 0.1), ("temperature", 0.5)], "DissipationRate")
_HEAT_DISSIPATE = _rows("fieldsToDissipate", "dissipate", [("temperature", 0.5)], "DissipationRate")
_DENSITY_ONLY = [("density", 1.0), ("emissionMode", EMISSION_GRID), ("emissionStrength", 0.0)]

SMOKE = {
    "label": "Smoke",
    "source": _source_rows([(ATTRIBUTE_DENSITY, 1.0), (ATTRIBUTE_TEMPERATURE, 1.0)]),
    "rasterize": "density temperature",
    "solver": _solver_sources(_SMOKE_SOURCES)
    + [("createFlameField", False), ("emitDensityFromFlame", False)]
    + _exports(["density", "temperature", "vel"]),
    "forces": [("PyroBuoyancy", []), ("PyroDissipate", _SMOKE_DISSIPATE), ("PyroDisturb", [("amount", 2.0)])],
    "material": _DENSITY_ONLY,
}

COLOR_SMOKE = {
    "label": "Color Smoke",
    "source": _source_rows([(ATTRIBUTE_DENSITY, 1.0), (ATTRIBUTE_TEMPERATURE, 1.0),
                            (ATTRIBUTE_COLOR, (1.0, 0.35, 0.1))]),
    "rasterize": "density temperature Cd",
    "solver": _solver_sources(_SMOKE_SOURCES + [("Cd", RANK_VECTOR, OPERATION_MAXIMUM)])
    + [("createFlameField", False), ("emitDensityFromFlame", False), ("advectionExtraFields", "Cd")]
    + _exports(["density", "temperature", "vel", "Cd"]),
    "forces": [("PyroBuoyancy", []), ("PyroDissipate", _SMOKE_DISSIPATE), ("PyroDisturb", [("amount", 2.0)]),
               ("PyroDiffuse", _rows("fieldsToDiffuse", "diffuse", [("Cd", 0.1)]))],
    "material": _DENSITY_ONLY,
}

FIRE = {
    "label": "Fire",
    "source": _source_rows([(ATTRIBUTE_FLAME, 1.0), (ATTRIBUTE_TEMPERATURE, 1.0)]),
    "rasterize": "flame temperature",
    "solver": _solver_sources(_FIRE_SOURCES)
    + [("createFlameField", True), ("emitDensityFromFlame", True),
       ("densityOperation", DENSITY_OPERATION_MAXIMUM), ("densityEmissionScale", 0.5)]
    + _exports(["density", "temperature", "vel", "flame"]),
    "forces": [("PyroBuoyancy", []), ("PyroDissipate", _HEAT_DISSIPATE), ("PyroTurbulence", [("amount", 1.0)])],
    "material": [("density", 0.5)] + _BLACKBODY
    + [("secondEmissionField", "flame"), ("secondEmissionMode", SECOND_EMISSION_COLOR),
       ("secondEmissionColor", (1.0, 0.45, 0.12, 1.0)), ("secondEmissionStrength", 0.5)],
}

# The source burns for frames 1 to 3 only, so the expansion throws out one burst rather than a
# steady jet. Its short-lived flame turns into density for a few frames where the Fire's burns for
# the whole shot, so only a large emission scale makes the burst read denser than a fire.
EXPLOSION = {
    "label": "Explosion",
    "source": _source_rows([(ATTRIBUTE_FLAME, 1.0), (ATTRIBUTE_TEMPERATURE, 2.5)]),
    "rasterize": "flame temperature",
    "solver": _solver_sources(_FIRE_SOURCES, Keys((1, True), (4, False)))
    + [("createFlameField", True), ("flameLifespan", 0.2), ("addExpansion", True), ("flameExpansionRate", 7.0),
       ("emitDensityFromFlame", True), ("densityOperation", DENSITY_OPERATION_ADD), ("densityEmissionScale", 6.0)]
    # Single Project leaves the part of the velocity the projection removed in the field, and the
    # next projection reflects it back with its sign flipped. The fast-changing expansion and the
    # divergent Disturb noise feed that part, so with one substep a frame the smoke would be
    # stretched and squeezed on alternate frames.
    + [("advectionReflection", ADVECTION_REFLECTION_DISABLED)]
    + _exports(["density", "temperature", "vel", "flame"]),
    "forces": [("PyroBuoyancy", []), ("PyroDissipate", _HEAT_DISSIPATE), ("PyroDisturb", [("amount", 4.0)]),
               ("PyroShred", [("amount", 2.0), ("temperatureThreshold", 0.5), ("thresholdWidth", 0.4),
                              ("clipGradient", 2.0)]),
               ("PyroSharpen", [("fields", "density vel")])],
    "post": [("VolumeKernel", [("iterateOver", "flame"), ("snippet", "@scatter = @flame;"),
                               ("createMissingGrids", True)]),
             ("VolumeBlur", [("group", "scatter"), ("radius", 3.0), ("radiusUnits", RADIUS_VOXELS)])],
    "material": [("density", 1.0)] + _BLACKBODY
    + [("scatterEmissionField", "scatter"), ("scatterEmissionStrength", 0.25)],
}


def _param(node, name):
    p = node.getParam(name)
    if p is None:
        raise RuntimeError("%s has no %s parameter" % (node.getScriptName(), name))
    return p


def _assign(node, values):
    # In order: a count is set before the rows it creates.
    for name, value in values:
        p = _param(node, name)
        if isinstance(value, Keys):
            for frame, v in value.keys:
                p.set(v, frame)
        elif isinstance(value, tuple):
            p.set(*value)
        else:
            p.setValue(value)


def _create(app, plugin_id, group=None):
    node = app.createNode(plugin_id, -1, group)
    if node is None:
        raise RuntimeError("could not create a %s node" % plugin_id)
    return node


def _connect(node, input_number, upstream):
    if not node.connectInput(input_number, upstream):
        raise RuntimeError("could not connect %s to input %d of %s"
                           % (upstream.getScriptName(), input_number, node.getScriptName()))


class _Grid(object):
    """Places nodes in columns and rows around an anchor node."""

    def __init__(self, anchor):
        x, y = anchor.getPosition()
        w, h = anchor.getSize()
        self.x = x
        self.y = y
        self.dx = w * 1.75
        self.dy = h * 2.5

    def put(self, node, column, row):
        node.setPosition(self.x + column * self.dx, self.y + row * self.dy)


def build_plume(app, spec):
    """Builds spec's network as one undo step, emitting from the selected node when there is one."""
    selected = list(app.getSelectedNodes())
    with app.newUndoStep(spec["label"]):
        emitter = selected[0] if selected else None
        source = None
        if emitter is not None:
            source = _create(app, "PyroSource")
            if not source.canConnectInput(0, emitter):
                app.notify("warning", spec["label"], "%s gives no geometry to emit from, so a sphere is emitted from instead."
                           % emitter.getScriptName())
                emitter = None
        if emitter is None:
            emitter = _create(app, "GeoPrimitive")
            _assign(emitter, [("type", SHAPE_SPHERE), ("sphereRadius", EMITTER_RADIUS)])
            if source is not None:
                _Grid(selected[0]).put(emitter, 1, 0)
        grid = _Grid(emitter)
        if source is None:
            source = _create(app, "PyroSource")
        grid.put(source, 0, 1)
        _connect(source, 0, emitter)
        _assign(source, spec["source"])

        raster = _create(app, "VolumeRasterizeAttributes")
        grid.put(raster, 0, 2)
        _connect(raster, 0, source)

        solver = _create(app, SOLVER_ID)
        grid.put(solver, 0, 3)
        _assign(raster, [("attributes", spec["rasterize"]), ("voxelSize", _param(solver, "voxelSize").getValue())])
        _connect(solver, SOURCING_INPUT, raster)
        _assign(solver, spec["solver"])

        upstream = None
        for row, (plugin_id, values) in enumerate(spec["forces"]):
            force = _create(app, plugin_id)
            grid.put(force, 1, row + 1)
            if upstream is not None:
                _connect(force, 0, upstream)
            _assign(force, values)
            upstream = force
        _connect(solver, FORCES_INPUT, upstream)

        tail = _cache_after(app, solver)
        grid.put(tail, 0, 4)
        row = 5
        for plugin_id, values in spec.get("post", []):
            node = _create(app, plugin_id)
            grid.put(node, 0, row)
            _connect(node, 0, tail)
            _assign(node, values)
            tail = node
            row += 1

        to_usd = _create(app, "GeoToUSD")
        grid.put(to_usd, 0, row)
        _connect(to_usd, 0, tail)
        material = _create(app, "USDVolumeMaterial")
        grid.put(material, 1, row)
        _assign(material, spec["material"])
        assign = _create(app, "USDAssignMaterial")
        grid.put(assign, 0, row + 1)
        _connect(assign, 0, to_usd)
        _connect(assign, MATERIAL_INPUT, material)
        # The volumes GeoToUSD writes are under its Path Prefix, and take a binding made there.
        _assign(assign, [("primPattern", _param(to_usd, "pathPrefix").getValue())])


def _cache_stem(cache):
    # Script names are unique only within one group and never hold a dot, so joining the group chain
    # with dots keeps caches in different groups from writing the same files.
    names = [cache.getScriptName()]
    group = cache.getContainerGroup()
    while group is not None:
        names.append(group.getScriptName())
        group = group.getContainerGroup()
    return ".".join(reversed(names))


def _cache_after(app, upstream, group=None):
    cache = _create(app, "GeoFileCache", group)
    _connect(cache, 0, upstream)
    _assign(cache, [("filename", "[Project]/geo/%s.v$VER3.$F4.ngeo" % _cache_stem(cache))])
    return cache


def _selected_solver(app, label):
    solvers = [n for n in app.getSelectedNodes() if n.getPluginID() == SOLVER_ID]
    if len(solvers) != 1:
        app.notify("warning", label, "Select one PyroSolver first: %s acts on the selected solver." % label)
        return None
    return solvers[0]


def _converts_to_sdf(app, collider, group):
    # Only a node can say what it takes, so a throwaway one is asked before the network is touched.
    with app.noUndoStep():
        probe = _create(app, "VDBFromPolygons", group)
        ok = probe.canConnectInput(0, collider)
        probe.destroy(False)
    return ok


def add_collision(app):
    """Feeds the selected PyroSolver's Collision input from a VDBFromPolygons built in the solver's own
    group, as one undo step.

    The VDBFromPolygons takes what the input had; with nothing there, it converts a cube placed
    above the source. An input it cannot take, such as a distance volume, is left as it is."""
    solver = _selected_solver(app, "Collision")
    if solver is None:
        return
    group = solver.getContainerGroup()
    collider = solver.getInput(COLLISION_INPUT)
    if collider is not None and collider.getPluginID() == "VDBFromPolygons":
        app.notify("info", "Collision", "%s already collides with %s." % (solver.getScriptName(), collider.getScriptName()))
        return
    if collider is not None and not _converts_to_sdf(app, collider, group):
        app.notify("warning", "Collision", "%s gives no polygons to turn into a solid, so %s keeps it as its collider."
                   % (collider.getScriptName(), solver.getScriptName()))
        return
    with app.newUndoStep("Collision"):
        grid = _Grid(solver)
        if collider is None:
            cube = _create(app, "GeoPrimitive", group)
            grid.put(cube, -1, -3)
            _assign(cube, [("type", SHAPE_CUBE)])
            collider = _create(app, "GeoTransform", group)
            grid.put(collider, -1, -2)
            _connect(collider, 0, cube)
            _assign(collider, [("translate", (0.0, COLLIDER_HEIGHT, 0.0))])
        else:
            solver.disconnectInput(COLLISION_INPUT)
        sdf = _create(app, "VDBFromPolygons", group)
        grid.put(sdf, -1, -1)
        _connect(sdf, 0, collider)
        _assign(sdf, [("useVoxelCount", False), ("voxelSize", _param(solver, "voxelSize").getValue())])
        _connect(solver, COLLISION_INPUT, sdf)


def add_cache(app):
    """Inserts a GeoFileCache after the selected PyroSolver, in the solver's own group, as one undo
    step: whatever read the solver reads the cache instead."""
    solver = _selected_solver(app, "Cache")
    if solver is None:
        return
    group = solver.getContainerGroup()
    collection = app if group is None else group
    name = solver.getScriptName()
    readers = []
    for node in collection.getChildren():
        for i in range(node.getMaxInputCount()):
            upstream = node.getInput(i)
            if upstream is not None and upstream.getScriptName() == name:
                readers.append((node, i))
    with app.newUndoStep("Cache"):
        x, y = solver.getPosition()
        w, h = solver.getSize()
        for node, i in readers:
            node.disconnectInput(i)
        cache = _cache_after(app, solver, group)
        cache.setPosition(x + w * 0.75, y + h * 1.75)
        for node, i in readers:
            _connect(node, i, cache)
