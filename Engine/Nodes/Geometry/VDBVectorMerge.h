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

#ifndef Engine_Nodes_Geometry_VDBVectorMerge_h
#define Engine_Nodes_Geometry_VDBVectorMerge_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBSdfOps.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VDBVECTORMERGE "VDBVectorMerge"

#define kVDBVectorMergeParamGroup "group"
#define kVDBVectorMergeParamVectorType "vectorType"
#define kVDBVectorMergeParamKeepComponents "keepComponents"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVDBVectorMergeInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
};

// The order of openvdb::VecType, which the choice indexes.
enum VDBVectorMergeVectorTypeEnum {
    eVDBVectorMergeVectorTypeInvariant = 0,
    eVDBVectorMergeVectorTypeCovariant,
    eVDBVectorMergeVectorTypeCovariantNormalize,
    eVDBVectorMergeVectorTypeContravariantRelative,
    eVDBVectorMergeVectorTypeContravariantAbsolute,
};

struct VDBVectorMergeParams {
    // Matched against the vector names, the component names without .x, .y or .z.
    std::string group = "*";
    VDBVectorMergeVectorTypeEnum vectorType = eVDBVectorMergeVectorTypeInvariant;
    // The component VDBs stay beside the vector instead of being replaced by it.
    bool keepComponents = false;
};

class VDBVectorMerge
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBVECTORMERGE,
        .label = "VDBVectorMerge",
        .description = "Merge the scalar VDB primitives of the input named <name>.x, <name>.y and <name>.z into one "
                       "vector VDB named <name>. Other geometry, and VDB primitives the group leaves out, pass "
                       "through.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VDBVectorMerge.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVDBVectorMergeInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBVectorMerge(node);
    }

    explicit VDBVectorMerge(NodePtr node);

    virtual ~VDBVectorMerge();

    /**
     * @brief Merges each `<name>.x`, `<name>.y`, `<name>.z` trio of scalar VDB primitives of
     * @p builder whose `<name>` params.group matches into a vector VDB named `<name>` on the .x
     * primitive. The vector grid has the .x grid's transform and metadata, the union of the three
     * topologies, and each component's values, active or not; .y and .z grids with another
     * transform are resampled into the .x grid's voxels first. It holds doubles when a component
     * does, integers when all three do, and floats otherwise. Incomplete trios and components of
     * other value types are left with a note in @p notes, which may be null.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VDBVectorMergeParams& params,
                      VDBNotes* notes,
                      std::string* error);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    VDBVectorMergeParams readParams(double time,
                                    ViewSpec view) const;

    KnobStringWPtr _group;
    KnobChoiceWPtr _vectorType;
    KnobBoolWPtr _keepComponents;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBVectorMerge_h
