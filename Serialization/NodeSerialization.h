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

#ifndef Serialization_NodeSerialization_h
#define Serialization_NodeSerialization_h

#include "Global/Macros.h"

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Serialization/KnobSerialization.h"
#include "Serialization/RotoSerialization.h"
#include "Serialization/SerializationFwd.h"
#include "Serialization/TrackerSerialization.h"

NATRON_NAMESPACE_ENTER
namespace Serialization {

/**
 * @brief Plain-data equivalent of an image layer description: its ID and its channel names.
 **/
struct LayerSerialization {
    std::string layerID;
    std::vector<std::string> channels;
};

/**
 * @brief Where a node sits in the node graph and how it is coloured. Each part is saved only
 * when its flag is set. color is the user colour, or a backdrop's body colour; it is never the
 * category colour.
 **/
struct NodeLayoutSerialization {
    bool hasPosition;
    double x;
    double y;

    bool hasSize;
    double width;
    double height;

    bool hasColor;
    float colorR;
    float colorG;
    float colorB;

    bool hasOverlayColor;
    float overlayR;
    float overlayG;
    float overlayB;

    // Panel height in pixels the user set on a knob's editor, by knob script name.
    std::map<std::string, int> knobHeights;

    NodeLayoutSerialization()
        : hasPosition(false)
        , x(0.)
        , y(0.)
        , hasSize(false)
        , width(0.)
        , height(0.)
        , hasColor(false)
        , colorR(0.f)
        , colorG(0.f)
        , colorB(0.f)
        , hasOverlayColor(false)
        , overlayR(0.f)
        , overlayG(0.f)
        , overlayB(0.f)
        , knobHeights()
    {
    }
};

/**
 * @brief Where a node came from when it was brought in by a template import: the import's key
 * in the project's template list and the ID of the node in that template. Both empty for a node
 * the artist made.
 **/
struct NodeOriginSerialization {
    std::string templateKey;
    std::string nodeId;

    bool isSet() const
    {
        return !templateKey.empty();
    }

    bool operator==(const NodeOriginSerialization& other) const
    {
        return templateKey == other.templateKey && nodeId == other.nodeId;
    }

    bool operator!=(const NodeOriginSerialization& other) const
    {
        return !(*this == other);
    }
};

/**
 * @brief What a viewer's 3D view shows of its scene, beside the scene itself: the draw states set on
 * its rows, the payloads its stage has loaded and the masks it composes the stage with. Paths are
 * absolute USD prim paths and need not exist in the scene the file is opened with. None of it
 * reaches the node's output.
 **/
struct SceneViewSerialization {
    // Prim path to the state set on it: "bbox", "passThrough", "geometry", "geometryLoad", "geometryForced",
    // "geometryLoadForced" or "hide".
    std::map<std::string, std::string> drawStates;

    // The paths of drawStates whose Pass Through was set for a row below, not chosen for the row.
    std::list<std::string> impliedPassThrough;

    // Prim path to the stage's load rule there: "all", "only" or "none". The root's rule when it
    // loads nothing is left out, as a viewer's stage starts that way.
    std::map<std::string, std::string> loadRules;

    // Whether the stage populates only the prims at and below populationMask, which may then be
    // empty and populate none. Otherwise populationMask holds the paths kept while every prim is
    // populated, for when the mask is turned back on.
    bool populationMasked = false;
    std::list<std::string> populationMask;

    // The identifiers of the layers the stage mutes.
    std::list<std::string> mutedLayers;

    // Variant set name to the selections to try, in order, on a prim that selects none.
    std::map<std::string, std::list<std::string>> variantFallbacks;

    bool isEmpty() const
    {
        return drawStates.empty() && impliedPassThrough.empty() && loadRules.empty() && !populationMasked && populationMask.empty() && mutedLayers.empty() && variantFallbacks.empty();
    }
};

/**
 * @brief A group a viewer's 3D group list colours, and its colour.
 **/
struct ViewerGroupColourSerialization {
    // "class:name", class being points, edges or primitives.
    std::string group;
    float r = 1.f;
    float g = 1.f;
    float b = 1.f;

    bool operator==(const ViewerGroupColourSerialization&) const = default;
};

/**
 * @brief Which of a viewer's 3D bars show, kept apart for its 2D and 3D views, and the groups its
 * 3D view's group list colours. The top bar shows only in the 3D view, so it has no 2D state.
 **/
struct ViewerBarsSerialization {
    bool toolBar2D = false;
    bool toolBar3D = true;
    bool displayBar2D = false;
    bool displayBar3D = true;
    bool topBar3D = true;
    // In the order they were coloured.
    std::vector<ViewerGroupColourSerialization> groupColours;

    bool operator==(const ViewerBarsSerialization&) const = default;

    bool isDefault() const
    {
        return *this == ViewerBarsSerialization();
    }
};

/**
 * @brief The saved state of one node: its plug-in, names and knobs, its input connections, its
 * roto and tracker data, its user knob layout and, for a group or a multi-instance node, the
 * nodes it holds. Node names are script names.
 **/
struct NodeSerialization {
    // The node's persistent ID, 32 lowercase hex characters, or empty when it is not known.
    std::string id;
    NodeOriginSerialization origin;
    std::string scriptName;
    std::string pluginID;
    int pluginMajorVersion;
    int pluginMinorVersion;

    // Empty unless the node is an unedited PyPlug instance, see Node::hasPyPlugBeenEdited().
    std::string pythonModule;
    unsigned int pythonModuleVersion;

    NodeLayoutSerialization layout;

    // The knobs that differ from their defaults, or carry an expression or a link.
    std::list<KnobSerialization> knobs;

    // Input label to the script name of the node connected there.
    std::map<std::string, std::string> inputs;

    // Still read and written so the file layout is stable, but ignored on load and saved as 0.
    std::uint64_t knobsAge;

    bool hasRotoContext;
    RotoContextSerialization rotoContext;
    bool hasTrackerContext;
    TrackerContextSerialization trackerContext;

    std::string multiInstanceParentName;
    std::list<GroupKnobSerialization> userPages;

    // The script names of every page of the node, in display order.
    std::list<std::string> pagesOrder;

    // The nodes of a group, or the instances of a multi-instance node.
    std::list<std::shared_ptr<NodeSerialization>> children;

    std::string cacheID;

    // A viewer's only; empty for every other node.
    SceneViewSerialization sceneView;

    // A viewer's only; the defaults for every other node.
    ViewerBarsSerialization viewerBars;

    NodeSerialization()
        : id()
        , origin()
        , scriptName()
        , pluginID()
        , pluginMajorVersion(-1)
        , pluginMinorVersion(-1)
        , pythonModule()
        , pythonModuleVersion(0)
        , layout()
        , knobs()
        , inputs()
        , knobsAge(0)
        , hasRotoContext(false)
        , rotoContext()
        , hasTrackerContext(false)
        , trackerContext()
        , multiInstanceParentName()
        , userPages()
        , pagesOrder()
        , children()
        , cacheID()
        , sceneView()
        , viewerBars()
    {
    }
};

/**
 * @brief The saved state of the top-level nodes of a project, in graph order.
 **/
struct NodeCollectionSerialization {
    std::list<NodeSerializationPtr> nodes;
};

} // namespace Serialization
NATRON_NAMESPACE_EXIT

#endif // Serialization_NodeSerialization_h
