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

#ifndef Engine_Nodes_Geometry_GeoUVFlatten_h
#define Engine_Nodes_Geometry_GeoUVFlatten_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoUVFlattenSolver.h"
#include "Engine/Geo/GeoUVPack.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOUVFLATTEN "GeoUVFlatten"

#define kGeoUVFlattenParamGroup "group"
#define kGeoUVFlattenParamUVAttribute "UVAttribute"
#define kGeoUVFlattenParamFlatteningMethod "flatteningMethod"
#define kGeoUVFlattenParamPreserveSeams "preserveSeams"
#define kGeoUVFlattenParamPreserveLayout "preserveLayout"
#define kGeoUVFlattenParamPreserveIslandBoundaryShapes "preserveIslandBoundaryShapes"
#define kGeoUVFlattenParamSeams "seams"
#define kGeoUVFlattenParamRectifyGroup "rectifyGroup"
#define kGeoUVFlattenParamEnablePins "enablePins"
#define kGeoUVFlattenParamPins "pins"
#define kGeoUVFlattenParamClearPins "clearPins"
#define kGeoUVFlattenParamEnableAxisAlignment "enableAxisAlignment"
#define kGeoUVFlattenParamAlignments "alignments"
#define kGeoUVFlattenParamEnableLoopStraightening "enableLoopStraightening"
#define kGeoUVFlattenParamStraightenings "straightenings"
#define kGeoUVFlattenParamEnableManualLayout "enableManualLayout"
#define kGeoUVFlattenParamLayoutSeams "layoutSeams"
#define kGeoUVFlattenParamOutputSeams "outputSeams"
#define kGeoUVFlattenParamOutputSeamsGroup "outputSeamsGroup"
#define kGeoUVFlattenParamOutputConstrainedIslands "outputConstrainedIslands"
#define kGeoUVFlattenParamOutputConstrainedIslandsGroup "outputConstrainedIslandsGroup"
#define kGeoUVFlattenParamCenter "center"
#define kGeoUVFlattenParamSize "size"

NATRON_NAMESPACE_ENTER

/** @brief A vertex pinned by its polygon's element number and its place in the polygon. */
struct GeoUVFlattenPinSpec {
    GeoIndex primitive = 0;
    int vertex = 0;
    GeoUV uv = { 0., 0. };
    // Where the polygon's next vertex goes when this is the only pin of its island; equal to uv,
    // the island only moves.
    GeoUV referenceUV = { 0., 0. };
};

struct GeoUVFlattenAlignmentSpec {
    // A vertex group pattern; one vertex of those wired to a point is enough.
    std::string group;
    GeoUVFlattenAxisEnum axis = eGeoUVFlattenAxisU;
    // Set for a row whose axis is neither U nor V; it is ignored and counted.
    bool malformed = false;
};

struct GeoUVFlattenParams {
    // A group pattern read as primitives (see geoSelectGroupAs()); empty flattens every polygon.
    std::string group;
    std::string uvAttribute = "uv";
    GeoUVFlattenMethodEnum method = eGeoUVFlattenMethodSCP;
    bool preserveSeams = false;
    bool preserveLayout = false;
    bool preserveIslandBoundaryShapes = false;
    // Edge patterns; unlike a group, empty selects no edge.
    std::string seams;
    // A vertex pattern of vertex edges; empty selects none.
    std::string rectifyGroup;
    bool enablePins = true;
    std::vector<GeoUVFlattenPinSpec> pins;
    bool enableAxisAlignment = true;
    std::vector<GeoUVFlattenAlignmentSpec> alignments;
    bool enableLoopStraightening = true;
    // Vertex patterns of vertex edges, each one loop.
    std::vector<std::string> straightenings;
    bool enableManualLayout = true;
    std::string layoutSeams;
    bool outputSeams = false;
    std::string outputSeamsGroup = "seams";
    bool outputConstrainedIslands = false;
    std::string outputConstrainedIslandsGroup = "constrainedprims";
    GeoUV center = { 0.5, 0.5 };
    GeoUV size = { 1., 1. };
    std::function<bool()> aborted;
};

/** @brief What went less than well, for the node's warning. */
struct GeoUVFlattenReport {
    int degenerateFaces = 0;
    // Islands whose ABF solve failed and were flattened with SCP instead.
    int fellBack = 0;
    int unsolved = 0;
    int nonpacked = 0;
    // Pins naming no polygon of the group or no vertex of it, or on an island Preserve Layout
    // keeps.
    int ignoredPins = 0;
    int ignoredAlignments = 0;
    bool aborted = false;
};

/**
 * @brief Cuts the group's polygons into islands along the seams, flattens each with the
 * method and its constraints, and packs them into the packing area, writing the result on the
 * vertex attribute params.uvAttribute (float32 x3 when made here; an existing vertex attribute of
 * two or more numeric components keeps its storage and its other components; a point one is
 * not written in place, a vertex attribute seeded from it receives the result).
 *
 * Packing keeps each island's orientation, so alignments and rectified quads stay on the axes:
 * free islands are first turned to their smallest bounding rectangle. Islands placed by two or
 * more pins, and with Preserve Layout the islands that already had uv, stay where they are and
 * the others are packed round them.
 *
 * With Enable Manual Layout off the islands are cut by the layout seams, flattened without
 * constraints and packed; the islands of the flattening seams are then flattened with their
 * constraints and each is fitted, by rotation, uniform scale and translation, onto where the
 * packing put its vertices. An island with alignments only turns by half turns, and one with
 * rectified quads by quarter turns, so the axes they were put on stay axes.
 *
 * Non-polygon primitives, and polygons outside the group, keep their uv. Fails, with
 * *errorMessage set, for a malformed pattern or an empty attribute name; returns false with
 * report->aborted set when params.aborted asks.
 **/
bool flattenGeoUVs(GeoDetailBuilder& detail,
                   const GeoUVFlattenParams& params,
                   GeoUVFlattenReport* report,
                   std::string* errorMessage);

/** @brief "u v" or "u, v"; false when it is neither. */
bool geoUVFlattenParseUV(const std::string& text,
                         GeoUV* uv);

/**
 * @brief Flattens polygons into texture space with the least angular distortion and packs the
 * pieces.
 **/
class GeoUVFlatten
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOUVFLATTEN,
        .label = "GeoUVFlatten",
        .description = "Cut the polygons of the input geometry into islands along seams, flatten each island into "
                       "texture space with the least angular distortion, and pack the islands into the packing "
                       "area, writing the vertex uv. Pins, axis-aligned vertex groups, straightened loops and a "
                       "rectify group steer the flattening; existing uv can keep its seams, its layout or the "
                       "shape of its island boundaries.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoUVFlatten.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoUVFlattenParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoUVFlatten(node);
    }

    explicit GeoUVFlatten(NodePtr node);

    virtual ~GeoUVFlatten();

    /**
     * @brief The pins the Pins table holds, in row order. A row that does not parse has primitive
     * -1, as it has for the cook, which ignores it.
     **/
    std::vector<GeoUVFlattenPinSpec> getPins() const;

    // The row of the pin on vertex @p vertex of polygon number @p primitive, the last one when
    // several rows name it, since the last wins; -1 for none.
    int findPin(GeoIndex primitive,
                int vertex) const;

    /**
     * @brief findPin() for vertex number @p vertex of @p detail, the geometry the pins apply to
     * (the node's input or output, which share their topology). -1 when @p vertex is not a vertex
     * of @p detail or no pin names it.
     **/
    int findPinAtVertex(const GeoDetail& detail,
                        GeoIndex vertex) const;

    /**
     * @brief Pins vertex @p vertex of polygon number @p primitive at @p uv as one undoable edit,
     * returning its row. A vertex already pinned has its pin moved, as by movePin(), instead of
     * gaining a second row. -1, storing nothing, for a negative number. Main thread.
     **/
    int addPin(GeoIndex primitive,
               int vertex,
               const GeoUV& uv);

    /**
     * @brief Moves the pin of row @p row to @p uv as one undoable edit. A Reference UV moves by the
     * same offset, so a lone pin's island keeps its turn and scale. False for no such row. Main
     * thread.
     **/
    bool movePin(int row,
                 const GeoUV& uv);

    // Removes row @p row as one undoable edit; false for no such row. Main thread.
    bool removePin(int row);

    // Removes every pin as one undoable edit. Main thread.
    void clearPins();

    // The Pins table, for a view that writes live drags itself.
    KnobRowTablePtr getPinsKnob() const;

    /**
     * @brief What addPin(), movePin() and removePin() would make of @p text, a value of the Pins
     * table, without storing it, for a view that writes the table itself. @p text comes back
     * unchanged when the edit does nothing. *row, when given, is the row pinned, or -1.
     **/
    std::string pinsTextWithPin(const std::string& text,
                                GeoIndex primitive,
                                int vertex,
                                const GeoUV& uv,
                                int* row) const;
    std::string pinsTextWithMove(const std::string& text,
                                 int row,
                                 const GeoUV& uv) const;
    std::string pinsTextWithout(const std::string& text,
                                int row) const;

    // The name UV Attribute holds, trimmed.
    std::string getUVAttributeName() const;

    /**
     * @brief The detail the last cook output, or null before one. A cook the cache answers does
     * not run, so this can be an older output.
     **/
    GeoDetailConstPtr getCookedOutput() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoUVFlattenParams readParams(double time,
                                  ViewSpec view) const;
    void updateEnabled();
    std::list<std::vector<std::string>> pinRows() const;
    // Stores @p rows as the Pins table in one undoable edit; nothing when they are what is stored.
    void writePinRows(const std::list<std::vector<std::string>>& rows);
    KnobRowTablePtr decodePinsText(const std::string& text,
                                   std::list<std::vector<std::string>>* rows) const;
    static int findPinRow(const std::list<std::vector<std::string>>& rows,
                          GeoIndex primitive,
                          int vertex);
    static int addPinRow(std::list<std::vector<std::string>>* rows,
                         GeoIndex primitive,
                         int vertex,
                         const GeoUV& uv);
    static bool movePinRow(std::list<std::vector<std::string>>* rows,
                           int row,
                           const GeoUV& uv);

    GeoGroupKnobs _group;
    KnobStringWPtr _uvAttribute;
    KnobChoiceWPtr _flatteningMethod;
    KnobBoolWPtr _preserveSeams;
    KnobBoolWPtr _preserveLayout;
    KnobBoolWPtr _preserveIslandBoundaryShapes;
    KnobStringWPtr _seams;
    KnobStringWPtr _rectifyGroup;
    KnobBoolWPtr _enablePins;
    KnobRowTableWPtr _pins;
    KnobButtonWPtr _clearPins;
    KnobBoolWPtr _enableAxisAlignment;
    KnobRowTableWPtr _alignments;
    KnobBoolWPtr _enableLoopStraightening;
    KnobRowTableWPtr _straightenings;
    KnobBoolWPtr _enableManualLayout;
    KnobStringWPtr _layoutSeams;
    KnobBoolWPtr _outputSeams;
    KnobStringWPtr _outputSeamsGroup;
    KnobBoolWPtr _outputConstrainedIslands;
    KnobStringWPtr _outputConstrainedIslandsGroup;
    KnobDoubleWPtr _center;
    KnobDoubleWPtr _size;
    mutable std::mutex _cookMutex;
    GeoDetailConstPtr _cookOutput;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoUVFlatten_h
