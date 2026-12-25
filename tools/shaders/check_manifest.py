#!/usr/bin/env python3
"""Check the shader manifests and their hand-written layout tables.

Fails when a manifest is malformed, or when cycles_layout.json or moonray_layout.json names a node
or attribute the manifest does not have, puts an attribute in two groups, has a wrong key-port
list or a wrong image input. Reports every Cycles attribute no group names: Natron puts those in an "Other" group.
Also fails when preview_map.json, the table that translates surface shaders to UsdPreviewSurface,
names a node, attribute or output the manifests do not have, or maps a value onto an input of
another type.
moonray_lightfilters.json, MoonRay's light filters, is checked the same way as a manifest; it has no
layout table, and every SceneObject binding in it must say how it is authored.

With --diff COMMITTED REGENERATED it compares two manifests instead and names every node,
attribute and output that differs (tools/shaders/check_manifest_drift.sh uses this).

The format is described in Engine/Nodes/docs/shader-manifest.md.
"""

import argparse
import json
import os
import re
import sys

_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_DIR = os.path.join(_REPO_ROOT, "Engine", "Nodes", "Scene", "Shaders", "manifest")
RENDERERS = ("cycles", "moonray", "preview")
SCHEMA = 1
KEY_PORT_THRESHOLD = 12
OTHER_GROUP = "Other"
KINDS = {
    "cycles": {"shader", "texture", "displacement", "utility"},
    "moonray": {"material", "map", "normal_map", "displacement", "volume"},
    "preview": {"surface", "texture", "primvar_reader"},
}


LIGHT_FILTERS = "moonray_lightfilters.json"
LIGHT_FILTER_KINDS = {"light_filter"}
BINDINGS = {"relationship", "shader"}

PREVIEW_MAP = "preview_map.json"
SURFACE_KINDS = {"cycles": "shader", "moonray": "material"}
# The UsdPreviewSurface inputs the preview map may set, by the kind of value each takes.
PREVIEW_INPUTS = {
    "diffuseColor": "color",
    "emissiveColor": "color",
    "specularColor": "color",
    "useSpecularWorkflow": "int",
    "metallic": "float",
    "roughness": "float",
    "clearcoat": "float",
    "clearcoatRoughness": "float",
    "opacity": "float",
    "opacityThreshold": "float",
    "ior": "float",
    "occlusion": "float",
}
TEXTURE_CHANNELS = ("rgb", "r", "g", "b", "a")
COLOR_TYPES = {"color", "vector", "point", "normal", "Rgb", "Vec3f"}
SCALAR_TYPES = {"float", "Float", "int", "Int", "boolean", "Bool"}


FORBIDDEN_NAMES = re.compile(r"\b(nuke|houdini|sidefx|foundry)\b", re.IGNORECASE)


def forbidden_strings(value, where):
    """Every string under value that names a product the docs must not mention."""
    if isinstance(value, str):
        return [where] if FORBIDDEN_NAMES.search(value) else []
    found = []
    if isinstance(value, dict):
        for key, item in value.items():
            found.extend(forbidden_strings(item, "%s.%s" % (where, key)))
    elif isinstance(value, list):
        for i, item in enumerate(value):
            found.extend(forbidden_strings(item, "%s[%d]" % (where, i)))
    return found


def load_json(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def load(directory, renderer):
    manifest = load_json(os.path.join(directory, renderer + ".json"))
    layout = load_json(os.path.join(directory, renderer + "_layout.json"))
    return manifest, layout


def ports(node):
    return [a for a in node["attributes"] if a["linkable"]]


def validate_manifest(manifest, renderer, kinds=None):
    """Errors in the manifest's own structure."""
    if kinds is None:
        kinds = KINDS[renderer]
    errors = []
    if manifest.get("schema") != SCHEMA:
        errors.append("%s: schema is %r, expected %d" % (renderer, manifest.get("schema"), SCHEMA))
    if manifest.get("renderer") != renderer:
        errors.append("%s: renderer is %r" % (renderer, manifest.get("renderer")))
    if not isinstance(manifest.get("source"), dict) or not manifest["source"].get("commit"):
        errors.append("%s: source has no commit" % renderer)
    nodes = manifest.get("nodes")
    if not isinstance(nodes, list) or not nodes:
        return errors + ["%s: no nodes" % renderer]
    for node in nodes:
        for where in forbidden_strings(node, "%s.%s" % (renderer, node.get("id"))):
            errors.append("%s: names a product docs must not mention (rewrite it in the generator)" % where)
    ids = [n.get("id") for n in nodes]
    if ids != sorted(ids):
        errors.append("%s: nodes are not sorted by id" % renderer)
    if len(set(ids)) != len(ids):
        errors.append("%s: duplicate node ids" % renderer)
    for node in nodes:
        where = "%s %s" % (renderer, node.get("id"))
        for key in ("id", "name", "kind", "targets", "attributes", "outputs"):
            if key not in node:
                errors.append("%s: no %s" % (where, key))
        if "plugin_id" in node and (not isinstance(node["plugin_id"], str) or not node["plugin_id"]):
            errors.append("%s: plugin_id must be a non-empty string" % where)
        if node.get("kind") not in kinds:
            errors.append("%s: kind %r" % (where, node.get("kind")))
        if renderer not in node.get("targets", []):
            errors.append("%s: targets do not include %s" % (where, renderer))
        names = [a.get("name") for a in node.get("attributes", [])]
        if len(set(names)) != len(names):
            errors.append("%s: duplicate attribute names" % where)
        groups = node.get("groups")
        for attr in node.get("attributes", []):
            aw = "%s.%s" % (where, attr.get("name"))
            for key in ("name", "type", "linkable", "port_only", "array"):
                if key not in attr:
                    errors.append("%s: no %s" % (aw, key))
            if attr.get("port_only"):
                if not attr.get("linkable"):
                    errors.append("%s: port-only but not linkable" % aw)
                if "default" in attr:
                    errors.append("%s: port-only with a default" % aw)
            elif "default" not in attr:
                errors.append("%s: no default" % aw)
            for choice in attr.get("enum", []):
                if not isinstance(choice.get("name"), str) or not isinstance(choice.get("value"), int):
                    errors.append("%s: malformed enum entry %r" % (aw, choice))
            if "group" in attr and (groups is None or attr["group"] not in groups):
                errors.append("%s: group %r is not in the node's groups" % (aw, attr["group"]))
        outputs = [o.get("name") for o in node.get("outputs", [])]
        if len(set(outputs)) != len(outputs):
            errors.append("%s: duplicate output names" % where)
    if renderer == "cycles":
        errors += validate_settings(manifest.get("settings"))
    elif "settings" in manifest:
        errors.append("%s: only the Cycles manifest has material settings" % renderer)
    return errors


def validate_light_filters(manifest):
    errors = validate_manifest(manifest, "moonray", LIGHT_FILTER_KINDS)
    for node in manifest.get("nodes") or []:
        for attr in node.get("attributes", []):
            aw = "moonray light filter %s.%s" % (node.get("id"), attr.get("name"))
            if attr.get("port_only") and attr.get("binding") not in BINDINGS:
                errors.append("%s: binding %r, expected one of %s" % (aw, attr.get("binding"), sorted(BINDINGS)))
            elif not attr.get("port_only") and "binding" in attr:
                errors.append("%s: binding on an attribute with a value" % aw)
    return errors


def validate_settings(settings):
    """Errors in the Cycles manifest's material settings, its Shader node's own inputs."""
    if not isinstance(settings, list) or not settings:
        return ["cycles: no material settings"]
    errors = []
    names = [s.get("name") for s in settings]
    if len(set(names)) != len(names):
        errors.append("cycles: duplicate material setting names")
    for setting in settings:
        where = "cycles setting %s" % setting.get("name")
        for key in ("name", "type", "default"):
            if key not in setting:
                errors.append("%s: no %s" % (where, key))
        if setting.get("type") == "enum":
            choices = [c.get("name") for c in setting.get("enum", [])]
            if not choices or setting.get("default") not in choices:
                errors.append("%s: its default is not one of its values" % where)
    return errors


def check_layout(manifest, layout, renderer):
    """Returns (errors, other): stale or wrong table entries, and (node, attribute) pairs that no
    Cycles group names."""
    errors = []
    other = []
    if layout.get("schema") != SCHEMA or layout.get("renderer") != renderer:
        errors.append("%s_layout: schema or renderer mismatch" % renderer)
    nodes = {n["id"]: n for n in manifest["nodes"]}
    entries = layout.get("nodes", {})
    for node_id in sorted(entries):
        if node_id not in nodes:
            errors.append("%s_layout: %s is not in the manifest" % (renderer, node_id))
    for node_id, node in sorted(nodes.items()):
        entry = entries.get(node_id, {})
        attrs = {a["name"]: a for a in node["attributes"]}
        where = "%s_layout %s" % (renderer, node_id)

        if renderer == "cycles":
            placed = set()
            group_names = set()
            for group in entry.get("groups", []):
                name = group.get("name", "")
                if not name or name == OTHER_GROUP or name in group_names:
                    errors.append("%s: bad or repeated group name %r" % (where, name))
                group_names.add(name)
                for attr in group.get("attributes", []):
                    if attr not in attrs:
                        errors.append("%s: group %s names %s, which the manifest does not have"
                                      % (where, name, attr))
                    elif attr in placed:
                        errors.append("%s: %s is in two groups" % (where, attr))
                    placed.add(attr)
            other.extend((node_id, a) for a in attrs if a not in placed)
        elif "groups" in entry:
            errors.append("%s: only Cycles groups come from the layout table" % where)

        aliases = entry.get("search_aliases", [])
        if not isinstance(aliases, list) or not all(isinstance(a, str) and a and a == a.strip().lower() for a in aliases):
            errors.append("%s: search_aliases must be a list of non-empty lowercase strings" % where)
        elif len(set(aliases)) != len(aliases):
            errors.append("%s: repeated search alias" % where)

        images = entry.get("image_inputs", {})
        if not isinstance(images, dict):
            errors.append("%s: image_inputs must be an object" % where)
            images = {}
        for name, settings in sorted(images.items()):
            if name not in attrs:
                errors.append("%s: image input %s, which the manifest does not have" % (where, name))
            elif attrs[name]["linkable"]:
                errors.append("%s: image input %s is already linkable" % (where, name))
            if not isinstance(settings, dict):
                errors.append("%s: the settings of image input %s must be an object" % (where, name))
                continue
            for setting, value in sorted(settings.items()):
                attr = attrs.get(setting)
                if attr is None:
                    errors.append("%s: image input %s sets %s, which the manifest does not have" % (where, name, setting))
                elif attr.get("enum") and value not in [option["name"] for option in attr["enum"]]:
                    errors.append("%s: image input %s sets %s to %r, which is not one of its options" % (where, name, setting, value))

        defaults = entry.get("defaults", {})
        if not isinstance(defaults, dict):
            errors.append("%s: defaults must be an object" % where)
            defaults = {}
        elif defaults and renderer != "cycles":
            errors.append("%s: only Cycles defaults come from the layout table" % where)
        for name, value in sorted(defaults.items()):
            attr = attrs.get(name)
            if attr is None:
                errors.append("%s: default for %s, which the manifest does not have" % (where, name))
            elif not attr["type"].startswith("array_") or not isinstance(value, list) or not value:
                errors.append("%s: the default for %s must be a non-empty array of an array attribute"
                              % (where, name))

        port_count = len(ports(node))
        if "key_ports" not in entry:
            if port_count > KEY_PORT_THRESHOLD:
                errors.append("%s: %d ports and no key-port list" % (where, port_count))
            continue
        key_ports = entry["key_ports"]
        if port_count <= KEY_PORT_THRESHOLD:
            errors.append("%s: key-port list for a node with %d ports" % (where, port_count))
        if len(key_ports) > KEY_PORT_THRESHOLD:
            errors.append("%s: %d key ports, at most %d" % (where, len(key_ports), KEY_PORT_THRESHOLD))
        if len(set(key_ports)) != len(key_ports):
            errors.append("%s: repeated key port" % where)
        for name in key_ports:
            attr = attrs.get(name)
            if attr is None:
                errors.append("%s: key port %s, which the manifest does not have" % (where, name))
            elif not attr["linkable"]:
                errors.append("%s: key port %s is not linkable" % (where, name))
            elif attr["port_only"]:
                errors.append("%s: key port %s is port-only, so always a port" % (where, name))
    return errors, other


def _value_kind(attr):
    """"color" or "float" for an attribute with a knob value a preview input can read, else None."""
    if attr.get("port_only") or attr.get("array"):
        return None
    if attr["type"] in COLOR_TYPES:
        return "color"
    if attr["type"] in SCALAR_TYPES:
        return "float"
    return None


def _check_preview_rule(where, rule, attrs):
    errors = []
    if not isinstance(rule, dict) or (("from" in rule) == ("value" in rule)):
        return ["%s: needs exactly one of from and value" % where]
    unknown = sorted(set(rule) - {"from", "scale_by", "value"})
    if unknown:
        errors.append("%s: unknown keys %s" % (where, ", ".join(unknown)))
    kind = PREVIEW_INPUTS[where.rsplit(".", 1)[1]]
    if "value" in rule:
        value = rule["value"]
        size = len(value) if isinstance(value, list) else 1
        if size != (3 if kind == "color" else 1) or not all(
                isinstance(v, (int, float)) for v in (value if isinstance(value, list) else [value])):
            errors.append("%s: value %r does not fit a %s input" % (where, value, kind))
        if "scale_by" in rule:
            errors.append("%s: scale_by needs from" % where)
        return errors
    source = attrs.get(rule["from"])
    if source is None:
        errors.append("%s: from %s, which the manifest does not have" % (where, rule["from"]))
    else:
        source_kind = _value_kind(source)
        if source_kind is None:
            errors.append("%s: from %s, which has no value" % (where, rule["from"]))
        elif source_kind == "color" and kind != "color":
            errors.append("%s: from %s, a colour, onto a %s input" % (where, rule["from"], kind))
    if "scale_by" in rule:
        scale = attrs.get(rule["scale_by"])
        if scale is None:
            errors.append("%s: scale_by %s, which the manifest does not have" % (where, rule["scale_by"]))
        elif _value_kind(scale) != "float":
            errors.append("%s: scale_by %s, which is not a number" % (where, rule["scale_by"]))
    return errors


def check_preview_map(preview, manifests, layouts):
    """Errors in the preview map, checked against the manifests and layouts, keyed by renderer."""
    errors = []
    if preview.get("schema") != SCHEMA:
        errors.append("preview_map: schema is %r, expected %d" % (preview.get("schema"), SCHEMA))
    unmapped = preview.get("unmapped", {})
    color = unmapped.get("diffuseColor") if isinstance(unmapped, dict) else None
    if set(unmapped) != {"diffuseColor"} or not isinstance(color, list) or len(color) != 3:
        errors.append("preview_map: unmapped must hold a diffuseColor of three numbers")
    renderers = preview.get("renderers", {})
    for renderer in sorted(set(renderers) - set(manifests)):
        errors.append("preview_map: unknown renderer %s" % renderer)
    for renderer in sorted(set(renderers) & set(manifests)):
        entry = renderers[renderer]
        nodes = {n["id"]: n for n in manifests[renderer]["nodes"]}
        unknown = sorted(set(entry) - {"surfaces", "layered", "textures"})
        if unknown:
            errors.append("preview_map %s: unknown keys %s" % (renderer, ", ".join(unknown)))
        for node_id, rules in sorted(entry.get("surfaces", {}).items()):
            where = "preview_map %s %s" % (renderer, node_id)
            node = nodes.get(node_id)
            if node is None:
                errors.append("%s: not in the manifest" % where)
                continue
            if node["kind"] != SURFACE_KINDS[renderer]:
                errors.append("%s: kind %s is not a surface shader" % (where, node["kind"]))
            attrs = {a["name"]: a for a in node["attributes"]}
            for name, rule in sorted(rules.items()):
                if name not in PREVIEW_INPUTS:
                    errors.append("%s: %s is not a UsdPreviewSurface input the preview sets" % (where, name))
                    continue
                errors.extend(_check_preview_rule("%s.%s" % (where, name), rule, attrs))
        for node_id, branch in sorted(entry.get("layered", {}).items()):
            where = "preview_map %s layered %s" % (renderer, node_id)
            node = nodes.get(node_id)
            if node is None:
                errors.append("%s: not in the manifest" % where)
                continue
            if node_id in entry.get("surfaces", {}):
                errors.append("%s: also a surface" % where)
            attr = next((a for a in node["attributes"] if a["name"] == branch), None)
            if attr is None or not attr["linkable"]:
                errors.append("%s: branch %s is not a port of the node" % (where, branch))
        images = layouts.get(renderer, {}).get("nodes", {})
        for node_id, rule in sorted(entry.get("textures", {}).items()):
            where = "preview_map %s texture %s" % (renderer, node_id)
            node = nodes.get(node_id)
            if node is None:
                errors.append("%s: not in the manifest" % where)
                continue
            if rule.get("file") not in images.get(node_id, {}).get("image_inputs", {}):
                errors.append("%s: file %s is not an image input of the node" % (where, rule.get("file")))
            outputs = {o["name"] for o in node["outputs"]}
            for output, channel in sorted(rule.get("outputs", {}).items()):
                if output not in outputs:
                    errors.append("%s: output %s, which the manifest does not have" % (where, output))
                if channel not in TEXTURE_CHANNELS:
                    errors.append("%s: output %s reads channel %r, not one of %s" % (where, output, channel, ", ".join(TEXTURE_CHANNELS)))
            if not rule.get("outputs"):
                errors.append("%s: no outputs" % where)
    return errors


def check(directory):
    """Returns (errors, other, summary) for the renderers' files, the light filters and the preview map in directory."""
    errors = []
    other = []
    summary = []
    manifests = {}
    layouts = {}
    for renderer in RENDERERS:
        try:
            manifest, layout = load(directory, renderer)
        except (OSError, ValueError) as e:
            errors.append("%s: %s" % (renderer, e))
            continue
        manifest_errors = validate_manifest(manifest, renderer)
        errors.extend(manifest_errors)
        if manifest_errors:
            continue
        manifests[renderer] = manifest
        layouts[renderer] = layout
        layout_errors, layout_other = check_layout(manifest, layout, renderer)
        errors.extend(layout_errors)
        other.extend((renderer,) + pair for pair in layout_other)
        summary.append("%s %d nodes, %d attributes" % (
            renderer, len(manifest["nodes"]), sum(len(n["attributes"]) for n in manifest["nodes"])))
    try:
        light_filters = load_json(os.path.join(directory, LIGHT_FILTERS))
    except (OSError, ValueError) as e:
        errors.append("light filters: %s" % e)
    else:
        light_filter_errors = validate_light_filters(light_filters)
        errors.extend(light_filter_errors)
        if not light_filter_errors:
            summary.append("moonray light filters %d nodes, %d attributes" % (
                len(light_filters["nodes"]), sum(len(n["attributes"]) for n in light_filters["nodes"])))
    plugins = {}
    for renderer, manifest in sorted(manifests.items()):
        for node in manifest["nodes"]:
            plugin = node.get("plugin_id") or node["id"]
            if plugin in plugins:
                errors.append("%s %s: plug-in ID %s is also %s's" % (renderer, node["id"], plugin, plugins[plugin]))
            plugins[plugin] = renderer
    if len(manifests) == len(RENDERERS):
        try:
            preview = load_json(os.path.join(directory, PREVIEW_MAP))
        except (OSError, ValueError) as e:
            errors.append("preview_map: %s" % e)
        else:
            errors.extend(check_preview_map(preview, manifests, layouts))
    return errors, other, summary


def _describe(value):
    text = json.dumps(value, sort_keys=True)
    return text if len(text) <= 80 else text[:77] + "..."


def _diff_fields(where, old, new):
    out = []
    for key in sorted(set(old) | set(new)):
        if old.get(key) != new.get(key):
            out.append("%s: %s was %s, regenerated %s" % (
                where, key, _describe(old.get(key, "(absent)")), _describe(new.get(key, "(absent)"))))
    return out


def _diff_named(where, kind, old, new):
    old_by = {e["name"]: e for e in old}
    new_by = {e["name"]: e for e in new}
    out = ["%s: %s %s is gone" % (where, kind, n) for n in old_by if n not in new_by]
    out += ["%s: %s %s is new" % (where, kind, n) for n in new_by if n not in old_by]
    for name in old_by:
        if name in new_by:
            out += _diff_fields("%s %s %s" % (where, kind, name), old_by[name], new_by[name])
    if not out and [e["name"] for e in old] != [e["name"] for e in new]:
        out.append("%s: %s order changed" % (where, kind))
    return out


def diff_manifests(old, new):
    """Differences between a committed manifest and a regenerated one, naming nodes and attributes."""
    out = []
    for key in sorted(set(old) | set(new)):
        if key not in ("nodes", "settings") and old.get(key) != new.get(key):
            out.append("%s was %s, regenerated %s" % (key, _describe(old.get(key)), _describe(new.get(key))))
    out += _diff_named("material", "setting", old.get("settings", []), new.get("settings", []))
    old_nodes = {n["id"]: n for n in old.get("nodes", [])}
    new_nodes = {n["id"]: n for n in new.get("nodes", [])}
    out += ["node %s is gone" % i for i in sorted(old_nodes) if i not in new_nodes]
    out += ["node %s is new" % i for i in sorted(new_nodes) if i not in old_nodes]
    for node_id in sorted(old_nodes):
        if node_id not in new_nodes:
            continue
        a, b = old_nodes[node_id], new_nodes[node_id]
        where = "node %s" % node_id
        rest = [k for k in set(a) | set(b) if k not in ("attributes", "outputs")]
        out += _diff_fields(where, {k: a.get(k) for k in rest if k in a}, {k: b.get(k) for k in rest if k in b})
        out += _diff_named(where, "attribute", a.get("attributes", []), b.get("attributes", []))
        out += _diff_named(where, "output", a.get("outputs", []), b.get("outputs", []))
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--manifest-dir", default=DEFAULT_DIR,
                        help="directory holding the manifests and layouts (default: the committed ones)")
    parser.add_argument("--strict", action="store_true",
                        help='also fail when an attribute falls into "Other"')
    parser.add_argument("--diff", nargs=2, metavar=("COMMITTED", "REGENERATED"),
                        help="compare two manifests instead, and fail when they differ")
    args = parser.parse_args(argv)

    if args.diff:
        changes = diff_manifests(load_json(args.diff[0]), load_json(args.diff[1]))
        for change in changes:
            print("check_manifest: %s: %s" % (os.path.basename(args.diff[0]), change), file=sys.stderr)
        if changes:
            print("check_manifest: %s differs from the renderer (%d changes)"
                  % (args.diff[0], len(changes)), file=sys.stderr)
            return 1
        print("check_manifest: %s matches the renderer" % args.diff[0])
        return 0

    errors, other, summary = check(args.manifest_dir)
    for renderer, node_id, attr in other:
        print('check_manifest: %s %s.%s is in no group and falls into "%s"'
              % (renderer, node_id, attr, OTHER_GROUP))
    for error in errors:
        print("check_manifest: error: %s" % error, file=sys.stderr)
    if errors or (args.strict and other):
        print("check_manifest: FAILED (%d errors, %d in Other)" % (len(errors), len(other)), file=sys.stderr)
        return 1
    print("check_manifest: OK (%s; %d in Other)" % ("; ".join(summary), len(other)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
