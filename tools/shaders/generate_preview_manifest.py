#!/usr/bin/env python3
"""Generate Natron's USD preview shader manifest (Engine/Nodes/Scene/Shaders/manifest/preview.json).

The source is USD's shader registry (Sdr), which reads usdShaders' shaderDefs.usda: the
UsdPreviewSurface family every Hydra renderer understands. Only the nodes a hand-built preview
network needs are kept: the surface, the image texture and the texture-coordinate reader.

Attribute and output types are the Sdf value types USD authors them with (color3f, float2, asset,
token, ...); the surface's outputs, which only a material output reads, are "terminal". A token
with options is an enum whose values are the options' positions. MoonRay has nodes of the same IDs,
so each node's plug-in ID is its ID with a "preview_" prefix.

Run it in the dev image, where USD's Python modules are installed. The manifest format is
described in Engine/Nodes/docs/shader-manifest.md.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from generate_moonray_manifest import format_json  # noqa: E402

_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_OUTPUT = os.path.join(_REPO_ROOT, "Engine", "Nodes", "Scene", "Shaders", "manifest", "preview.json")
SCHEMA = 1

# Shader ID -> manifest kind.
NODES = {
    "UsdPreviewSurface": "surface",
    "UsdPrimvarReader_float2": "primvar_reader",
    "UsdUVTexture": "texture",
}

# MoonRay's manifest has rdl2 classes of the same IDs, so the plug-ins take this prefix.
PLUGIN_ID_PREFIX = "preview_"

# Sdr lists outputs by name; these go first, since a connection with no output named reads the first.
FIRST_OUTPUTS = ("surface", "rgb")


def single(value):
    """A float as the shortest text that reads back as the same 32-bit float."""
    return float("%.7g" % value)


def plain(value):
    """An Sdr default as JSON: numbers, lists of numbers, or text."""
    if isinstance(value, bool):
        return value
    if isinstance(value, int):
        return value
    if isinstance(value, float):
        return single(value)
    if isinstance(value, str):
        return value
    if hasattr(value, "path"):
        return value.path
    try:
        return [single(v) for v in value]
    except TypeError:
        return str(value)


def sdf_type(prop):
    """The Sdf value type USD authors prop with."""
    defined = prop.GetMetadata().get("sdrUsdDefinitionType")
    if defined:
        return str(defined)
    return str(prop.GetTypeAsSdfType().GetSdfType())


def attribute_entry(prop):
    entry = {"name": str(prop.GetName()), "type": sdf_type(prop)}
    options = [str(name) for name, _ in prop.GetOptions()]
    default = plain(prop.GetDefaultValue())
    entry["default"] = default
    if options:
        entry["enum"] = [{"name": name, "value": i} for i, name in enumerate(options)]
    entry["linkable"] = bool(prop.IsConnectable()) and prop.GetMetadata().get("connectable") != "0"
    entry["port_only"] = False
    entry["array"] = False
    return entry


def output_entry(prop):
    terminal = str(prop.GetType()) == "terminal"
    entry = {"name": str(prop.GetName()), "type": "terminal" if terminal else sdf_type(prop)}
    entry["array"] = False
    return entry


def build_manifest():
    from pxr import Sdr, Usd

    registry = Sdr.Registry()
    nodes = []
    for shader_id in sorted(NODES):
        node = registry.GetShaderNodeByIdentifier(shader_id)
        if not node:
            raise RuntimeError("USD's shader registry has no " + shader_id)
        nodes.append({
            "id": shader_id,
            "plugin_id": PLUGIN_ID_PREFIX + shader_id,
            "name": shader_id,
            "kind": NODES[shader_id],
            "targets": ["preview"],
            "attributes": [attribute_entry(node.GetShaderInput(n)) for n in sorted(node.GetShaderInputNames())],
            "outputs": [output_entry(node.GetShaderOutput(n)) for n in
                        sorted(node.GetShaderOutputNames(), key=lambda n: (n not in FIRST_OUTPUTS, n))],
        })
    version = ".".join(str(v) for v in Usd.GetVersion())
    source = {
        "description": "USD's shader registry (Sdr), read from usdShaders' shaderDefs.usda",
        "repository": "https://github.com/PixarAnimationStudios/OpenUSD",
        "commit": "v" + version,
        "generator": "tools/shaders/generate_preview_manifest.py",
    }
    return {"schema": SCHEMA, "renderer": "preview", "source": source, "nodes": nodes}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", default=DEFAULT_OUTPUT,
                        help="manifest to write, or - for stdout (default: the committed manifest)")
    args = parser.parse_args(argv)

    manifest = build_manifest()
    text = format_json(manifest) + "\n"
    if args.output == "-":
        sys.stdout.write(text)
    else:
        with open(args.output, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    attrs = sum(len(n["attributes"]) for n in manifest["nodes"])
    print("generate_preview_manifest: %d shaders, %d attributes" % (len(manifest["nodes"]), attrs),
          file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
