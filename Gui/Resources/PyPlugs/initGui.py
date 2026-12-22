# Bundled GUI start-up script, run once after the first window is created (see
# AppManager::getAllNonOFXPluginsPaths(), which finds it under <bin>/../Plugins/PyPlugs).
#
# Adds the Merge Presets submenu and the All Layers items to the nodes menu's Merge submenu, which
# the toolbox, the node graph's right-click menu and the tab menu all show. A preset is the Merge node with its operation set,
# not a plug-in of its own, so projects only ever hold Merge.
#
# Adds the material builder presets to the nodes menu's USD/Materials submenu: each is a USDMaterialBuilder
# with a renderer's surface shader already wired to its Output node's surface terminal.
#
# Every initGui.py runs in the __main__ namespace, so everything here lives inside functions and
# only _natronMergePresetActions and _natronMaterialBuilderPresetActions are left behind.

import NatronEngine
import NatronGui


def _natronAddMergePresets():
    # Menu label, then the Merge operation (an option ID of its "operation" choice, from MergeOps.h).
    # None of these carries a shortcut here: the nodes menu's Mask, Stencil and All Layers
    # actions are bound by object name in GuiApplicationManager10.cpp.
    presets = [
        ("Plus", "plus"),
        ("Matte", "matte"),
        ("Multiply", "multiply"),
        ("In", "in"),
        ("Out", "out"),
        ("Screen", "screen"),
        ("Max", "max"),
        ("Min", "min"),
        ("Difference", "difference"),
        ("Mask", "mask"),
        ("Stencil", "stencil"),
    ]
    # Label, then operation, of the actions that also set the Merge's "bLayers" to All.
    allLayersItems = [
        ("Mask All Layers", "mask"),
        ("Stencil All Layers", "stencil"),
    ]
    # Set on each preset action to its operation, so scripts and tests can tell the presets apart
    # from plug-in actions with the same label.
    presetProperty = "natronMergePreset"
    presetsMenuLabel = "Merge Presets"

    def setAllLayers(node):
        # "bLayers" is a channel set (ChannelSetParam): All is its row 0's mode, and an All row
        # merges every layer of B whatever rows follow it. Without the param the node keeps its
        # default layers.
        param = node.getParam("bLayers")
        if param is None or not hasattr(param, "setAll"):
            return
        param.setAll()

    def createMerge(operation, allLayers=False):
        # createNodeInGraph() creates the node as the nodes menu does, in the graph and at the
        # position of the creation context the tab menu or the node graph's shortcut sets.
        active = NatronGui.natron.getActiveInstance()
        if active is None:
            return None
        app = NatronGui.natron.getGuiInstance(active.getAppID())
        if app is None:
            return None
        node = app.createNodeInGraph("Merge")
        if node is None:
            return None
        param = node.getParam("operation")
        if param is not None:
            param.set(operation)
        if allLayers:
            setAllLayers(node)
        return node

    # PySide ties a returned child's wrapper to its owner's, so the menus and actions are kept for
    # the life of the process.
    keep = []
    menu = NatronGui.natron.nodesMenu()
    if menu is None:
        return keep
    keep.append(menu)
    submenu = None
    # The plug-in submenus carry their grouping as the natronGrouping property.
    for action in menu.actions():
        if action.property("natronGrouping") == "Merge" and action.menu() is not None:
            keep.append(action)
            submenu = action.menu()
            break
    if submenu is None:
        submenu = menu.addMenu("Merge")
    keep.append(submenu)
    # Another search path may hold a copy of this script: add each item once.
    presetsMenu = None
    for action in submenu.actions():
        if action.menu() is not None and action.objectName() == "MergePresetsMenu":
            keep.append(action)
            presetsMenu = action.menu()
            break
    if presetsMenu is None:
        presetsMenu = submenu.addMenu(presetsMenuLabel)
        presetsMenu.menuAction().setObjectName("MergePresetsMenu")
        for label, operation in presets:
            action = presetsMenu.addAction(label)
            # The object names of Mask and Stencil are the IDs of their shortcuts.
            action.setObjectName("MergePreset" + label)
            action.setProperty(presetProperty, operation)
            action.triggered.connect(lambda checked=False, op=operation: createMerge(op))
            keep.append(action)
        for label, operation in allLayersItems:
            action = submenu.addAction(label)
            action.setObjectName("Merge" + label.replace(" ", ""))
            action.triggered.connect(lambda checked=False, op=operation: createMerge(op, True))
            keep.append(action)
    keep.append(presetsMenu)
    return keep


_natronMergePresetActions = globals().get("_natronMergePresetActions", []) + _natronAddMergePresets()
del _natronAddMergePresets


def _natronAddMaterialBuilderPresets():
    # Menu label, object name, then the surface shader's plug-in ID and the Output port it feeds.
    presets = [
        ("USD Cycles Principled BSDF Builder", "USDCyclesPrincipledBSDFBuilder", "cycles_principled_bsdf", "cycles_surface"),
        ("USD MoonRay Dwa Base Builder", "USDMoonRayDwaBaseBuilder", "DwaBaseMaterial", "moonray_surface"),
        ("USD MaterialX OpenPBR Builder", "USDMaterialXOpenPBRBuilder", "mtlx_open_pbr_surface", "mtlx_surface"),
        ("USD MaterialX Standard Surface Builder", "USDMaterialXStandardSurfaceBuilder", "mtlx_standard_surface", "mtlx_surface"),
    ]
    presetProperty = "natronMaterialBuilderPreset"
    gap = 80

    def createBuilder(shaderId, terminal):
        active = NatronGui.natron.getActiveInstance()
        if active is None:
            return None
        app = NatronGui.natron.getGuiInstance(active.getAppID())
        if app is None:
            return None
        builder = app.createNodeInGraph("USDMaterialBuilder")
        if builder is None:
            return None
        outputs = [n for n in builder.getChildren() if n.getPluginID() == "ShaderOutput"]
        if not outputs:
            return builder
        output = outputs[0]
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False),
                 "CreateNodeArgsPropAutoConnect": NatronEngine.BoolNodeCreationProperty(False)}
        shader = app.createNode(shaderId, -1, builder, props)
        if shader is None:
            return builder
        x, y = output.getPosition()
        outputWidth, outputHeight = output.getSize()
        shaderWidth, shaderHeight = shader.getSize()
        shader.setPosition(x - shaderWidth - gap, y + (outputHeight - shaderHeight) / 2.0)
        ports = output.getPorts()
        if terminal in ports:
            output.connectInput(ports.index(terminal), shader)
        return builder

    def findSubmenu(menu, grouping):
        for action in menu.actions():
            if action.property("natronGrouping") == grouping and action.menu() is not None:
                return action, action.menu()
        return None, menu.addMenu(grouping)

    keep = []
    menu = NatronGui.natron.nodesMenu()
    if menu is None:
        return keep
    keep.append(menu)
    for grouping in ("USD", "Materials"):
        action, menu = findSubmenu(menu, grouping)
        if action is not None:
            keep.append(action)
        keep.append(menu)
    # Another search path may hold a copy of this script: add each item once.
    existing = set(a.objectName() for a in menu.actions())
    for label, objectName, shaderId, terminal in presets:
        if objectName in existing:
            continue
        action = menu.addAction(label)
        action.setObjectName(objectName)
        action.setProperty(presetProperty, shaderId)
        action.triggered.connect(lambda checked=False, s=shaderId, t=terminal: createBuilder(s, t))
        keep.append(action)
    return keep


_natronMaterialBuilderPresetActions = globals().get("_natronMaterialBuilderPresetActions", []) + _natronAddMaterialBuilderPresets()
del _natronAddMaterialBuilderPresets
