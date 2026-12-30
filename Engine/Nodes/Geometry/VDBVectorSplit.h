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

#ifndef Engine_Nodes_Geometry_VDBVectorSplit_h
#define Engine_Nodes_Geometry_VDBVectorSplit_h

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

#define PLUGINID_NATRON_VDBVECTORSPLIT "VDBVectorSplit"

#define kVDBVectorSplitParamGroup "group"
#define kVDBVectorSplitParamKeepVector "keepVector"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVDBVectorSplitInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
};

struct VDBVectorSplitParams {
    std::string group = "*";
    // The vector VDB stays beside its components instead of being replaced by them.
    bool keepVector = false;
};

class VDBVectorSplit
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBVECTORSPLIT,
        .label = "VDBVectorSplit",
        .description = "Split each vector VDB primitive of the input into three scalar VDBs named after it with .x, "
                       ".y and .z. Other geometry, and VDB primitives the group leaves out, pass through.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VDBVectorSplit.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVDBVectorSplitInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBVectorSplit(node);
    }

    explicit VDBVectorSplit(NodePtr node);

    virtual ~VDBVectorSplit();

    /**
     * @brief Splits the vector VDB primitives of @p builder that params.group selects into
     * `<name>.x`, `<name>.y` and `<name>.z`, each holding one component of every value, active
     * or not, with the vector grid's topology, transform and metadata. Float vectors give float
     * grids, double ones double grids and integer ones int32 grids. Selected grids that do not
     * hold vectors are left with a note in @p notes, which may be null.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VDBVectorSplitParams& params,
                      VDBNotes* notes,
                      std::string* error);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    VDBVectorSplitParams readParams(double time,
                                    ViewSpec view) const;

    KnobStringWPtr _group;
    KnobBoolWPtr _keepVector;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBVectorSplit_h
