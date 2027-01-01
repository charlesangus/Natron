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

/*
 * A port of display-transforms/opendrt/OpenDRT.dctl (OpenDRT v1.1.0) from
 * open-display-transform by Jed Smith (https://github.com/jedypod/open-display-transform),
 * pinned at d6e81ea69be2bea68ad93fc08bf4b711d1460395, GPL-3.0.
 */

#ifndef Engine_Nodes_Color_ODTOpenDRT_h
#define Engine_Nodes_Color_ODTOpenDRT_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Color/OpenDRT.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_ODTOPENDRT "ODTOpenDRT"
#define PLUGIN_MAJOR_NATRON_ODTOPENDRT 1

#define kODTOpenDRTParamLookPreset "lookPreset"
#define kODTOpenDRTParamCurrentLook "currentLook"
#define kODTOpenDRTParamTonescalePreset "tonescalePreset"
#define kODTOpenDRTParamDisplayEncodingPreset "displayEncodingPreset"
#define kODTOpenDRTParamInputGamut "inputGamut"
#define kODTOpenDRTParamInputTransferFunction "inputTransferFunction"
#define kODTOpenDRTParamTonescaleOverlay "tonescaleOverlay"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kODTOpenDRTInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

/**
 * @brief OpenDRT, a picture formation from scene-linear (or camera log) RGB to a display
 * encoding, through OpenDRT::bake() and render(). Alpha is left as it is. The presets are
 * menus that write their values into the controls when picked, so the controls alone define
 * the render.
 **/
struct ODTOpenDRTOp {
    struct Params {
        OpenDRT::Baked baked;
        // The output format's origin at render scale 1, which the overlay's pixel positions
        // are measured from.
        double formatX1;
        double formatY1;
    };

    // One knob per OpenDRT::Settings field, in the order of the node's control table.
    struct ControlKnob {
        KnobDoubleWPtr number;
        KnobBoolWPtr toggle;
        KnobChoiceWPtr menu;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_ODTOPENDRT,
        .label = "ODT OpenDRT",
        .description = "OpenDRT v1.1.0: a picture formation from scene-linear or camera log RGB to a display encoding, "
                       "with a tonescale, a creative white, purity compression, brilliance and hue shifts.\n"
                       "Set Input Gamut and Input Transfer Function to the footage, and the Display Encoding Preset to the display. "
                       "Picking a look, tonescale or display encoding preset writes its values into the controls, "
                       "which can then be adjusted.",
        .grouping = PLUGIN_GROUP_COLOR "/Transform",
        .majorVersion = PLUGIN_MAJOR_NATRON_ODTOPENDRT,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/ODTOpenDRT.png",
        .inputs = kODTOpenDRTInputs,
    };
    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::Premult, Stage::MaskMix, Stage::PassThroughUnprocessed },
        .layers = LayerPolicy::color(true, true, true, false),
        .op = OpKind::Point,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);
    Params bake(const KnobReader& reader) const;
    bool isIdentity(const Params& params,
                    const PassContext& context) const;
    void row(const Params& params,
             const PassContext& context,
             const RowIO& io) const;
    GpuOpRef gpu(const Params& params,
                 const PassContext& context) const;

    OpenDRT::Settings settings(const KnobReader& reader) const WARN_UNUSED_RETURN;

    std::vector<ControlKnob> controls;
    KnobChoiceWPtr lookPreset;
    KnobStringWPtr currentLook;
    KnobChoiceWPtr tonescalePreset;
    KnobChoiceWPtr displayEncodingPreset;
    EffectInstance* effect = nullptr;
};

static_assert(PointOp<ODTOpenDRTOp>);

class ODTOpenDRT
    : public ImageNode<ODTOpenDRTOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ODTOpenDRT(node);
    }

    explicit ODTOpenDRT(NodePtr node);

    virtual ~ODTOpenDRT();

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;

    /**
     * @brief The Params the op renders with at (time, view).
     **/
    ODTOpenDRTOp::Params bakeOpenDRT(double time,
                                     ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The op's CPU kernel over one row at render scale 1.
     **/
    void openDrtRow(const ODTOpenDRTOp::Params& params,
                    const RowIO& io) const;

    /**
     * @brief The op's CPU kernel over one row under context.
     **/
    void openDrtRow(const ODTOpenDRTOp::Params& params,
                    const PassContext& context,
                    const RowIO& io) const;

    /**
     * @brief The controls' values at (time, view).
     **/
    OpenDRT::Settings settingsAt(double time,
                                 ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Sets every control whose value differs from settings, each recorded for undo first.
     **/
    void writeSettings(const OpenDRT::Settings& settings);

    /**
     * @brief The Current Look label for the look picked last and the controls' values: the
     * look's name, followed by " (edited)" once a control the look sets holds another value.
     **/
    static std::string currentLookText(OpenDRT::LookPreset look,
                                       const OpenDRT::Settings& settings) WARN_UNUSED_RETURN;

private:
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    // Whether a change of reason is an edit to act on, rather than a load, a restore, an undo
    // or redo, or a time change.
    bool isEdit(ValueChangedReasonEnum reason,
                bool originatedFromMainThread) const WARN_UNUSED_RETURN;

    OpenDRT::LookPreset pickedLook() const WARN_UNUSED_RETURN;

    void refreshCurrentLook(double time);

    bool _applying;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Color_ODTOpenDRT_h
