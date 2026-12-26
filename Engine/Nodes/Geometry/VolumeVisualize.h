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

#ifndef Engine_Nodes_Geometry_VolumeVisualize_h
#define Engine_Nodes_Geometry_VolumeVisualize_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/VolumeGuides.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeBackgroundJobs.h"

#define PLUGINID_NATRON_VOLUMEVISUALIZE "VolumeVisualize"

#define kVolumeVisualizeParamGroup "group"
#define kVolumeVisualizeParamMode "mode"
#define kVolumeVisualizeParamPlaneAxis "planeAxis"
#define kVolumeVisualizeParamPlaneOffset "planeOffset"
#define kVolumeVisualizeParamRange "range"
#define kVolumeVisualizeParamComputeRange "computeRange"
#define kVolumeVisualizeParamOverrideDivisions "overrideDivisions"
#define kVolumeVisualizeParamDivisions "divisions"
#define kVolumeVisualizeParamColorRamp "colorRamp"
#define kVolumeVisualizeParamGuidesOnly "guidesOnly"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVolumeVisualizeInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
};

class VolumeVisualize
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VOLUMEVISUALIZE,
        .label = "VolumeVisualize",
        .description = "Draw the VDB primitives of the input as geometry you can see: a coloured slice through "
                       "the voxels, a point per active voxel, a line per vector, or the box around the active "
                       "voxels, or the same sampled on a lattice of chosen divisions. Several grids are drawn side "
                       "by side, each guide named after its grid. The input passes through unless Guides Only is "
                       "on.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVolumeVisualizeInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VolumeVisualize(node);
    }

    explicit VolumeVisualize(NodePtr node);

    virtual ~VolumeVisualize();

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

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    void updateVisibility();
    void refreshEnabledKnobs();
    // Fills Range from the first grid Group matches in the input last rendered at the current
    // frame, on a worker thread.
    void computeRange();
    void postMessage(MessageTypeEnum type,
                     const std::string& message);

    VolumeGuideSettings readSettings(double time,
                                     ViewSpec view) const;

    KnobStringWPtr _group;
    KnobChoiceWPtr _mode;
    KnobChoiceWPtr _planeAxis;
    KnobDoubleWPtr _planeOffset;
    KnobDoubleWPtr _range;
    KnobButtonWPtr _computeRange;
    KnobBoolWPtr _overrideDivisions;
    KnobIntWPtr _divisions;
    KnobParametricWPtr _colorRamp;
    KnobBoolWPtr _guidesOnly;

    // The input of the latest render and the time it was rendered at, for Compute Range.
    std::mutex _renderedMutex;
    GeoDetailConstPtr _renderedInput;
    double _renderedTime = 0.;

    std::mutex _messageMutex;
    std::string _posted;

    NodeBackgroundJobs _backgroundJobs { this };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VolumeVisualize_h
