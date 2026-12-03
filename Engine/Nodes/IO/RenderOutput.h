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

#ifndef Engine_Nodes_IO_RenderOutput_h
#define Engine_Nodes_IO_RenderOutput_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/IO/OcioSpaceKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_RENDEROUTPUT "RenderOutput"

#define kRenderOutputParamPurpose "purpose"
#define kRenderOutputParamUseOutputSettings "useOutputSettings"
#define kRenderOutputParamFileType "fileType"
#define kRenderOutputParamResize "resize"
#define kRenderOutputParamResizeValue "resizeValue"
#define kRenderOutputParamOutputColourspace "outputColourspace"
#define kRenderOutputParamBitDepth "bitDepth"
#define kRenderOutputParamQuality "quality"
#define kRenderOutputParamFileNameTemplate "fileNameTemplate"

#define kRenderOutputResizeNone "none"
#define kRenderOutputResizeLongEdge "longEdge"
#define kRenderOutputResizeShortEdge "shortEdge"
#define kRenderOutputResizeWidth "width"
#define kRenderOutputResizeHeight "height"
#define kRenderOutputResizePercent "percent"

#define kRenderOutputDefaultFileNameTemplate "{stem}_{purpose}"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kRenderOutputInputs[] = {
    InputSpec { .label = "Source" },
};

/**
 * @brief Marks where a graph's results are. The image passes through untouched, as a route()
 * answer, so the node costs nothing to render; its knobs are read by whatever attaches a
 * Reformat and a Write after it.
 **/
class RenderOutput
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new RenderOutput(node);
    }

    explicit RenderOutput(NodePtr node)
        : NativeEffectBase(node)
    {
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_RENDEROUTPUT,
        .label = "RenderOutput",
        .description = "Marks where the results of a graph are. The image passes through unchanged. "
                       "The purpose names what the result is for, such as web or print, and the "
                       "optional output settings describe the file to write for it.",
        .grouping = PLUGIN_GROUP_IMAGE,
        .majorVersion = 1,
        .minorVersion = 0,
        .inputs = kRenderOutputInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    // Shows the purpose next to the node's label.
    void refreshSublabel();

    // Enables the output settings while Use Output Settings is on, and the resize value while a resize is chosen.
    void refreshEnabled();

    KnobStringWPtr _purpose;
    KnobBoolWPtr _useOutputSettings;
    KnobChoiceWPtr _fileType;
    KnobChoiceWPtr _resize;
    KnobIntWPtr _resizeValue;
    KnobChoiceWPtr _bitDepth;
    KnobIntWPtr _quality;
    KnobStringWPtr _fileNameTemplate;
    OcioSpaceKnobs _outputSpace;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_IO_RenderOutput_h
