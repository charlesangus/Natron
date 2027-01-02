"""Every native node's entry in the nodes menu draws an icon.

The native plug-in IDs are read from the NodeSpecs under Engine/Nodes (Python has no view of the
native registry): the braced NodeSpec literals that are not internal-use-only and the spec.id
assignments and makeSpec() helper calls of the specs built in code, each PLUGINID_* macro resolved
through the #defines under Engine. Every PLUGINID_* defined under Engine/Nodes must be found that way or be listed in
NOT_NODESPEC, so a spec written in a form the scan misses fails the test. No nodes-menu action of such
an ID that is registered in this build may have a null icon; IDs the menu does not list (deprecated or
hidden nodes) are reported. A native node whose menu entry has no icon fails, and so does one with no
menu entry whose spec names no icon or an icon file that is not under Gui/Resources, since Python
exposes no plug-in icon for a node the menu does not list (LoopEnd, whose menu entry is the merged
loop pair, is covered this way). The
Geometry menu's Modify submenu is opened and saved to $NATRON_GUI_TEST_OUT/node-icons-geometry.png;
too tall for one column on the 1920x1080 screen, it must lie inside the screen's available area with
every entry in view and its entries flowed into more than one column, rather than scrolling.
Curve nodes are offered only inside a Curve Network, so a network's graph is opened and every
registered curve_* plug-in but its Output must be in that graph's toolbar with an icon.
Every native node's spec icon must be an SVG; a node whose spec grouping starts outside NON_IMAGE_GROUPS is an
image node; any native node on a PNG must be listed in PNG_ICON_ALLOWED, and the two kinds fail separately.

Usage: Tests/gui/run-gui-test.sh Tests/gui/node_icons_present.py [natron-binary]
"""
import os
import re
import sys
import traceback
from pathlib import Path

ROOT = Path(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()))
sys.path.insert(0, str(ROOT / "Tests" / "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 120

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"

# These register through a shader or kernel layout or a getPluginID() override, not a NodeSpec.
NOT_NODESPEC = frozenset({
    "PLUGINID_NATRON_SHADEROUTPUT", "PLUGINID_NATRON_SHADERPARAMETER", "PLUGINID_NATRON_USDMATERIALBUILDER",
    "PLUGINID_NATRON_CURVENETWORK", "PLUGINID_CURVE_OUTPUT", "PLUGINID_CURVE_CONSTANT",
    "PLUGINID_CURVE_WAVE", "PLUGINID_CURVE_NOISE", "PLUGINID_CURVE_FETCH", "PLUGINID_CURVE_LIMIT",
    "PLUGINID_CURVE_SLOPE", "PLUGINID_CURVE_AREA", "PLUGINID_CURVE_FILTER", "PLUGINID_CURVE_LAG",
    "PLUGINID_CURVE_SPRING", "PLUGINID_CURVE_SHIFT", "PLUGINID_CURVE_TRIM", "PLUGINID_CURVE_CYCLE",
    "PLUGINID_CURVE_STRETCH", "PLUGINID_CURVE_RESAMPLE", "PLUGINID_CURVE_RENAME", "PLUGINID_CURVE_DELETE",
    "PLUGINID_CURVE_SWITCH", "PLUGINID_CURVE_MERGE", "PLUGINID_CURVE_MATH", "PLUGINID_CURVE_BLEND",
    "PLUGINID_CURVE_LAYERMIX", "PLUGINID_CURVE_KEYED",
    "PLUGINID_CURVE_KERNEL", "PLUGINID_CURVE_EXPRESSION", "PLUGINID_CURVE_KERNELGRAPH",
    "PLUGINID_CURVE_VIEWER", "PLUGINID_CURVE_EXPORT", "PLUGINID_CURVE_IMAGE_SAMPLE", "PLUGINID_CURVE_SHAPE",
    "PLUGINID_CURVE_TRACK", "PLUGINID_CURVE_CAMERA", "PLUGINID_CURVE_GEOMETRY", "PLUGINID_CURVE_PROJECT",
    "PLUGINID_NATRON_SHADERGROUP", "PLUGINID_NATRON_SHADERGROUPINPUT", "PLUGINID_NATRON_SHADERGROUPOUTPUT",
    "PLUGINID_NATRON_SHADERPLACEHOLDER", "PLUGINID_NATRON_SHADERSCENEINPUT", "PLUGINID_NATRON_USDEDITMATERIAL",
    "PLUGINID_NATRON_GEOKERNELGRAPH", "PLUGINID_NATRON_PARTICLEKERNELGRAPH",
    "PLUGINID_KERNEL_CODE", "PLUGINID_KERNEL_CONTEXT", "PLUGINID_KERNEL_FORLOOPBEGIN",
    "PLUGINID_KERNEL_FORLOOPEND", "PLUGINID_KERNEL_GRAPHINPUT", "PLUGINID_KERNEL_GROUP", "PLUGINID_KERNEL_GROUPINPUT",
    "PLUGINID_KERNEL_GROUPOUTPUT", "PLUGINID_KERNEL_OUTPUT", "PLUGINID_KERNEL_PARAMETER", "PLUGINID_KERNEL_RAMP",
    "PLUGINID_KERNEL_READATTRIBUTE", "PLUGINID_KERNEL_READFROMINPUT", "PLUGINID_KERNEL_WHILELOOPBEGIN",
    "PLUGINID_KERNEL_WHILELOOPEND", "PLUGINID_KERNEL_WRITEATTRIBUTE",
})

# Top-level menu groups of the nodes that are not image nodes: a node is an image node unless its spec's
# grouping starts in one of these, so a group added later is held to the SVG rule until listed here.
NON_IMAGE_GROUPS = frozenset({"3D", "Geometry", "USD", "VDB", "Pyro", "Particles", "Curves", "Shader", "Kernel",
                              "Loop", "Reverse Flow Variable"})
# Native nodes still drawing a PNG icon: the USD, geometry and built-in ones that wait for their redraw.
# An entry whose node has gone SVG fails the test, so the list only shrinks.
PNG_ICON_ALLOWED = frozenset({
    "GeoCurvePoints", "ViewerProcessInput",
    "USDApplyLook", "USDAssignMaterial", "USDBakeLook", "USDBakeTextures", "USDCamera", "USDCard",
    "USDComponentGeometry", "USDComponentGeometryVariants", "USDComponentMaterial", "USDComponentOutput",
    "USDConfigureLayer", "USDCube", "USDCylinder", "USDEditPrim", "USDEditTransform", "USDEmissiveMaterial",
    "USDLayerBegin", "USDLayerBreak", "USDLayerEnd", "USDLensDistortion", "USDLight", "USDMerge", "USDOpenPBR",
    "USDPreviewSurface", "USDPrune", "USDReference", "USDRender", "USDScopePrim", "USDSetAttribute",
    "USDShaderTweak", "USDSphere", "USDVariant", "USDVolume", "USDVolumeMaterial", "USDWrite", "USDXformPrim",
})
CURVE_PREFIX = "curve_"
# The Output and the Curve Viewer every curve network makes for itself are not offered in its menus.
CURVE_UNLISTED = frozenset({"curve_Output", "curve_Viewer"})
SHOT_SUBMENU = "Modify"

SPEC_BLOCK = re.compile(r"NodeSpec\s+\w+\s*=\s*\{(.*?)\n\s*\};", re.S)
SPEC_ID = re.compile(r"\.id\s*=\s*([A-Z_0-9]+|\"[^\"]+\")")
SPEC_ASSIGN = re.compile(r"\bspec\.id\s*=\s*(PLUGINID_\w+|\"[^\"]+\")")
SPEC_HELPER = re.compile(r"\bmakeSpec\(\s*(PLUGINID_\w+|\"[^\"]+\")")
SPEC_INTERNAL = re.compile(r"\.internal\s*=\s*true")
SPEC_ICON = re.compile(r"\bicon\s*=\s*([^;,]+?)\s*[;,\n]")
SPEC_GROUPING = re.compile(r"\bgrouping\s*=\s*([^;,\n]+)")
GROUP_DEFINE = re.compile(r"#define\s+((?:PLUGIN_GROUP_|kKernelNodeGroup)\w*)[ \t]+([^\n]+)")
GROUP_PART = re.compile(r'"([^"]*)"|\b((?:PLUGIN_GROUP_|kKernelNodeGroup)\w*)\b')
ICON_ROOTS = {"NATRON_IMAGES_PATH": Path("Gui") / "Resources" / "Images",
              "NATRON_ICONS_PATH": Path("Gui") / "Resources" / "Icons"}
ICON_EXPR = re.compile(r'^(NATRON_IMAGES_PATH|NATRON_ICONS_PATH)\s*((?:"[^"]*"|PLUGINID_\w+|\s)+)$')
ICON_PART = re.compile(r'"([^"]*)"|(PLUGINID_\w+)')
PLUGINID_DEFINE = re.compile(r'#define\s+(PLUGINID_\w+)\s+"([^"]+)"')


def call_args(text, pos):
    """(top-level arguments, index past the closing parenthesis) of the call whose first argument starts
    at pos, skipping commas and parentheses inside string literals."""
    args, depth, quote, start, i = [], 0, False, pos, pos
    while i < len(text):
        c = text[i]
        if quote:
            if c == "\\":
                i += 1
            elif c == '"':
                quote = False
        elif c == '"':
            quote = True
        elif c == "(":
            depth += 1
        elif c == ")":
            if depth == 0:
                args.append(text[start:i].strip())
                return args, i + 1
            depth -= 1
        elif c == "," and depth == 0:
            args.append(text[start:i].strip())
            start = i + 1
        i += 1
    return args, len(text)


def resolve_grouping(expr, group_defs, depth=0):
    """The menu path a spec's grouping expression names, or None if a macro in it is unknown."""
    path = ""
    for lit, macro in GROUP_PART.findall(expr):
        if macro:
            if depth > 8 or macro not in group_defs:
                return None
            lit = resolve_grouping(group_defs[macro], group_defs, depth + 1)
            if lit is None:
                return None
        path += lit
    return path


def icon_relpath(token, defines):
    """Path under the icon root that a spec's icon expression names, or None if it is not a plain path."""
    m = ICON_EXPR.match(token) if token else None
    if m is None:
        return None
    return "".join(lit or defines.get(macro, "?") for lit, macro in ICON_PART.findall(m.group(2)))


def native_plugin_ids():
    """(resolved IDs, unresolved (file, token) pairs, PLUGINID_* defined under Engine/Nodes that no spec
    names, icon expressions, PLUGINID_ defines, resolved menu groupings) of the native node specs that are not internal-use-only."""
    defines, node_defines = {}, set()
    for f in (ROOT / "Engine").rglob("*.h"):
        for m in PLUGINID_DEFINE.finditer(f.read_text(errors="ignore")):
            defines[m.group(1)] = m.group(2)
            if (ROOT / "Engine" / "Nodes") in f.parents:
                node_defines.add(m.group(1))
    ids, unresolved, named = set(), [], set()
    icons, groupings = {}, {}
    group_defs = {m.group(1): m.group(2) for f in [ROOT / "Global" / "Macros.h", *(ROOT / "Engine").rglob("*.h")]
                  for m in GROUP_DEFINE.finditer(f.read_text(errors="ignore"))}

    def add(fname, token, icon_text):
        pid = token.strip('"') if token.startswith('"') else defines.get(token)
        if pid is None:
            unresolved.append((fname, token))
        else:
            ids.add(pid)
            im = SPEC_ICON.search(icon_text + "\n")
            icons.setdefault(pid, im.group(1) if im else None)
            gm = SPEC_GROUPING.search(icon_text)
            groupings.setdefault(pid, resolve_grouping(gm.group(1), group_defs) if gm else None)

    for f in sorted((ROOT / "Engine" / "Nodes").rglob("*")):
        if f.suffix not in (".h", ".cpp"):
            continue
        text = f.read_text(errors="ignore")
        for m in SPEC_BLOCK.finditer(text):
            body = m.group(1)
            idm = SPEC_ID.search(body)
            if idm is None:
                continue
            named.add(idm.group(1))
            if not SPEC_INTERNAL.search(body):
                add(f.name, idm.group(1), body)
        helpers = list(SPEC_HELPER.finditer(text))
        for i, m in enumerate(helpers):
            named.add(m.group(1))
            args, close = call_args(text, m.start(1))
            if len(args) > 3:
                add(f.name, m.group(1), "icon = %s;" % args[3])
            else:
                end = helpers[i + 1].start() if i + 1 < len(helpers) else len(text)
                add(f.name, m.group(1), text[close:end])
        assigns = list(SPEC_ASSIGN.finditer(text))
        for i, m in enumerate(assigns):
            named.add(m.group(1))
            end = assigns[i + 1].start() if i + 1 < len(assigns) else len(text)
            add(f.name, m.group(1), text[m.end():end])
    uncovered = sorted(node_defines - named - NOT_NODESPEC)
    return ids, unresolved, uncovered, icons, defines, groupings


def icon_problem(token, defines):
    """Why a spec's icon expression does not name an existing image, or None."""
    if token is None or token in ('""', "nullptr"):
        return "no icon"
    m = ICON_EXPR.match(token)
    if m is None:
        return "unrecognised icon expression %s" % token
    rel = icon_relpath(token, defines)
    if not (ROOT / ICON_ROOTS[m.group(1)] / rel).is_file():
        return "missing file %s" % rel
    return None


try:
    import NatronGui
    from PySide6.QtCore import QPoint
    from PySide6.QtWidgets import QApplication, QMenu

    import guitest as gt
    import shader_graph_util as sg
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def plugin_actions(menu, found):
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None:
                plugin_actions(sub, found)
            elif a.property(PROP_ID):
                found.setdefault(str(a.property(PROP_ID)), []).append(a)
        return found

    def steps():
        ok = yield ("until", lambda: len([w for w in gt.widgets_of("Gui") if w.isVisible()]) > 0, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("native plug-ins")
        native, unresolved, uncovered, spec_icons, defines, groupings = native_plugin_ids()
        require(len(native) > 100, "the NodeSpec scan finds the native nodes (%d)" % len(native))
        check(not unresolved, "every NodeSpec id resolves to a plug-in ID (unresolved %r)" % unresolved)
        check(not uncovered, "every PLUGINID_* under Engine/Nodes is a scanned NodeSpec id (missed %r)" % uncovered)
        registered = set(NatronGui.natron.getPluginIDs())
        expected = sorted(native & registered)
        report("NOTE %d native nodes registered, %d native IDs not in this build: %r"
               % (len(expected), len(native - registered), sorted(native - registered)))

        gt.section("menu icons")
        menu = NatronGui.natron.nodesMenu()
        require(menu is not None, "natron.nodesMenu() returns a menu")
        actions = plugin_actions(menu, {})
        absent = [pid for pid in expected if pid not in actions]
        report("NOTE registered native nodes with no nodes-menu entry: %r" % absent)
        require(len(absent) < len(expected), "the nodes menu lists native nodes")
        iconless = sorted(pid for pid in expected if pid in actions and any(a.icon().isNull() for a in actions[pid]))
        check(not iconless, "every native node's menu entry has an icon (iconless %r)" % iconless)

        gt.section("spec icons")
        bad = {pid: icon_problem(spec_icons.get(pid), defines) for pid in expected}
        bad = {pid: why for pid, why in bad.items() if why}
        check(not bad, "every registered native node's spec names an existing icon (%r)" % bad)
        check(icon_problem(spec_icons.get("LoopEnd"), defines) is None and "LoopEnd" in expected,
              "LoopEnd is registered and has an icon")

        gt.section("svg icons")
        png = {pid: icon_relpath(spec_icons.get(pid), defines) for pid in expected}
        png = {pid: rel for pid, rel in png.items() if rel is not None and not rel.endswith(".svg")}
        # A spec built by a shared helper names no grouping the scan can see; it counts as an image node, so it is
        # held to the stricter rule.
        is_image = lambda pid: (groupings.get(pid) or "").split("/")[0] not in NON_IMAGE_GROUPS
        image_png = sorted(pid for pid in png if is_image(pid) and pid not in PNG_ICON_ALLOWED)
        other_png = sorted(pid for pid in png if not is_image(pid) and pid not in PNG_ICON_ALLOWED)
        check(not image_png, "every native image node's icon is an SVG (PNG: %r)"
              % {pid: png[pid] for pid in image_png})
        check(not other_png, "every other native node's icon is an SVG or is in PNG_ICON_ALLOWED (PNG: %r)"
              % {pid: png[pid] for pid in other_png})
        stale = sorted(pid for pid in PNG_ICON_ALLOWED if pid in registered and pid not in png)
        check(not stale, "PNG_ICON_ALLOWED names only nodes still on a PNG (now SVG: %r)" % stale)
        report("NOTE %d native nodes still on a PNG icon, all in PNG_ICON_ALLOWED; old-beside-new contact sheets "
               "for the redrawn ones: tools/icons/sample_sheet.py" % len(png))

        gt.section("shot")
        geo_menu, modify_action = None, None
        for a in menu.actions():
            if a.property(PROP_OWNED) and a.property(PROP_GROUPING) == "Geometry" and gt.menu_of(a) is not None:
                geo_menu = gt.menu_of(a)
        if geo_menu is not None:
            for a in geo_menu.actions():
                if a.property(PROP_GROUPING) == SHOT_SUBMENU and gt.menu_of(a) is not None:
                    modify_action = a
        require(modify_action is not None, "the Geometry menu has a %s submenu" % SHOT_SUBMENU)
        sub = gt.menu_of(modify_action)
        # popup() returns at once and leaves the menu open for the shot; exec() would block this step.
        geo_menu.popup(QPoint(100, 100))
        yield ("sleep", SETTLE_MS)
        geo_menu.setActiveAction(modify_action)
        ok = yield ("until", lambda: sub.isVisible(), 2.0)
        if not ok:
            sub.popup(geo_menu.mapToGlobal(geo_menu.actionGeometry(modify_action).topRight()))
            yield ("sleep", SETTLE_MS)
        shown = [a for a in sub.actions() if a.property(PROP_ID)]
        check(sub.isVisible() and bool(shown) and not any(a.icon().isNull() for a in shown),
              "the %s submenu is open with an icon on each of its %d nodes" % (SHOT_SUBMENU, len(shown)))
        gt.shot("node-icons-geometry.png")

        gt.section("columns")
        area = sub.screen().availableGeometry()
        frame = sub.geometry()
        report("NOTE %s menu %dx%d at (%d, %d), screen area %dx%d at (%d, %d)"
               % (SHOT_SUBMENU, frame.width(), frame.height(), frame.x(), frame.y(),
                  area.width(), area.height(), area.x(), area.y()))
        check(area.contains(frame), "the %s menu lies inside the screen's available area" % SHOT_SUBMENU)
        entries = [sub.actionGeometry(a) for a in sub.actions() if a.isVisible() and not a.isSeparator()]
        hidden = [r for r in entries if not sub.rect().contains(r)]
        check(bool(entries) and not hidden, "all %d %s entries are in view, none behind a scroll arrow (%d outside)"
              % (len(entries), SHOT_SUBMENU, len(hidden)))
        lefts = sorted({r.x() for r in entries})
        report("NOTE %s menu columns start at x %r" % (SHOT_SUBMENU, lefts))
        top = min((r.y() for r in entries), default=0)
        top_row = sorted({r.x() for r in entries if r.y() == top})
        check(len(top_row) > 1 and top_row[-1] - top_row[0] >= min(r.width() for r in entries),
              "the %s menu flows into more than one column (top-row entries at x %r)" % (SHOT_SUBMENU, top_row))
        sub.close()
        geo_menu.close()
        popup = QApplication.activePopupWidget()
        if isinstance(popup, QMenu):
            popup.close()
        yield ("sleep", SETTLE_MS)

        gt.section("curve network icons")
        curve_ids = sorted(pid for pid in registered if pid.startswith(CURVE_PREFIX) and pid not in CURVE_UNLISTED)
        require(bool(curve_ids), "curve nodes are registered")
        network = sg.create(app, "CurveNetwork", 0, 0)
        yield ("sleep", SETTLE_MS)
        require(sg.open_graph(app, network), "the curve network's graph has a tab")
        ok = yield ("until", lambda: sg.graph_of(network) is not None and sg.graph_of(network).isVisible(), 10.0)
        require(ok, "the curve network's graph is shown")
        ok = yield ("until", sg.toolbox_settled(lambda n: n > 1), 20.0)
        check(ok, "the curve network's toolbar settles (%d buttons)" % len(sg.toolbox_buttons()))
        listed = {}
        for button in sg.toolbox_buttons():
            plugin_actions(gt.menu_of(button), listed)
        absent = [pid for pid in curve_ids if pid not in listed]
        check(not absent, "the curve network's toolbar lists every curve node (absent %r)" % absent)
        iconless = sorted(pid for pid in curve_ids if pid in listed and any(a.icon().isNull() for a in listed[pid]))
        check(not iconless, "every curve node's toolbar entry has an icon (iconless %r)" % iconless)
        sg.show_root_graph(app)
        yield ("sleep", SETTLE_MS)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
