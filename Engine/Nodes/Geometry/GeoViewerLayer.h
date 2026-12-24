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

#ifndef Engine_Nodes_Geometry_GeoViewerLayer_h
#define Engine_Nodes_Geometry_GeoViewerLayer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

class GeoUsdConvert;
struct GeoBounds;

/** @brief What a click in a 3D view showing geometry picks. */
enum GeoComponentEnum {
    eGeoComponentObjects = 0,
    eGeoComponentPoints,
    eGeoComponentEdges,
    eGeoComponentPrimitives,
};

/**
 * @brief Picked components of the geometry a 3D view shows, in its numbering. The type says
 * which list is used: point or primitive numbers in elements, ascending and unique, or for edges
 * point-number pairs in edges, each with p0 <= p1, ascending and unique.
 **/
struct GeoComponentSelection {
    GeoComponentEnum type = eGeoComponentObjects;
    std::vector<GeoIndex> elements;
    std::vector<GeoEdge> edges;

    bool empty() const
    {
        return elements.empty() && edges.empty();
    }

    // Sorts and removes duplicates.
    void normalize();

    bool operator==(const GeoComponentSelection&) const = default;
};

/**
 * @brief The geometry a viewer shows, which its scene payload carries. Storm draws the detail read
 * from it through a scene index; the other delegates compose it as a natrongeo layer opened for
 * the viewer as its consumer, with no time in its key, so it is the same layer at every frame and
 * for every geometry node viewed.
 *
 * serve() and showFrame() only swap the detail served. The layer, once open, is edited when its
 * owner calls refreshLayer(), with the lock it holds over the stage composing the layer taken
 * exclusively. No other stage composes the layer, so that lock is all a refresh needs: the layers
 * GeoToUSD serves to scene nodes are separate layers and never see these edits.
 *
 * The layer is converted with the default GeoUsdConvertOptions, placeAtSource off, so it shows
 * the detail's positions exactly as they are, never placed back where geometry read from USD
 * came from.
 **/
class GeoViewerLayer {
public:
    /**
     * @brief Serves the layer under a key of its own to @p consumer, which only tells the
     * consumers of one key apart.
     **/
    explicit GeoViewerLayer(const std::string& consumer);
    ~GeoViewerLayer();

    GeoViewerLayer(const GeoViewerLayer&) = delete;
    GeoViewerLayer& operator=(const GeoViewerLayer&) = delete;

    const std::string& getIdentifier() const;

    // Makes @p detail the one served, and drops the frames serveFrame() holds. Any thread.
    void serve(const GeoDetailConstPtr& detail);

    /**
     * @brief The group's template node as evaluated for a frame: the geometry it draws behind the
     * displayed detail, the node, and a hash of that node's hash before the evaluation with the
     * frame and view evaluated, so it differs between frames of an animated template.
     **/
    struct Template {
        NodeWPtr node;
        GeoDetailConstPtr detail;
        U64 hash = 0;
    };

    /**
     * @brief Holds @p detail, evaluated at @p frame, until showFrame() picks it. Playback evaluates
     * frames ahead of the one shown, so a frame waits here until the timeline reaches it. An
     * evaluation outside playback (@p sequential false) drops the frames held before it, which an
     * edit may have outdated. The first detail ever held is served at once, so the first sync
     * shows it. @p templateEntry, when set, is held and shown with the detail, so the template
     * never lags the detail a frame during playback; none means the frame shows no template.
     * Any thread.
     **/
    void serveFrame(const GeoDetailConstPtr& detail,
                    int frame,
                    bool sequential,
                    const NodeWPtr& sourceNode = NodeWPtr(),
                    U64 sourceHash = 0,
                    const std::optional<Template>& templateEntry = std::nullopt);

    /**
     * @brief Serves the detail held for @p frame from now on, letting go of it. True when that
     * changed the detail served, so the viewer needs a sync; false when no detail is held for
     * @p frame. Any thread.
     **/
    bool showFrame(int frame);

    /**
     * @brief The detail served, and in *sourceNode and *sourceHash the node serveFrame() was told
     * it was evaluated from and that node's hash then. Either pointer may be null.
     **/
    GeoDetailConstPtr getDetail(NodeWPtr* sourceNode = nullptr,
                                U64* sourceHash = nullptr) const;

    // The template served with the detail, none when the frame shown has none. Any thread.
    std::optional<Template> getTemplate() const;

    /**
     * @brief The detail served, read for drawing: getServedFrame() reports its frame from now on,
     * as it does for a read of the layer. *sourceNode, when given, is the node serveFrame() was
     * told that detail was evaluated from. Any thread.
     **/
    GeoDetailConstPtr readDetail(NodeWPtr* sourceNode = nullptr);

    /**
     * @brief The frame the detail last read, by readDetail() or by the layer, was evaluated at.
     * False before showFrame() picked any.
     **/
    bool getServedFrame(int* frame) const;

    /**
     * @brief Returns in *payload the stack holding the layer alone, opening it on the detail
     * served the first time. Later calls return the same stack, so syncing a stage to it edits
     * nothing and refreshLayer() applies a new detail in place.
     **/
    bool openLayer(ScenePayload* payload,
                   std::string* errorMessage);

    // Lets go of the stack openLayer() returned; the next call opens the layer again.
    void closeLayer();

    /**
     * @brief Brings the open layer to the detail served now. Must hold off every reader of the
     * stage composing it. Sets *edited when the layer was edited; does nothing while it is closed.
     **/
    bool refreshLayer(bool* edited,
                      std::string* errorMessage);

    // The conversion the open layer holds, null while it is closed.
    std::shared_ptr<const GeoUsdConvert> layerConvert() const;

    struct Pick {
        // The prim made of the primitives.
        std::string primPath;
        // Their primitive numbers, ascending.
        std::vector<GeoIndex> primitives;
    };

    /**
     * @brief A hit of a pick in a 3D view: the prim drawn and the point, edge or face of it the
     * pick landed on, numbered as the renderer numbers them, or -1 for the prim as a whole, with
     * the instancers drawing it, outermost first, and the instance of each.
     **/
    struct ComponentHit {
        std::string primPath;
        int index = -1;
        std::vector<std::pair<std::string, int>> instancers;
    };

    /**
     * @brief Maps a prim @p convert authors, or a prim under it, back to the primitives it was
     * made from. False when the prim is none of its partitions'. Any thread.
     **/
    static bool pickPrimitives(const GeoUsdConvert& convert,
                               const std::string& primPath,
                               Pick* pick);

    /**
     * @brief The world bounds of what @p convert draws at @p primPath: the partitions at or below
     * it, or for a prim inside a partition, that partition, as pickPrimitives() maps it. An
     * override of packed USD counts only when @p primPath is its own path. False when that is
     * nothing. Any thread.
     **/
    static bool primBounds(const GeoUsdConvert& convert,
                           const std::string& primPath,
                           GeoBounds* bounds);

    /**
     * @brief The world bounds of @p convert's partition @p partition: a packed primitive counts by
     * its transformed bounds, the rest by the points it uses, padded as their served extent is:
     * each point by its own half width, curves by GeoUsdConvert::partitionWidthPadding(). False when that is
     * nothing or there is no such partition. Any thread.
     **/
    static bool partitionBounds(const GeoUsdConvert& convert,
                                std::size_t partition,
                                GeoBounds* bounds);

    /**
     * @brief Adds to @p selection the edges or primitives of @p convert's detail its type picks
     * that @p hits land on: an edge of a mesh prim, a face of a mesh prim or a curve of a curves
     * prim, or a whole packed primitive drawn by a point instancer, as a native instance or, for
     * packed USD, by its source prim. With
     * @p firstOnly, only the first hit that maps to anything counts. Packed primitives are not
     * edges. Any thread; @p selection is left normalized.
     **/
    static void mapComponentHits(const GeoUsdConvert& convert,
                                 const std::vector<ComponentHit>& hits,
                                 bool firstOnly,
                                 GeoComponentSelection* selection);

    /**
     * @brief Per mesh or curves prim of @p convert, the faces or edges of it that the primitives
     * or edges of @p selection are, numbered as the renderer numbers them, for it to highlight. A
     * mesh edge has one number per face using it. Packed primitives and points have none. Any
     * thread.
     **/
    static std::vector<std::pair<std::string, std::vector<int>>> componentHighlights(const GeoUsdConvert& convert,
                                                                                     const GeoComponentSelection& selection);

    // What the layer is served from, shared with its provider.
    struct Slot;

private:
    const std::string _key;
    const std::string _consumer;
    const std::string _identifier;

    const std::shared_ptr<Slot> _slot;
    mutable std::mutex _mutex;
    ScenePayload _payload;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoViewerLayer_h
