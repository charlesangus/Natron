/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#include <algorithm>
#include <map>

#include "Serialization/Yaml/YamlPrivate.h"

NATRON_NAMESPACE_ENTER
namespace Serialization {
namespace YamlDetail {

    namespace {

        std::vector<NodeSerializationPtr>
        sortedByScriptName(const std::list<NodeSerializationPtr>& nodes,
                           const std::string& parentFullName)
        {
            std::vector<NodeSerializationPtr> sorted;
            sorted.reserve(nodes.size());
            for (const NodeSerializationPtr& node : nodes) {
                if (node) {
                    sorted.push_back(node);
                }
            }
            std::stable_sort(sorted.begin(), sorted.end(), [](const NodeSerializationPtr& a, const NodeSerializationPtr& b) {
                return a->scriptName < b->scriptName;
            });
            for (std::size_t i = 1; i < sorted.size(); ++i) {
                if (sorted[i]->scriptName == sorted[i - 1]->scriptName) {
                    throw YamlError("two nodes are named \"" + sorted[i]->scriptName + "\" in " + (parentFullName.empty() ? std::string("the project") : "the group " + parentFullName));
                }
            }

            return sorted;
        }

        void
        emitStringMap(YAML::Emitter& em,
                      const std::map<std::string, std::string>& values)
        {
            em << YAML::BeginMap;
            for (const std::pair<const std::string, std::string>& entry : values) {
                emitKey(em, entry.first);
                em << YAML::Value;
                emitString(em, entry.second);
            }
            em << YAML::EndMap;
        }

        std::map<std::string, std::string>
        readStringMap(const YAML::Node& node,
                      const std::string& context,
                      YamlWarnings* warnings)
        {
            std::map<std::string, std::string> values;
            MapReader reader(node, context, warnings);
            for (const std::pair<std::string, YAML::Node>& entry : reader.entries()) {
                values[entry.first] = readString(entry.second, context + "." + entry.first);
            }

            return values;
        }

        void
        emitStringListMap(YAML::Emitter& em,
                          const std::map<std::string, std::list<std::string>>& values)
        {
            em << YAML::BeginMap;
            for (const std::pair<const std::string, std::list<std::string>>& entry : values) {
                emitKey(em, entry.first);
                em << YAML::Value;
                emitStringList(em, entry.second);
            }
            em << YAML::EndMap;
        }

        std::map<std::string, std::list<std::string>>
        readStringListMap(const YAML::Node& node,
                          const std::string& context,
                          YamlWarnings* warnings)
        {
            std::map<std::string, std::list<std::string>> values;
            MapReader reader(node, context, warnings);
            for (const std::pair<std::string, YAML::Node>& entry : reader.entries()) {
                values[entry.first] = readStringList(entry.second, context + "." + entry.first);
            }

            return values;
        }

        void
        emitSceneView(YAML::Emitter& em,
                      const SceneViewSerialization& view)
        {
            em << YAML::BeginMap;
            if (!view.drawStates.empty()) {
                emitKey(em, "drawStates");
                em << YAML::Value;
                emitStringMap(em, view.drawStates);
            }
            if (!view.impliedPassThrough.empty()) {
                emitKey(em, "impliedPassThrough");
                em << YAML::Value;
                emitStringList(em, view.impliedPassThrough);
            }
            if (!view.loadRules.empty()) {
                emitKey(em, "loadRules");
                em << YAML::Value;
                emitStringMap(em, view.loadRules);
            }
            // Present even when empty: an empty mask populates nothing, and an absent one everything.
            if (view.populationMasked || !view.populationMask.empty()) {
                emitKey(em, "populationMask");
                em << YAML::Value;
                emitStringList(em, view.populationMask);
            }
            if (!view.populationMasked && !view.populationMask.empty()) {
                emitKey(em, "populateAll");
                em << YAML::Value;
                emitBool(em, true);
            }
            if (!view.mutedLayers.empty()) {
                emitKey(em, "mutedLayers");
                em << YAML::Value;
                emitStringList(em, view.mutedLayers);
            }
            if (!view.variantFallbacks.empty()) {
                emitKey(em, "variantFallbacks");
                em << YAML::Value;
                emitStringListMap(em, view.variantFallbacks);
            }
            em << YAML::EndMap;
        }

        SceneViewSerialization
        readSceneView(const YAML::Node& node,
                      const std::string& context,
                      YamlWarnings* warnings)
        {
            SceneViewSerialization view;
            MapReader reader(node, context, warnings);
            if (YAML::Node drawStates = reader.get("drawStates")) {
                view.drawStates = readStringMap(drawStates, context + ".drawStates", warnings);
            }
            if (YAML::Node implied = reader.get("impliedPassThrough")) {
                view.impliedPassThrough = readStringList(implied, context + ".impliedPassThrough");
            }
            if (YAML::Node loadRules = reader.get("loadRules")) {
                view.loadRules = readStringMap(loadRules, context + ".loadRules", warnings);
            }
            if (YAML::Node populationMask = reader.get("populationMask")) {
                view.populationMasked = true;
                view.populationMask = readStringList(populationMask, context + ".populationMask");
            }
            if (YAML::Node populateAll = reader.get("populateAll")) {
                view.populationMasked = view.populationMasked && !readBool(populateAll, context + ".populateAll");
            }
            if (YAML::Node mutedLayers = reader.get("mutedLayers")) {
                view.mutedLayers = readStringList(mutedLayers, context + ".mutedLayers");
            }
            if (YAML::Node variantFallbacks = reader.get("variantFallbacks")) {
                view.variantFallbacks = readStringListMap(variantFallbacks, context + ".variantFallbacks", warnings);
            }
            reader.finish();

            return view;
        }

        const std::pair<const char*, bool ViewerBarsSerialization::*> kViewerBarFlags[] = {
            { "toolBar2D", &ViewerBarsSerialization::toolBar2D },
            { "toolBar3D", &ViewerBarsSerialization::toolBar3D },
            { "displayBar2D", &ViewerBarsSerialization::displayBar2D },
            { "displayBar3D", &ViewerBarsSerialization::displayBar3D },
            { "topBar3D", &ViewerBarsSerialization::topBar3D },
        };

        void
        emitViewerBars(YAML::Emitter& em,
                       const ViewerBarsSerialization& bars)
        {
            em << YAML::BeginMap;
            for (const auto& flag : kViewerBarFlags) {
                emitKey(em, flag.first);
                em << YAML::Value;
                emitBool(em, bars.*(flag.second));
            }
            if (!bars.groupColours.empty()) {
                emitKey(em, "groupColours");
                em << YAML::Value << YAML::BeginSeq;
                for (const ViewerGroupColourSerialization& colour : bars.groupColours) {
                    em << YAML::Flow << YAML::BeginMap;
                    emitKey(em, "group");
                    em << YAML::Value;
                    emitString(em, colour.group);
                    emitFloatTriple(em, "colour", colour.r, colour.g, colour.b);
                    em << YAML::EndMap;
                }
                em << YAML::EndSeq;
            }
            em << YAML::EndMap;
        }

        ViewerBarsSerialization
        readViewerBars(const YAML::Node& node,
                       const std::string& context,
                       YamlWarnings* warnings)
        {
            ViewerBarsSerialization bars;
            MapReader reader(node, context, warnings);
            for (const auto& flag : kViewerBarFlags) {
                if (YAML::Node value = reader.get(flag.first)) {
                    bars.*(flag.second) = readBool(value, context + "." + flag.first);
                }
            }
            if (YAML::Node colours = reader.get("groupColours")) {
                const std::string listContext = context + ".groupColours";
                if (!colours.IsSequence()) {
                    fail(colours, listContext, "expected a list of coloured groups");
                }
                for (std::size_t i = 0; i < colours.size(); ++i) {
                    const std::string entryContext = listContext + "[" + std::to_string(i) + "]";
                    MapReader entry(colours[i], entryContext, warnings);
                    ViewerGroupColourSerialization colour;
                    colour.group = readString(entry.get("group"), entryContext + ".group");
                    const std::vector<float> rgb = readFloatTriple(entry.get("colour"), entryContext + ".colour");
                    colour.r = rgb[0];
                    colour.g = rgb[1];
                    colour.b = rgb[2];
                    entry.finish();
                    bars.groupColours.push_back(colour);
                }
            }
            reader.finish();

            return bars;
        }

        void
        emitNode(YAML::Emitter& em,
                 const NodeSerialization& node,
                 const std::string& fullName,
                 BlobSink& sink,
                 std::set<std::string>* usedPaths,
                 bool withIdentity,
                 bool withOrigin)
        {
            em << YAML::BeginMap;
            if (withIdentity && !node.id.empty()) {
                emitKey(em, "id");
                em << YAML::Value;
                emitString(em, node.id);
            }
            if (withOrigin && node.origin.isSet()) {
                emitKey(em, "origin");
                em << YAML::Value << YAML::Flow << YAML::BeginMap;
                emitKey(em, "template");
                em << YAML::Value;
                emitString(em, node.origin.templateKey);
                emitKey(em, "node");
                em << YAML::Value;
                emitString(em, node.origin.nodeId);
                em << YAML::EndMap;
            }
            emitKey(em, "plugin");
            em << YAML::Value;
            emitString(em, node.pluginID);
            emitKey(em, "version");
            em << YAML::Value << YAML::Flow << YAML::BeginSeq;
            emitInt(em, node.pluginMajorVersion);
            emitInt(em, node.pluginMinorVersion);
            em << YAML::EndSeq;
            if (withIdentity && !node.cacheID.empty()) {
                emitKey(em, "cacheID");
                em << YAML::Value;
                emitString(em, node.cacheID);
            }
            if (!node.pythonModule.empty()) {
                emitKey(em, "python");
                em << YAML::Value << YAML::Flow << YAML::BeginMap;
                emitKey(em, "module");
                em << YAML::Value;
                emitString(em, node.pythonModule);
                emitKey(em, "version");
                em << YAML::Value;
                emitInt(em, node.pythonModuleVersion);
                em << YAML::EndMap;
            }
            if (node.layout.hasPosition) {
                emitDoublePair(em, "pos", node.layout.x, node.layout.y);
            }
            if (node.layout.hasSize) {
                emitDoublePair(em, "size", node.layout.width, node.layout.height);
            }
            if (node.layout.hasColor) {
                emitFloatTriple(em, "color", node.layout.colorR, node.layout.colorG, node.layout.colorB);
            }
            if (node.layout.hasOverlayColor) {
                emitFloatTriple(em, "overlay", node.layout.overlayR, node.layout.overlayG, node.layout.overlayB);
            }
            if (!node.layout.knobHeights.empty()) {
                emitKey(em, "knobHeights");
                em << YAML::Value << YAML::Flow << YAML::BeginMap;
                for (const std::pair<const std::string, int>& entry : node.layout.knobHeights) {
                    emitKey(em, entry.first);
                    em << YAML::Value;
                    emitInt(em, entry.second);
                }
                em << YAML::EndMap;
            }
            if (!node.knobs.empty()) {
                emitKey(em, "knobs");
                em << YAML::Value;
                emitKnobMap(em, node.knobs);
            }
            if (!node.inputs.empty()) {
                emitKey(em, "inputs");
                em << YAML::Value << YAML::Flow << YAML::BeginMap;
                for (std::map<std::string, std::string>::const_iterator it = node.inputs.begin(); it != node.inputs.end(); ++it) {
                    emitKey(em, it->first);
                    em << YAML::Value;
                    emitString(em, it->second);
                }
                em << YAML::EndMap;
            }
            if (!node.pagesOrder.empty()) {
                emitKey(em, "pages");
                em << YAML::Value;
                emitStringList(em, node.pagesOrder);
            }
            if (!node.userPages.empty()) {
                emitKey(em, "userPages");
                em << YAML::Value;
                emitUserPages(em, node.userPages);
            }
            if (!node.sceneView.isEmpty()) {
                emitKey(em, "sceneView");
                em << YAML::Value;
                emitSceneView(em, node.sceneView);
            }
            if (!node.viewerBars.isDefault()) {
                emitKey(em, "viewerBars");
                em << YAML::Value;
                emitViewerBars(em, node.viewerBars);
            }
            BlobEncodeContext blobs { &sink, fullName, usedPaths };
            if (node.hasRotoContext) {
                emitKey(em, "roto");
                em << YAML::Value;
                emitRotoContext(em, node.rotoContext, blobs);
            }
            if (node.hasTrackerContext) {
                emitKey(em, "tracker");
                em << YAML::Value;
                emitTrackerContext(em, node.trackerContext, blobs);
            }
            if (!node.children.empty()) {
                emitKey(em, "children");
                em << YAML::Value;
                emitNodeMap(em, node.children, fullName, sink, usedPaths, withIdentity, withOrigin);
            }
            em << YAML::EndMap;
        }

        NodeSerializationPtr
        readNode(const std::string& scriptName,
                 const YAML::Node& node,
                 const BlobSource& source,
                 const std::string& context,
                 YamlWarnings* warnings)
        {
            NodeSerializationPtr result = std::make_shared<NodeSerialization>();
            NodeSerialization& data = *result;
            MapReader reader(node, context, warnings);
            data.scriptName = scriptName;
            if (YAML::Node id = reader.get("id")) {
                data.id = readString(id, context + ".id");
            }
            if (YAML::Node origin = reader.get("origin")) {
                MapReader originReader(origin, context + ".origin", warnings);
                data.origin.templateKey = readString(originReader.get("template"), context + ".origin.template");
                data.origin.nodeId = readString(originReader.get("node"), context + ".origin.node");
                originReader.finish();
                if (data.origin.templateKey.empty()) {
                    fail(origin, context + ".origin", "an origin needs a template key");
                }
            }
            data.pluginID = readString(reader.get("plugin"), context + ".plugin");
            if (data.pluginID.empty()) {
                fail(node, context, "a node needs a plugin ID");
            }
            YAML::Node version = reader.get("version");
            if (!version || !version.IsSequence() || (version.size() != 2)) {
                fail(version ? version : node, context + ".version", "expected [major, minor]");
            }
            data.pluginMajorVersion = readInt(version[0], context + ".version");
            data.pluginMinorVersion = readInt(version[1], context + ".version");
            if (YAML::Node cacheID = reader.get("cacheID")) {
                data.cacheID = readString(cacheID, context + ".cacheID");
            }
            if (YAML::Node python = reader.get("python")) {
                MapReader pythonReader(python, context + ".python", warnings);
                data.pythonModule = readString(pythonReader.get("module"), context + ".python.module");
                data.pythonModuleVersion = readUInt(pythonReader.get("version"), context + ".python.version");
                pythonReader.finish();
            }
            if (YAML::Node pos = reader.get("pos")) {
                const std::vector<double> values = readDoubleVector(pos, context + ".pos", 2);
                data.layout.hasPosition = true;
                data.layout.x = values[0];
                data.layout.y = values[1];
            }
            if (YAML::Node size = reader.get("size")) {
                const std::vector<double> values = readDoubleVector(size, context + ".size", 2);
                data.layout.hasSize = true;
                data.layout.width = values[0];
                data.layout.height = values[1];
            }
            if (YAML::Node color = reader.get("color")) {
                const std::vector<float> values = readFloatTriple(color, context + ".color");
                data.layout.hasColor = true;
                data.layout.colorR = values[0];
                data.layout.colorG = values[1];
                data.layout.colorB = values[2];
            }
            if (YAML::Node overlay = reader.get("overlay")) {
                const std::vector<float> values = readFloatTriple(overlay, context + ".overlay");
                data.layout.hasOverlayColor = true;
                data.layout.overlayR = values[0];
                data.layout.overlayG = values[1];
                data.layout.overlayB = values[2];
            }
            if (YAML::Node heights = reader.get("knobHeights")) {
                MapReader heightsReader(heights, context + ".knobHeights", warnings);
                for (const std::pair<std::string, YAML::Node>& entry : heightsReader.entries()) {
                    data.layout.knobHeights[entry.first] = readInt(entry.second, context + ".knobHeights." + entry.first);
                }
            }
            if (YAML::Node knobs = reader.get("knobs")) {
                data.knobs = readKnobMap(knobs, context + ".knobs", warnings);
            }
            if (YAML::Node inputs = reader.get("inputs")) {
                MapReader inputsReader(inputs, context + ".inputs", warnings);
                for (const std::pair<std::string, YAML::Node>& entry : inputsReader.entries()) {
                    data.inputs[entry.first] = readString(entry.second, context + ".inputs." + entry.first);
                }
            }
            if (YAML::Node pages = reader.get("pages")) {
                data.pagesOrder = readStringList(pages, context + ".pages");
            }
            if (YAML::Node userPages = reader.get("userPages")) {
                data.userPages = readUserPages(userPages, context + ".userPages", warnings);
            }
            if (YAML::Node sceneView = reader.get("sceneView")) {
                data.sceneView = readSceneView(sceneView, context + ".sceneView", warnings);
            }
            if (YAML::Node viewerBars = reader.get("viewerBars")) {
                data.viewerBars = readViewerBars(viewerBars, context + ".viewerBars", warnings);
            }
            if (YAML::Node roto = reader.get("roto")) {
                data.hasRotoContext = true;
                data.rotoContext = readRotoContext(roto, source, context + ".roto", warnings);
            }
            if (YAML::Node tracker = reader.get("tracker")) {
                data.hasTrackerContext = true;
                data.trackerContext = readTrackerContext(tracker, source, context + ".tracker", warnings);
            }
            if (YAML::Node children = reader.get("children")) {
                data.children = readNodeMap(children, source, context + ".children", warnings);
            }
            reader.finish();

            return result;
        }

    } // namespace

    void
    emitNodeMap(YAML::Emitter& em,
                const std::list<NodeSerializationPtr>& nodes,
                const std::string& parentFullName,
                BlobSink& sink,
                std::set<std::string>* usedPaths,
                bool withIdentity,
                bool withOrigin)
    {
        const std::vector<NodeSerializationPtr> sorted = sortedByScriptName(nodes, parentFullName);
        if (sorted.empty()) {
            em << YAML::Flow << YAML::BeginMap << YAML::EndMap;

            return;
        }
        em << YAML::BeginMap;
        for (const NodeSerializationPtr& node : sorted) {
            emitKey(em, node->scriptName);
            em << YAML::Value;
            const std::string fullName = parentFullName.empty() ? node->scriptName : parentFullName + "." + node->scriptName;
            emitNode(em, *node, fullName, sink, usedPaths, withIdentity, withOrigin);
        }
        em << YAML::EndMap;
    }

    std::list<NodeSerializationPtr>
    readNodeMap(const YAML::Node& node,
                const BlobSource& source,
                const std::string& context,
                YamlWarnings* warnings)
    {
        std::vector<NodeSerializationPtr> nodes;
        MapReader reader(node, context, warnings);
        for (const std::pair<std::string, YAML::Node>& entry : reader.entries()) {
            if (entry.first.empty()) {
                fail(entry.second, context, "a node needs a script name");
            }
            nodes.push_back(readNode(entry.first, entry.second, source, context + "." + entry.first, warnings));
        }
        std::stable_sort(nodes.begin(), nodes.end(), [](const NodeSerializationPtr& a, const NodeSerializationPtr& b) {
            return a->scriptName < b->scriptName;
        });

        return std::list<NodeSerializationPtr>(nodes.begin(), nodes.end());
    }

} // namespace YamlDetail
} // namespace Serialization
NATRON_NAMESPACE_EXIT
