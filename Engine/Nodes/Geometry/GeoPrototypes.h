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

#ifndef Engine_Nodes_Geometry_GeoPrototypes_h
#define Engine_Nodes_Geometry_GeoPrototypes_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_GEOPROTOTYPES "GeoPrototypes"

#define kGeoPrototypesParamGroups "groups"
#define kGeoPrototypesEntryPointsGroup "pointsGroup"
#define kGeoPrototypesEntryPointIndex "pointIndex"
#define kGeoPrototypesEntryPointAttribute "pointAttribute"
#define kGeoPrototypesEntryPrototypesGroup "prototypesGroup"
#define kGeoPrototypesEntryPrototypeIndex "prototypeIndex"
#define kGeoPrototypesEntrySeed "seed"
#define kGeoPrototypesEntryPrototypeAttribute "prototypeAttribute"

NATRON_NAMESPACE_ENTER

/** @brief What a Groups row writes to its points. */
enum GeoPrototypesPointIndexEnum {
    // The prototype's number among all the Prototypes input's primitives.
    eGeoPrototypesPointIndexIndex = 0,
    // The prototype's name or path primitive attribute.
    eGeoPrototypesPointIndexName,
    eGeoPrototypesPointIndexPath,
};

/** @brief How a Groups row picks each point's prototype. */
enum GeoPrototypesPrototypeIndexEnum {
    eGeoPrototypesPrototypeIndexRandom = 0,
    // The point's integer attribute holds a prototype number.
    eGeoPrototypesPrototypeIndexIndex,
    // The point's string attribute matches the prototype's primitive attribute of the same name.
    eGeoPrototypesPrototypeIndexName,
    eGeoPrototypesPrototypeIndexPath,
};

/** @brief The attribute name each Point Index or Prototype Index choice starts with. */
const char* geoPrototypesPointAttributeDefault(GeoPrototypesPointIndexEnum mode);
const char* geoPrototypesPrototypeAttributeDefault(GeoPrototypesPrototypeIndexEnum mode);

struct GeoPrototypesRow {
    std::string pointsGroup;
    GeoPrototypesPointIndexEnum pointIndex = eGeoPrototypesPointIndexIndex;
    std::string pointAttribute = "index";
    std::string prototypesGroup;
    GeoPrototypesPrototypeIndexEnum prototypeIndex = eGeoPrototypesPrototypeIndexRandom;
    int seed = 0;
    std::string prototypeAttribute = "index";
};

struct GeoPrototypesParams {
    std::vector<GeoPrototypesRow> rows = { GeoPrototypesRow() };
};

/**
 * @brief Applies @p params.rows in order to the points of @p builder: each row picks, for every
 * point in its Points Group, one primitive of @p prototypes in its Prototypes Group, and writes
 * that prototype's number (counting every primitive of @p prototypes from 0) or its name or path
 * to the row's point attribute. Random choice is keyed on the point's `id` attribute when it has
 * one, else its point number.
 *
 * Points whose index, name or path matches no prototype in the group, and every point of a row
 * whose Prototypes Group is empty, are left unchanged; @p warnings gets one line per row with
 * such points, giving their count. Fails, with *errorMessage set, for a bad group, a missing
 * point or prototype attribute, or an existing point attribute of the wrong kind.
 **/
bool geoPrototypes(GeoDetailBuilder& builder,
                   const GeoDetail& prototypes,
                   const GeoPrototypesParams& params,
                   std::string* errorMessage,
                   std::vector<std::string>* warnings = nullptr);

/**
 * @brief Assigns each point a prototype, one primitive of the second input, for GeoCopyToPoints.
 **/
class GeoPrototypes
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Points", .kind = eDataKindGeometry },
        InputSpec { .label = "Prototypes", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPROTOTYPES,
        .label = "GeoPrototypes",
        .description = "Assign each point one of the Prototypes input's primitives, at random or by matching an index, "
                       "name or path, and write its number, name or path to a point attribute. The numbers count every "
                       "Prototypes primitive, so they work as GeoCopyToPoints' Piece Attribute.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPrototypes.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPrototypes(node);
    }

    explicit GeoPrototypes(NodePtr node);

    virtual ~GeoPrototypes();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateRowVisibility(int block);

    static RepeatedBlockSpec rowSpec();

    NativeKnobRepeat _groups;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPrototypes_h
