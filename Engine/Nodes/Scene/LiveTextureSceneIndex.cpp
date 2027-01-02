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

#include "LiveTextureSceneIndex.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <QtCore/QDebug>

#ifdef emit
#define NATRON_LIVETEXTURESCENEINDEX_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/math.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/materialFilteringSceneIndexBase.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usdShade/udimUtils.h>
#ifdef NATRON_LIVETEXTURESCENEINDEX_RESTORE_EMIT
#undef NATRON_LIVETEXTURESCENEINDEX_RESTORE_EMIT
#define emit
#endif

#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/LiveTextureSharedMemory.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/UdimFileTiles.h"
#include "Engine/Nodes/Scene/VdbMapSceneIndex.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace LiveTextureSceneIndex {
/*
 * A prim's file stays held after it moves on to another texture, since a frame's render can still be
 * reading the file while the next frame's network is filtered. Two per texture node bound what a plate
 * sequence keeps in RAM outside the store's budget.
 */
class TextureHolds {
public:
    // What a texture node reads: one file, or a UDIM set's tiles with kLiveTextureUdimToken in the
    // path where each tile's name has its number.
    struct Held {
        std::string uri;
        std::vector<LiveTextureBufferConstPtr> buffers;
        std::string path;
        std::vector<int> tiles;
    };

    // False, with the reason in *failure when the store's own does not cover it, if there is no file.
    bool get(const SdfPath& prim,
             const TfToken& node,
             const std::string& uri,
             Held* result,
             std::string* failure)
    {
        const Key key(prim, node);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (findLocked(key, uri, result)) {
                return true;
            }
        }
        // Outside the lock: the first export of a large plate must not stall other prims' filtering.
        Held exported;
        bool noRoom = false;
        if (!exportFiles(uri, &exported, &noRoom, failure)) {
            if (!noRoom) {
                return false;
            }
            // The render stops for want of room: the image it is reading stays, not the missing colour.
            std::lock_guard<std::mutex> lock(_mutex);
            const std::map<Key, Generations>::const_iterator held = _holds.find(key);
            if (held == _holds.end()) {
                return false;
            }
            *result = held->second.current;

            return true;
        }
        Held dropped;
        std::lock_guard<std::mutex> lock(_mutex);
        // The prim's network is filtered once per render context, possibly at once on other threads:
        // another can have held the file while this one exported it, and holding it twice would let
        // the one before it go while a render can still read it.
        if (findLocked(key, uri, result)) {
            return true;
        }
        Generations& generations = _holds[key];
        dropped = std::move(generations.previous);
        generations.previous = std::move(generations.current);
        generations.current = exported;
        *result = std::move(exported);

        return true;
    }

    void forget(const SdfPathVector& paths)
    {
        std::vector<LiveTextureBufferConstPtr> released;
        std::lock_guard<std::mutex> lock(_mutex);

        released.swap(_retired);
        for (std::map<Key, Generations>::iterator it = _holds.begin(); it != _holds.end();) {
            const SdfPath& prim = it->first.first;
            if (std::none_of(paths.begin(), paths.end(), [&prim](const SdfPath& path) { return prim.HasPrefix(path); })) {
                ++it;
                continue;
            }
            for (Held* held : { &it->second.current, &it->second.previous }) {
                for (LiveTextureBufferConstPtr& buffer : held->buffers) {
                    _retired.push_back(std::move(buffer));
                }
            }
            it = _holds.erase(it);
        }
    }

private:
    typedef std::pair<SdfPath, TfToken> Key;

    struct Generations {
        Held current;
        Held previous;
    };

    // A set's tiles all or none: a set missing a tile the store holds would show the renderer's own
    // colour for it, not the missing colour with a warning.
    static bool exportFiles(const std::string& uri,
                            Held* result,
                            bool* noRoom,
                            std::string* failure)
    {
        LiveTextureStore& store = LiveTextureStore::instance();
        const std::string token(kLiveTextureUdimToken);
        const std::size_t at = uri.find(token);

        result->uri = uri;
        if (at == std::string::npos) {
            const LiveTextureBufferConstPtr buffer = store.exportToSharedMemory(uri);
            *noRoom = !buffer && !store.getNoRoom(uri).empty();
            if (!buffer) {
                return false;
            }
            result->buffers.push_back(buffer);
            result->path = buffer->getFilePath();

            return true;
        }
        result->tiles = store.getHeldTiles(uri);
        if (result->tiles.empty()) {
            return false;
        }
        for (int declared : store.getDeclaredTiles(uri)) {
            if (std::find(result->tiles.begin(), result->tiles.end(), declared) == result->tiles.end()) {
                *failure = "UDIM tile " + std::to_string(declared) + " is not in the store";

                return false;
            }
        }
        for (int tile : result->tiles) {
            std::string tileUri = uri;
            tileUri.replace(at, token.size(), std::to_string(tile));
            const LiveTextureBufferConstPtr buffer = store.exportToSharedMemory(tileUri, uri, tile);
            if (!buffer) {
                *noRoom = !store.getNoRoom(tileUri).empty();
                std::string reason = *noRoom ? store.getNoRoom(tileUri) : store.getFailure(tileUri);
                *failure = "UDIM tile " + std::to_string(tile) + (reason.empty() ? std::string(" could not be exported to shared memory") : ": " + reason);

                return false;
            }
            const std::string pattern = LiveTextureSharedMemory::udimPattern(buffer->getFilePath(), tile);
            if (pattern.empty() || (!result->path.empty() && (pattern != result->path))) {
                *failure = "UDIM tile " + std::to_string(tile) + " is in a file of another set, " + buffer->getFilePath();

                return false;
            }
            result->path = pattern;
            result->buffers.push_back(buffer);
        }

        return true;
    }

    bool findLocked(const Key& key,
                    const std::string& uri,
                    Held* result) const
    {
        const std::map<Key, Generations>::const_iterator found = _holds.find(key);

        if (found == _holds.end()) {
            return false;
        }
        for (const Held* held : { &found->second.current, &found->second.previous }) {
            if (!held->buffers.empty() && (held->uri == uri)) {
                *result = *held;

                return true;
            }
        }

        return false;
    }

    std::mutex _mutex;
    std::map<Key, Generations> _holds;
    // The files of the materials the last forget() removed.
    std::vector<LiveTextureBufferConstPtr> _retired;
};

/*
 * Hydra filters a material's network again on every read of it, so the tiles of its UDIM files on
 * disk are remembered, and a warning about them is posted once until what it says changes.
 */
class UdimFiles {
public:
    enum ConcernEnum {
        eConcernBeyondUsd,
        eConcernNoTile,
        eConcernTooManyTiles
    };

    UdimFileTiles tiles(const std::string& path)
    {
        // A listing is revalidated by its directory's time, which a tile rewritten in place leaves.
        const std::uint64_t reloads = FileStampRegistry::instance().reloadCount();
        if (_reloads.exchange(reloads) != reloads) {
            _listings.clear();
        }

        return _listings.get(path);
    }

    // Posts message about concern for node of material unless it was the last posted for it; an
    // empty message says the concern no longer applies, so that it is posted again if it returns.
    void report(const SdfPath& material,
                const TfToken& node,
                ConcernEnum concern,
                const std::string& message)
    {
        const Key key(material, node, concern);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (message.empty()) {
                _posted.erase(key);

                return;
            }
            std::string& posted = _posted[key];
            if (posted == message) {
                return;
            }
            posted = message;
        }
        qWarning().noquote() << QString::fromStdString(message);
    }

    void forget(const SdfPathVector& paths)
    {
        _listings.clear();
        std::lock_guard<std::mutex> lock(_mutex);
        for (std::map<Key, std::string>::iterator it = _posted.begin(); it != _posted.end();) {
            const SdfPath& material = std::get<0>(it->first);
            if (std::any_of(paths.begin(), paths.end(), [&material](const SdfPath& path) { return material.HasPrefix(path); })) {
                it = _posted.erase(it);
            } else {
                ++it;
            }
        }
    }

private:
    typedef std::tuple<SdfPath, TfToken, int> Key;

    UdimFileTilesCache _listings;
    std::atomic<std::uint64_t> _reloads { 0 };
    std::mutex _mutex;
    std::map<Key, std::string> _posted;
};

/*
 * A renderer keeps what it loaded from a texture file for as long as a material names the file by
 * the same path, so a file reloaded (FileStampRegistry::noteReload()) is named by another spelling
 * of its path from then on: the path with "./" and "/" segments before its file name, a different
 * sequence for each reload. The materials naming one are remembered, so that the scene index can
 * dirty those whose file was reloaded since they were filtered.
 */
class TextureReads {
public:
    // The spelling of path for the reloads of the file at key, for material, which reads it.
    std::string spell(const SdfPath& material,
                      const std::string& key,
                      const std::string& path)
    {
        const std::string reloadKey = FileStampRegistry::reloadKey(key);
        const std::uint64_t generation = FileStampRegistry::instance().reloadGeneration(reloadKey);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _read[material][reloadKey] = generation;
        }

        return spelling(path, generation);
    }

    static std::string spelling(const std::string& path,
                                std::uint64_t generation)
    {
        if (generation == 0) {
            return path;
        }
        const std::size_t slash = path.rfind('/');
        const std::string directory = (slash == std::string::npos) ? std::string("./") : path.substr(0, slash + 1);
        std::string segments;
        for (std::uint64_t bits = generation; bits; bits >>= 1) {
            segments += (bits & 1) ? "./" : "/";
        }

        return directory + segments + path.substr((slash == std::string::npos) ? 0 : slash + 1);
    }

    // The materials reading a file reloaded since they were last filtered.
    SdfPathVector reloaded() const
    {
        const FileStampRegistry& registry = FileStampRegistry::instance();
        SdfPathVector materials;
        std::lock_guard<std::mutex> lock(_mutex);

        for (const std::pair<const SdfPath, std::map<std::string, std::uint64_t>>& read : _read) {
            for (const std::pair<const std::string, std::uint64_t>& file : read.second) {
                if (registry.reloadGeneration(file.first) != file.second) {
                    materials.push_back(read.first);
                    break;
                }
            }
        }

        return materials;
    }

    void forget(const SdfPathVector& paths)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (std::map<SdfPath, std::map<std::string, std::uint64_t>>::iterator it = _read.begin(); it != _read.end();) {
            const SdfPath& material = it->first;
            if (std::any_of(paths.begin(), paths.end(), [&material](const SdfPath& path) { return material.HasPrefix(path); })) {
                it = _read.erase(it);
            } else {
                ++it;
            }
        }
    }

private:
    mutable std::mutex _mutex;
    std::map<SdfPath, std::map<std::string, std::uint64_t>> _read;
};
} // namespace LiveTextureSceneIndex

namespace {
using LiveTextureSceneIndex::MaterialFilter;
using LiveTextureSceneIndex::TextureHolds;
using LiveTextureSceneIndex::TextureReads;
using LiveTextureSceneIndex::UdimFiles;

const TfToken&
usdTextureType()
{
    static const TfToken token("UsdUVTexture");

    return token;
}

// The value type of a MaterialX image node's output, which its id ends with, or empty when type is
// no MaterialX image node.
std::string
materialXImageType(const TfToken& type)
{
    const std::string& id = type.GetString();
    for (const char* prefix : { "ND_image_", "ND_tiledimage_" }) {
        const std::size_t length = std::strlen(prefix);
        if (id.compare(0, length, prefix) == 0) {
            return id.substr(length);
        }
    }

    return std::string();
}

// The parameter naming the file a node of type reads, null for a type that reads none.
const TfToken*
fileParameter(const TfToken& type)
{
    static const std::map<TfToken, TfToken> files = {
        { usdTextureType(), TfToken("file") },
        { TfToken("cycles_image_texture"), TfToken("filename") },
        { TfToken("cycles_environment_texture"), TfToken("filename") },
        { TfToken("cycles_mx_hextiledimage"), TfToken("filename") },
        { TfToken("cycles_mx_hextilednormalmap"), TfToken("filename") },
        { TfToken("ImageMap"), TfToken("texture") },
        { TfToken("ImageNormalMap"), TfToken("tangent_space_normal_texture") },
    };
    const std::map<TfToken, TfToken>::const_iterator found = files.find(type);
    if (found != files.end()) {
        return &found->second;
    }
    static const TfToken materialXFile("file");
    if (!materialXImageType(type).empty()) {
        return &materialXFile;
    }

    return nullptr;
}

// The Cycles image nodes whose colour space and alpha are their own sockets, not the
// sourceColorSpace hdCycles maps from a UsdUVTexture.
bool
isCyclesTextureType(const TfToken& type)
{
    static const TfToken image("cycles_image_texture");
    static const TfToken environment("cycles_environment_texture");
    static const TfToken hexTiledImage("cycles_mx_hextiledimage");
    static const TfToken hexTiledNormalMap("cycles_mx_hextilednormalmap");

    return type == image || type == environment || type == hexTiledImage || type == hexTiledNormalMap;
}

VtValue
missingOutput(const GfVec4f& colour,
              const TfToken& textureType,
              const TfToken& output)
{
    static const TfToken rgb("rgb");
    static const TfToken color("color");
    static const TfToken out("out");
    static const TfToken alpha("alpha");
    static const char* const channels = "rgba";

    const std::string imageType = materialXImageType(textureType);
    if (!imageType.empty()) {
        if (output != out) {
            return VtValue();
        }
        if (imageType == "float") {
            return VtValue(colour[0]);
        }
        if (imageType == "vector2") {
            return VtValue(GfVec2f(colour[0], colour[1]));
        }
        if ((imageType == "color4") || (imageType == "vector4")) {
            return VtValue(colour);
        }
        if ((imageType == "color3") || (imageType == "vector3")) {
            return VtValue(GfVec3f(colour[0], colour[1], colour[2]));
        }
        return VtValue();
    }
    if ((output == rgb) || (output == color) || (output == out)) {
        return VtValue(GfVec3f(colour[0], colour[1], colour[2]));
    }
    if (output == alpha) {
        return VtValue(colour[3]);
    }
    if (output.size() == 1) {
        const char* channel = std::strchr(channels, output.GetString()[0]);
        if (channel) {
            return VtValue(colour[int(channel - channels)]);
        }
    }

    return VtValue();
}

// Whether input is the encoded tangent-space colour a normal-map node of type decodes: MaterialX's
// normalmap, Cycles' normal map node, or MoonRay's RgbToNormalMap.
bool
isNormalMapColour(const TfToken& type,
                  const TfToken& input)
{
    static const TfToken cyclesNormalMap("cycles_normal_map");
    static const TfToken rgbToNormalMap("RgbToNormalMap");
    static const TfToken color("color");
    static const TfToken rgb("input");
    static const TfToken in("in");
    static const std::string materialX("ND_normalmap_");

    if (type == cyclesNormalMap) {
        return input == color;
    }
    if (type == rgbToNormalMap) {
        return input == rgb;
    }

    return (input == in) && (type.GetString().compare(0, materialX.size(), materialX) == 0);
}

void
replaceWithMissingColour(HdMaterialNetworkInterface* network,
                         const TfToken& texture,
                         bool cycles)
{
    // A colour has no value meaning "unperturbed" for a normal, so with the texture gone it keeps
    // the geometry's; a normal map's encoded colour gets the one that decodes to it. An authored
    // fallback on the texture loses to the colour: it signals an error.
    static const TfToken normalInput("normal");

    const GfVec4f colour(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2], kLiveTextureMissingColour[3]);
    const GfVec4f neutralNormal(0.5f, 0.5f, 1.f, 1.f);
    const TfToken textureType = network->GetNodeType(texture);

    for (const TfToken& node : network->GetNodeNames()) {
        if (node == texture) {
            continue;
        }
        const TfToken nodeType = network->GetNodeType(node);
        for (const TfToken& input : network->GetNodeInputConnectionNames(node)) {
            const HdMaterialNetworkInterface::InputConnectionVector connections = network->GetNodeInputConnection(node, input);
            HdMaterialNetworkInterface::InputConnectionVector kept;
            VtValue value;
            for (const HdMaterialNetworkInterface::InputConnection& connection : connections) {
                if (connection.upstreamNodeName == texture) {
                    value = missingOutput(isNormalMapColour(nodeType, input) ? neutralNormal : colour, textureType, connection.upstreamOutputName);
                } else {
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
            if (!value.IsEmpty() && (input != normalInput)) {
                network->SetNodeParameterValue(node, input, value);
            }
        }
    }
    for (const TfToken& terminal : network->GetTerminalNames()) {
        if (network->GetTerminalConnection(terminal).second.upstreamNodeName == texture) {
            network->DeleteTerminal(terminal);
        }
    }
    if (!cycles) {
        network->DeleteNode(texture);

        return;
    }
    // A deleted node stays among the names hdCycles iterates, with no type to create it from: it
    // reports an error for each. An unconnected value node is one it creates and ignores.
    static const TfToken valueType("cycles_value");
    for (const TfToken& input : network->GetNodeInputConnectionNames(texture)) {
        network->DeleteNodeInputConnection(texture, input);
    }
    for (const TfToken& parameter : network->GetAuthoredNodeParameterNames(texture)) {
        network->DeleteNodeParameter(texture, parameter);
    }
    network->SetNodeType(texture, valueType);
} // replaceWithMissingColour

/*
 * A set with gaps is not an error: a tile with no file reads as no texture would. Only a set with
 * no tile on disk at all gets the missing colour, and a warning.
 *
 * Cycles loads only the tiles a texture lists, and hdCycles lists none for a file on disk, so the
 * tiles on disk are listed. Cycles' kernel still gives its missing-image colour for coordinates in
 * a tile not listed, which a set laid out with gaps leaves no geometry in.
 *
 * Storm finds the tiles itself and samples a gap as zero; a set with no tile at all would draw the
 * texture node's fallback. MoonRay's image map gives its default colour in a gap once told to.
 *
 * MoonRay's MaterialX image shaders find the tiles themselves only in scalar mode: vectorized, their
 * image shader returns the fatal colour for every UDIM file. The filter expands the node per tile,
 * as for Storm (expandUdimImage()).
 */
// A MoonRay image map reading a UDIM set gives the colour it defaults to where no tile is, the
// gaps included, rather than the fatal colour; left unauthored, that is black, as no texture would.
void
defaultWhereNoTile(HdMaterialNetworkInterface* network,
                   const TfToken& node)
{
    static const TfToken imageMapType("ImageMap");
    static const TfToken useDefault("use_default_color_when_missing");
    static const TfToken defaultColour("default_color");

    if (network->GetNodeType(node) != imageMapType) {
        return;
    }
    network->SetNodeParameterValue(node, useDefault, VtValue(true));
    if (network->GetNodeParameterValue(node, defaultColour).IsEmpty()) {
        network->SetNodeParameterValue(node, defaultColour, VtValue(GfVec3f(0.f)));
    }
}

std::string
udimTextureName(const HdMaterialNetworkInterface* network,
                const TfToken& node,
                const std::string& path)
{
    return "UDIM texture " + path + " read by node " + node.GetString() + " of material " + network->GetMaterialPrimPath().GetString();
}

// The tiles found, none when the node was given the missing colour or was left as it is.
UdimFileTiles
layOutUdimFile(HdMaterialNetworkInterface* network,
               UdimFiles& udimFiles,
               const TfToken& node,
               const std::string& path,
               MaterialFilter::RendererEnum renderer)
{
    static const TfToken tilesParameter("tiles");

    const bool cycles = (renderer == MaterialFilter::eRendererCycles);
    const bool moonRay = (renderer == MaterialFilter::eRendererMoonRay);
    if (!UsdShadeUdimUtils::IsUdimIdentifier(path) || (cycles && !network->GetNodeParameterValue(node, tilesParameter).IsEmpty())) {
        return UdimFileTiles();
    }
    UdimFileTiles tiles = udimFiles.tiles(path);
    const std::string texture = udimTextureName(network, node, path);
    const SdfPath material = network->GetMaterialPrimPath();

    udimFiles.report(material, node, UdimFiles::eConcernBeyondUsd,
                     tiles.beyond.empty() ? std::string()
                                          : texture + " has tiles " + joinUdimTiles(tiles.beyond) + " above " + std::to_string(LiveTextureSource::kLastUsdUdimTile)
                             + ", the last tile USD looks for, and they do not show.");
    udimFiles.report(material, node, UdimFiles::eConcernNoTile, tiles.found.empty() ? texture + " has no tile on disk, so the missing colour is used." : std::string());
    if (tiles.found.empty()) {
        replaceWithMissingColour(network, node, cycles);

        return tiles;
    }
    if (cycles) {
        network->SetNodeParameterValue(node, tilesParameter, VtValue(VtIntArray(tiles.found.begin(), tiles.found.end())));
    } else if (moonRay) {
        defaultWhereNoTile(network, node);
    }

    return tiles;
}

void expandUdimImage(HdMaterialNetworkInterface* network, const TfToken& node, const UdimFileTiles& tiles, bool moonRay);

// A live set's tiles laid out as a set on disk is: pattern holds kLiveTextureUdimToken where each
// tile's file has its number. The store holds every tile it lists, so there is no gap below one.
UdimFileTiles
liveUdimTiles(const std::string& pattern,
              std::vector<int> tiles)
{
    static const std::string token(kLiveTextureUdimToken);

    std::sort(tiles.begin(), tiles.end());
    tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());
    UdimFileTiles out;
    const std::size_t at = pattern.find(token);
    for (const int tile : tiles) {
        out.found.push_back(tile);
        out.files.push_back((at == std::string::npos) ? pattern : pattern.substr(0, at) + std::to_string(tile) + pattern.substr(at + token.size()));
    }

    return out;
}

// Names the file of path, which parameter of node reads, by its spelling for the file's reloads;
// only while node is still of type, which the missing colour takes it from.
void
respellFile(HdMaterialNetworkInterface* network,
            TextureReads& reads,
            const TfToken& node,
            const TfToken& type,
            const TfToken& parameter,
            const std::string& path)
{
    if (network->GetNodeType(node) != type) {
        return;
    }
    const std::string spelt = reads.spell(network->GetMaterialPrimPath(), path, path);
    if (spelt == path) {
        return;
    }
    HdMaterialNetworkInterface::NodeParamData data = network->GetNodeParameterData(node, parameter);
    const bool text = data.value.IsHolding<std::string>();
    if (!text && !data.value.IsHolding<SdfAssetPath>()) {
        return;
    }
    data.value = text ? VtValue(spelt) : VtValue(SdfAssetPath(spelt, spelt));
    network->SetNodeParameterData(node, parameter, data);
}

// tiles with each file spelled for the reloads of the set at pattern, which material reads.
UdimFileTiles
respellTiles(const HdMaterialNetworkInterface* network,
             TextureReads& reads,
             const std::string& pattern,
             UdimFileTiles tiles)
{
    for (std::string& file : tiles.files) {
        file = reads.spell(network->GetMaterialPrimPath(), pattern, file);
    }

    return tiles;
}

void
filterNetwork(HdMaterialNetworkInterface* network,
              TextureHolds& holds,
              UdimFiles& udimFiles,
              TextureReads& reads,
              bool cycles)
{
    static const TfToken sourceColorSpace("sourceColorSpace");
    static const TfToken cyclesColourSpace("colorspace");
    static const TfToken raw("raw");
    // hdCycles hands parameters it does not map to the image node's sockets of the same name.
    static const TfToken alphaType("alpha_type");
    static const TfToken channelPacked("channel_packed");
    static const TfToken tilesParameter("tiles");
    static const TfToken cyclesImageType("cycles_image_texture");
    static const TfToken imageNormalMapType("ImageNormalMap");
    static const TfToken imageMapType("ImageMap");

    const std::string prefix = kLiveTextureScheme "://";
    std::vector<std::pair<TfToken, UdimFileTiles>> expansions;

    for (const TfToken& node : network->GetNodeNames()) {
        const TfToken type = network->GetNodeType(node);
        const TfToken* const parameter = fileParameter(type);
        if (!parameter) {
            continue;
        }
        const bool native = isCyclesTextureType(type);
        const VtValue file = network->GetNodeParameterValue(node, *parameter);
        // A renderer's own image node can type its file as a string, which the renderer opens as
        // it is, so a string gets the file's path in place of the URI.
        const bool text = file.IsHolding<std::string>();
        if (!text && !file.IsHolding<SdfAssetPath>()) {
            continue;
        }
        // Not the resolved path: that is empty whenever the store has let the texture go.
        const std::string uri = text ? file.UncheckedGet<std::string>() : file.UncheckedGet<SdfAssetPath>().GetAssetPath();
        if (uri.compare(0, prefix.size(), prefix) != 0) {
            // UsdImaging hands a UDIM asset resolved against the layer authoring it, the token kept,
            // whenever one of its tiles resolves. The layer is not known here, so a path left
            // relative is looked for in the working directory, where the resolver looks for an
            // unanchored path and Cycles opens a relative file name.
            const std::string resolved = text ? uri : file.UncheckedGet<SdfAssetPath>().GetResolvedPath();
            const std::string path = resolved.empty() ? uri : resolved;
            if (cycles && ((type == usdTextureType()) || (type == cyclesImageType))) {
                layOutUdimFile(network, udimFiles, node, path, MaterialFilter::eRendererCycles);
            } else if (!cycles && !materialXImageType(type).empty()) {
                UdimFileTiles tiles = layOutUdimFile(network, udimFiles, node, path, MaterialFilter::eRendererMoonRay);
                if (!tiles.found.empty()) {
                    expansions.emplace_back(node, respellTiles(network, reads, path, std::move(tiles)));
                    continue;
                }
            } else if (!cycles && ((type == usdTextureType()) || (type == imageMapType))) {
                // The image map reads the tiles itself; this only reports a set missing.
                (void)layOutUdimFile(network, udimFiles, node, path, MaterialFilter::eRendererMoonRay);
            }
            respellFile(network, reads, node, type, *parameter, path);
            continue;
        }
        TextureHolds::Held held;
        std::string failure;
        bool found = holds.get(network->GetMaterialPrimPath(), node, uri, &held, &failure);
        // Only these read a set's tiles: Cycles substitutes the tiles it is given, MoonRay's image
        // map globs the files, and a MaterialX image node gets one image node per tile below.
        if (found && !held.tiles.empty() && (cycles ? ((type != usdTextureType()) && (type != cyclesImageType)) : (type == imageNormalMapType))) {
            found = false;
            failure = "a UDIM set is read by a " + type.GetString() + " node, which cannot read tiles";
        }
        if (found) {
            const VtValue path = text ? VtValue(held.path) : VtValue(SdfAssetPath(uri, held.path));
            if (!materialXImageType(type).empty()) {
                // The buffer already holds working-space values, so a colour space authored on the
                // file would convert them a second time.
                HdMaterialNetworkInterface::NodeParamData data = network->GetNodeParameterData(node, *parameter);
                data.value = path;
                data.colorSpace = TfToken();
                network->DeleteNodeParameter(node, *parameter);
                network->SetNodeParameterData(node, *parameter, data);
            } else {
                network->SetNodeParameterValue(node, *parameter, path);
            }
            if (native) {
                network->SetNodeParameterValue(node, cyclesColourSpace, VtValue(std::string(raw.GetString())));
                network->SetNodeParameterValue(node, alphaType, VtValue(std::string(channelPacked.GetString())));
            } else if (cycles && (type == usdTextureType())) {
                // Any other space converts from the one it names into Cycles' scene linear, which is
                // the working space only while that is the configuration's scene_linear role.
                network->SetNodeParameterValue(node, sourceColorSpace, VtValue(raw));
                // Cycles premultiplies a file of straight colour as it loads it and divides again only
                // where the alpha output is connected, so with the alpha unused the colour darkens.
                network->SetNodeParameterValue(node, alphaType, VtValue(channelPacked));
            }
            // Cycles substitutes only the tiles it is given into the path's kLiveTextureUdimToken.
            if (cycles && !held.tiles.empty() && ((type == usdTextureType()) || (type == cyclesImageType))) {
                network->SetNodeParameterValue(node, tilesParameter, VtValue(VtIntArray(held.tiles.begin(), held.tiles.end())));
            }
            // MoonRay's MaterialX image shaders cannot read a UDIM file, a live set's no more than one on disk.
            if (!cycles && !held.tiles.empty() && !materialXImageType(type).empty()) {
                expansions.emplace_back(node, liveUdimTiles(held.path, held.tiles));
            }
            if (!cycles && !held.tiles.empty()) {
                defaultWhereNoTile(network, node);
            }
        } else {
            const LiveTextureStore& store = LiveTextureStore::instance();
            std::string reason = failure;
            if (reason.empty()) {
                reason = store.getFailure(uri);
            }
            if (reason.empty()) {
                reason = store.getNoRoom(uri);
            }
            if (reason.empty()) {
                reason = store.contains(uri) ? "its image could not be exported to shared memory" : "no such image is in the store";
            }
            qWarning().noquote() << "Live texture" << QString::fromStdString(uri) << "read by node" << QString::fromStdString(node.GetString()) << "of material"
                                 << QString::fromStdString(network->GetMaterialPrimPath().GetString()) << "is missing, so the missing colour is used:" << QString::fromStdString(reason);
            replaceWithMissingColour(network, node, cycles);
        }
    }
    for (const std::pair<TfToken, UdimFileTiles>& expansion : expansions) {
        expandUdimImage(network, expansion.first, expansion.second, true);
    }
}

/*
 * Storm binds up to five textures of its own beside a material's: the dome light's four and the
 * texture a MaterialX material's environment lighting falls back to.
 */
const int kStormOwnTextureUnits = 5;
// What GL guarantees a fragment shader, for when no Storm context has been seen yet.
const int kGlMinimumTextureUnits = 16;

std::atomic<int> g_stormTextureUnits(0);

// The texture units a Storm material can have to itself on the GPU Storm last drew with.
std::size_t
stormMaterialTextureUnits()
{
    const int perStage = g_stormTextureUnits.load();

    return (std::size_t)std::max(0, ((perStage > 0) ? perStage : kGlMinimumTextureUnits) - kStormOwnTextureUnits);
}

/*
 * Storm binds a UDIM file as a texture array, which the shader MaterialX generates for an image node
 * samples as one texture, so the material would not compile. Each tile gets an image node of its own
 * reading the tile's file, at the texture coordinates moved so that the tile's square is 0 to 1, and
 * a chain of ifequal nodes keeps the tile whose square the coordinates are in, where the floor of
 * the moved coordinates is (0, 0). Anywhere else, the gaps included, the texture is the node's
 * default, zero unless authored, as the node gives with no image. A tiledimage's tiling, offset and
 * sizes apply to the coordinates first, as its own graph applies them. The tiles clamp, where one
 * repeating would blend in its opposite edge.
 *
 * For MoonRay the network is already MoonRay's, whose texcoord shader returns v negated, so the
 * coordinates read for a node that connects none are flipped back.
 */
void
expandUdimImage(HdMaterialNetworkInterface* network,
                const TfToken& node,
                const UdimFileTiles& tiles,
                bool moonRay)
{
    typedef HdMaterialNetworkInterface::InputConnectionVector Connections;
    static const TfToken fileName("file");
    static const TfToken texcoordName("texcoord");
    static const TfToken uAddressName("uaddressmode");
    static const TfToken vAddressName("vaddressmode");
    static const TfToken inName("in");
    static const TfToken in1Name("in1");
    static const TfToken in2Name("in2");
    static const TfToken value1Name("value1");
    static const TfToken defaultName("default");
    static const TfToken outName("out");
    static const TfToken texcoordType("ND_texcoord_vector2");
    static const TfToken multiplyType("ND_multiply_vector2");
    static const TfToken subtractType("ND_subtract_vector2");
    static const TfToken floorType("ND_floor_vector2");
    static const TfToken dotType("ND_dotproduct_vector2");
    static const std::string tiledPrefix("ND_tiledimage_");
    struct Step {
        TfToken input;
        TfToken type;
        const char* suffix;
    };
    static const Step steps[] = {
        { TfToken("uvtiling"), TfToken("ND_multiply_vector2"), "Tiling" },
        { TfToken("uvoffset"), TfToken("ND_subtract_vector2"), "Offset" },
        { TfToken("realworldimagesize"), TfToken("ND_divide_vector2"), "ImageSize" },
        { TfToken("realworldtilesize"), TfToken("ND_multiply_vector2"), "TileSize" },
    };

    const TfToken type = network->GetNodeType(node);
    const std::string valueType = materialXImageType(type);
    const bool tiled = type.GetString().compare(0, tiledPrefix.size(), tiledPrefix) == 0;
    const std::string base = node.GetString() + "_udim";
    const auto output = [](const TfToken& upstream) {
        return Connections(1, HdMaterialNetworkInterface::InputConnection { upstream, outName });
    };
    const auto feed = [network](const TfToken& target, const TfToken& input, const Connections& connections, const VtValue& value) {
        if (!connections.empty()) {
            network->SetNodeInputConnection(target, input, connections);
        } else if (!value.IsEmpty()) {
            network->SetNodeParameterValue(target, input, value);
        }
    };
    const auto isTransformInput = [tiled](const TfToken& input) {
        if ((input == fileName) || (input == texcoordName) || (input == uAddressName) || (input == vAddressName)) {
            return true;
        }
        return tiled && std::any_of(std::begin(steps), std::end(steps), [&input](const Step& step) { return step.input == input; });
    };

    Connections uv = network->GetNodeInputConnection(node, texcoordName);
    VtValue uvValue;
    if (uv.empty()) {
        uvValue = network->GetNodeParameterValue(node, texcoordName);
    }
    if (uv.empty() && uvValue.IsEmpty()) {
        const TfToken reader(base + "Texcoord");
        network->SetNodeType(reader, texcoordType);
        uv = output(reader);
        if (moonRay) {
            const TfToken flip(base + "TexcoordFlip");
            network->SetNodeType(flip, multiplyType);
            network->SetNodeInputConnection(flip, in1Name, uv);
            network->SetNodeParameterValue(flip, in2Name, VtValue(GfVec2f(1.f, -1.f)));
            uv = output(flip);
        }
    }
    if (tiled) {
        for (const Step& step : steps) {
            const Connections by = network->GetNodeInputConnection(node, step.input);
            const VtValue byValue = by.empty() ? network->GetNodeParameterValue(node, step.input) : VtValue();
            // Left out, the step is its default's identity.
            if (by.empty() && byValue.IsEmpty()) {
                continue;
            }
            const TfToken stepNode(base + step.suffix);
            network->SetNodeType(stepNode, step.type);
            feed(stepNode, in1Name, uv, uvValue);
            feed(stepNode, in2Name, by, byValue);
            uv = output(stepNode);
            uvValue = VtValue();
        }
    }

    const Connections defaultConnection = network->GetNodeInputConnection(node, defaultName);
    const VtValue defaultValue = defaultConnection.empty() ? network->GetNodeParameterValue(node, defaultName) : VtValue();
    const HdMaterialNetworkInterface::NodeParamData file = network->GetNodeParameterData(node, fileName);
    const bool text = file.value.IsHolding<std::string>();
    const TfToken imageType("ND_image_" + valueType);
    const TfToken pickType("ND_ifequal_" + valueType);
    const VtValue clamp(std::string("clamp"));
    TfToken previous;
    for (std::size_t i = 0; (i < tiles.found.size()) && (i < tiles.files.size()); ++i) {
        const int tile = tiles.found[i];
        const std::string number = std::to_string(tile);
        const TfToken moved(base + number + "Uv");
        const TfToken cell(base + number + "Cell");
        const TfToken inside(base + number + "Inside");
        const TfToken image(base + number);
        const TfToken pick(base + number + "Pick");

        network->SetNodeType(moved, subtractType);
        feed(moved, in1Name, uv, uvValue);
        network->SetNodeParameterValue(moved, in2Name, VtValue(GfVec2f(float((tile - 1001) % 10), float((tile - 1001) / 10))));
        network->SetNodeType(cell, floorType);
        network->SetNodeInputConnection(cell, inName, output(moved));
        network->SetNodeType(inside, dotType);
        network->SetNodeInputConnection(inside, in1Name, output(cell));
        network->SetNodeInputConnection(inside, in2Name, output(cell));

        network->SetNodeType(image, imageType);
        for (const TfToken& parameter : network->GetAuthoredNodeParameterNames(node)) {
            if (!isTransformInput(parameter)) {
                network->SetNodeParameterData(image, parameter, network->GetNodeParameterData(node, parameter));
            }
        }
        for (const TfToken& input : network->GetNodeInputConnectionNames(node)) {
            if (!isTransformInput(input)) {
                network->SetNodeInputConnection(image, input, network->GetNodeInputConnection(node, input));
            }
        }
        HdMaterialNetworkInterface::NodeParamData tileFile = file;
        tileFile.value = text ? VtValue(tiles.files[i]) : VtValue(SdfAssetPath(tiles.files[i], tiles.files[i]));
        network->SetNodeParameterData(image, fileName, tileFile);
        network->SetNodeInputConnection(image, texcoordName, output(moved));
        network->SetNodeParameterValue(image, uAddressName, clamp);
        network->SetNodeParameterValue(image, vAddressName, clamp);

        network->SetNodeType(pick, pickType);
        network->SetNodeInputConnection(pick, value1Name, output(inside));
        network->SetNodeInputConnection(pick, in1Name, output(image));
        if (!previous.IsEmpty()) {
            network->SetNodeInputConnection(pick, in2Name, output(previous));
        } else {
            feed(pick, in2Name, defaultConnection, defaultValue);
        }
        previous = pick;
    }
    if (previous.IsEmpty()) {
        return;
    }

    for (const TfToken& downstream : network->GetNodeNames()) {
        if (downstream == node) {
            continue;
        }
        for (const TfToken& input : network->GetNodeInputConnectionNames(downstream)) {
            Connections connections = network->GetNodeInputConnection(downstream, input);
            bool routed = false;
            for (HdMaterialNetworkInterface::InputConnection& connection : connections) {
                if (connection.upstreamNodeName == node) {
                    connection.upstreamNodeName = previous;
                    connection.upstreamOutputName = outName;
                    routed = true;
                }
            }
            if (routed) {
                network->SetNodeInputConnection(downstream, input, connections);
            }
        }
    }
    for (const TfToken& terminal : network->GetTerminalNames()) {
        if (network->GetTerminalConnection(terminal).second.upstreamNodeName == node) {
            network->SetTerminalConnection(terminal, HdMaterialNetworkInterface::InputConnection { previous, outName });
        }
    }
    network->DeleteNode(node);
} // expandUdimImage

/*
 * Storm reads the textures of UsdUVTexture and MaterialX image nodes through its resolver, live
 * ones included, so only UDIM files on disk need anything of the filter. Their MaterialX image
 * nodes take a texture unit per tile, so those that would leave the material more than it can bind
 * get the missing colour: past the limit, the whole material would not compile.
 */
void
filterStormNetwork(HdMaterialNetworkInterface* network,
                   UdimFiles& udimFiles,
                   TextureReads& reads)
{
    const std::string prefix = kLiveTextureScheme "://";
    const std::size_t materialUnits = stormMaterialTextureUnits();
    std::size_t units = 0;
    std::vector<std::pair<TfToken, std::pair<std::string, UdimFileTiles>>> expansions;

    for (const TfToken& node : network->GetNodeNames()) {
        const TfToken type = network->GetNodeType(node);
        const bool materialX = !materialXImageType(type).empty();
        if ((type != usdTextureType()) && !materialX) {
            continue;
        }
        const VtValue file = network->GetNodeParameterValue(node, *fileParameter(type));
        const bool text = file.IsHolding<std::string>();
        if (!text && !file.IsHolding<SdfAssetPath>()) {
            continue;
        }
        const std::string uri = text ? file.UncheckedGet<std::string>() : file.UncheckedGet<SdfAssetPath>().GetAssetPath();
        const std::string resolved = text ? uri : file.UncheckedGet<SdfAssetPath>().GetResolvedPath();
        const std::string path = resolved.empty() ? uri : resolved;
        // A UsdUVTexture's UDIM set takes a unit for its texels and one for its layout.
        const std::size_t nodeUnits = UsdShadeUdimUtils::IsUdimIdentifier(path) ? 2 : 1;
        if (uri.compare(0, prefix.size(), prefix) == 0) {
            units += nodeUnits;
            continue;
        }
        if (!UsdShadeUdimUtils::IsUdimIdentifier(path)) {
            units += nodeUnits;
            respellFile(network, reads, node, type, *fileParameter(type), path);
            continue;
        }
        UdimFileTiles tiles = layOutUdimFile(network, udimFiles, node, path, MaterialFilter::eRendererStorm);
        if (tiles.found.empty()) {
            continue;
        }
        if (!materialX) {
            units += nodeUnits;
            respellFile(network, reads, node, type, *fileParameter(type), path);
            continue;
        }
        expansions.emplace_back(node, std::make_pair(path, respellTiles(network, reads, path, std::move(tiles))));
    }
    for (const std::pair<TfToken, std::pair<std::string, UdimFileTiles>>& expansion : expansions) {
        const UdimFileTiles& tiles = expansion.second.second;
        if (units + tiles.found.size() > materialUnits) {
            const std::size_t room = (units < materialUnits) ? materialUnits - units : 0;
            udimFiles.report(network->GetMaterialPrimPath(), expansion.first, UdimFiles::eConcernTooManyTiles,
                             udimTextureName(network, expansion.first, expansion.second.first) + " has " + std::to_string(tiles.found.size())
                                 + " tiles, too many UDIM tiles for Storm's MaterialX path, which binds a texture per tile and has room for " + std::to_string(room)
                                 + " more in this material on this GPU, so the missing colour is used.");
            replaceWithMissingColour(network, expansion.first, false);
            continue;
        }
        udimFiles.report(network->GetMaterialPrimPath(), expansion.first, UdimFiles::eConcernTooManyTiles, std::string());
        units += tiles.found.size();
        expandUdimImage(network, expansion.first, tiles, false);
    }
} // filterStormNetwork

/*
 * hdCycles maps no UsdTransform2d, so it would drop the node and with it the connection to the texture's
 * st, misplacing every image whose window is not the format. Cycles' mapping node computes the same
 * scale, rotation and translation, in radians. Socket names match case-insensitively, so scale and
 * rotation keep their names and only change type.
 */
void
transformsToMappingNodes(HdMaterialNetworkInterface* network)
{
    static const TfToken transformType("UsdTransform2d");
    static const TfToken mappingType("cycles_mapping");
    static const TfToken inName("in");
    static const TfToken resultName("result");
    static const TfToken scaleName("scale");
    static const TfToken rotationName("rotation");
    static const TfToken translationName("translation");
    static const TfToken vectorSocket("Vector");
    static const TfToken locationSocket("Location");

    const TfTokenVector nodes = network->GetNodeNames();

    for (const TfToken& node : nodes) {
        if (network->GetNodeType(node) != transformType) {
            continue;
        }
        network->SetNodeType(node, mappingType);

        const VtValue scale = network->GetNodeParameterValue(node, scaleName);
        if (scale.IsHolding<GfVec2f>()) {
            const GfVec2f& value = scale.UncheckedGet<GfVec2f>();
            network->SetNodeParameterValue(node, scaleName, VtValue(GfVec3f(value[0], value[1], 1.f)));
        }
        const VtValue rotation = network->GetNodeParameterValue(node, rotationName);
        if (rotation.IsHolding<float>()) {
            network->SetNodeParameterValue(node, rotationName, VtValue(GfVec3f(0.f, 0.f, float(GfDegreesToRadians(rotation.UncheckedGet<float>())))));
        }
        const VtValue translation = network->GetNodeParameterValue(node, translationName);
        if (translation.IsHolding<GfVec2f>()) {
            const GfVec2f& value = translation.UncheckedGet<GfVec2f>();
            network->SetNodeParameterValue(node, locationSocket, VtValue(GfVec3f(value[0], value[1], 0.f)));
        }
        network->DeleteNodeParameter(node, translationName);

        const HdMaterialNetworkInterface::InputConnectionVector coordinates = network->GetNodeInputConnection(node, inName);
        if (!coordinates.empty()) {
            network->SetNodeInputConnection(node, vectorSocket, coordinates);
            network->DeleteNodeInputConnection(node, inName);
        }

        for (const TfToken& downstream : nodes) {
            for (const TfToken& input : network->GetNodeInputConnectionNames(downstream)) {
                HdMaterialNetworkInterface::InputConnectionVector connections = network->GetNodeInputConnection(downstream, input);
                bool renamed = false;
                for (HdMaterialNetworkInterface::InputConnection& connection : connections) {
                    if ((connection.upstreamNodeName == node) && (connection.upstreamOutputName == resultName)) {
                        connection.upstreamOutputName = vectorSocket;
                        renamed = true;
                    }
                }
                if (renamed) {
                    network->SetNodeInputConnection(downstream, input, connections);
                }
            }
        }
    }
} // transformsToMappingNodes

// Tells the filter which materials the scene no longer has, by the paths they were last at.
class Removals final
    : public HdSceneIndexObserver {
public:
    explicit Removals(const LiveTextureSceneIndex::MaterialFilter& filter)
        : _filter(filter)
    {
    }

    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& /*entries*/) override
    {
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        SdfPathVector paths;

        paths.reserve(entries.size());
        for (const RemovedPrimEntry& entry : entries) {
            paths.push_back(entry.primPath);
        }
        _filter.forget(paths);
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& /*entries*/) override
    {
    }

    void PrimsRenamed(const HdSceneIndexBase& /*sender*/,
                      const RenamedPrimEntries& entries) override
    {
        SdfPathVector paths;

        paths.reserve(entries.size());
        for (const RenamedPrimEntry& entry : entries) {
            paths.push_back(entry.oldPrimPath);
        }
        _filter.forget(paths);
    }

private:
    const LiveTextureSceneIndex::MaterialFilter _filter;
};

class LiveTextureMaterialSceneIndex;
typedef TfRefPtr<LiveTextureMaterialSceneIndex> LiveTextureMaterialSceneIndexRefPtr;

// The live scene indices by renderInstanceId. One leaves it in its destructor, which waits for a
// reloadTextures() using it.
struct InstanceRegistry {
    std::mutex mutex;
    std::multimap<std::string, LiveTextureMaterialSceneIndex*> byId;
};

InstanceRegistry&
instanceRegistry()
{
    static InstanceRegistry registry;

    return registry;
}

thread_local LiveTextureSceneIndex::EngineScope* activeScope = nullptr;

class LiveTextureMaterialSceneIndex
    : public HdMaterialFilteringSceneIndexBase {
public:
    static LiveTextureMaterialSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr& input,
                                                   const LiveTextureSceneIndex::MaterialFilter& filter,
                                                   const std::string& renderInstanceId)
    {
        return TfCreateRefPtr(new LiveTextureMaterialSceneIndex(input, filter, renderInstanceId));
    }

    ~LiveTextureMaterialSceneIndex() override
    {
        {
            InstanceRegistry& registry = instanceRegistry();
            std::lock_guard<std::mutex> lock(registry.mutex);
            for (std::multimap<std::string, LiveTextureMaterialSceneIndex*>::iterator it = registry.byId.begin(); it != registry.byId.end();) {
                it = (it->second == this) ? registry.byId.erase(it) : std::next(it);
            }
        }
        _GetInputSceneIndex()->RemoveObserver(HdSceneIndexObserverPtr(&_removals));
    }

    // Dirties the materials reading a file reloaded since they were filtered, which filtering
    // again names by its new spelling.
    void reloadTextures()
    {
        const SdfPathVector materials = _materialFilter.reloadedMaterials();
        if (materials.empty()) {
            return;
        }
        HdSceneIndexObserver::DirtiedPrimEntries entries;
        entries.reserve(materials.size());
        for (const SdfPath& material : materials) {
            entries.emplace_back(material, HdDataSourceLocatorSet(HdMaterialSchema::GetDefaultLocator()));
        }
        _SendPrimsDirtied(entries);
    }

protected:
    FilteringFnc _GetFilteringFunction() const override
    {
        return _filter;
    }

private:
    LiveTextureMaterialSceneIndex(const HdSceneIndexBaseRefPtr& input,
                                  const LiveTextureSceneIndex::MaterialFilter& filter,
                                  const std::string& renderInstanceId)
        : HdMaterialFilteringSceneIndexBase(input)
        , _filter(filter)
        , _materialFilter(filter)
        , _removals(filter)
    {
        // The base class's observer of the input cannot be overridden, so this one is added beside it.
        _GetInputSceneIndex()->AddObserver(HdSceneIndexObserverPtr(&_removals));
        InstanceRegistry& registry = instanceRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.byId.emplace(renderInstanceId, this);
    }

    FilteringFnc _filter;
    const LiveTextureSceneIndex::MaterialFilter _materialFilter;
    Removals _removals;
};

void
registerFor(const std::string& rendererDisplayName,
            LiveTextureSceneIndex::MaterialFilter (*makeFilter)())
{
    HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
        rendererDisplayName,
        [makeFilter](const std::string& renderInstanceId, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
            LiveTextureSceneIndex::EngineScope::noteInstance(renderInstanceId);

            return LiveTextureMaterialSceneIndex::New(input, makeFilter(), renderInstanceId);
        },
        nullptr,
        0,
        HdSceneIndexPluginRegistry::InsertionOrderAtStart);
}
} // anonymous namespace

namespace LiveTextureSceneIndex {
void
registerSceneIndices()
{
    static std::once_flag once;

    std::call_once(once, []() {
        registerFor(kRenderDelegateCyclesDisplayName, makeCyclesMaterialFilter);
        registerFor("Moonray", makeMaterialFilter);
        // The plugInfo displayName of HdStormRendererPlugin, which the registry keys renderers by.
        registerFor("GL", makeStormMaterialFilter);
    });
}

EngineScope::EngineScope()
    : _previous(activeScope)
{
    activeScope = this;
}

EngineScope::~EngineScope()
{
    activeScope = _previous;
}

void
EngineScope::noteInstance(const std::string& renderInstanceId)
{
    if (activeScope) {
        activeScope->_instanceIds.push_back(renderInstanceId);
    }
}

void
reloadTextures(const std::vector<std::string>& renderInstanceIds)
{
    InstanceRegistry& registry = instanceRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    for (const std::string& id : renderInstanceIds) {
        const std::pair<std::multimap<std::string, LiveTextureMaterialSceneIndex*>::iterator, std::multimap<std::string, LiveTextureMaterialSceneIndex*>::iterator> range = registry.byId.equal_range(id);
        for (std::multimap<std::string, LiveTextureMaterialSceneIndex*>::iterator it = range.first; it != range.second; ++it) {
            it->second->reloadTextures();
        }
    }
}

void
setStormTextureImageUnits(int units)
{
    g_stormTextureUnits = units;
}

MaterialFilter::MaterialFilter(RendererEnum renderer)
    : _holds(std::make_shared<TextureHolds>())
    , _vdbHolds(std::make_shared<VdbMapSceneIndex::VdbMapHolds>())
    , _udimFiles(std::make_shared<UdimFiles>())
    , _reads(std::make_shared<TextureReads>())
    , _renderer(renderer)
{
}

void
MaterialFilter::operator()(HdMaterialNetworkInterface* network) const
{
    if (_renderer == eRendererStorm) {
        filterStormNetwork(network, *_udimFiles, *_reads);

        return;
    }
    const bool cycles = (_renderer == eRendererCycles);
    filterNetwork(network, *_holds, *_udimFiles, *_reads, cycles);
    if (cycles) {
        transformsToMappingNodes(network);
    } else {
        VdbMapSceneIndex::filterNetwork(network, *_vdbHolds);
    }
}

void
MaterialFilter::forget(const SdfPathVector& paths) const
{
    _holds->forget(paths);
    _vdbHolds->forget(paths);
    _udimFiles->forget(paths);
    _reads->forget(paths);
}

SdfPathVector
MaterialFilter::reloadedMaterials() const
{
    return _reads->reloaded();
}

MaterialFilter
makeMaterialFilter()
{
    return MaterialFilter(MaterialFilter::eRendererMoonRay);
}

MaterialFilter
makeCyclesMaterialFilter()
{
    return MaterialFilter(MaterialFilter::eRendererCycles);
}

MaterialFilter
makeStormMaterialFilter()
{
    return MaterialFilter(MaterialFilter::eRendererStorm);
}
} // namespace LiveTextureSceneIndex

NATRON_NAMESPACE_EXIT
