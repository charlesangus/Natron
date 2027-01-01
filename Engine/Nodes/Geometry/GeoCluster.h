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

#ifndef Engine_Nodes_Geometry_GeoCluster_h
#define Engine_Nodes_Geometry_GeoCluster_h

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
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_GEOCLUSTER "GeoCluster"

#define kGeoClusterParamGroup "group"
#define kGeoClusterParamAttribute "attribute"
#define kGeoClusterParamAttributeType "attributeType"
#define kGeoClusterParamProbabilities "probabilities"
#define kGeoClusterParamRowGroup "row"
#define kGeoClusterEntryProbability "probability"
#define kGeoClusterEntryValue "value"
#define kGeoClusterParamSize "size"
#define kGeoClusterParamRoughness "roughness"
#define kGeoClusterParamBlurAmount "blurAmount"
#define kGeoClusterParamBlurRadius "blurRadius"
#define kGeoClusterParamVisualize "visualize"
#define kGeoClusterParamSeed "seed"

NATRON_NAMESPACE_ENTER

enum GeoClusterAttributeTypeEnum {
    eGeoClusterAttributeInteger = 0,
    eGeoClusterAttributeString,
};

struct GeoClusterRow {
    double probability = 1.;
    // Written instead of the row number for a String attribute.
    std::string value;
};

/** @brief What GeoCluster writes; the defaults are the knobs' defaults. */
struct GeoClusterParams {
    std::string group;
    std::string attribute = "index";
    GeoClusterAttributeTypeEnum attributeType = eGeoClusterAttributeInteger;
    std::vector<GeoClusterRow> rows = { GeoClusterRow(), GeoClusterRow() };
    double size = 1.;
    double roughness = 0.;
    // The share of points whose sampling position is displaced, and by how far.
    double blurAmount = 1.;
    double blurRadius = 0.;
    bool visualize = false;
    int seed = 3;
};

/**
 * @brief Gives each selected point one row of @p params.rows, in clumps whose shares follow the
 * normalised probabilities. Each row in turn wins when an evenly spread noise of its own, at the
 * point's position divided by size, is below its probability over what the rows before it left;
 * the last row with a probability above 0 takes the rest. A Blur Amount share of the points
 * (picked from their positions) samples the noise Blur Radius away in a random direction, which
 * frays the clump edges.
 *
 * Writes the row number, counting from 0, to an integer point attribute, or the row's value to a
 * string one. Visualize writes a random colour per value to Cd. Fails, with *errorMessage set,
 * for no row with a probability above 0, or an existing attribute of the wrong kind.
 **/
bool geoCluster(GeoDetailBuilder& builder,
                const GeoClusterParams& params,
                std::string* errorMessage);

/**
 * @brief Assigns values to points in natural clumps, with set shares per value.
 **/
class GeoCluster
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCLUSTER,
        .label = "GeoCluster",
        .description = "Assign values to points in natural clumps, such as which plant grows where: each row of the "
                       "Probabilities list gets a share of the points, in patches shaped by noise. Writes the row number "
                       "or a string per row.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoCluster.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoClusterParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoCluster(node);
    }

    explicit GeoCluster(NodePtr node);

    virtual ~GeoCluster();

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

    void updateVisibility();

    static RepeatedBlockSpec rowSpec();

    GeoGroupKnobs _group;
    KnobStringWPtr _attribute;
    KnobChoiceWPtr _attributeType;
    NativeKnobRepeat _rows;
    KnobDoubleWPtr _size;
    KnobDoubleWPtr _roughness;
    KnobDoubleWPtr _blurAmount;
    KnobDoubleWPtr _blurRadius;
    KnobBoolWPtr _visualize;
    KnobIntWPtr _seed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoCluster_h
