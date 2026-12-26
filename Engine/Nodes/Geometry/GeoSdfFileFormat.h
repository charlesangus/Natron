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

#ifndef Engine_Nodes_Geometry_GeoSdfFileFormat_h
#define Engine_Nodes_Geometry_GeoSdfFileFormat_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <pxr/pxr.h>

#include "Engine/GeoDetail.h"

PXR_NAMESPACE_OPEN_SCOPE
class SdfLayer;
template <class T>
class TfRefPtr;
PXR_NAMESPACE_CLOSE_SCOPE

NATRON_NAMESPACE_ENTER

struct GeoUsdInputScene;
struct GeoUsdConvertOptions;

/**
 * @brief Geometry served to OpenUSD as layers, without writing files.
 *
 * A provider is registered under a key; the layer "natrongeo:<key>.natrongeo" then opens
 * through SdfLayer::FindOrOpen and reads the provider's current detail, translated by
 * GeoUsdConvert on demand. The layers are read-only: saving or exporting one fails.
 * refresh() brings an open layer to the provider's current detail with field-level edits, so
 * stages see change notices for the prims that changed only.
 **/
namespace GeoLayers {

/**
 * @brief Defines the file format and resolver and registers their plugInfo.json. Called once at
 * startup, before any stage is opened; later calls return the first result.
 **/
bool registerPlugin(std::string* errorMessage);

/**
 * @brief The layer identifier serving @p key. @p rootPath and @p packedMode ("instancer",
 * "native", "xforms" or "unpack") become file format arguments when not empty, and so does @p consumer: a
 * layer opened for a consumer is a layer of its own, served by the provider registered for that
 * consumer, so its owner can refresh it without disturbing the stages composing the others.
 **/
std::string identifier(const std::string& key,
                       const std::string& rootPath = std::string(),
                       const std::string& packedMode = std::string(),
                       const std::string& consumer = std::string());

/**
 * @brief Serves @p key to @p consumer from @p provider, which is called on whichever thread opens
 * or refreshes the layer and must return the detail current at that time.
 **/
void setProvider(const std::string& key,
                 std::function<GeoDetailConstPtr()> provider,
                 const std::string& consumer = std::string());
void removeProvider(const std::string& key,
                    const std::string& consumer = std::string());

/**
 * @brief Builds an anonymous layer holding the geometry of @p name at every frame of @p frames,
 * each authored at the time code of the same index in @p timeCodes, for @p view. Null when it
 * cannot, with @p errorMessage set unless @p aborted returned true. Called on the thread asking for
 * the layer, which may hold the Python GIL and must hold no SceneWriteBarrier read scope.
 **/
typedef std::function<PXR_NS::TfRefPtr<PXR_NS::SdfLayer>(const std::string& name,
                                                         const std::vector<double>& frames,
                                                         const std::vector<double>& timeCodes,
                                                         int view,
                                                         const std::function<bool()>& aborted,
                                                         std::string* errorMessage)>
    Sampler;

/**
 * @brief The key of a layer holding one frame of geometry that varies with time, which the
 * sampler set for @p owner samples over a frame range, handed @p name. @p owner must not hold '+'.
 **/
std::string sampledKey(const std::string& owner,
                       const std::string& name);

/**
 * @brief Lets a writer ask @p owner for the geometry of its sampledKey() keys over a frame range.
 * It outlives the providers of those keys, so a layer a scene still holds stays sampled after its
 * provider is removed, until removeSamplers(). A new sampler replaces the owner's previous one.
 **/
void setSampler(const std::string& owner,
                Sampler sampler);

/**
 * @brief Lets a writer ask @p owner for what the session layer @p identifier, which holds
 * geometry authored over some other range, holds over a frame range; the sampler is handed
 * @p identifier as its name. Replaces the layer the owner set before.
 **/
void setLayerSampler(const std::string& owner,
                     const std::string& identifier,
                     Sampler sampler);

// Removes what setSampler() and setLayerSampler() set for @p owner.
void removeSamplers(const std::string& owner);

/**
 * @brief The layer the sampler serving @p identifier builds, see Sampler. True with a null
 * @p layer when @p identifier names neither a sampledKey() layer nor a setLayerSampler() layer:
 * the layer holds what it has at every time. False, with @p errorMessage set, when the sampler
 * failed or when @p identifier names a sampledKey() layer whose owner has no sampler any more;
 * false when @p aborted returned true.
 **/
bool sampledLayer(const std::string& identifier,
                  const std::vector<double>& frames,
                  const std::vector<double>& timeCodes,
                  int view,
                  const std::function<bool()>& aborted,
                  PXR_NS::TfRefPtr<PXR_NS::SdfLayer>* layer,
                  std::string* errorMessage);

/**
 * @brief The stage @p key's layer is composed over, as GeoUsdConvertOptions::inputScene; null
 * for none. Taken by the next open or refresh of the layer.
 **/
void setInputScene(const std::string& key,
                   std::shared_ptr<const GeoUsdInputScene> scene,
                   const std::string& consumer = std::string());
std::shared_ptr<const GeoUsdInputScene> currentInputScene(const std::string& key,
                                                          const std::string& consumer = std::string());
/**
 * @brief The conversion options @p key's layer is built with, before its file format arguments
 * apply; their inputScene is ignored, see setInputScene(). Without them the defaults apply.
 * Taken by the next open of the layer; a refresh keeps the options the layer was built with.
 **/
void setConvertOptions(const std::string& key,
                       const GeoUsdConvertOptions& options,
                       const std::string& consumer = std::string());
GeoUsdConvertOptions currentConvertOptions(const std::string& key,
                                           const std::string& consumer = std::string());
bool hasProvider(const std::string& key,
                 const std::string& consumer = std::string());

/** @brief The provider's current detail, null without a provider. */
GeoDetailConstPtr currentDetail(const std::string& key,
                                const std::string& consumer = std::string());

/**
 * @brief Whether @p identifier, a layer identifier or an asset path, names a geometry layer: one
 * that exists only in this session, which nothing outside it can open.
 **/
bool isLayerIdentifier(const std::string& identifier);

/** @brief Whether @p identifier names a geometry layer opened for a consumer, and which. */
bool isConsumerLayer(const std::string& identifier,
                     std::string* consumer = nullptr);

/**
 * @brief Applies the difference between the open layer @p identifier and its provider's current
 * detail as field edits in one change block. Prims whose topology or property set changed are
 * removed and authored again; the others only change values. Does nothing when the detail is
 * unchanged, along with the input scene. Must not run concurrently with readers of the layer.
 * @p edited, when given, tells whether the layer was edited.
 **/
bool refresh(const std::string& identifier,
             std::string* errorMessage,
             bool* edited = nullptr);

/**
 * @brief How many times refresh() has edited a layer in place. A stack holding a served layer
 * keeps its identity and hash across such an edit, so this is what tells a view of it that the
 * stage it composed is out of date.
 **/
U64 getEditCount();

} // namespace GeoLayers

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoSdfFileFormat_h
