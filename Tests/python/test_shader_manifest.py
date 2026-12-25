#!/usr/bin/env python3
"""Checks the committed shader and light-filter manifests (Engine/Nodes/Scene/Shaders/manifest) and
their layout tables with tools/shaders/check_manifest.py. Needs only the host's python3, no renderer.
"""

import copy
import json
import os
import shutil
import sys
import tempfile
import unittest

_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
_TOOLS = os.path.join(_REPO_ROOT, "tools", "shaders")
_MANIFESTS = os.path.join(_REPO_ROOT, "Engine", "Nodes", "Scene", "Shaders", "manifest")
sys.path.insert(0, _TOOLS)

import check_manifest  # noqa: E402
from generate_moonray_manifest import format_json  # noqa: E402

_FILES = ("cycles.json", "moonray.json", "preview.json", "cycles_layout.json", "moonray_layout.json",
          "preview_layout.json", "preview_map.json", "moonray_lightfilters.json")


def _load(name):
    with open(os.path.join(_MANIFESTS, name), encoding="utf-8") as f:
        return json.load(f)


def _node(manifest, node_id):
    return next(n for n in manifest["nodes"] if n["id"] == node_id)


class ShaderManifestTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cycles = _load("cycles.json")
        cls.moonray = _load("moonray.json")
        cls.light_filters = _load("moonray_lightfilters.json")

    def test_manifests_are_valid(self):
        for renderer, manifest in (("cycles", self.cycles), ("moonray", self.moonray)):
            self.assertEqual(check_manifest.validate_manifest(manifest, renderer), [])

    def test_files_are_in_canonical_layout(self):
        for name in _FILES:
            with open(os.path.join(_MANIFESTS, name), encoding="utf-8") as f:
                text = f.read()
            self.assertEqual(text, format_json(json.loads(text)) + "\n", name)

    def test_dwa_base_material(self):
        node = _node(self.moonray, "DwaBaseMaterial")
        self.assertEqual(node["kind"], "material")
        self.assertEqual(node["targets"], ["moonray"])
        self.assertGreaterEqual(len(node["attributes"]), 100)
        self.assertIn("Specular", node["groups"])
        grouped = [a for a in node["attributes"] if "group" in a]
        self.assertGreaterEqual(len(grouped), 100)
        self.assertEqual(set(a["group"] for a in grouped), set(node["groups"]))
        albedo = next(a for a in node["attributes"] if a["name"] == "albedo")
        self.assertEqual((albedo["type"], albedo["default"], albedo["linkable"]), ("Rgb", [1.0, 1.0, 1.0], True))
        normal = next(a for a in node["attributes"] if a["name"] == "input_normal")
        self.assertTrue(normal["port_only"])
        self.assertEqual(normal["interface"], "NormalMap")

    def test_moonray_has_no_display_filters_or_scene_classes(self):
        ids = [n["id"] for n in self.moonray["nodes"]]
        self.assertFalse([i for i in ids if i.endswith("DisplayFilter")])
        for absent in ("RectLight", "PerspectiveCamera", "RdlMeshGeometry", "DecayLightFilter"):
            self.assertNotIn(absent, ids)
        self.assertFalse([i for i in ids if i.startswith("Test")])
        for present in ("ImageMap", "ImageNormalMap", "NormalDisplacement", "VdbVolume", "UsdPreviewSurface"):
            self.assertIn(present, ids)

    def test_light_filters_are_valid(self):
        self.assertEqual(check_manifest.validate_light_filters(self.light_filters), [])
        ids = [n["id"] for n in self.light_filters["nodes"]]
        self.assertFalse([i for i in ids if i.startswith("Test")])
        self.assertFalse(set(ids) & {n["id"] for n in self.moonray["nodes"]})
        for node in self.light_filters["nodes"]:
            self.assertEqual((node["kind"], node["targets"]), ("light_filter", ["moonray"]))
            self.assertEqual([(o["name"], o["interface"]) for o in node["outputs"]], [("out", "LightFilter")])

    def test_light_filter_classes_and_attributes(self):
        expected = {
            "DecayLightFilter": ["on", "falloff_near", "falloff_far", "near_start", "near_end", "far_start",
                                 "far_end"],
            "BarnDoorLightFilter": ["on", "node_xform", "projector_type", "projector_focal_distance",
                                    "projector_width", "projector_height", "pre_barn_mode", "pre_barn_distance",
                                    "edge_scale_top", "edge_scale_bottom", "edge_scale_left", "edge_scale_right",
                                    "density", "invert", "radius", "edge", "mode", "size_top", "size_bottom",
                                    "size_left", "size_right", "use_light_xform", "rotation", "color"],
            "RodLightFilter": ["on", "node_xform", "width", "depth", "height", "radius", "edge", "color",
                               "intensity", "density", "invert", "ramp_in_distances", "ramp_out_distances",
                               "ramp_interpolation_types"],
            "CookieLightFilter": ["on", "projector", "node_xform", "projector_type", "projector_focal",
                                  "projector_film_width_aperture", "projector_pixel_aspect_ratio", "texture_map",
                                  "blur_near_distance", "blur_midpoint", "blur_far_distance", "blur_near_value",
                                  "blur_mid_value", "blur_far_value", "blur_type", "outside_projection",
                                  "density", "invert"],
            "CookieLightFilter_v2": ["on", "projector", "node_xform", "projector_type", "projector_focal",
                                     "projector_film_width_aperture", "projector_pixel_aspect_ratio",
                                     "blur_near_distance", "blur_midpoint", "blur_far_distance",
                                     "blur_near_value", "blur_mid_value", "blur_far_value", "blur_type",
                                     "outside_projection", "density", "invert", "texture", "gamma"],
            "IntensityLightFilter": ["on", "intensity", "exposure", "color", "invert", "light_path_selection"],
            "ColorRampLightFilter": ["on", "node_xform", "use_xform", "begin_distance", "end_distance", "colors",
                                     "distances", "interpolation_types", "intensity", "density", "mode",
                                     "wrap_mode"],
            "CombineLightFilter": ["on", "light_filters", "mode"],
        }
        for node_id, names in expected.items():
            node = _node(self.light_filters, node_id)
            self.assertEqual([a["name"] for a in node["attributes"]], names, node_id)

        decay = {a["name"]: a for a in _node(self.light_filters, "DecayLightFilter")["attributes"]}
        self.assertEqual((decay["far_end"]["type"], decay["far_end"]["default"]), ("Float", 0.0))
        self.assertEqual(decay["far_end"]["group"], "Properties")
        combine = {a["name"]: a for a in _node(self.light_filters, "CombineLightFilter")["attributes"]}
        self.assertEqual([c["name"] for c in combine["mode"]["enum"]], ["multiply", "min", "max", "add", "subtract"])
        cookie_v2 = {a["name"]: a for a in _node(self.light_filters, "CookieLightFilter_v2")["attributes"]}
        self.assertTrue(cookie_v2["texture"]["asset"])
        self.assertNotIn("binding", cookie_v2["texture"])

    def test_light_filter_bindings(self):
        bindings = {(n["id"], a["name"]): (a["binding"], a.get("interface"), a["array"])
                    for n in self.light_filters["nodes"] for a in n["attributes"] if "binding" in a}
        self.assertEqual(bindings, {
            ("CombineLightFilter", "light_filters"): ("relationship", None, True),
            ("CookieLightFilter", "projector"): ("relationship", "Camera", False),
            ("CookieLightFilter", "texture_map"): ("shader", "Map", False),
            ("CookieLightFilter_v2", "projector"): ("relationship", "Camera", False),
        })

    def test_light_filter_without_binding_fails(self):
        def unmark(document):
            cookie = _node(document, "CookieLightFilter")
            del next(a for a in cookie["attributes"] if a["name"] == "texture_map")["binding"]

        errors, _, _ = self._check_copy(unmark, "moonray_lightfilters.json")
        self.assertTrue(any("CookieLightFilter.texture_map" in e and "binding" in e for e in errors), errors)

    def test_principled_bsdf(self):
        node = _node(self.cycles, "cycles_principled_bsdf")
        self.assertEqual(node["name"], "principled_bsdf")
        self.assertEqual(len(node["attributes"]), 33)
        self.assertEqual([o["name"] for o in node["outputs"]], ["BSDF"])
        base = next(a for a in node["attributes"] if a["name"] == "base_color")
        self.assertEqual((base["type"], base["default"], base["linkable"]), ("color", [0.8, 0.8, 0.8], True))
        distribution = next(a for a in node["attributes"] if a["name"] == "distribution")
        self.assertFalse(distribution["linkable"])
        self.assertIn(distribution["default"], [c["name"] for c in distribution["enum"]])

    def test_image_texture_outputs(self):
        node = _node(self.cycles, "cycles_image_texture")
        self.assertEqual([(o["ui_name"], o["type"]) for o in node["outputs"]], [("Color", "color"), ("Alpha", "float")])

    def test_cycles_has_no_osl_or_internal_nodes(self):
        names = [n["name"] for n in self.cycles["nodes"]]
        self.assertFalse([n for n in names if n.startswith("osl") or n.startswith("convert_")])
        for absent in ("output", "proxy", "set_normal", "mix_closure_weight"):
            self.assertNotIn(absent, names)
        self.assertTrue(all(n["id"] == "cycles_" + n["name"] for n in self.cycles["nodes"]))

    def test_check_manifest_passes(self):
        errors, other, _ = check_manifest.check(_MANIFESTS)
        self.assertEqual(errors, [])
        self.assertEqual(other, [])

    def test_principled_groups_cover_every_attribute(self):
        layout = _load("cycles_layout.json")["nodes"]["cycles_principled_bsdf"]
        grouped = [a for g in layout["groups"] for a in g["attributes"]]
        node = _node(self.cycles, "cycles_principled_bsdf")
        self.assertEqual(sorted(grouped), sorted(a["name"] for a in node["attributes"]))

    def _check_copy(self, edit, name="cycles.json"):
        tmp = tempfile.mkdtemp(prefix="shader-manifest.")
        try:
            for copied in _FILES:
                shutil.copy(os.path.join(_MANIFESTS, copied), tmp)
            path = os.path.join(tmp, name)
            document = _load(name)
            edit(document)
            with open(path, "w", encoding="utf-8") as f:
                f.write(format_json(document) + "\n")
            return check_manifest.check(tmp)
        finally:
            shutil.rmtree(tmp)

    def test_removed_attribute_makes_the_layout_stale(self):
        def drop_base_color(manifest):
            node = _node(manifest, "cycles_principled_bsdf")
            node["attributes"] = [a for a in node["attributes"] if a["name"] != "base_color"]

        errors, _, _ = self._check_copy(drop_base_color)
        self.assertTrue(any("base_color" in e and "cycles_principled_bsdf" in e for e in errors), errors)

    def test_new_attribute_falls_into_other(self):
        def add_socket(manifest):
            node = _node(manifest, "cycles_diffuse_bsdf")
            extra = copy.deepcopy(node["attributes"][0])
            extra["name"] = "new_socket"
            node["attributes"].append(extra)

        errors, other, _ = self._check_copy(add_socket)
        self.assertEqual(errors, [])
        self.assertEqual(other, [("cycles", "cycles_diffuse_bsdf", "new_socket")])

    def test_preview_map_maps_the_main_surface_shaders(self):
        surfaces = _load("preview_map.json")["renderers"]
        self.assertIn("cycles_principled_bsdf", surfaces["cycles"]["surfaces"])
        self.assertIn("DwaBaseMaterial", surfaces["moonray"]["surfaces"])

    def test_removed_attribute_makes_the_preview_map_stale(self):
        def drop_albedo(manifest):
            node = _node(manifest, "DwaBaseMaterial")
            node["attributes"] = [a for a in node["attributes"] if a["name"] != "albedo"]

        errors, _, _ = self._check_copy(drop_albedo, "moonray.json")
        self.assertTrue(any("preview_map" in e and "DwaBaseMaterial" in e and "albedo" in e for e in errors), errors)

    def test_stale_preview_map_names_fail(self):
        def stale(preview):
            cycles = preview["renderers"]["cycles"]
            cycles["surfaces"]["cycles_principled_bsdf"]["roughness"] = {"from": "roughnes"}
            cycles["surfaces"]["cycles_principled_bsdf"]["diffuseColour"] = {"from": "base_color"}
            cycles["surfaces"]["cycles_no_such_bsdf"] = {}
            cycles["layered"]["cycles_mix_closure"] = "closure3"
            cycles["textures"]["cycles_image_texture"]["outputs"]["colour"] = "rgb"

        errors, _, _ = self._check_copy(stale, "preview_map.json")
        for expected in ("roughnes", "diffuseColour", "cycles_no_such_bsdf", "closure3", "colour"):
            self.assertTrue(any(expected in e for e in errors), (expected, errors))

    def test_preview_map_refuses_a_colour_on_a_number(self):
        def colour_on_metallic(preview):
            preview["renderers"]["moonray"]["surfaces"]["DwaBaseMaterial"]["metallic"] = {"from": "albedo"}

        errors, _, _ = self._check_copy(colour_on_metallic, "preview_map.json")
        self.assertTrue(any("DwaBaseMaterial.metallic" in e and "albedo" in e for e in errors), errors)

    def test_preview_nodes_take_plugin_ids_of_their_own(self):
        preview = _load("preview.json")
        moonray_ids = {n["id"] for n in _load("moonray.json")["nodes"]}
        for node in preview["nodes"]:
            self.assertIn(node["id"], moonray_ids)
            self.assertNotEqual(node["id"], node["plugin_id"])

        def clash(document):
            del document["nodes"][0]["plugin_id"]

        errors, _, _ = self._check_copy(clash, "preview.json")
        self.assertTrue(any("plug-in ID" in e for e in errors), errors)


if __name__ == "__main__":
    unittest.main(verbosity=1)
