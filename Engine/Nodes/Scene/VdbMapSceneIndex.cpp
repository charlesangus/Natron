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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "VdbMapSceneIndex.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

#ifdef emit
#define NATRON_VDBMAPSCENEINDEX_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/types.h>
#ifdef NATRON_VDBMAPSCENEINDEX_RESTORE_EMIT
#undef NATRON_VDBMAPSCENEINDEX_RESTORE_EMIT
#define emit
#endif

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/VdbMapStore.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// Gives up, leaving no file, once the render filtering the network is cancelled: the render then
// drops its engine, so the next one filters again.
bool
ensureFile(const GeoVDBGridConstPtr& grid,
           const std::string& name,
           std::string* path)
{
    std::string error;

    return grid && geoEnsureVDBFile(*grid, name, geoVDBCacheDirectory(), path, &error, LiveTextureStore::currentExportAbort());
}

bool
isVdbMap(const TfToken& type)
{
    static const TfToken v1("OpenVdbMap");
    static const TfToken v2("OpenVdbMap_v2");

    return (type == v1) || (type == v2);
}

// The type of input of node: its value's, or for an input without one the type its shader
// declares it with.
SdfValueTypeName
inputType(HdMaterialNetworkInterface* network,
          const TfToken& node,
          const TfToken& input)
{
    const VtValue current = network->GetNodeParameterValue(node, input);
    if (current.IsHolding<float>()) {
        return SdfValueTypeNames->Float;
    }
    if (current.IsHolding<GfVec3f>()) {
        return SdfValueTypeNames->Float3;
    }
    if (!current.IsEmpty()) {
        return SdfValueTypeName();
    }
    const NetworkNodeLayout* layout = NetworkNode::findLayout(network->GetNodeType(node).GetString());
    if (!layout) {
        return SdfValueTypeName();
    }
    for (const NetworkAttribute& attribute : layout->attributes) {
        if (attribute.name == input.GetString()) {
            return ShaderAuthoring::inputValueType(attribute);
        }
    }

    return SdfValueTypeName();
}

void
replaceWithDefaultValue(HdMaterialNetworkInterface* network,
                        const TfToken& map)
{
    static const TfToken defaultValue("default_value");

    const VtValue authored = network->GetNodeParameterValue(map, defaultValue);
    const GfVec3f colour = authored.IsHolding<GfVec3f>() ? authored.UncheckedGet<GfVec3f>() : GfVec3f(0.f);

    for (const TfToken& node : network->GetNodeNames()) {
        if (node == map) {
            continue;
        }
        for (const TfToken& input : network->GetNodeInputConnectionNames(node)) {
            const HdMaterialNetworkInterface::InputConnectionVector connections = network->GetNodeInputConnection(node, input);
            HdMaterialNetworkInterface::InputConnectionVector kept;
            for (const HdMaterialNetworkInterface::InputConnection& connection : connections) {
                if (connection.upstreamNodeName != map) {
                    kept.push_back(connection);
                }
            }
            if (kept.size() == connections.size()) {
                continue;
            }
            if (kept.empty()) {
                network->DeleteNodeInputConnection(node, input);
            } else {
                network->SetNodeInputConnection(node, input, kept);
            }
            // A map can bind a scalar attribute, which reads its first channel. The delegate
            // rejects a value of the wrong type, so an input of no known type keeps its default.
            const SdfValueTypeName type = inputType(network, node, input);
            if (type == SdfValueTypeNames->Float) {
                network->SetNodeParameterValue(node, input, VtValue(colour[0]));
            } else if (type && (type.GetType() == SdfValueTypeNames->Float3.GetType())) {
                network->SetNodeParameterValue(node, input, VtValue(colour));
            }
        }
    }
    for (const TfToken& terminal : network->GetTerminalNames()) {
        if (network->GetTerminalConnection(terminal).second.upstreamNodeName == map) {
            network->DeleteTerminal(terminal);
        }
    }
    network->DeleteNode(map);
}
} // anonymous namespace

namespace VdbMapSceneIndex {
std::string
VdbMapHolds::get(const SdfPath& prim,
                 const TfToken& node,
                 const std::string& uri)
{
    const Key key(prim, node);
    std::vector<Held> marked;
    std::error_code error;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const std::map<Key, Generations>::const_iterator found = _holds.find(key);
        if ((found != _holds.end()) && ((found->second.current.uri == uri) || (found->second.previous.uri == uri))) {
            marked.push_back(found->second.current);
            marked.push_back(found->second.previous);
        }
    }
    if (!marked.empty()) {
        std::string path;
        for (const Held& held : marked) {
            std::string ensured;
            if (held.uri == uri) {
                if (ensureFile(held.grid, held.name, &ensured)) {
                    path = ensured;
                }
            } else if (!held.path.empty() && std::filesystem::exists(held.path, error)) {
                // Only marks it used: an evicted file of the other generation is not written again.
                (void)ensureFile(held.grid, held.name, &ensured);
            }
        }

        return path;
    }
    // Outside the lock: writing a large grid must not stall other prims' filtering.
    Held held;
    held.uri = uri;
    if (!VdbMapStore::instance().find(uri, &held.grid, &held.name) || !ensureFile(held.grid, held.name, &held.path)) {
        return std::string();
    }
    Held dropped;
    std::lock_guard<std::mutex> lock(_mutex);
    Generations& generations = _holds[key];
    // The prim's network is filtered once per render context, possibly at once on other threads.
    if ((generations.current.uri == uri) || (generations.previous.uri == uri)) {
        return held.path;
    }
    dropped = std::move(generations.previous);
    generations.previous = std::move(generations.current);
    generations.current = held;

    return held.path;
}

void
VdbMapHolds::forget(const SdfPathVector& paths)
{
    std::vector<Held> released;
    std::lock_guard<std::mutex> lock(_mutex);

    for (std::map<Key, Generations>::iterator it = _holds.begin(); it != _holds.end();) {
        const SdfPath& prim = it->first.first;
        if (std::none_of(paths.begin(), paths.end(), [&prim](const SdfPath& path) { return prim.HasPrefix(path); })) {
            ++it;
            continue;
        }
        released.push_back(std::move(it->second.current));
        released.push_back(std::move(it->second.previous));
        it = _holds.erase(it);
    }
}

void
filterNetwork(HdMaterialNetworkInterface* network,
              VdbMapHolds& holds)
{
    static const TfToken texture("texture");

    const std::string prefix = kVdbMapScheme "://";

    for (const TfToken& node : network->GetNodeNames()) {
        if (!isVdbMap(network->GetNodeType(node))) {
            continue;
        }
        const VtValue file = network->GetNodeParameterValue(node, texture);
        const bool text = file.IsHolding<std::string>();
        if (!text && !file.IsHolding<SdfAssetPath>()) {
            continue;
        }
        const std::string uri = text ? file.UncheckedGet<std::string>() : file.UncheckedGet<SdfAssetPath>().GetAssetPath();
        if (uri.compare(0, prefix.size(), prefix) != 0) {
            continue;
        }
        const std::string path = holds.get(network->GetMaterialPrimPath(), node, uri);
        if (path.empty()) {
            replaceWithDefaultValue(network, node);
        } else {
            network->SetNodeParameterValue(node, texture, text ? VtValue(path) : VtValue(SdfAssetPath(uri, path)));
        }
    }
}
} // namespace VdbMapSceneIndex

NATRON_NAMESPACE_EXIT
