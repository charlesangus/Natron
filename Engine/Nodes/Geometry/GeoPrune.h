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

#ifndef Engine_Nodes_Geometry_GeoPrune_h
#define Engine_Nodes_Geometry_GeoPrune_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPRUNE "GeoPrune"

#define kGeoPruneParamGroup "group"
#define kGeoPruneParamAttribute "attribute"
#define kGeoPruneParamMethod "method"
#define kGeoPruneParamSeedAttribute "seedAttribute"
#define kGeoPruneParamNoiseSize "noiseSize"
#define kGeoPruneParamThreshold "threshold"

NATRON_NAMESPACE_ENTER

enum GeoPruneMethodEnum {
    eGeoPruneMethodRandom = 0,
    eGeoPruneMethodNoise,
    eGeoPruneMethodThreshold,
};

/** @brief What GeoPrune removes; the defaults are the knobs' defaults. */
struct GeoPruneParams {
    // The points that may be removed; blank selects every point.
    std::string group;
    // The point attribute whose first component is each point's mask value.
    std::string attribute = "mask";
    GeoPruneMethodEnum method = eGeoPruneMethodRandom;
    // The point attribute the random number or the noise position comes from (Random and Noise).
    std::string seedAttribute = "P";
    double noiseSize = 0.1;
    double threshold = 0.5;
};

/**
 * @brief Removes each selected point whose mask value is less than or equal to its threshold:
 * a random number in [0, 1) from the bits of the point's seed attribute value (Random), the
 * evenly spread noise at the seed value divided by noiseSize (Noise), or the threshold itself.
 * A mask of 0 is always removed and a mask of 1 never is, except by a Threshold of 1. Since the
 * thresholds depend on each point's own values, removing other points upstream leaves the choice
 * for the rest unchanged.
 *
 * The removed points leave the primitives using them, and primitives left with too few points are
 * deleted. Fails, with *errorMessage naming it, for a missing or non-numeric attribute or seed
 * attribute; nothing is removed then.
 **/
bool geoPrune(GeoDetailBuilder& builder,
              const GeoPruneParams& params,
              std::string* errorMessage);

/**
 * @brief Removes points by a mask attribute, against random, noise or fixed thresholds.
 **/
class GeoPrune
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPRUNE,
        .label = "GeoPrune",
        .description = "Remove points by a mask attribute: a point goes when its mask is at or below a random "
                       "number, a noise value or a fixed threshold. Mask 0 removes every point and mask 1 keeps "
                       "them all, so painted masks thin scattered points smoothly.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPrune.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoPruneParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPrune(node);
    }

    explicit GeoPrune(NodePtr node);

    virtual ~GeoPrune();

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

    GeoGroupKnobs _group;
    KnobStringWPtr _attribute;
    KnobChoiceWPtr _method;
    KnobStringWPtr _seedAttribute;
    KnobDoubleWPtr _noiseSize;
    KnobDoubleWPtr _threshold;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPrune_h
