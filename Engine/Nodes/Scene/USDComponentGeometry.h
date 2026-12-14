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

#ifndef Engine_Nodes_Scene_USDComponentGeometry_h
#define Engine_Nodes_Scene_USDComponentGeometry_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDCOMPONENTGEOMETRY "USDComponentGeometry"

#define kUSDComponentGeometryParamVariantName "variantName"
#define kUSDComponentGeometryParamEnforceKindHierarchy "enforceKindHierarchy"

#define kUSDComponentGeometryInputRender 0
#define kUSDComponentGeometryInputProxy 1
#define kUSDComponentGeometryInputSimProxy 2

NATRON_NAMESPACE_ENTER

/**
 * @brief Gathers the geometry of its scene inputs into the geometry part of a USD component: a
 * layer of its own holding /ASSET, an Xform, over a Scope named geo, which holds the composed
 * root prims of the Render input. With a Proxy or Sim Proxy input connected, geo holds Scopes
 * render, proxy and simproxy instead, with the purposes render, proxy and guide. The layer
 * starts a stack of its own: nothing of the inputs' stacks goes on below it, and it is tagged as
 * the component's geometry.
 **/
class USDComponentGeometry
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Render", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Proxy", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Sim Proxy", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCOMPONENTGEOMETRY,
        .label = "USDComponentGeometry",
        .description = "Gather the geometry of a scene into the geometry part of a USD component, under /ASSET/geo. "
                       "Connect a Proxy or Sim Proxy scene to give the component viewport and simulation stand-ins.",
        .grouping = PLUGIN_GROUP_USD_COMPOSITION,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDComponentGeometry.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDComponentGeometry(node);
    }

    explicit USDComponentGeometry(NodePtr node);

    virtual ~USDComponentGeometry();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    std::string getDefaultVariantName() const;

    KnobStringWPtr _variantName;
    KnobBoolWPtr _enforceKindHierarchy;

    struct Findings {
        std::string instances;
        std::string unloadedPayloads;
        std::string clearedKinds;
    };

    // What the copy of one set of inputs, load set and settings found, by a digest of them: a memoized
    // layer is not authored again, so its findings are kept to show the warning on every evaluation.
    std::mutex _findingsMutex;
    std::map<U64, Findings> _findings;
    // The unloaded payloads the last viewer evaluation found. A write loads everything and would
    // otherwise clear the line while the viewer still shows the partial copy.
    std::string _viewerUnloadedPayloads;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDComponentGeometry_h
