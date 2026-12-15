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

#ifndef Engine_Nodes_Deep_DeepMerge_h
#define Engine_Nodes_Deep_DeepMerge_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPMERGE "DeepMerge"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepMergeInputs[] = {
    InputSpec { .label = "A", .kind = eDataKindDeep, .role = InputRole::Source, .optional = true },
    InputSpec { .label = "B", .kind = eDataKindDeep, .role = InputRole::Source, .optional = true },
};

/**
 * @brief Merges two deep inputs, A and B, one of two ways.
 *
 * Combine concatenates both inputs' samples into one pixel, sorted front-to-back but not
 * tidied: overlapping samples are left overlapping for whatever consumes them to tidy on demand,
 * so nothing is split or merged before it has to be. The output carries the union of the two
 * inputs' channels, a channel one input lacks reading as zero on that input's samples.
 *
 * Holdout keeps A's samples only, each attenuated by the transparency B accumulates in front of
 * it: an A sample behind a fully covering B sample goes to zero, one behind a half-transparent B sample
 * is halved, alpha included, since every channel is premultiplied. Where a B sample overlaps an
 * A sample the overlap is worked out with the OpenEXR "Interpreting Deep Pixels" split and merge
 * rules -- A's sample is cut at B's boundaries, the part of B in front of a piece attenuates it
 * in full and the part coincident with it by half -- which is what makes the result agree with
 * combining A and B and dropping B's colour. B's own colour never reaches the output.
 *
 * Holdout Output picks what holdout hands on: the held-out deep samples, the same samples
 * flattened into a flat image the way DeepToImage flattens them, or only the alpha of that flat
 * image. The two flat choices make this an image node, which is why the output kind follows the
 * knobs rather than staying the declared deep kind.
 **/
class DeepMerge
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPMERGE,
        .label = "DeepMerge",
        .description = "Merge two deep inputs. Combine puts both inputs' samples into one "
                       "deep pixel, sorted front-to-back and left untidied; Holdout keeps A's "
                       "samples, each attenuated by the transparency B accumulates in front of "
                       "it, and drops B's colour. Holdout Output hands the held-out samples on "
                       "as deep data, flattened into an image, or as the alpha of that image alone.",
        .grouping = PLUGIN_GROUP_DEEP_MERGE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-merge.svg",
        .isWriter = false,
        .outputKind = eDataKindDeep,
        .inputs = kDeepMergeInputs,
        .mainInput = 1,
    };

    enum OperationEnum {
        eOperationCombine = 0,
        eOperationHoldout
    };

    enum HoldoutOutputEnum {
        eHoldoutOutputDeep = 0,
        eHoldoutOutputFlattened,
        eHoldoutOutputMatte
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepMerge(node);
    }

    explicit DeepMerge(NodePtr node)
        : NativeEffectBase(node)
        , _operation()
        , _holdoutOutput()
        , _outputsFlatImageKnown(false)
    {
    }

    virtual DataKindEnum getOutputDataKind() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool producesMetadataLayerImplicitly() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual EffectInstance::PassThroughEnum isPassThroughForNonRenderedLayers() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The host reads this once, when the node is created, so it cannot follow Holdout Output.
    // The flat outputs need it: every render() call pulls both deep inputs over its own window,
    // and splitting one frame's window across threads would have each re-render them in turn.
    // The deep output never consults it.
    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eRenderSafetyFullySafe;
    }

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;
    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;

    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getDeepLayers(double time,
                               ViewIdx view,
                               std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    OperationEnum getOperation() const WARN_UNUSED_RETURN;

    /**
     * @brief Holdout Output's choice when the operation is Holdout, the deep output otherwise.
     **/
    HoldoutOutputEnum getHoldoutOutput() const WARN_UNUSED_RETURN;

    bool outputsFlatImage() const WARN_UNUSED_RETURN
    {
        return getHoldoutOutput() != eHoldoutOutputDeep;
    }

    void refreshHoldoutOutputState();

    StatusEnum pullDeepInput(const RenderActionArgs& args,
                             int inputNb,
                             DeepImagePtr* image) WARN_UNUSED_RETURN;

    StatusEnum renderCombine(const DeepRenderActionArgs& args,
                             const DeepImagePtr& a,
                             const DeepImagePtr& b) WARN_UNUSED_RETURN;

    StatusEnum renderHoldout(const DeepRenderActionArgs& args,
                             const DeepImagePtr& a,
                             const DeepImagePtr& b,
                             bool alphaOnly) WARN_UNUSED_RETURN;

    KnobChoiceWPtr _operation;
    KnobChoiceWPtr _holdoutOutput;

    // The output kind the graph was last told about, set and read on the main thread only.
    bool _outputsFlatImageKnown;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepMerge_h
