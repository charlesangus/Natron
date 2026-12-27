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

#ifndef Engine_Nodes_Geometry_VolumeSharpen_h
#define Engine_Nodes_Geometry_VolumeSharpen_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VolumeFilterOps.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VOLUMESHARPEN "VolumeSharpen"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVolumeSharpenInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
    InputSpec { .label = "Mask", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
};

class VolumeSharpen
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VOLUMESHARPEN,
        .label = "VolumeSharpen",
        .description = "Sharpen the volumes among the VDB primitives of the input by pushing each voxel away from "
                       "a blur of its neighbours, vectors per component, where it differs from the blur by more "
                       "than a threshold. A VDB on the Mask input can limit where it acts. SDFs are left as they "
                       "are. Other geometry, and VDB primitives the group leaves out, pass through.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VolumeSharpen.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVolumeSharpenInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VolumeSharpen(node);
    }

    explicit VolumeSharpen(NodePtr node);

    virtual ~VolumeSharpen();

    /**
     * @brief Sharpens the float, double and vector grids of @p builder that params.filter.group
     * selects, each a new grid under the same name, keeping their active voxels. @p mask is the
     * detail holding the alpha mask VDB; it may be null. Grids that cannot be sharpened are left
     * with a note in @p notes. False with @p error set for bad settings or an empty mask range, or "aborted" when exec.aborted stops it.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VolumeSharpenParams& params,
                      const GeoDetail* mask,
                      VDBNotes* notes,
                      std::string* error,
                      const VolumeFilterExec& exec = VolumeFilterExec());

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

    VolumeSharpenParams readParams(double time,
                                   ViewSpec view) const;

    VolumeFilterKnobs _filter;
    KnobDoubleWPtr _amount;
    KnobDoubleWPtr _threshold;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VolumeSharpen_h
