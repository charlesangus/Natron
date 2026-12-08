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

#ifndef Engine_Nodes_Geometry_GeoAttribPromote_h
#define Engine_Nodes_Geometry_GeoAttribPromote_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoAttribReduce.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBPROMOTE "GeoAttribPromote"

#define kGeoAttribPromoteParamOriginalName "originalName"
#define kGeoAttribPromoteParamOriginalClass "originalClass"
#define kGeoAttribPromoteParamNewClass "newClass"
#define kGeoAttribPromoteParamUsePieceAttribute "usePieceAttribute"
#define kGeoAttribPromoteParamPieceAttribute "pieceAttribute"
#define kGeoAttribPromoteParamMethod "promotionMethod"
#define kGeoAttribPromoteParamUseIndexAttribute "useIndexAttribute"
#define kGeoAttribPromoteParamIndexAttribute "indexAttribute"
#define kGeoAttribPromoteParamChangeNewName "changeNewName"
#define kGeoAttribPromoteParamNewName "newName"
#define kGeoAttribPromoteParamDeleteOriginal "deleteOriginal"

NATRON_NAMESPACE_ENTER

/** @brief What GeoAttribPromote does; the defaults are the knobs' defaults. */
struct GeoAttribPromoteParams {
    std::string originalName;
    GeoAttribClassEnum originalClass = eGeoAttribClassPoint;
    GeoAttribClassEnum newClass = eGeoAttribClassPrimitive;
    bool usePieceAttribute = false;
    std::string pieceAttribute = "name";
    GeoReduceMethodEnum method = eGeoReduceMaximum;
    bool useIndexAttribute = false;
    std::string indexAttribute = "index";
    bool changeNewName = false;
    std::string newName;
    bool deleteOriginal = true;
};

/**
 * @brief Moves attributes to another element class, reducing each destination element's source
 * elements with one method from GeoAttribReduce.
 *
 * A destination element's sources come from the topology: the points of a primitive or vertex
 * run, the primitives or vertices using a point, a vertex's point or primitive, every element
 * for the detail. A piece attribute on the new class groups destination elements instead: all
 * elements of a piece take the reduction over the union of its elements' sources, deduplicated
 * in element order.
 **/
class GeoAttribPromote
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBPROMOTE,
        .label = "GeoAttribPromote",
        .description = "Move attributes between points, vertices, primitives and the whole geometry, combining the values of the elements that meet.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribPromote.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribPromote(node);
    }

    explicit GeoAttribPromote(NodePtr node);
    virtual ~GeoAttribPromote();

    /**
     * @brief False with @p error set when an attribute cannot be reduced with the method, a new
     * name is invalid or ambiguous, or the piece attribute is missing. Nothing matching, or the
     * same class without a piece attribute, adds to @p warnings and leaves the input unchanged.
     **/
    static bool promoteAttributes(GeoDetailBuilder& builder,
                                  const GeoAttribPromoteParams& params,
                                  std::string* error,
                                  std::vector<std::string>* warnings);

    /**
     * @brief @p originalName with its first matching wildcard term's matches substituted, in
     * order, into the wildcards of @p newPattern. False when @p originalPattern has no positive
     * term matching.
     **/
    static bool renameByPattern(const std::string& originalPattern,
                                const std::string& newPattern,
                                const std::string& originalName,
                                std::string* result);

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

    void updateVisibility();

    KnobStringWPtr _originalName;
    KnobChoiceWPtr _originalClass;
    KnobChoiceWPtr _newClass;
    KnobBoolWPtr _usePiece;
    KnobStringWPtr _piece;
    KnobChoiceWPtr _method;
    KnobBoolWPtr _useIndex;
    KnobStringWPtr _index;
    KnobBoolWPtr _changeName;
    KnobStringWPtr _newName;
    KnobBoolWPtr _deleteOriginal;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribPromote_h
