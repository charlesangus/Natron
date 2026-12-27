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

#ifndef Engine_Nodes_Geometry_GeoClean_h
#define Engine_Nodes_Geometry_GeoClean_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOCLEAN "GeoClean"

#define kGeoCleanParamGroup "group"
#define kGeoCleanParamRemoveDegenerate "removeDegenerate"
#define kGeoCleanParamDegenerateTolerance "degenerateTolerance"
#define kGeoCleanParamRemoveUnusedPoints "removeUnusedPoints"
#define kGeoCleanParamRemoveDuplicates "removeDuplicates"
#define kGeoCleanParamFixWinding "fixWinding"
#define kGeoCleanParamMakeManifold "makeManifold"

NATRON_NAMESPACE_ENTER

/** @brief What GeoClean repairs; the defaults are the knobs' defaults. */
struct GeoCleanParams {
    std::string group;
    bool removeDegenerate = true;
    double degenerateTolerance = 0.;
    bool removeUnusedPoints = true;
    bool removeDuplicates = true;
    bool fixWinding = false;
    bool makeManifold = false;
};

/**
 * @brief Repairs polygon and polyline defects, each repair a toggle. Stages run in this order:
 * degenerate primitives, duplicate primitives, winding, manifold points, unused points.
 *
 * Bezier curves and packed primitives pass through untouched. Removed primitives are
 * tombstoned, so the numbering of what remains keeps its order; a primitive that only loses
 * repeated vertices is rebuilt at the end of the primitive numbering.
 **/
class GeoClean
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCLEAN,
        .label = "GeoClean",
        .description = "Remove degenerate and duplicate primitives and unused points, make polygon winding consistent, "
                       "and split non-manifold points.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoClean.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoCleanParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoClean(node);
    }

    explicit GeoClean(NodePtr node);
    virtual ~GeoClean();

    /** @brief False with @p error set for a malformed group pattern. */
    static bool clean(GeoDetailBuilder& builder,
                      const GeoCleanParams& params,
                      std::string* error);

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

    void updateEnabled();

    GeoGroupKnobs _group;
    KnobBoolWPtr _removeDegenerate;
    KnobDoubleWPtr _degenerateTolerance;
    KnobBoolWPtr _removeUnusedPoints;
    KnobBoolWPtr _removeDuplicates;
    KnobBoolWPtr _fixWinding;
    KnobBoolWPtr _makeManifold;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoClean_h
