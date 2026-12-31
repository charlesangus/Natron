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

#ifndef Engine_Nodes_Geometry_GeoMerge_h
#define Engine_Nodes_Geometry_GeoMerge_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOMERGE "GeoMerge"

#define kGeoMergeInputCount 64

NATRON_NAMESPACE_ENTER

/**
 * @brief Combines geometry from any number of inputs.
 **/
class GeoMerge
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "", .kind = eDataKindGeometry, .role = InputRole::Variadic, .optional = true, .count = kGeoMergeInputCount, .firstNumber = 0 },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOMERGE,
        .label = "GeoMerge",
        .description = "Combine the geometry of every connected input into one, in input order: "
                       "points, vertices and primitives keep their order within each input and "
                       "follow those of the inputs before. An attribute some inputs lack takes "
                       "its default on their elements. Attributes of one name but different "
                       "types are widened to a type holding both (integer to float, a longer "
                       "tuple); string against number keeps the first input's and warns. Normals, "
                       "colours and UVs held on different classes by different inputs all go to "
                       "the finest class any input uses (vertex, then point, then primitive), "
                       "each input's values copied there; points that no primitive uses keep "
                       "theirs. When they all hold one on the detail but with different "
                       "values, each input's value goes onto its own primitives. Groups of one "
                       "name are combined.",
        .grouping = PLUGIN_GROUP_GEOMETRY_COMBINE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoMerge.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoMerge(node);
    }

    explicit GeoMerge(NodePtr node);
    virtual ~GeoMerge();

    /**
     * @brief The inputs appended in order; null entries are skipped. The result shares the first
     * input's pages wherever its attributes need no widening. A normal, colour or UV attribute
     * (by type, or named N, Cd or uv) that the inputs hold on different classes goes to the finest
     * class any input holds it on, vertices when points meet primitives; inputs' values on coarser
     * classes are copied onto it and dropped, except on points no primitive uses. Detail values
     * of such an attribute that differ between inputs go onto each input's primitives the same way;
     * equal ones stay on the detail. Attributes that cannot be widened
     * to one type keep the first description met and add a line to @p warnings. Topology and
     * plain numeric values are copied on up to AppTLS::currentThreadBudget() threads; the result
     * is the same at every thread count.
     **/
    static GeoDetail merge(std::span<const GeoDetailConstPtr> inputs,
                           std::vector<std::string>* warnings);

    /**
     * @brief merge() that asks @p cancelled, on the calling thread only, between inputs and
     * between parallel chunks, and returns nothing once it answers true.
     **/
    static std::optional<GeoDetail> merge(std::span<const GeoDetailConstPtr> inputs,
                                          std::vector<std::string>* warnings,
                                          const std::function<bool()>& cancelled);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMerge_h
