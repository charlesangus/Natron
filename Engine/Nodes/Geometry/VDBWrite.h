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

#ifndef Engine_Nodes_Geometry_VDBWrite_h
#define Engine_Nodes_Geometry_VDBWrite_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VDBWRITE "VDBWrite"
// The same name as Write's file knob, which `NatronRenderer -w <node> <file>` overrides.
#define kVDBWriteParamFile "filename"
#define kVDBWriteParamGroup "group"
#define kVDBWriteParamGroupType "groupType"
#define kVDBWriteParamSaveFloatAsHalf "saveFloatAsHalf"
#define kVDBWriteParamCompression "compression"
#define kVDBWriteParamFrameRange "frameRange"
#define kVDBWriteParamFirstFrame "firstFrame"
#define kVDBWriteParamLastFrame "lastFrame"

NATRON_NAMESPACE_ENTER

enum VDBWriteCompressionEnum {
    eVDBWriteCompressionNone = 0,
    eVDBWriteCompressionZip,
    eVDBWriteCompressionBlosc,
};

struct VDBWriteParams {
    std::string group;
    // Points or primitives; nullopt guesses the class from the group.
    std::optional<GeoSelectionClassEnum> groupType;
    bool saveFloatAsHalf = false;
    VDBWriteCompressionEnum compression = eVDBWriteCompressionZip;
};

/**
 * @brief Writes the grids of the VDB primitives of its input to OpenVDB files, one per frame, and
 * passes the input through unchanged.
 *
 * Rendering the node (Render, the render queue or `NatronRenderer -w`) writes each frame of its
 * frame range to the file its Filename names at that frame; evaluating it writes nothing. Each
 * grid is stored under the primitive's name with its class, transform and metadata; grids that
 * share a name are all written, in primitive order.
 **/
class VDBWrite
    : public NativeEffectBase {
public:
    enum FrameRangeEnum {
        eFrameRangeInput = 0,
        eFrameRangeProject,
        eFrameRangeManual,
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBWRITE,
        .label = "VDBWrite",
        .description = "Write the VDB primitives of the input to OpenVDB (.vdb) files, one per frame, when the node "
                       "is rendered. The input passes through unchanged.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VDBWrite.png",
        .isWriter = true,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kVDBWriteParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        .geoGroupTypeKnob = kVDBWriteParamGroupType,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBWrite(node);
    }

    explicit VDBWrite(NodePtr node);
    virtual ~VDBWrite();

    /**
     * @brief Writes the grids of the VDB primitives of @p detail that @p params selects to the
     * .vdb file at @p path, replacing it whole. False with @p error naming the cause, and the path
     * for a file that cannot be written, when nothing is selected or the write fails; @p aborted
     * is asked as geoWriteVDBFile() asks it.
     **/
    static bool writeFile(const GeoDetail& detail,
                          const VDBWriteParams& params,
                          const std::string& path,
                          std::string* error,
                          const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

    /** @brief The file pattern the Filename names, as GeoFile::expandPattern() returns it. */
    std::string currentPattern() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void getFrameRange(double* first,
                               double* last) OVERRIDE FINAL;
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool servesDownstream() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum writeGeometryFrame(double time,
                                          ViewIdx view,
                                          const GeoDetailConstPtr& detail,
                                          std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool rendersFramesInOrder() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string outputFilePattern() OVERRIDE FINAL;

    VDBWriteParams paramsAt(double time,
                            ViewIdx view) const;
    void refreshKnobVisibility();
    void onRenderFinished();
    void onRenderFinishedOnItsThread(int retCode);

    KnobOutputFileWPtr _file;
    GeoGroupKnobs _group;
    KnobBoolWPtr _saveFloatAsHalf;
    KnobChoiceWPtr _compression;
    KnobChoiceWPtr _frameRange;
    KnobIntWPtr _firstFrame;
    KnobIntWPtr _lastFrame;

    std::mutex _writtenPathsMutex;
    std::vector<std::string> _writtenPaths;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBWrite_h
