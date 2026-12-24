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

#ifndef Engine_Nodes_Geometry_GeoAttribDelete_h
#define Engine_Nodes_Geometry_GeoAttribDelete_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBDELETE "GeoAttribDelete"

#define kGeoAttribDeleteParamPrependReference "prependReference"
#define kGeoAttribDeleteParamDeleteNonSelected "deleteNonSelected"
#define kGeoAttribDeleteParamPointAttributes "pointAttributes"
#define kGeoAttribDeleteParamVertexAttributes "vertexAttributes"
#define kGeoAttribDeleteParamPrimitiveAttributes "primitiveAttributes"
#define kGeoAttribDeleteParamDetailAttributes "detailAttributes"

NATRON_NAMESPACE_ENTER

struct GeoAttribDeleteParams {
    // Indexed by GeoAttribClassEnum.
    std::array<std::string, kGeoAttribClassCount> patterns;
    bool deleteNonSelected = false;
    bool prependReference = false;
};

/**
 * @brief Deletes point, vertex, primitive and detail attributes by name pattern.
 *
 * Each class's pattern is a geoNameMatchesPattern list. With Delete Non Selected the matching
 * attributes are kept and every other one of that class is deleted. P is never deleted.
 **/
class GeoAttribDelete
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Reference", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBDELETE,
        .label = "GeoAttribDelete",
        .description = "Delete point, vertex, primitive or detail attributes by name pattern, or keep only the matching ones.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribDelete.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribDelete(node);
    }

    explicit GeoAttribDelete(NodePtr node);
    virtual ~GeoAttribDelete();

    /**
     * @brief The pattern applied to @p cls: with prependReference and a @p reference, the
     * reference's attribute names of that class come before the typed pattern.
     **/
    static std::string effectivePattern(const GeoAttribDeleteParams& params,
                                        GeoAttribClassEnum cls,
                                        const GeoDetail* reference);

    /**
     * @brief True when the typed point pattern names P explicitly and would delete it: a P term
     * that selects it, or with deleteNonSelected a ^P term that leaves it unselected. The
     * reference never changes this.
     **/
    static bool namesPosition(const GeoAttribDeleteParams& params);

    /**
     * @brief Removes the selected attributes (or, with deleteNonSelected, the others) and returns
     * the names removed per class, in creation order. @p reference may be null. @p namedPosition,
     * when given, is set to namesPosition(params).
     **/
    static std::array<std::vector<std::string>, kGeoAttribClassCount> deleteAttributes(GeoDetailBuilder& builder,
                                                                                       const GeoAttribDeleteParams& params,
                                                                                       const GeoDetail* reference,
                                                                                       bool* namedPosition);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoAttribDeleteParams readParams(double time,
                                     ViewSpec view) const;
    void updatePositionMessage(double time,
                               ViewSpec view);

    KnobBoolWPtr _prependReference;
    KnobBoolWPtr _deleteNonSelected;
    std::array<KnobStringWPtr, kGeoAttribClassCount> _patterns;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribDelete_h
