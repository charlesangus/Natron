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

#ifndef Engine_Nodes_Geometry_GeoInstanceOverlap_h
#define Engine_Nodes_Geometry_GeoInstanceOverlap_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <span>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/InstanceOverlap.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOINSTANCEOVERLAP "GeoInstanceOverlap"

#define kGeoInstanceOverlapParamShape "shape"
#define kGeoInstanceOverlapParamPadding "padding"
#define kGeoInstanceOverlapParamUpAxis "upAxis"
#define kGeoInstanceOverlapParamMode "mode"
#define kGeoInstanceOverlapParamPriority "priority"
#define kGeoInstanceOverlapParamPriorityAttribute "priorityAttribute"
#define kGeoInstanceOverlapParamSeed "seed"
#define kGeoInstanceOverlapParamIterations "iterations"
#define kGeoInstanceOverlapParamLeftoverAction "leftoverAction"
#define kGeoInstanceOverlapParamOutputGroup "outputGroup"

// The point attributes, tried in this order, whose integer value picks a point's prototype.
#define kGeoInstanceOverlapVariantAttribute "variant"
#define kGeoInstanceOverlapPieceAttribute "piece"

#define kGeoInstanceOverlapPrototypeCount 16

NATRON_NAMESPACE_ENTER

/** @brief What GeoInstanceOverlap does; the defaults are the knobs' defaults. */
struct GeoInstanceOverlapParams {
    InstanceOverlap::Shape shape = InstanceOverlap::Shape::OrientedBox;
    double padding = 0.;
    InstanceOverlap::UpAxis upAxis = InstanceOverlap::UpAxis::Y;
    InstanceOverlap::Mode mode = InstanceOverlap::Mode::Remove;
    InstanceOverlap::Priority priority = InstanceOverlap::Priority::Random;
    std::string priorityAttribute = "pscale";
    int seed = 0;
    int iterations = 10;
    InstanceOverlap::LeftoverAction leftoverAction = InstanceOverlap::LeftoverAction::Remove;
    // Blank deletes the losing points. A name keeps every point and puts the losing and the
    // pushed ones in a point group of that name.
    std::string outputGroup;
    // Optional; asked on the calling thread.
    std::function<bool()> aborted;
};

/** @brief What a run did. */
struct GeoInstanceOverlapReport {
    std::size_t removed = 0;
    std::size_t moved = 0;
    std::size_t leftovers = 0;
    // Points whose variant or piece value names no connected prototype; they never collide.
    std::size_t unmatched = 0;
};

/**
 * @brief The InstanceOverlap prototype of one prototype detail: its bounds, and its points unless
 * it holds packed or VDB primitives, whose extent its points do not describe. A null or empty
 * detail gives an empty prototype, which never collides.
 **/
InstanceOverlap::Prototype geoInstanceOverlapPrototype(const GeoDetailConstPtr& detail);

/**
 * @brief Removes the overlapping points of @p points, or pushes them apart, treating each point
 * as a copy of one of @p prototypes placed exactly as GeoCopyToPoints places an expanded copy
 * (geoCopyPointTransform() with target orientations and implicit normals on). The integer variant point attribute,
 * else the piece one, numbers the prototype of each point; without either every point takes the
 * first. Push re-projects the moved points onto the closest point of @p surface when it is given
 * and has polygons. Fails, with *errorMessage set, for an attribute priority whose attribute is
 * not a numeric point attribute, a variant or piece attribute that is not an integer, an
 * invalid Output Group name, or an abort.
 **/
bool removeGeoInstanceOverlaps(GeoDetailBuilder& points,
                               std::span<const GeoDetailConstPtr> prototypes,
                               const GeoDetail* surface,
                               const GeoInstanceOverlapParams& params,
                               GeoInstanceOverlapReport* report,
                               std::string* errorMessage);

/**
 * @brief Removes or separates points whose prototype copies would overlap.
 **/
class GeoInstanceOverlap
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Points", .kind = eDataKindGeometry },
        InputSpec { .label = "Surface", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
        InputSpec { .label = "Prototype", .kind = eDataKindGeometry, .role = InputRole::Variadic, .optional = true, .count = kGeoInstanceOverlapPrototypeCount, .firstNumber = 0 },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOINSTANCEOVERLAP,
        .label = "GeoInstanceOverlap",
        .description = "Find the points whose copies of the Prototype geometry would overlap, and remove them or push "
                       "them apart. Each point stands for the copy GeoCopyToPoints would place on it, and its variant "
                       "or piece attribute picks which Prototype input it copies. Remove keeps the points in priority "
                       "order and drops each one that overlaps a point already kept. Push moves overlapping points "
                       "apart, back onto the Surface when one is connected.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoInstanceOverlap.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoInstanceOverlap(node);
    }

    explicit GeoInstanceOverlap(NodePtr node);

    virtual ~GeoInstanceOverlap();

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

    GeoInstanceOverlapParams readParams(double time,
                                        ViewSpec view) const;
    void updateVisibility();

    KnobChoiceWPtr _shape;
    KnobDoubleWPtr _padding;
    KnobChoiceWPtr _upAxis;
    KnobChoiceWPtr _mode;
    KnobChoiceWPtr _priority;
    KnobStringWPtr _priorityAttribute;
    KnobIntWPtr _seed;
    KnobIntWPtr _iterations;
    KnobChoiceWPtr _leftoverAction;
    KnobStringWPtr _outputGroup;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoInstanceOverlap_h
