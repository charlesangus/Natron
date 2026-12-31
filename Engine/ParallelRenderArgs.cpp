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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "ParallelRenderArgs.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <QCoreApplication>
#include <QDateTime>
#include <QStringList>
#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/Settings.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {

/**
 * @brief Layers asked of one frame/view at the mipmap level its consumer reads it at.
 **/
struct PlanesRequest {
    NodePtr node;
    double time = 0.;
    ViewIdx view;
    unsigned int mipmapLevel = 0;
    U64 contextKey = 0;
    std::list<ImageLayerDesc> comps;
};

/**
 * @brief Queues on pending the layers of added that the effect of request passes through rather than produces, asked
 * of its pass-through input at the pass-through time and view and at request's mipmap level, where renderRoI() fetches
 * them, so its task renders the layer and the fetch finds it in the frame store.
 * A target that needs nothing from that input has no edge to it, yet renderRoI() still pulls the layer from it, so the
 * edge is added here when the input's frame/view was walked over the target's whole RoI: the pull becomes planned.
 * Only a requested layer that resolves to a pass-through adds one, so a graph that passes nothing through is unchanged.
 **/
void
queuePassThroughPlanes(FrameRequestMap& requests,
                       const PlanesRequest& request,
                       FrameViewRequest* target,
                       const std::list<ImageLayerDesc>& added,
                       std::vector<PlanesRequest>* pending)
{
    const EffectInstancePtr effect = request.node->getEffectInstance();
    FrameRequestMap::const_iterator nodeRequest = requests.find(NodeCtxKey(request.node, request.contextKey));
    if (!effect || (nodeRequest == requests.end()) || !nodeRequest->second) {
        return;
    }
    EffectInstance::ComponentsNeededMap neededComps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime = 0.;
    int passThroughView = 0;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInput = -1;
    effect->getComponentsNeededAndProduced_public(nodeRequest->second->nodeHash, request.time, request.view, &neededComps, &passThroughLayers, &passThroughTime,
                                                  &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
    // renderRoI() returns no plane at all from an effect that declares no output layers.
    const EffectInstance::ComponentsNeededMap::const_iterator produced = neededComps.find(-1);
    const EffectInstancePtr input = (passThroughInput >= 0) ? effect->getInput(passThroughInput) : EffectInstancePtr();
    if ((produced == neededComps.end()) || passThroughLayers.empty() || !input) {
        return;
    }

    PlanesRequest passed;
    passed.node = input->getNode();
    passed.time = passThroughTime;
    passed.view = ViewIdx(passThroughView);
    passed.mipmapLevel = request.mipmapLevel;
    passed.contextKey = restrictContextToNode(nodeRequest->second->context, passed.node, 0);
    for (const ImageLayerDesc& layer : added) {
        if (ImageLayerDesc::findEquivalentLayer(layer, produced->second.begin(), produced->second.end()) != produced->second.end()) {
            continue;
        }
        const std::list<ImageLayerDesc>::const_iterator found = ImageLayerDesc::findEquivalentLayer(layer, passThroughLayers.cbegin(), passThroughLayers.cend());
        if (found != passThroughLayers.cend()) {
            passed.comps.push_back(*found);
        }
    }
    if (passed.comps.empty()) {
        return;
    }

    bool walked = false;
    for (const FrameViewRequest::TaskEdge& edge : target->dependencies) {
        if ((edge.inputNb == passThroughInput) && (edge.time == passed.time) && (edge.view == passed.view) && (edge.contextKey == passed.contextKey) && (edge.node.lock() == passed.node)) {
            // An edge at another level is a task the fetch does not read, and a second task at this level would
            // render the input twice, so the pull stays as it was.
            if (edge.mipmapLevel != passed.mipmapLevel) {
                return;
            }
            walked = true;
            break;
        }
    }
    if (!walked) {
        FrameViewRequest* inputRequest = requests.findFrameViewRequest(NodeCtxKey(passed.node, passed.contextKey), passed.time, passed.view);
        if (!inputRequest || inputRequest->finalData.finalPixelRoI.isNull() || !inputRequest->finalData.finalPixelRoI.contains(target->finalData.finalPixelRoI)) {
            return;
        }
        // Every dependency must stay numbered before its consumer.
        if ((inputRequest->dfsPostOrder == -1) || (target->dfsPostOrder == -1) || (inputRequest->dfsPostOrder >= target->dfsPostOrder)) {
            return;
        }
        FrameViewRequest::TaskEdge edge;
        edge.node = passed.node;
        edge.time = passed.time;
        edge.view = passed.view;
        edge.mipmapLevel = passed.mipmapLevel;
        edge.inputNb = passThroughInput;
        edge.contextKey = passed.contextKey;
        target->dependencies.push_back(edge);
        ++inputRequest->consumers;
    }

    pending->push_back(std::move(passed));
} // queuePassThroughPlanes

} // namespace

static void
mergeRequestedComponents(FrameRequestMap& requests,
                         const NodePtr& node,
                         U64 contextKey,
                         double time,
                         ViewIdx view,
                         unsigned int mipmapLevel,
                         const std::list<ImageLayerDesc>& comps)
{
    std::vector<PlanesRequest> pending(1);
    pending.front().node = node;
    pending.front().contextKey = contextKey;
    pending.front().time = time;
    pending.front().view = view;
    pending.front().mipmapLevel = mipmapLevel;
    pending.front().comps = comps;

    // Targets already hold everything their identity source or pass-through consumer held, so a walk stops once
    // nothing is new.
    while (!pending.empty()) {
        const PlanesRequest request = std::move(pending.back());
        pending.pop_back();
        FrameViewRequest* target = request.node ? requests.findFrameViewRequest(NodeCtxKey(request.node, request.contextKey), request.time, request.view) : 0;
        if (!target) {
            continue;
        }
        std::list<ImageLayerDesc> added;
        for (const ImageLayerDesc& layer : request.comps) {
            if (std::find(target->componentsRequested.begin(), target->componentsRequested.end(), layer) == target->componentsRequested.end()) {
                target->componentsRequested.push_back(layer);
                added.push_back(layer);
            }
        }
        if (added.empty()) {
            continue;
        }
        if (target->globalData.isIdentity) {
            if (target->dependencies.empty()) {
                continue;
            }
            // An identity frame/view renders nothing itself, so whatever is requested from it is requested from its
            // alias target.
            const FrameViewRequest::TaskEdge& alias = target->dependencies.front();
            PlanesRequest aliased;
            aliased.node = alias.node.lock();
            aliased.time = alias.time;
            aliased.view = alias.view;
            aliased.mipmapLevel = alias.mipmapLevel;
            aliased.contextKey = alias.contextKey;
            aliased.comps = request.comps;
            pending.push_back(std::move(aliased));
            continue;
        }
        queuePassThroughPlanes(requests, request, target, added, &pending);
    }
} // mergeRequestedComponents

static void
addTaskEdge(FrameRequestMap& requests,
            FrameViewRequest* consumer,
            const NodePtr& inputNode,
            U64 inputContextKey,
            double inputTime,
            ViewIdx inputView,
            unsigned int mipmapLevel,
            int inputNb,
            const std::list<ImageLayerDesc>& comps)
{
    FrameViewRequest* input = requests.findFrameViewRequest(NodeCtxKey(inputNode, inputContextKey), inputTime, inputView);

    if (!consumer || !input) {
        return;
    }

    // A consumer whose RoI grows is walked again and makes the same calls, which must not count twice.
    bool alreadyThere = false;
    for (std::vector<FrameViewRequest::TaskEdge>::const_iterator it = consumer->dependencies.begin(); it != consumer->dependencies.end(); ++it) {
        if ((it->time == inputTime) && (it->view == inputView) && (it->mipmapLevel == mipmapLevel) && (it->inputNb == inputNb) && (it->contextKey == inputContextKey) && (it->node.lock() == inputNode)) {
            alreadyThere = true;
            break;
        }
    }
    if (!alreadyThere) {
        FrameViewRequest::TaskEdge edge;
        edge.node = inputNode;
        edge.time = inputTime;
        edge.view = inputView;
        edge.mipmapLevel = mipmapLevel;
        edge.inputNb = inputNb;
        edge.contextKey = inputContextKey;
        consumer->dependencies.push_back(edge);
        ++input->consumers;
    }

    mergeRequestedComponents(requests, inputNode, inputContextKey, inputTime, inputView, mipmapLevel, comps);
}

static void
assignDfsPostOrder(FrameRequestMap& requests,
                   FrameViewRequest* fvRequest)
{
    if (fvRequest->dfsPostOrder == -1) {
        fvRequest->dfsPostOrder = requests.nextDfsPostOrder++;
    }
}

/// Keyed by the effect each input resolves to once transform reroutes are applied and by the input number, so an
/// effect feeding two inputs of the same node, such as its source and its mask, is two entries.
typedef std::map<std::pair<EffectInstancePtr, /*inputNb*/ int>, FrameRangesMap> PreRenderFrames;

static void
collectPreRenderFrames(const NodePtr& node,
                       const FramesNeededMap& framesNeeded,
                       const InputMatrixMapPtr& reroutesMap,
                       double time,
                       ViewIdx view,
                       bool includeRotoPaintTree,
                       PreRenderFrames* framesToRender)
{
    EffectInstancePtr effect = node->getEffectInstance();

    for (FramesNeededMap::const_iterator it = framesNeeded.begin(); it != framesNeeded.end(); ++it) {
        int inputNb = it->first;
        bool inputIsMask = effect->isInputMask(inputNb);
        ImageLayerDesc maskComps;
        int channelForAlphaInput;
        if ( !effect->isMaskEnabled(inputNb) ) {
            continue;
        }

        std::list<ImageLayerDesc> availableLayers;
        effect->getAvailableLayers(time, view, inputNb, &availableLayers);

        channelForAlphaInput = effect->getMaskChannel(inputNb, availableLayers, &maskComps);

        //No mask
        if ( inputIsMask && ( (channelForAlphaInput == -1) || (maskComps.getNumComponents() == 0) ) ) {
            continue;
        }

        //Redirect for transforms if needed
        EffectInstancePtr inputEffect;
        if (reroutesMap) {
            InputMatrixMap::const_iterator foundReroute = reroutesMap->find(inputNb);
            if ( foundReroute != reroutesMap->end() ) {
                inputEffect = foundReroute->second.newInputEffect->getInput(foundReroute->second.newInputNbToFetchFrom);
            }
        }

        if (!inputEffect) {
            inputEffect = effect->getInput(inputNb);
        }

        //Never pre-render the mask if we are rendering a node of the rotopaint tree
        if ( node->getAttachedRotoItem() && inputEffect && inputEffect->isRotoPaintNode() ) {
            continue;
        }

        if (inputEffect) {
            (*framesToRender)[std::make_pair(inputEffect, inputNb)] = it->second;
        }
    }

    // The render pass does not pre-render the internal rotopaint tree: RotoPaint::render pulls it with getImage()
    // on the bottom Merge. Only the request pass walks it, as inputNb -1.
    if (includeRotoPaintTree && node->isRotoPaintingNode()) {
        NodePtr btmMerge = effect->getNode()->getRotoContext()->getRotoPaintBottomMergeNode();
        if (btmMerge) {
            FrameRangesMap frames;
            std::vector<OfxRangeD> vec;
            OfxRangeD r;
            r.min = r.max = time;
            vec.push_back(r);
            frames[view] = vec;
            (*framesToRender)[std::make_pair(btmMerge->getEffectInstance(), -1)] = frames;
        }
    }
}

EffectInstance::RenderRoIRetCode
EffectInstance::treeRecurseFunctor(const NodePtr& node,
                                   const FramesNeededMap& framesNeeded,
                                   const RoIMap& inputRois,
                                   const InputMatrixMapPtr& reroutesMap,
                                   StorageModeEnum renderStorageMode, // if the render of this node is in OpenGL
                                   unsigned int originalMipmapLevel,
                                   double time,
                                   ViewIdx view,
                                   EffectInstance::InputImagesMap* inputImages,
                                   const EffectInstance::ComponentsNeededMap* neededComps,
                                   bool useScaleOneInputs,
                                   bool byPassCache)
{
    EffectInstancePtr effect = node->getEffectInstance();

    PreRenderFrames framesToRender;
    collectPreRenderFrames(node, framesNeeded, reroutesMap, time, view, false /*includeRotoPaintTree*/, &framesToRender);

    const ParallelRenderArgsPtr effectArgs = effect->getFrameArgs();
    const RenderContextPtr effectContext = effectArgs ? effectArgs->context : RenderContextPtr();

    for (PreRenderFrames::const_iterator it = framesToRender.begin(); it != framesToRender.end(); ++it) {
        const EffectInstancePtr& inputEffect = it->first.first;

        int inputNb = it->first.second;

        if (effect->pullsInputInRender(inputNb, time, view, effectContext)) {
            continue;
        }

        // An input requested under several contexts is pulled by the render action, once per context
        // under an InputContextScope; one requested under a single other context is pre-rendered under it.
        std::vector<RenderContextPtr> inputContexts;
        std::unique_ptr<InputContextScope> inputContextScope;
        if (effect->getInputContexts(inputNb, time, view, effectContext, &inputContexts)) {
            if (inputContexts.size() != 1) {
                continue;
            }
            inputContextScope.reset(new InputContextScope(effect.get(), inputContexts.front()));
        }
        InputContextArgs inputContext(effect.get(), inputEffect);

        ImageList* inputImagesList = 0;
        {
            EffectInstance::InputImagesMap::iterator foundInputImages = inputImages->find(inputNb);
            if ( foundInputImages == inputImages->end() ) {
                std::pair<InputImagesMap::iterator, bool> ret = inputImages->insert( std::make_pair( inputNb, ImageList() ) );
                inputImagesList = &ret.first->second;
                assert(ret.second);
            }
        }

        ///What region are we interested in for this input effect ? (This is in Canonical coords)
        RectD roi;
        bool roiIsInRequestPass = false;
        ParallelRenderArgsPtr frameArgs = inputContext.args() ? inputContext.args() : inputEffect->getFrameArgs();
        if (frameArgs && frameArgs->request) {
            roiIsInRequestPass = true;
        }

        if (!roiIsInRequestPass) {
            RoIMap::const_iterator foundInputRoI = inputRois.find(inputEffect);
            if ( foundInputRoI == inputRois.end() ) {
                continue;
            }
            // It's OK to have an infinite RoI, since we intersect with the source RoD in the end,
            // and it actually happens quite often when composing Transforms,
            // see getInputsRoIsFunctor(),
            // which calls transformInputRois(),
            // which calls Transform::transformRegionFromRoD(),
            // which calls Transform::transformRegionFromPoints(),
            // which sets the input RoI to infinite.
            /*
            if ( foundInputRoI->second.isInfinite() ) {
                effect->setPersistentMessage( eMessageTypeError, tr("%1 asked for an infinite region of interest upstream.").arg( QString::fromUtf8( node->getScriptName_mt_safe().c_str() ) ).toStdString() );

                return EffectInstance::eRenderRoIRetCodeFailed;
            }
            */

            if ( foundInputRoI->second.isNull() ) {
                continue;
            }
            roi = foundInputRoI->second;
        }

        ///There cannot be frames needed without components needed.
        const std::list<ImageLayerDesc>* compsNeeded = 0;

        if (neededComps) {
            EffectInstance::ComponentsNeededMap::const_iterator foundCompsNeeded = neededComps->find(inputNb);
            if (foundCompsNeeded != neededComps->end()) {
                compsNeeded = &foundCompsNeeded->second;
            } else {
                continue;
            }
        }

        // An unplanned region is the consumer's canonical one, read at the consumer's clip ratio as
        // getImage() reads it; a source a concatenated transform reroutes to is read at its own.
        const bool rerouted = inputEffect != effect->getInput(inputNb);
        const NodeMetadataConstPtr clipMetadata = effect->getRenderMetadata(time, view);
        double clipPar = clipMetadata ? clipMetadata->getPixelAspectRatio(inputNb) : 1.;

        // The input's metadata, read below for the depth to pull it at, is the one of the context
        // it is pulled under.
        inputContext.install();
        if (rerouted) {
            const NodeMetadataConstPtr sourceMetadata = inputEffect->getRenderMetadata(time, view);
            if (sourceMetadata) {
                clipPar = sourceMetadata->getPixelAspectRatio(-1);
            }
        }

        {
            assert(inputNb != -1); //< see getInputNumber

            ///For all views requested in input
            for (FrameRangesMap::const_iterator viewIt = it->second.begin(); viewIt != it->second.end(); ++viewIt) {
                ///For all frames in this view
                for (U32 range = 0; range < viewIt->second.size(); ++range) {
                    int nbFramesPreFetched = 0;

                    // A range with fractional bounds is read anywhere within it, so only whole-frame ranges and single
                    // times are rendered ahead.
                    if (isPlannedRange(viewIt->second[range])) {
                        for (double f = viewIt->second[range].min;
                             f <= viewIt->second[range].max && nbFramesPreFetched < NATRON_MAX_FRAMES_NEEDED_PRE_FETCHING;
                             f += 1.) {
                            /// Render the input image with the bit depth of its preference, at the frame read
                            const NodeMetadataConstPtr inputMetadata = inputEffect->getRenderMetadata(f, viewIt->first);
                            ImageBitDepthEnum inputPrefDepth = inputMetadata->getBitDepth(-1);

                            if (!compsNeeded || compsNeeded->empty()) {
                                continue;
                            }

                            const bool roiIsPlanned = roiIsInRequestPass && frameArgs->request->getFrameViewRequest(f, viewIt->first);
                            if (roiIsInRequestPass && !roiIsPlanned) {
                                // The request planned this input under this context at other frames only, as for a Feedback
                                // iteration a time offset in the body moves. Left to the render action, the input would be
                                // pulled from inside it, and a chain it drives would render this same effect again.
                                const RoIMap::const_iterator ownRoI = inputRois.find(inputEffect);
                                roi = (ownRoI != inputRois.end()) ? ownRoI->second : RectD();
                            }

                            // The planned RoI is what every rect of the frame reads together, so the rect being rendered
                            // has to be asked: its own RoI may not reach an input a plan left out for it.
                            if (roiIsInRequestPass && !inputRois.empty()) {
                                const FrameViewRequest* inputRequest = frameArgs->request->getFrameViewRequest(f, viewIt->first);
                                if (inputRequest && inputRoIMissesRoD(inputRois, inputEffect, inputRequest->globalData.rod)) {
                                    continue;
                                }
                            }

                            const unsigned int upstreamMipmapLevel = useScaleOneInputs ? 0 : originalMipmapLevel;
                            const RenderScale upstreamScale = useScaleOneInputs ? RenderScale::identity : RenderScale::fromMipmapLevel(originalMipmapLevel);
                            RectI inputRoIPixelCoords;
                            if (!roiIsPlanned || !frameArgs->request->getFrameViewPixelRoI(f, viewIt->first, upstreamMipmapLevel, &inputRoIPixelCoords)) {
                                inputRoIPixelCoords = roi.toPixelEnclosing(upstreamMipmapLevel, clipPar);
                            }

                            std::map<ImageLayerDesc, ImagePtr> inputImgs;
                            {
                                std::unique_ptr<EffectInstance::RenderRoIArgs> renderArgs;
                                renderArgs.reset(new EffectInstance::RenderRoIArgs(f, //< time
                                                                                   upstreamScale, //< scale
                                                                                   upstreamMipmapLevel, //< mipmapLevel (redundant with the scale)
                                                                                   viewIt->first, //< view
                                                                                   byPassCache,
                                                                                   inputRoIPixelCoords, //< roi in pixel coordinates
                                                                                   RectD(), // < did we precompute any RoD to speed-up the call ?
                                                                                   *compsNeeded, //< requested comps
                                                                                   inputPrefDepth,
                                                                                   false,
                                                                                   effect.get(),
                                                                                   renderStorageMode /*returnStorage*/,
                                                                                   time /*callerRenderTime*/));

                                EffectInstance::RenderRoIRetCode ret;
                                bool freshInput = false;
                                ret = EffectInstance::renderInputOrTakeFromStore(inputEffect, inputNb, renderArgs.get(), &inputImgs, effect.get(), &inputContext, &freshInput); //< requested bitdepth
                                if (ret != EffectInstance::eRenderRoIRetCodeOk) {
                                    return ret;
                                }
                                // An input the cache served lights no edge: nothing ran upstream for this render.
                                if (freshInput) {
                                    node->noteInputExecution(inputNb);
                                }
                            }
                            for (std::map<ImageLayerDesc, ImagePtr>::iterator it3 = inputImgs.begin(); it3 != inputImgs.end(); ++it3) {
                                if (inputImagesList && it3->second) {
                                    inputImagesList->push_back(it3->second);
                                }
                            }

                            if (effect->aborted()) {
                                return EffectInstance::eRenderRoIRetCodeAborted;
                            }

                            if (!inputImgs.empty()) {
                                ++nbFramesPreFetched;
                            }
                        } // for all frames
                    }
                } // for all ranges
            } // for all views
        }
    } // for all inputs
    return EffectInstance::eRenderRoIRetCodeOk;
} // EffectInstance::treeRecurseFunctor

RectD
levelZeroCanonicalWindow(const RectI& pixel,
                         double par)
{
    RectD ret = pixel.toCanonical_noClipping(0, par);

    if (pixel.x1 <= kOfxFlagInfiniteMin) {
        ret.x1 = kOfxFlagInfiniteMin;
    }
    if (pixel.y1 <= kOfxFlagInfiniteMin) {
        ret.y1 = kOfxFlagInfiniteMin;
    }
    if (pixel.x2 >= kOfxFlagInfiniteMax) {
        ret.x2 = kOfxFlagInfiniteMax;
    }
    if (pixel.y2 >= kOfxFlagInfiniteMax) {
        ret.y2 = kOfxFlagInfiniteMax;
    }

    return ret;
}

namespace {

/**
 * @brief One step of the request pass. A visit is one RoI request on a frame/view. The other kinds are work the
 * requesting frame/view does once the visit pushed just above them has walked everything upstream of it, so edges,
 * consumer counts, components and post-order numbers come out as they would from a depth-first recursion.
 * A warm item caches one node's RoD at a frame/view and mipmap level, and its needed components at that frame/view,
 * once its own inputs' are cached, so that no RoD query nor layer resolution (both of whose defaults recurse into the
 * inputs' results) goes more than one node deep.
 **/
struct RequestPassItem {
    enum KindEnum {
        eKindVisit,
        eKindInputEdge,
        eKindInputComponents,
        eKindIdentityEdge,
        eKindFinish,
        eKindWarmRoD
    };

    KindEnum kind = eKindVisit;
    NodePtr node;
    double time = 0.;
    ViewIdx view;
    unsigned int mipmapLevel = 0;
    RectD roi;
    FrameViewRequest* consumer = 0;
    int inputNb = -1;
    std::shared_ptr<const std::list<ImageLayerDesc>> comps;

    // The context node is visited under, restricted to what its output can read, and its hash.
    RenderContextPtr context;
    U64 contextKey = 0;

    // The pixel aspect ratio roi is read at on the visited node's grid; 0 reads it at the node's own ratio.
    double readPar = 0.;
};

int
saturatedPixelCoordinate(double v)
{
    if (v <= kOfxFlagInfiniteMin) {
        return kOfxFlagInfiniteMin;
    }
    if (v >= kOfxFlagInfiniteMax) {
        return kOfxFlagInfiniteMax;
    }

    return (int)v;
}

/**
 * @brief The pixels roi covers at mipmap level 0 and pixel aspect par, as RectD::toPixelEnclosing() computes them,
 * except that a side of roi at the infinite flag stays at it and a side past the int range saturates to the flag.
 **/
RectI
levelZeroPixelRoI(const RectD& roi,
                  double par)
{
    RectI ret;

    ret.x1 = (roi.x1 <= kOfxFlagInfiniteMin) ? kOfxFlagInfiniteMin : saturatedPixelCoordinate(std::floor(roi.x1 / par));
    ret.y1 = (roi.y1 <= kOfxFlagInfiniteMin) ? kOfxFlagInfiniteMin : saturatedPixelCoordinate(std::floor(roi.y1));
    ret.x2 = (roi.x2 >= kOfxFlagInfiniteMax) ? kOfxFlagInfiniteMax : saturatedPixelCoordinate(std::ceil(roi.x2 / par));
    ret.y2 = (roi.y2 >= kOfxFlagInfiniteMax) ? kOfxFlagInfiniteMax : saturatedPixelCoordinate(std::ceil(roi.y2));

    return ret;
}

/**
 * @brief A visit of node under context, which it restricts to what node's output can read.
 **/
RequestPassItem
makeVisitItem(const NodePtr& node,
              const RenderContextPtr& context,
              double time,
              ViewIdx view,
              unsigned int mipmapLevel,
              const RectD& roi)
{
    RequestPassItem item;

    item.kind = RequestPassItem::eKindVisit;
    item.node = node;
    item.time = time;
    item.view = view;
    item.mipmapLevel = mipmapLevel;
    item.roi = roi;
    item.contextKey = restrictContextToNode(context, node, &item.context);

    return item;
}

/**
 * @brief The RoD cache keys the pass has already checked or scheduled: effect, time, view, mipmap level and the
 * context key the effect answers under.
 **/
typedef std::set<std::tuple<const EffectInstance*, double, int, unsigned int, U64>> WarmedRoDSet;

/**
 * @brief Collects a warm item for each input frame/view the effect needs at time/view whose components (unless
 * rodOnly) are not cached, or whose RoD at the level the effect's own RoD query at rodMipmapLevel forwards to its
 * inputs is not known, skipping keys already in warmed when it is set.
 **/
void
collectInputRoDWarmItems(const EffectInstancePtr& effect,
                         U64 hash,
                         double time,
                         ViewIdx view,
                         unsigned int framesNeededMipmapLevel,
                         unsigned int rodMipmapLevel,
                         WarmedRoDSet* warmed,
                         std::vector<RequestPassItem>* warmItems,
                         bool rodOnly = false)
{
    const FramesNeededMap framesNeeded = effect->getFramesNeeded_public(hash, time, view, framesNeededMipmapLevel);
    // getRegionOfDefinition_public runs the action at scale 1 for effects without render scale support.
    const unsigned int inputLevel = (effect->supportsRenderScaleMaybe() == EffectInstance::eSupportsNo) ? 0 : rodMipmapLevel;
    const RenderScale inputScale = RenderScale::fromMipmapLevel(inputLevel);
    // The inputs answer the effect's queries under the context its actions answer for.
    RenderContextPtr acting;
    if (renderContextsInUse()) {
        ActionContextScope::current(&acting);
    }

    for (FramesNeededMap::const_iterator it = framesNeeded.begin(); it != framesNeeded.end(); ++it) {
        const EffectInstancePtr input = effect->getInput(it->first);
        if (!input) {
            continue;
        }
        for (FrameRangesMap::const_iterator viewIt = it->second.begin(); viewIt != it->second.end(); ++viewIt) {
            for (std::vector<RangeD>::const_iterator range = viewIt->second.begin(); range != viewIt->second.end(); ++range) {
                if (!isPlannedRange(*range)) {
                    continue;
                }
                for (double f = range->min; f <= range->max; f += 1.) {
                    // Clips query the nearest enabled node upstream, with its own render hash.
                    const EffectInstancePtr target = input->getNearestNonDisabled(f);
                    if (!target) {
                        continue;
                    }
                    RenderContextPtr targetContext;
                    const U64 targetKey = acting ? restrictContextToNode(acting, target->getNode(), &targetContext) : 0;
                    if (warmed && !warmed->insert(std::make_tuple(target.get(), f, viewIt->first.value(), inputLevel, targetKey)).second) {
                        continue;
                    }
                    const U64 targetHash = target->getRenderHash();
                    if (target->isRegionOfDefinitionKnown(targetHash, f, inputScale, viewIt->first) && (rodOnly || target->hasComponentsNeededInCache(targetHash, f, viewIt->first))) {
                        continue;
                    }
                    RequestPassItem warmItem;
                    warmItem.kind = RequestPassItem::eKindWarmRoD;
                    warmItem.node = target->getNode();
                    warmItem.time = f;
                    warmItem.view = viewIt->first;
                    warmItem.mipmapLevel = inputLevel;
                    warmItem.context = targetContext;
                    warmItem.contextKey = targetKey;
                    warmItems->push_back(warmItem);
                }
            }
        }
    }
}

/**
 * @brief Pushes item back under the warm items when there are any, so it runs again once they have all completed.
 **/
bool
deferUnderWarmItems(const RequestPassItem& item,
                    std::vector<RequestPassItem>& warmItems,
                    std::vector<RequestPassItem>* stack)
{
    if (warmItems.empty()) {
        return false;
    }
    stack->push_back(item);
    stack->insert(stack->end(), std::make_move_iterator(warmItems.begin()), std::make_move_iterator(warmItems.end()));

    return true;
}

/**
 * @brief Computes the RoD of the item's effect and, unless rodOnly, its components, once its inputs' are known.
 **/
void
computeWarmItem(const RequestPassItem& item,
                bool rodOnly)
{
    const EffectInstancePtr effect = item.node->getEffectInstance();
    const utilityProfile::Span timed("request_pass_warm_rod", [&item]() { return item.node->getScriptName_mt_safe(); });
    // The effect answers under the context of the consumer that needs its RoD.
    ActionContextScope acting(item.contextKey != 0, item.context);
    const U64 hash = effect->getRenderHash();

    RectD rod;
    bool isProjectFormat = false;
    // A failure is known too, and the visit that needs this RoD reports it.
    ignore_result(effect->getRegionOfDefinition_public(hash, item.time, RenderScale::fromMipmapLevel(item.mipmapLevel), item.view, &rod, &isProjectFormat));
    if (rodOnly) {
        return;
    }

    // A consumer's isIdentity and layer queries read these through getPresentLayers, keyed on this effect's own hash.
    EffectInstance::ComponentsNeededMap comps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime = 0.;
    int passThroughView = 0;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInputNb = -1;
    effect->getComponentsNeededAndProduced_public(hash, item.time, item.view, &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInputNb);
}

void
warmRoDItem(const RequestPassItem& item,
            WarmedRoDSet* warmed,
            std::vector<RequestPassItem>* stack)
{
    std::vector<RequestPassItem> warmItems;
    {
        const EffectInstancePtr effect = item.node->getEffectInstance();
        ActionContextScope acting(item.contextKey != 0, item.context);
        collectInputRoDWarmItems(effect, effect->getRenderHash(), item.time, item.view, item.mipmapLevel, item.mipmapLevel, warmed, &warmItems);
    }
    if (deferUnderWarmItems(item, warmItems, stack)) {
        return;
    }
    computeWarmItem(item, false /*rodOnly*/);
}

/**
 * @brief Computes each of roots and every item upstream of them that collectInputRoDWarmItems finds missing, in
 * post-order: each once, and only after everything it reads, so each computation finds its inputs known and goes one
 * node deep.
 **/
void
warmUpstreamFirst(std::vector<RequestPassItem> roots,
                  bool rodOnly)
{
    const auto keyOf = [](const RequestPassItem& item) {
        return WarmedRoDSet::value_type(item.node->getEffectInstance().get(), item.time, item.view.value(), item.mipmapLevel, item.contextKey);
    };
    struct Entry {
        RequestPassItem item;
        bool expanded;
    };
    WarmedRoDSet reached;
    std::vector<Entry> stack;
    std::vector<RequestPassItem> inputs;

    for (std::vector<RequestPassItem>::iterator it = roots.begin(); it != roots.end(); ++it) {
        stack.push_back(Entry { std::move(*it), false });
    }
    while (!stack.empty()) {
        if (stack.back().expanded) {
            const RequestPassItem item = std::move(stack.back().item);
            stack.pop_back();
            computeWarmItem(item, rodOnly);
            continue;
        }
        const RequestPassItem item = stack.back().item;
        // Reached already, by an item computed before or, through a cycle only, by one this item is upstream of.
        if (!reached.insert(keyOf(item)).second) {
            stack.pop_back();
            continue;
        }
        stack.back().expanded = true;
        inputs.clear();
        {
            const EffectInstancePtr effect = item.node->getEffectInstance();
            ActionContextScope acting(item.contextKey != 0, item.context);
            collectInputRoDWarmItems(effect, effect->getRenderHash(), item.time, item.view, item.mipmapLevel, item.mipmapLevel, NULL, &inputs, rodOnly);
        }
        for (std::vector<RequestPassItem>::iterator it = inputs.begin(); it != inputs.end(); ++it) {
            stack.push_back(Entry { std::move(*it), false });
        }
    }
}

/**
 * @brief Whether the RoD of each non-mask input of effect at time, which the default RoD query reads, is known.
 **/
bool
directInputRegionsOfDefinitionKnown(EffectInstance* effect,
                                    double time,
                                    ViewIdx view,
                                    unsigned int mipmapLevel)
{
    const unsigned int inputLevel = (effect->supportsRenderScaleMaybe() == EffectInstance::eSupportsNo) ? 0 : mipmapLevel;
    const RenderScale inputScale = RenderScale::fromMipmapLevel(inputLevel);

    for (int i = 0; i < effect->getNInputs(); ++i) {
        if (effect->isInputMask(i)) {
            continue;
        }
        const EffectInstancePtr input = effect->getInput(i);
        const EffectInstancePtr target = input ? input->getNearestNonDisabled(time) : EffectInstancePtr();
        if (target && !target->isRegionOfDefinitionKnown(target->getRenderHash(), time, inputScale, view)) {
            return false;
        }
    }

    return true;
}

RequestPassItem
makeConsumerItem(RequestPassItem::KindEnum kind,
                 FrameViewRequest* consumer,
                 const NodePtr& inputNode,
                 U64 inputContextKey,
                 double inputTime,
                 ViewIdx inputView,
                 unsigned int mipmapLevel,
                 int inputNb)
{
    RequestPassItem item;

    item.kind = kind;
    item.consumer = consumer;
    item.node = inputNode;
    item.contextKey = inputContextKey;
    item.time = inputTime;
    item.view = inputView;
    item.mipmapLevel = mipmapLevel;
    item.inputNb = inputNb;

    return item;
}

/**
 * @brief The frame args the pass runs nodeRequest's actions under: a copy of the node's own args
 * carrying the entry's context and hash, made on the first visit of the entry. Null when the node
 * has no frame args.
 **/
ParallelRenderArgsPtr
passContextArgs(const EffectInstancePtr& effect,
                const NodeCtxKey& key,
                const NodeFrameRequest& nodeRequest,
                ContextFrameArgsMap* passArgs)
{
    ContextFrameArgsMap::iterator found = passArgs->find(key);

    if (found != passArgs->end()) {
        return found->second;
    }
    const ParallelRenderArgsPtr base = effect->getFrameArgs();
    if (!base) {
        return ParallelRenderArgsPtr();
    }
    ParallelRenderArgsPtr args = std::make_shared<ParallelRenderArgs>(*base);
    args->context = nodeRequest.context;
    args->contextKey = nodeRequest.contextKey;
    args->nodeHash = nodeRequest.nodeHash;
    args->request.reset();
    args->metadata.reset();
    passArgs->insert(std::make_pair(key, args));

    return args;
}

/**
 * @brief Records node as pulling an input under contexts of its own.
 **/
void
noteContextFanOut(FrameRequestMap& requests,
                  const NodePtr& node,
                  bool underEmptyContext)
{
    for (std::pair<NodePtr, bool>& fanOut : requests.contextFanOuts) {
        if (fanOut.first == node) {
            fanOut.second = fanOut.second || underEmptyContext;

            return;
        }
    }
    requests.contextFanOuts.push_back(std::make_pair(node, underEmptyContext));
}

/**
 * @brief A frame/view whose context requests marked afterConsumers wait until the walk has
 * reached it from every consumer it has.
 **/
struct DeferredContextRequest {
    NodePtr node;
    RenderContextPtr context;
    U64 contextKey = 0;
    double time = 0.;
    ViewIdx view;
    unsigned int mipmapLevel = 0;
    FrameViewRequest* fvRequest = 0;
};

struct DeferredContextRequests {
    // Planned last in, first out: a chain of them, each requesting the one before, is planned
    // from its last link down, each link once.
    std::vector<DeferredContextRequest> pending;
    std::set<const FrameViewRequest*> queued;
};

/**
 * @brief The visit and edge items of the requests of contextRequests whose afterConsumers is
 * afterConsumers, made by node's frame/view fvRequest under contextKey at time/view.
 **/
StatusEnum
appendContextRequestItems(const EffectInstancePtr& effect,
                          const NodePtr& node,
                          FrameViewRequest* fvRequest,
                          U64 contextKey,
                          double time,
                          ViewIdx view,
                          unsigned int upstreamMipmapLevel,
                          const std::vector<EffectInstance::ContextNodeRequest>& contextRequests,
                          bool afterConsumers,
                          std::vector<RequestPassItem>* items)
{
    for (const EffectInstance::ContextNodeRequest& contextRequest : contextRequests) {
        if ((contextRequest.afterConsumers != afterConsumers) || !contextRequest.node || !contextRequest.node->getEffectInstance() || contextRequest.roi.isNull()) {
            continue;
        }
        const RequestPassItem visit = makeVisitItem(contextRequest.node, contextRequest.context, contextRequest.time, contextRequest.view, upstreamMipmapLevel, contextRequest.roi);
        if ((contextRequest.node == node) && (visit.contextKey == contextKey) && (contextRequest.time == time) && (contextRequest.view == view)) {
            // The node would wait on its own output.
            effect->setPersistentMessage(eMessageTypeError, EffectInstance::tr("%1 requests its own output under the context it renders under.").arg(QString::fromUtf8(node->getScriptName_mt_safe().c_str())).toStdString());

            return eStatusFailed;
        }
        std::list<ImageLayerDesc> comps = contextRequest.comps;
        if (comps.empty()) {
            comps.push_back(ImageLayerDesc::getRGBAComponents());
        }
        items->push_back(visit);
        RequestPassItem consumerItem = makeConsumerItem(RequestPassItem::eKindInputEdge, fvRequest, contextRequest.node, visit.contextKey, contextRequest.time, contextRequest.view, upstreamMipmapLevel,
                                                        FrameViewRequest::TaskEdge::kContextRequestInputNb);
        consumerItem.comps = std::make_shared<std::list<ImageLayerDesc>>(std::move(comps));
        items->push_back(consumerItem);
    }

    return eStatusOK;
}

/**
 * @brief Plans the deferred requests of request, asked again for the whole region its consumers
 * request by now.
 **/
StatusEnum
planDeferredContextRequests(const DeferredContextRequest& request,
                            FrameRequestMap& requests,
                            ContextFrameArgsMap* passArgs,
                            std::vector<RequestPassItem>* stack)
{
    const EffectInstancePtr effect = request.node ? request.node->getEffectInstance() : EffectInstancePtr();
    const NodeCtxKey nodeKey(request.node, request.contextKey);
    FrameRequestMap::iterator found = requests.find(nodeKey);

    if (!effect || (found == requests.end()) || !found->second) {
        return eStatusOK;
    }
    ContextFrameArgsScope contextScope;
    if (request.contextKey != 0) {
        contextScope.install(effect, passContextArgs(effect, nodeKey, *found->second, passArgs));
    }
    std::vector<EffectInstance::ContextNodeRequest> contextRequests;
    effect->getContextNodeRequests(request.time, request.view, request.context, request.fvRequest->finalData.actionWindow, &contextRequests);
    std::vector<RequestPassItem> items;
    if (appendContextRequestItems(effect, request.node, request.fvRequest, request.contextKey, request.time, request.view, request.mipmapLevel, contextRequests, true, &items) == eStatusFailed) {
        return eStatusFailed;
    }
    stack->insert(stack->end(), std::make_move_iterator(items.rbegin()), std::make_move_iterator(items.rend()));

    return eStatusOK;
}

// Appends to pieces up to four disjoint rectangles covering a less b.
void
appendRectDifference(const RectI& a,
                     const RectI& b,
                     std::vector<RectI>* pieces)
{
    if (a.isNull()) {
        return;
    }
    const RectI cut = a.intersect(b);
    if (cut.isNull()) {
        pieces->push_back(a);

        return;
    }
    const RectI candidates[] = {
        RectI(a.x1, a.y1, a.x2, cut.y1),
        RectI(a.x1, cut.y2, a.x2, a.y2),
        RectI(a.x1, cut.y1, cut.x1, cut.y2),
        RectI(cut.x2, cut.y1, a.x2, cut.y2),
    };
    for (const RectI& piece : candidates) {
        if (!piece.isNull()) {
            pieces->push_back(piece);
        }
    }
}

StatusEnum
visitRequestPassItem(bool useTransforms,
                     const RequestPassItem& item,
                     FrameRequestMap& requests,
                     WarmedRoDSet* warmed,
                     ContextFrameArgsMap* passArgs,
                     DeferredContextRequests* deferred,
                     std::vector<RequestPassItem>* stack,
                     std::vector<RequestPassNewWork>* newWork)
{
    const NodePtr& node = item.node;
    const double time = item.time;
    const ViewIdx view = item.view;
    const unsigned int originalMipmapLevel = item.mipmapLevel;
    NodeFrameRequestPtr nodeRequest;
    EffectInstancePtr effect = node->getEffectInstance();
    const auto nodeName = [&node]() { return node->getScriptName_mt_safe(); };
    const utilityProfile::Span timedVisit("request_pass_visit", nodeName);

    assert(effect);

    if (effect->supportsRenderScaleMaybe() == EffectInstance::eSupportsMaybe) {
        /*
           If this flag was not set already that means it probably failed all calls to getRegionOfDefinition.
           We safely fail here
         */
        return eStatusFailed;
    }
    assert(effect->supportsRenderScaleMaybe() == EffectInstance::eSupportsNo ||
           effect->supportsRenderScaleMaybe() == EffectInstance::eSupportsYes);
    bool supportsRs = effect->supportsRenderScale();
    unsigned int mappedLevel = supportsRs ? originalMipmapLevel : 0;
    const NodeCtxKey nodeKey(node, item.contextKey);
    FrameRequestMap::iterator foundNode = requests.find(nodeKey);
    if ( foundNode != requests.end() ) {
        nodeRequest = foundNode->second;
    } else {
        ///Setup global data for the node for the whole frame render

        NodeFrameRequestPtr tmp = std::make_shared<NodeFrameRequest>();
        tmp->mappedScale = RenderScale::fromMipmapLevel(mappedLevel);
        tmp->context = item.context;
        tmp->contextKey = item.contextKey;
        tmp->nodeHash = mixRenderContextKey(effect->getRenderHash(), item.contextKey);
        if ((item.contextKey != 0) && !requests.contextArgs) {
            requests.contextArgs = std::make_shared<ContextFrameArgsMap>();
        }
        if (item.contextKey != 0) {
            // The node's actions run under each of its contexts this frame: room for the results of
            // each, so they do not evict one another before the frame is done.
            int& reserved = requests.reservedActionsCacheStates[node.get()];
            if (reserved < kContextCountWarningThreshold) {
                ++reserved;
                tmp->actionsCacheReservation = effect->reserveActionsCacheState();
            }
        }

        std::pair<FrameRequestMap::iterator, bool> ret = requests.insert(std::make_pair(nodeKey, tmp));
        assert(ret.second);
        nodeRequest = ret.first->second;
    }
    assert(nodeRequest);

    // Under a nonzero context key, the node's actions (metadata, identity, RoD, frames and regions
    // needed) answer for the context it is visited under, as its render will.
    ContextFrameArgsScope contextScope;
    if (item.contextKey != 0) {
        contextScope.install(effect, passContextArgs(effect, nodeKey, *nodeRequest, passArgs));
    }

    ///Okay now we concentrate on this particular frame/view pair

    FrameViewPair frameView;
    frameView.time = time;
    frameView.view = view;

    FrameViewRequest* fvRequest = 0;
    NodeFrameViewRequestData::iterator foundFrameView = nodeRequest->frames.find(frameView);
    NodeMetadataConstPtr renderMetadata;
    {
        const utilityProfile::Span timed("request_pass_metadata", nodeName);
        renderMetadata = effect->getRenderMetadata(time, view);
    }
    const double par = renderMetadata->getPixelAspectRatio(-1);
    EffectInstance::ViewInvarianceLevel viewInvariance = effect->isViewInvariant();

    // A consumer reads this node's pixels at its clip's ratio. The node's own actions answer for
    // those pixels in its own canonical coordinates; a window read at its own ratio is passed on
    // unconverted, so that same-ratio regions stay exactly as the consumer asked.
    const bool readAtOwnRatio = (item.readPar == 0.) || (item.readPar == par);
    const RectI pixelRenderWindow = levelZeroPixelRoI(item.roi, readAtOwnRatio ? par : item.readPar);
    const RectD unclippedRenderWindow = readAtOwnRatio ? item.roi : levelZeroCanonicalWindow(pixelRenderWindow, par);
    RectD canonicalRenderWindow = unclippedRenderWindow;

    if ( foundFrameView != nodeRequest->frames.end() ) {
        fvRequest = &foundFrameView->second;
        if (fvRequest->walking && renderContextsInUse()) {
            // Reached from what it depends on, through inputs and the nodes effects request under
            // contexts they name: it would wait on itself.
            effect->setPersistentMessage(eMessageTypeError, EffectInstance::tr("%1 depends on its own output at frame %2 through the contexts its upstream nodes request.").arg(QString::fromUtf8(node->getScriptName_mt_safe().c_str())).arg(time).toStdString());

            return eStatusFailed;
        }
    } else {
        ///Set up global data specific for this frame view, this is the first time it has been requested so far

        {
            std::vector<RequestPassItem> warmItems;
            collectInputRoDWarmItems(effect, nodeRequest->nodeHash, time, view, mappedLevel, nodeRequest->mappedScale.toMipmapLevel(), warmed, &warmItems);
            if (deferUnderWarmItems(item, warmItems, stack)) {
                return eStatusOK;
            }
        }

        fvRequest = &nodeRequest->frames[frameView];

        if (item.contextKey != 0) {
            // The snapshot the frame args of this entry carry, as the node's own args carry the
            // empty context's.
            const utilityProfile::Span timed("request_pass_metadata", nodeName);
            U64 metadataHash = 0;
            NodeMetadataConstPtr metadata = effect->getMetadata(time, view, &metadataHash);
            if (metadataHash == nodeRequest->nodeHash) {
                fvRequest->globalData.metadata = metadata;
            }
        }

        ///Check identity
        fvRequest->globalData.identityInputNb = -1;
        fvRequest->globalData.inputIdentityTime = 0.;
        fvRequest->globalData.identityView = view;

        const RectI identityRegionPixel = unclippedRenderWindow.toPixelEnclosing(mappedLevel, par);

        if ((view != 0) && (viewInvariance == EffectInstance::eViewInvarianceAllViewsInvariant)) {
            fvRequest->globalData.isIdentity = true;
            fvRequest->globalData.identityInputNb = -2;
            fvRequest->globalData.inputIdentityTime = time;
        } else {
            try {
                const utilityProfile::Span timed("request_pass_identity", nodeName);
                fvRequest->globalData.isIdentity = effect->isIdentity_public(true, nodeRequest->nodeHash, time, nodeRequest->mappedScale, identityRegionPixel, view, &fvRequest->globalData.inputIdentityTime, &fvRequest->globalData.identityView, &fvRequest->globalData.identityInputNb);
            } catch (...) {
                return eStatusFailed;
            }
        }

        /*
           Do NOT call getRegionOfDefinition on the identity time, if the plug-in returns an identity time different from
           this time, we expect that it handles getRegionOfDefinition itself correctly.
         */
        double rodTime = time; //fvRequest->globalData.isIdentity ? fvRequest->globalData.inputIdentityTime : time;
        ViewIdx rodView = view; //fvRequest->globalData.isIdentity ? fvRequest->globalData.identityView : view;

        ///Get the RoD
        StatusEnum stat;
        {
            const utilityProfile::Span timed("request_pass_rod", nodeName);
            stat = effect->getRegionOfDefinition_public(nodeRequest->nodeHash, rodTime, nodeRequest->mappedScale, rodView, &fvRequest->globalData.rod, &fvRequest->globalData.isProjectFormat);
        }
        //If failed it should have failed earlier
        if ( (stat == eStatusFailed) && !fvRequest->globalData.rod.isNull() ) {
            return stat;
        }


        ///Concatenate transforms if needed
        if (useTransforms) {
            fvRequest->globalData.transforms = std::make_shared<InputMatrixMap>();
//#pragma message WARN("TODO: can set draftRender properly here?")
            effect->tryConcatenateTransforms( time, /*draftRender=*/false, view, nodeRequest->mappedScale, fvRequest->globalData.transforms.get() );
        }

        ///Get the frame/views needed for this frame/view
        const utilityProfile::Span timedFrames("request_pass_frames_needed", nodeName);
        fvRequest->globalData.frameViewsNeeded = effect->getFramesNeeded_public(nodeRequest->nodeHash, time, view, mappedLevel);
    } // if (foundFrameView != nodeRequest->frames.end()) {

    assert(fvRequest);

    if (!readAtOwnRatio) {
        canonicalRenderWindow.clipIfOverlaps(fvRequest->globalData.rod);
    }

    bool finalRoIEmpty = fvRequest->finalData.finalPixelRoI.isNull();
    const bool actionWindowEmpty = fvRequest->finalData.actionWindow.isNull();
    if (!finalRoIEmpty && fvRequest->finalData.finalPixelRoI.contains(pixelRenderWindow) && !actionWindowEmpty && fvRequest->finalData.actionWindow.contains(unclippedRenderWindow)) {
        // Do not recurse if the roi did not add anything new to render
        return eStatusOK;
    }
    if (actionWindowEmpty) {
        fvRequest->finalData.actionWindow = unclippedRenderWindow;
    } else {
        fvRequest->finalData.actionWindow.merge(unclippedRenderWindow);
    }
    const RectI previousFinalRoI = fvRequest->finalData.finalPixelRoI;
    if (finalRoIEmpty) {
        fvRequest->finalData.finalPixelRoI = pixelRenderWindow;
    } else {
        fvRequest->finalData.finalPixelRoI.merge(pixelRenderWindow);
    }
    if (newWork) {
        RequestPassNewWork added;
        added.key = nodeKey;
        added.time = time;
        added.view = view;
        if (finalRoIEmpty) {
            added.roi = pixelRenderWindow;
            newWork->push_back(added);
        } else {
            // The final RoI is one bounding rectangle, so what the entry renders anew is the merged rectangle less the
            // previous one, the corner fill of a merge included.
            std::vector<RectI> pieces;
            appendRectDifference(fvRequest->finalData.finalPixelRoI, previousFinalRoI, &pieces);
            for (const RectI& piece : pieces) {
                added.roi = piece;
                newWork->push_back(added);
            }
        }
    }

    if (fvRequest->globalData.identityInputNb == -2) {
        // The node is an identity of itself at another time or view, pulled where renderRoI pulls
        // it: either differing is a valid hop, both equal would recurse forever.
        const ViewIdx inputView = (viewInvariance == EffectInstance::eViewInvarianceAllViewsInvariant) ? ViewIdx(0) : fvRequest->globalData.identityView;
        assert(fvRequest->globalData.inputIdentityTime != time || inputView != view);
        if ((fvRequest->globalData.inputIdentityTime != time) || (inputView != view)) {
            fvRequest->walking = true;
            stack->push_back(makeConsumerItem(RequestPassItem::eKindIdentityEdge, fvRequest, node, item.contextKey, fvRequest->globalData.inputIdentityTime, inputView, originalMipmapLevel, -2));
            RequestPassItem selfVisit = makeVisitItem(node, item.context, fvRequest->globalData.inputIdentityTime, inputView, originalMipmapLevel, unclippedRenderWindow);
            selfVisit.readPar = par;
            stack->push_back(selfVisit);

            return eStatusOK;
        }

        //Should fail on the assert above
        return eStatusFailed;
    } else if (fvRequest->globalData.identityInputNb != -1) {
        EffectInstancePtr inputEffectIdentity = effect->getIdentitySource(fvRequest->globalData.identityInputNb);
        if (inputEffectIdentity) {
            NodePtr inputIdentityNode = inputEffectIdentity->getNode();
            // A node setting context variables may pass its input through: the input is visited
            // under the one context the node requests it under, as its render pulls it.
            RenderContextPtr identityContext = item.context;
            std::vector<RenderContextPtr> identityContexts;
            if (effect->getInputContexts(fvRequest->globalData.identityInputNb, time, view, item.context, &identityContexts) && (identityContexts.size() == 1)) {
                noteContextFanOut(requests, node, item.contextKey == 0);
                identityContext = identityContexts.front();
            }
            // renderRoI hands the identity input the pixels it was asked for, unclipped, so the input
            // is planned for those pixels: read on this node's grid.
            RequestPassItem visit = makeVisitItem(inputIdentityNode, identityContext, fvRequest->globalData.inputIdentityTime, fvRequest->globalData.identityView, originalMipmapLevel, unclippedRenderWindow);
            visit.readPar = par;
            fvRequest->walking = true;
            stack->push_back(makeConsumerItem(RequestPassItem::eKindIdentityEdge, fvRequest, inputIdentityNode, visit.contextKey, fvRequest->globalData.inputIdentityTime, fvRequest->globalData.identityView, originalMipmapLevel, fvRequest->globalData.identityInputNb));
            stack->push_back(visit);

            return eStatusOK;
        }

        // Always accept if identity has no input, it will produce a black image in the worst case scenario.
        assignDfsPostOrder(requests, fvRequest);

        return eStatusOK;
    }

    ///Compute the regions of interest in input for this RoI
    FrameViewPerRequestData fvPerRequestData;
    ///Transform Rois and get the reroutes map
    InputMatrixMapPtr roiTransforms;
    if (useTransforms && fvRequest->globalData.transforms) {
        roiTransforms = fvRequest->globalData.transforms;
        fvRequest->globalData.reroutesMap.reset(new std::map<int, EffectInstancePtr>());
    }
    {
        const utilityProfile::Span timed("request_pass_roi", nodeName);
        effect->getRegionsOfInterest_public(time, nodeRequest->mappedScale, fvRequest->globalData.rod, canonicalRenderWindow, view, &fvPerRequestData.inputsRoi,
                                            roiTransforms, roiTransforms ? fvRequest->globalData.reroutesMap.get() : nullptr);
    }

    EffectInstance::ComponentsNeededMap neededComps;
    {
        std::list<ImageLayerDesc> passThroughLayers;
        double passThroughTime;
        int passThroughView;
        std::bitset<4> processChannels;
        EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
        int passThroughInput;
        const utilityProfile::Span timed("request_pass_components", nodeName);
        effect->getComponentsNeededAndProduced_public(nodeRequest->nodeHash, time, view, &neededComps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
    }

    // Mirrors the choice renderRoI makes before renderInputImagesForRoI.
    const bool useScaleOneInputs = effect->pullsInputsAtScaleOne();
    // Same level as treeRecurseFunctor picks for this input when rendering.
    const unsigned int upstreamMipmapLevel = useScaleOneInputs ? 0 : originalMipmapLevel;

    PreRenderFrames framesToRender;
    collectPreRenderFrames(node, fvRequest->globalData.frameViewsNeeded, fvRequest->globalData.transforms, time, view, true /*includeRotoPaintTree*/, &framesToRender);

    std::vector<RequestPassItem> inputItems;
    std::vector<RenderContextPtr> inputContexts;
    for (PreRenderFrames::const_iterator it = framesToRender.begin(); it != framesToRender.end(); ++it) {
        const EffectInstancePtr& inputEffect = it->first.first;
        NodePtr inputNode = inputEffect->getNode();
        assert(inputNode);

        int inputNb = it->first.second;

        inputContexts.clear();
        if (effect->getInputContexts(inputNb, time, view, item.context, &inputContexts)) {
            noteContextFanOut(requests, node, item.contextKey == 0);
        } else {
            inputContexts.push_back(item.context);
        }

        RoIMap::const_iterator foundInputRoI = fvPerRequestData.inputsRoi.find(inputEffect);
        // An infinite RoI is fine: it is intersected with the source RoD, and composed Transforms often produce one.
        if ((foundInputRoI == fvPerRequestData.inputsRoi.end()) || foundInputRoI->second.isNull()) {
            continue;
        }
        const RectD& roi = foundInputRoI->second;
        // The rotopaint tree (input -1) is pulled by the render action, not read through a clip. A
        // concatenated transform reroutes the input to the chain's source, whose region
        // transformInputRois() left in the source's own canonical coordinates, at the source's ratio.
        const bool rerouted = (inputNb >= 0) && (inputEffect != effect->getInput(inputNb));
        const double inputReadPar = ((inputNb >= 0) && !rerouted) ? renderMetadata->getPixelAspectRatio(inputNb) : 0.;

        std::shared_ptr<const std::list<ImageLayerDesc>> compsNeeded;
        EffectInstance::ComponentsNeededMap::const_iterator foundCompsNeeded = neededComps.find(inputNb);
        if ((inputNb != -1) && (foundCompsNeeded != neededComps.end()) && !foundCompsNeeded->second.empty()) {
            compsNeeded = std::make_shared<std::list<ImageLayerDesc>>(foundCompsNeeded->second);
        }

        for (FrameRangesMap::const_iterator viewIt = it->second.begin(); viewIt != it->second.end(); ++viewIt) {
            for (U32 range = 0; range < viewIt->second.size(); ++range) {
                int nbFramesPreFetched = 0;

                // A range with fractional bounds is read anywhere within it, so only whole-frame ranges and single
                // times are planned.
                if (isPlannedRange(viewIt->second[range])) {
                    for (double f = viewIt->second[range].min; f <= viewIt->second[range].max; f += 1.) {
                        // Frames past the pre-fetch cap are still walked: getImage pulls them during the
                        // render and their renderRoI uses this request data.
                        const bool preFetched = nbFramesPreFetched < NATRON_MAX_FRAMES_NEEDED_PRE_FETCHING;
                        for (const RenderContextPtr& inputContext : inputContexts) {
                            RequestPassItem visit = makeVisitItem(inputNode, inputContext, f, viewIt->first, upstreamMipmapLevel, roi);
                            visit.readPar = inputReadPar;
                            const U64 inputContextKey = visit.contextKey;
                            inputItems.push_back(visit);
                            if (compsNeeded) {
                                RequestPassItem consumerItem = makeConsumerItem(preFetched ? RequestPassItem::eKindInputEdge : RequestPassItem::eKindInputComponents,
                                                                                fvRequest, inputNode, inputContextKey, f, viewIt->first, upstreamMipmapLevel, inputNb);
                                consumerItem.comps = compsNeeded;
                                inputItems.push_back(consumerItem);
                            }
                        }
                        if (compsNeeded && preFetched) {
                            ++nbFramesPreFetched;
                        }
                    }
                }
            }
        }
    }

    // Nodes the effect renders under a context it names, such as its own output under another one.
    // Walked before the inputs, so a chain of a node over its own earlier outputs runs from its first
    // link and each input is rendered just before the link that consumes it.
    std::vector<RequestPassItem> contextItems;
    std::vector<EffectInstance::ContextNodeRequest> contextRequests;
    effect->getContextNodeRequests(time, view, item.context, canonicalRenderWindow, &contextRequests);
    if (appendContextRequestItems(effect, node, fvRequest, item.contextKey, time, view, upstreamMipmapLevel, contextRequests, false, &contextItems) == eStatusFailed) {
        return eStatusFailed;
    }
    for (const EffectInstance::ContextNodeRequest& contextRequest : contextRequests) {
        if (contextRequest.afterConsumers && deferred->queued.insert(fvRequest).second) {
            DeferredContextRequest pending;
            pending.node = node;
            pending.context = item.context;
            pending.contextKey = item.contextKey;
            pending.time = time;
            pending.view = view;
            pending.mipmapLevel = upstreamMipmapLevel;
            pending.fvRequest = fvRequest;
            deferred->pending.push_back(std::move(pending));
            break;
        }
    }
    inputItems.insert(inputItems.begin(), std::make_move_iterator(contextItems.begin()), std::make_move_iterator(contextItems.end()));

    fvRequest->walking = true;
    stack->push_back(makeConsumerItem(RequestPassItem::eKindFinish, fvRequest, NodePtr(), item.contextKey, time, view, originalMipmapLevel, -1));
    // Reversed so the first input frame is walked first and each edge item pops right after its visit's whole subtree.
    stack->insert(stack->end(), std::make_move_iterator(inputItems.rbegin()), std::make_move_iterator(inputItems.rend()));

    return eStatusOK;
} // visitRequestPassItem

} // namespace

namespace {

StatusEnum
runRequestPass(bool useTransforms,
               const std::vector<RequestPassItem>& roots,
               FrameRequestMap& requests,
               std::vector<RequestPassNewWork>* newWork)
{
    // An explicit stack rather than recursion: the walk is as deep as the longest upstream chain, and request passes
    // run on pool threads with default-sized stacks.
    std::vector<RequestPassItem> stack;
    WarmedRoDSet warmed;
    const EffectInstance::RegionOfDefinitionFailureScope failures;
    // The frame args the pass runs each entry under a nonzero context key under. Kept apart from
    // the frame's, which are made from the finished entries.
    ContextFrameArgsMap passArgs;
    // The pass answers for its own entries' contexts, whatever context the actions it was started
    // from answer for.
    RenderContextPtr acting;
    ActionContextScope emptyContext(renderContextsInUse() && ActionContextScope::current(&acting) && acting, RenderContextPtr());

    DeferredContextRequests deferred;

    // Reversed, so that the roots are walked in their order.
    stack.assign(roots.rbegin(), roots.rend());

    for (;;) {
        if (stack.empty()) {
            if (deferred.pending.empty()) {
                break;
            }
            const DeferredContextRequest request = std::move(deferred.pending.back());
            deferred.pending.pop_back();
            deferred.queued.erase(request.fvRequest);
            if (planDeferredContextRequests(request, requests, &passArgs, &stack) == eStatusFailed) {
                return eStatusFailed;
            }
            continue;
        }
        const RequestPassItem item = std::move(stack.back());
        stack.pop_back();

        switch (item.kind) {
        case RequestPassItem::eKindVisit:
            if (visitRequestPassItem(useTransforms, item, requests, &warmed, &passArgs, &deferred, &stack, newWork) == eStatusFailed) {
                return eStatusFailed;
            }
            break;
        case RequestPassItem::eKindInputEdge:
            addTaskEdge(requests, item.consumer, item.node, item.contextKey, item.time, item.view, item.mipmapLevel, item.inputNb, *item.comps);
            break;
        case RequestPassItem::eKindInputComponents:
            mergeRequestedComponents(requests, item.node, item.contextKey, item.time, item.view, item.mipmapLevel, *item.comps);
            break;
        case RequestPassItem::eKindIdentityEdge: {
            // The alias carries what consumers had requested from the identity frame/view before its target was walked.
            const std::list<ImageLayerDesc> comps = item.consumer->componentsRequested;
            addTaskEdge(requests, item.consumer, item.node, item.contextKey, item.time, item.view, item.mipmapLevel, item.inputNb, comps);
            assignDfsPostOrder(requests, item.consumer);
            item.consumer->walking = false;
            break;
        }
        case RequestPassItem::eKindFinish:
            assignDfsPostOrder(requests, item.consumer);
            item.consumer->walking = false;
            break;
        case RequestPassItem::eKindWarmRoD:
            warmRoDItem(item, &warmed, &stack);
            break;
        }
    }

    return eStatusOK;
} // runRequestPass

} // namespace

StatusEnum
EffectInstance::getInputsRoIsFunctor(bool useTransforms,
                                     double time,
                                     ViewIdx view,
                                     unsigned originalMipmapLevel,
                                     const NodePtr& node,
                                     const NodePtr& /*callerNode*/,
                                     const NodePtr& /*treeRoot*/,
                                     const RectD& canonicalRenderWindow,
                                     FrameRequestMap& requests,
                                     const RenderContextPtr& rootContext)
{
    // The root renders under rootContext, the empty context when null.
    const std::vector<RequestPassItem> roots(1, makeVisitItem(node, rootContext, time, view, originalMipmapLevel, canonicalRenderWindow));

    return runRequestPass(useTransforms, roots, requests, 0);
} // EffectInstance::getInputsRoIsFunctor

namespace {

/**
 * @brief The contexts reached from the fan-out rendering under the empty context: the most
 * entries under nonzero keys a node has among those its entry reaches through dependencies under
 * nonzero keys. Adds the nodes reached to reached.
 **/
int
contextsUnderFanOut(const FrameRequestMap& request,
                    const NodePtr& fanOut,
                    std::set<const Node*>* reached)
{
    std::map<const Node*, int> entriesPerNode;
    std::set<NodeCtxKey> seen;
    std::vector<NodeCtxKey> pending(1, NodeCtxKey(fanOut, 0));
    int contextCount = 0;

    while (!pending.empty()) {
        const NodeCtxKey key = pending.back();
        pending.pop_back();
        FrameRequestMap::const_iterator found = request.find(key);
        if ((found == request.end()) || !found->second) {
            continue;
        }
        for (NodeFrameViewRequestData::const_iterator fv = found->second->frames.begin(); fv != found->second->frames.end(); ++fv) {
            for (const FrameViewRequest::TaskEdge& dependency : fv->second.dependencies) {
                if (dependency.contextKey == 0) {
                    continue;
                }
                NodePtr dependencyNode = dependency.node.lock();
                if (!dependencyNode) {
                    continue;
                }
                NodeCtxKey dependencyKey(dependencyNode, dependency.contextKey);
                if (!seen.insert(dependencyKey).second) {
                    continue;
                }
                reached->insert(dependencyNode.get());
                contextCount = std::max(contextCount, ++entriesPerNode[dependencyNode.get()]);
                pending.push_back(std::move(dependencyKey));
            }
        }
    }

    return contextCount;
}

typedef std::map<NodeWPtr, std::vector<NodeWPtr>, std::owner_less<NodeWPtr>> ContextCountWarningsMap;

std::mutex contextCountWarningsMutex;
// By tree root, the fan-outs its last request pass posted the warning on.
ContextCountWarningsMap contextCountWarnings;
std::atomic<bool> anyContextCountWarnings { false };

/**
 * @brief Past kContextCountWarningThreshold contexts in request, posts a warning on each fan-out
 * rendering under the empty context whose contexts, its nested fan-outs' included, are past it
 * (else, the contexts being spread over several, on the one with the most), naming the fan-outs
 * multiplying them, and logs it once per render. Takes the warning back from the other fan-outs of
 * request and from those the previous pass of treeRoot posted it on.
 **/
void
reportContextCount(const NodePtr& treeRoot,
                   const FrameRequestMap& request)
{
    if (request.contextFanOuts.empty() && !anyContextCountWarnings.load()) {
        return;
    }
    // The contexts of the frame are those of the node rendering under the most: the entries of
    // a node nested fan-outs feed multiply, while their keys, restricted per node, differ between
    // nodes for one context.
    std::map<const Node*, int> entriesPerNode;
    int contextCount = 0;
    for (FrameRequestMap::const_iterator it = request.begin(); it != request.end(); ++it) {
        if (it->first.ctxKey != 0) {
            contextCount = std::max(contextCount, ++entriesPerNode[it->first.node.get()]);
        }
    }

    struct Warning {
        NodePtr node;
        int contextCount;
        std::set<const Node*> reached;
    };
    std::vector<Warning> warnings;
    if ((contextCount > kContextCountWarningThreshold) && !request.contextFanOuts.empty()) {
        Warning most;
        most.contextCount = -1;
        for (const std::pair<NodePtr, bool>& fanOut : request.contextFanOuts) {
            if (!fanOut.second) {
                continue;
            }
            Warning warning;
            warning.node = fanOut.first;
            warning.contextCount = contextsUnderFanOut(request, fanOut.first, &warning.reached);
            if (warning.contextCount > kContextCountWarningThreshold) {
                warnings.push_back(warning);
            } else if (warning.contextCount > most.contextCount) {
                most = warning;
            }
        }
        if (warnings.empty() && most.node) {
            most.contextCount = contextCount;
            warnings.push_back(most);
        }
    }

    std::vector<NodeWPtr> previous;
    {
        std::vector<NodeWPtr> posted;
        for (const Warning& warning : warnings) {
            posted.push_back(warning.node);
        }
        std::lock_guard<std::mutex> l(contextCountWarningsMutex);
        ContextCountWarningsMap::iterator found = contextCountWarnings.find(treeRoot);
        if (found != contextCountWarnings.end()) {
            previous.swap(found->second);
            if (posted.empty()) {
                contextCountWarnings.erase(found);
            } else {
                found->second.swap(posted);
            }
        } else if (!posted.empty()) {
            contextCountWarnings[treeRoot].swap(posted);
        }
        // Roots deleted since they posted one have nothing left to take back.
        for (ContextCountWarningsMap::iterator it = contextCountWarnings.begin(); it != contextCountWarnings.end();) {
            if (it->first.expired()) {
                it = contextCountWarnings.erase(it);
            } else {
                ++it;
            }
        }
        anyContextCountWarnings.store(!contextCountWarnings.empty());
    }
    auto warned = [&warnings](const Node* node) {
        for (const Warning& warning : warnings) {
            if (warning.node.get() == node) {
                return true;
            }
        }

        return false;
    };
    for (const std::pair<NodePtr, bool>& fanOut : request.contextFanOuts) {
        if (!warned(fanOut.first.get())) {
            fanOut.first->clearContextCountWarning();
        }
    }
    for (const NodeWPtr& previousNode : previous) {
        const NodePtr node = previousNode.lock();
        if (node && !warned(node.get())) {
            node->clearContextCountWarning();
        }
    }
    if (warnings.empty()) {
        return;
    }

    U64 renderSequence = 0;
    const EffectInstancePtr rootEffect = treeRoot ? treeRoot->getEffectInstance() : EffectInstancePtr();
    const ParallelRenderArgsPtr rootArgs = rootEffect ? rootEffect->getFrameArgs() : ParallelRenderArgsPtr();
    const AbortableRenderInfoPtr abortInfo = rootArgs ? rootArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    if (abortInfo) {
        renderSequence = abortInfo->getRenderSequence();
    }
    for (const Warning& warning : warnings) {
        QStringList names;
        for (const std::pair<NodePtr, bool>& fanOut : request.contextFanOuts) {
            if ((fanOut.first == warning.node) || warning.reached.count(fanOut.first.get())) {
                names.push_back(QString::fromUtf8(fanOut.first->getFullyQualifiedName().c_str()));
            }
        }
        const QString message = EffectInstance::tr("A frame renders under %1 contexts, more than the %2 expected; they are fanned out by %3.")
                                    .arg(warning.contextCount)
                                    .arg(kContextCountWarningThreshold)
                                    .arg(names.join(QString::fromUtf8(", ")));
        if (warning.node->setContextCountWarning(message, renderSequence)) {
            appPTR->writeToErrorLog_mt_safe(QString::fromUtf8(warning.node->getLabel_mt_safe().c_str()), QDateTime::currentDateTime(), message);
        }
    }
} // reportContextCount
} // namespace

StatusEnum
EffectInstance::computeRequestPass(double time,
                                   ViewIdx view,
                                   unsigned int mipmapLevel,
                                   const RectD& renderWindow,
                                   const NodePtr& treeRoot,
                                   FrameRequestMap& request,
                                   const RenderContextPtr& rootContext)
{
    bool doTransforms = appPTR->getCurrentSettings()->isTransformConcatenationEnabled();
    StatusEnum stat = getInputsRoIsFunctor(doTransforms,
                                           time,
                                           view,
                                           mipmapLevel,
                                           treeRoot,
                                           treeRoot,
                                           treeRoot,
                                           renderWindow,
                                           request,
                                           rootContext);

    if (stat == eStatusFailed) {
        return stat;
    }
    {
        const utilityProfile::Span timed("request_pass_context_count");
        reportContextCount(treeRoot, request);
    }

    return eStatusOK;
}

void
EffectInstance::warmRegionsOfDefinition(double time,
                                        ViewIdx view,
                                        unsigned int mipmapLevel,
                                        const NodePtr& treeRoot)
{
    if (!treeRoot || !treeRoot->getEffectInstance()) {
        return;
    }
    // No context of its own: the root answers under whatever context the caller's own query on it runs under.
    RequestPassItem root;
    root.kind = RequestPassItem::eKindWarmRoD;
    root.node = treeRoot;
    root.time = time;
    root.view = view;
    root.mipmapLevel = mipmapLevel;

    const RegionOfDefinitionFailureScope failures;
    warmUpstreamFirst(std::vector<RequestPassItem>(1, root), false /*rodOnly*/);
}

void
EffectInstance::warmInputRegionsOfDefinition(U64 hash,
                                             double time,
                                             ViewIdx view,
                                             unsigned int mipmapLevel)
{
    // Within one of this effect's own actions, warming would run its frames-needed action nested in that one.
    if ((getRecursionLevel() != 0) || directInputRegionsOfDefinitionKnown(this, time, view, mipmapLevel)) {
        return;
    }

    std::vector<RequestPassItem> roots;
    collectInputRoDWarmItems(shared_from_this(), hash, time, view, mipmapLevel, mipmapLevel, NULL, &roots, true /*rodOnly*/);
    warmUpstreamFirst(std::move(roots), true /*rodOnly*/);
}

StatusEnum
EffectInstance::extendRequestPass(const std::vector<RequestPassRoot>& roots,
                                  FrameRequestMap& request,
                                  std::vector<RequestPassNewWork>* newWork)
{
    if (roots.empty()) {
        return eStatusOK;
    }
    std::vector<RequestPassItem> items;
    items.reserve(roots.size());
    for (const RequestPassRoot& root : roots) {
        if (!root.node || !root.node->getEffectInstance()) {
            return eStatusFailed;
        }
        items.push_back(makeVisitItem(root.node, root.context, root.time, root.view, root.mipmapLevel, root.roi));
    }
    const bool doTransforms = appPTR->getCurrentSettings()->isTransformConcatenationEnabled();

    return runRequestPass(doTransforms, items, request, newWork);
}

const FrameViewRequest*
NodeFrameRequest::getFrameViewRequest(double time,
                                      ViewIdx view) const
{
    for (NodeFrameViewRequestData::const_iterator it = frames.begin(); it != frames.end(); ++it) {
        if (it->first.time == time) {
            if ( (it->first.view == -1) || (it->first.view == view) ) {
                return &it->second;
            }
        }
    }

    return 0;
}

FrameViewRequest*
NodeFrameRequest::findFrameViewRequest(double time,
                                       ViewIdx view)
{
    FrameViewPair frameView;
    frameView.time = time;
    frameView.view = view;
    NodeFrameViewRequestData::iterator found = frames.find(frameView);

    return found == frames.end() ? 0 : &found->second;
}

FrameViewRequest*
FrameRequestMap::findFrameViewRequest(const NodeCtxKey& node,
                                      double time,
                                      ViewIdx view)
{
    iterator found = find(node);

    if ((found == end()) || !found->second) {
        return 0;
    }

    return found->second->findFrameViewRequest(time, view);
}

const FrameViewRequest*
FrameRequestMap::findFrameViewRequest(const NodeCtxKey& node,
                                      double time,
                                      ViewIdx view) const
{
    const_iterator found = find(node);

    if ((found == end()) || !found->second) {
        return 0;
    }

    return found->second->findFrameViewRequest(time, view);
}

void
FrameRequestMap::installContextArgs(const std::function<ParallelRenderArgsPtr(const NodePtr&)>& baseArgsOf) const
{
    if (!contextArgs) {
        return;
    }
    for (const_iterator it = begin(); it != end(); ++it) {
        if (!it->second || !it->first.node) {
            continue;
        }
        const ParallelRenderArgsPtr base = baseArgsOf(it->first.node);
        if (!base) {
            continue;
        }
        base->contextArgs = contextArgs;
        if (it->first.ctxKey == 0) {
            continue;
        }
        ParallelRenderArgsPtr& args = (*contextArgs)[it->first];
        if (args) {
            continue;
        }
        args = std::make_shared<ParallelRenderArgs>(*base);
        args->context = it->second->context;
        args->contextKey = it->second->contextKey;
        args->request = it->second;
        args->nodeHash = it->second->nodeHash;
        // The snapshot the pass took under this entry's context, never the node's own.
        const FrameViewRequest* frameView = it->second->findFrameViewRequest(base->time, base->view);
        args->metadata = frameView ? frameView->globalData.metadata : NodeMetadataConstPtr();
    }
}

ParallelRenderArgsPtr
FrameRequestMap::getContextArgs(const NodeCtxKey& key) const
{
    if (!contextArgs || (key.ctxKey == 0)) {
        return ParallelRenderArgsPtr();
    }
    ContextFrameArgsMap::const_iterator found = contextArgs->find(key);

    return (found == contextArgs->end()) ? ParallelRenderArgsPtr() : found->second;
}

namespace {
// kept with what context holds of every variable that a path expanding a kept string goes
// through. The read-sets close over the project's values only, so a variable that only a value
// set downstream spells would be dropped and the path would expand it to the project's value. A
// kept binding of a project variable is a value that may spell any of them at some time, so all
// that context holds are kept with it.
RenderContextPtr
withSpelledVariables(const RenderContextPtr& context,
                     const RenderContextPtr& kept,
                     const NodePtr& node)
{
    std::vector<std::string> texts;
    std::vector<std::string> bound;
    for (const RenderContext::Entry& entry : kept->entries()) {
        if (!entry.first.ns.empty()) {
            continue;
        }
        if (const std::string* text = std::get_if<std::string>(&entry.second)) {
            if (text->find('[') != std::string::npos) {
                texts.push_back(*text);
            }
        } else if (std::holds_alternative<RenderContextBinding>(entry.second)) {
            bound.push_back(entry.first.name);
        }
    }
    if (texts.empty() && bound.empty()) {
        return kept;
    }
    const AppInstancePtr app = node->getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return kept;
    }
    std::map<std::string, std::string> env;
    project->getEnvironmentVariables(env);

    RenderContext::Builder builder(kept);
    bool added = false;
    std::set<std::string> visited;
    const auto keep = [&](const std::string& name) {
        if (!visited.insert(name).second) {
            return;
        }
        const RenderContextName plain = RenderContextName::plain(name);
        const RenderContextValue* value = context->find(plain);
        if (!value) {
            // The project's value is what expands; it may spell more.
            std::map<std::string, std::string>::const_iterator found = env.find(name);
            if (found != env.end()) {
                texts.push_back(found->second);
            }

            return;
        }
        if (!kept->find(plain)) {
            builder.set(plain, *value);
            const RenderContextName labelsName = RenderContextName::choiceLabels(name);
            if (const RenderContextValue* labels = context->find(labelsName)) {
                builder.set(labelsName, *labels);
            }
            added = true;
        }
        if (const std::string* text = std::get_if<std::string>(value)) {
            texts.push_back(*text);
        } else if (std::holds_alternative<RenderContextBinding>(*value)) {
            bound.push_back(name);
        }
    };
    bool allKept = false;
    while (!texts.empty() || !bound.empty()) {
        if (!bound.empty()) {
            const bool projectVariable = env.find(bound.back()) != env.end();
            bound.pop_back();
            if (projectVariable && !allKept) {
                allKept = true;
                for (std::map<std::string, std::string>::const_iterator it = env.begin(); it != env.end(); ++it) {
                    keep(it->first);
                }
            }
            continue;
        }
        const std::string text = texts.back();
        texts.pop_back();
        for (std::map<std::string, std::string>::const_iterator it = env.begin(); it != env.end(); ++it) {
            if (text.find('[' + it->first + ']') != std::string::npos) {
                keep(it->first);
            }
        }
    }

    return added ? builder.build() : kept;
} // withSpelledVariables

// kept with RenderContextName::fileStamps() set to the stamps of the files the node and its
// upstream read at a path kept changes, or without it when there are none. The base paths' stamps
// are in the node hashes already; these are not, so without them a file edited at an overridden
// path would be served stale from a persistent cache.
RenderContextPtr
withFileStamps(const RenderContextPtr& kept,
               const NodePtr& node)
{
    const RenderContextName stampsName = RenderContextName::fileStamps();
    bool setsPlainVariable = false;
    for (const RenderContext::Entry& entry : kept->entries()) {
        if (entry.first.ns.empty()) {
            setsPlainVariable = true;
            break;
        }
    }
    std::map<std::string, U64> stamps;
    if (setsPlainVariable) {
        const std::shared_ptr<const std::vector<KnobFileWPtr>> files = node->getUpstreamPathVariableFiles();
        for (const KnobFileWPtr& weakFile : *files) {
            if (const KnobFilePtr file = weakFile.lock()) {
                file->appendContextFileStamps(kept, &stamps);
            }
        }
    }
    if (stamps.empty()) {
        if (!kept->find(stampsName)) {
            return kept;
        }
        RenderContextPtr without = RenderContext::Builder(kept).erase(stampsName).build();

        return without;
    }
    ContentHasher h;
    for (std::map<std::string, U64>::const_iterator it = stamps.begin(); it != stamps.end(); ++it) {
        h.appendString(it->first);
        h.appendU64(it->second);
    }

    return RenderContext::Builder(kept).set(stampsName, RenderContextValue((std::int64_t)h.finalize())).build();
}

// The overlays whose input key is being computed on this thread: a cycle through an expression
// reaches the same one again, and the key it is part of is not known yet.
thread_local std::vector<std::pair<const Node*, int>> overlaysKeying;

// A hash of the keys the inputs node's getUpstreamKeyOverlays() lists have under the contexts
// their effects give them over kept (null for the empty context), 0 when none has one. Those keys
// carry the stamps of the files read at overridden paths, and recursively those of farther
// overlays, which no node hash below the overlays holds.
U64
overriddenFileStampsKey(const RenderContextPtr& kept,
                        const NodePtr& node)
{
    const Node::KeyOverlaysPtr overlays = node->getUpstreamKeyOverlays();
    if (!overlays || overlays->empty()) {
        return 0;
    }
    const RenderContextPtr base = kept ? kept : RenderContext::empty();
    ContentHasher h;
    bool any = false;
    for (const Node::KeyOverlay& overlay : *overlays) {
        const NodePtr owner = overlay.node.lock();
        if (!owner) {
            continue;
        }
        const std::pair<const Node*, int> keying(owner.get(), overlay.inputNb);
        if (std::find(overlaysKeying.begin(), overlaysKeying.end(), keying) != overlaysKeying.end()) {
            continue;
        }
        const EffectInstancePtr effect = owner->getEffectInstance();
        const NodePtr input = owner->getInput(overlay.inputNb);
        RenderContextPtr overlaid;
        if (!effect || !input || !effect->getInputContextForKey(overlay.inputNb, base, &overlaid) || !overlaid) {
            continue;
        }
        struct KeyingScope {
            explicit KeyingScope(const std::pair<const Node*, int>& keying)
            {
                overlaysKeying.push_back(keying);
            }

            ~KeyingScope()
            {
                overlaysKeying.pop_back();
            }
        };
        U64 inputKey = 0;
        {
            const KeyingScope scope(keying);
            inputKey = restrictContextToNode(overlaid, input, nullptr);
        }
        if (inputKey) {
            h.appendI64(overlay.inputNb);
            h.appendU64(inputKey);
            any = true;
        }
    }
    if (!any) {
        return 0;
    }
    const U64 key = h.finalize();

    return key ? key : 1;
}
} // anonymous namespace

U64
restrictContextToNode(const RenderContextPtr& context,
                      const NodePtr& node,
                      RenderContextPtr* restricted)
{
    if (restricted) {
        restricted->reset();
    }
    if (!node) {
        return 0;
    }
    RenderContextPtr kept;
    if (context && !context->isEmpty()) {
        const RenderContextReadSetConstPtr reads = node->getUpstreamContextReadSet();
        if (reads) {
            kept = context->restrictTo(*reads);
        }
    }
    const RenderContextName overriddenName = RenderContextName::overriddenFileStamps();
    if (kept && kept->find(overriddenName)) {
        kept = RenderContext::Builder(kept).erase(overriddenName).build();
    }
    if (kept && kept->isEmpty()) {
        kept.reset();
    }
    if (kept) {
        kept = withSpelledVariables(context, kept, node);
    }
    const U64 overridden = overriddenFileStampsKey(kept, node);
    if (kept) {
        kept = withFileStamps(kept, node);
    }
    if (overridden) {
        kept = RenderContext::Builder(kept).set(overriddenName, RenderContextValue((std::int64_t)overridden)).build();
    }
    if (!kept || kept->isEmpty()) {
        return 0;
    }
    if (restricted) {
        *restricted = kept;
    }

    return kept->hash();
}

RenderContextPtr
viewerDisplayContextOf(const NodePtr& node,
                       U64* contextKey)
{
    if (contextKey) {
        *contextKey = 0;
    }
    if (!node || !viewerDisplayHasReaders()) {
        return RenderContextPtr();
    }
    RenderContextPtr restricted;
    const U64 key = restrictContextToNode(withViewerDisplay(RenderContextPtr()), node, &restricted);
    if (contextKey) {
        *contextKey = key;
    }

    return restricted;
}

namespace {

typedef std::vector<std::pair<const EffectInstance*, RenderContextPtr>> InputContextScopeStack;

InputContextScopeStack&
inputContextScopes()
{
    thread_local InputContextScopeStack scopes;

    return scopes;
}

typedef std::vector<RenderContextPtr> ActionContextStack;

ActionContextStack&
actionContexts()
{
    thread_local ActionContextStack contexts;

    return contexts;
}

} // namespace

ActionContextScope::ActionContextScope(bool active,
                                       const RenderContextPtr& context)
{
    if (active) {
        open(context);
    }
}

ActionContextScope::~ActionContextScope()
{
    if (!_open) {
        return;
    }
    ActionContextStack& contexts = actionContexts();
    assert(!contexts.empty());
    if (!contexts.empty()) {
        contexts.pop_back();
    }
}

void
ActionContextScope::open(const RenderContextPtr& context)
{
    if (_open) {
        return;
    }
    actionContexts().push_back(context);
    _open = true;
}

bool
ActionContextScope::current(RenderContextPtr* context)
{
    const ActionContextStack& contexts = actionContexts();

    if (contexts.empty()) {
        return false;
    }
    *context = contexts.back();

    return true;
}

InputContextScope::InputContextScope(const EffectInstance* consumer,
                                     const RenderContextPtr& context)
{
    inputContextScopes().push_back(std::make_pair(consumer, context));
}

InputContextScope::~InputContextScope()
{
    InputContextScopeStack& scopes = inputContextScopes();

    assert(!scopes.empty());
    if (!scopes.empty()) {
        scopes.pop_back();
    }
}

bool
InputContextScope::current(const EffectInstance* consumer,
                           RenderContextPtr* context)
{
    const InputContextScopeStack& scopes = inputContextScopes();

    for (InputContextScopeStack::const_reverse_iterator it = scopes.rbegin(); it != scopes.rend(); ++it) {
        if (it->first == consumer) {
            *context = it->second;

            return true;
        }
    }

    return false;
}

ParallelRenderArgsPtr
copyFrameArgs(const ParallelRenderArgsPtr& args)
{
    ParallelRenderArgsPtr copy = std::make_shared<ParallelRenderArgs>(*args);
    std::lock_guard<std::mutex> l(args->retainedMetadata.mutex);

    copy->retainedMetadata.answers = args->retainedMetadata.answers;

    return copy;
}

ContextFrameArgsScope::ContextFrameArgsScope(const EffectInstancePtr& effect,
                                             const ParallelRenderArgsPtr& args)
{
    install(effect, args);
}

ContextFrameArgsScope::~ContextFrameArgsScope() = default;

void
ContextFrameArgsScope::install(const EffectInstancePtr& effect,
                               const ParallelRenderArgsPtr& args)
{
    if (_token.isInstalled() || !effect || !args) {
        return;
    }
    _token = FrameArgsToken(effect.get(), args);
    _actions.open(args->context);
}

InputContextArgs::InputContextArgs(const EffectInstance* consumer,
                                   const EffectInstancePtr& input,
                                   int inputNb,
                                   double time,
                                   ViewIdx view)
    : _input(input)
{
    if (!consumer || !input) {
        return;
    }
    RenderContextPtr context;
    const bool scoped = InputContextScope::current(consumer, &context);
    const ParallelRenderArgsPtr consumerArgs = consumer->getFrameArgs();
    if (!scoped) {
        const RenderContextPtr consumerContext = consumerArgs ? consumerArgs->context : RenderContextPtr();
        // An input the consumer requests under one context of its own is pulled under it, as the
        // request pass planned it.
        std::vector<RenderContextPtr> inputContexts;
        if ((inputNb >= 0) && consumer->getInputContexts(inputNb, time, view, consumerContext, &inputContexts) && (inputContexts.size() == 1)) {
            context = inputContexts.front();
        } else {
            context = consumerContext;
        }
        if (!context) {
            return;
        }
    }
    const NodePtr inputNode = input->getNode();
    RenderContextPtr restricted;
    _contextKey = restrictContextToNode(context, inputNode, &restricted);
    if (_contextKey == 0) {
        return;
    }
    _context = restricted;
    const std::shared_ptr<const ContextFrameArgsMap> planned = consumerArgs ? consumerArgs->contextArgs.lock() : std::shared_ptr<const ContextFrameArgsMap>();
    if (planned) {
        ContextFrameArgsMap::const_iterator found = planned->find(NodeCtxKey(inputNode, _contextKey));
        if ((found != planned->end()) && found->second) {
            _args = found->second;

            return;
        }
    }
    // The request pass did not plan this pull: it renders under a copy of the input's own args with
    // no request.
    const ParallelRenderArgsPtr base = input->getFrameArgs();
    if (!base) {
        // Outside a frame render there are no args to give a context to.
        _contextKey = 0;

        return;
    }
    _args = std::make_shared<ParallelRenderArgs>(*base);
    _args->context = restricted;
    _args->contextKey = _contextKey;
    _args->nodeHash = mixRenderContextKey(base->request ? base->request->nodeHash : base->nodeHash, _contextKey);
    _args->request.reset();
    // The input's own snapshot is the empty context's: under this one, its metadata is read live.
    _args->metadata.reset();
}

void
InputContextArgs::install()
{
    if (_installed) {
        return;
    }
    _installed = true;
    if (_args) {
        _scope.install(_input, _args);

        return;
    }
    // Under key 0 the input answers under the empty context, whatever context the actions running
    // on this thread answer for.
    RenderContextPtr acting;
    if (_input && ActionContextScope::current(&acting) && acting) {
        _emptyActions.open(RenderContextPtr());
    }
}

RectI
downscalePlannedPixelRoI(const RectI& pixel,
                         unsigned int level)
{
    // Rounding x2 and y2 up adds 2^level - 1 first, which would overflow a side that close to the flag.
    const int upperLimit = kOfxFlagInfiniteMax - ((1 << level) - 1);
    const bool x1Infinite = pixel.x1 <= kOfxFlagInfiniteMin;
    const bool y1Infinite = pixel.y1 <= kOfxFlagInfiniteMin;
    const bool x2Infinite = pixel.x2 >= upperLimit;
    const bool y2Infinite = pixel.y2 >= upperLimit;
    RectI finite = pixel;
    if (x1Infinite) {
        finite.x1 = 0;
    }
    if (y1Infinite) {
        finite.y1 = 0;
    }
    if (x2Infinite) {
        finite.x2 = 0;
    }
    if (y2Infinite) {
        finite.y2 = 0;
    }
    RectI ret = finite.downscalePowerOfTwoSmallestEnclosing(level);
    if (x1Infinite) {
        ret.x1 = kOfxFlagInfiniteMin;
    }
    if (y1Infinite) {
        ret.y1 = kOfxFlagInfiniteMin;
    }
    if (x2Infinite) {
        ret.x2 = kOfxFlagInfiniteMax;
    }
    if (y2Infinite) {
        ret.y2 = kOfxFlagInfiniteMax;
    }

    return ret;
}

bool
NodeFrameRequest::getFrameViewPixelRoI(double time,
                                       ViewIdx view,
                                       unsigned int level,
                                       RectI* roi) const
{
    const FrameViewRequest* fv = getFrameViewRequest(time, view);

    if (!fv) {
        return false;
    }
    *roi = downscalePlannedPixelRoI(fv->finalData.finalPixelRoI, level);

    return true;
}

struct FindDependenciesNode
{
    bool recursed;
    int visitCounter;

    FindDependenciesNode()
        : recursed(false), visitCounter(0) {}
};


typedef std::map<NodePtr,FindDependenciesNode> FindDependenciesMap;

namespace {
std::mutex g_metadataSnapshotHookMutex;
ParallelRenderArgsSetter::MetadataSnapshotHook g_metadataSnapshotHook;

// A snapshot that raced an edit is retaken at most this many times, so a graph edited faster than
// it can be snapshotted does not hold the render thread; see buildArgsMap() for what follows.
const int kMaxMetadataSnapshotRetries = 3;

// Inputs come before the nodes reading them, so each derivation finds its inputs' answers already
// cached instead of recursing the depth of the graph on the calling thread's stack. Iterative for
// the same reason.
std::vector<NodePtr>
upstreamFirstOrder(const std::set<NodePtr>& nodes)
{
    std::vector<NodePtr> order;
    std::set<NodePtr> visited;
    std::vector<std::pair<NodePtr, int>> stack;

    order.reserve(nodes.size());
    for (std::set<NodePtr>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (!visited.insert(*it).second) {
            continue;
        }
        stack.push_back(std::make_pair(*it, 0));
        while (!stack.empty()) {
            const NodePtr node = stack.back().first;
            const int nInputs = node->getNInputs();
            NodePtr next;
            while (!next && (stack.back().second < nInputs)) {
                NodePtr input = node->getInput(stack.back().second++);
                if (input && nodes.count(input) && visited.insert(input).second) {
                    next = input;
                }
            }
            if (next) {
                stack.push_back(std::make_pair(next, 0));
            } else {
                order.push_back(node);
                stack.pop_back();
            }
        }
    }

    return order;
}

// Fills moved with the nodes whose answer belongs to another hash than their args', that is
// where an edit landed between reading the hashes and reading the answers. Empty when the snapshot
// is consistent.
void
snapshotMetadata(double time,
                 ViewIdx view,
                 const std::vector<NodePtr>& order,
                 const std::map<NodePtr, ParallelRenderArgsPtr>& args,
                 std::vector<NodePtr>* moved)
{
    ParallelRenderArgsSetter::MetadataSnapshotHook hook;
    {
        std::lock_guard<std::mutex> lock(g_metadataSnapshotHookMutex);
        hook = g_metadataSnapshotHook;
    }
    moved->clear();
    for (std::vector<NodePtr>::const_iterator it = order.begin(); it != order.end(); ++it) {
        std::map<NodePtr, ParallelRenderArgsPtr>::const_iterator found = args.find(*it);
        EffectInstancePtr effect = (*it)->getEffectInstance();
        if ((found == args.end()) || !effect) {
            continue;
        }
        U64 hash = 0;
        found->second->metadata = effect->getMetadata(time, view, &hash);
        // 0: no derivation could be told to belong to one hash, which a knob written anywhere in
        // the project while deriving causes. A node still at nodeHash then has not moved, and a
        // write to it not yet marked aborts the frame when it marks, as any edit made after.
        U64 current = 0;
        if ((hash != found->second->nodeHash) && ((hash != 0) || !(*it)->getHashValueIfUpToDate(&current) || (current != found->second->nodeHash))) {
            moved->push_back(*it);
        }
        if (hook) {
            hook(*it);
        }
    }
}
} // anon namespace

void
ParallelRenderArgsSetter::setMetadataSnapshotHookForTests(const MetadataSnapshotHook& hook)
{
    std::lock_guard<std::mutex> lock(g_metadataSnapshotHookMutex);
    g_metadataSnapshotHook = hook;
}

/**
 * @brief Adds node and the nodes its expressions depend on to finalNodes. Returns whether the walk should go on to
 * node's inputs: false when node is not created or was already walked.
 **/
static bool
enterUpstreamDependencyNode(const NodePtr& node,
                            FindDependenciesMap& finalNodes)
{
    if ( !node || !node->isNodeCreated() ) {
        return false;
    }

    {
        FindDependenciesMap::iterator found = finalNodes.find(node);
        if (found != finalNodes.end()) {
            if (found->second.recursed) {
                ++found->second.visitCounter;

                return false;
            }
            finalNodes.erase(found);
        }
    }

    {
        FindDependenciesNode n;
        n.recursed = true;
        n.visitCounter = 1;
        finalNodes.insert(std::make_pair(node, n));
    }

    // Expression dependencies are already transitive through knobs, and the render never pulls images from them, so
    // they get frame args with no visit and their inputs are not walked; if the render does reach one through an
    // input later, the branch above upgrades it to a visited node.
    std::set<NodePtr> expressionsDeps;
    node->getEffectInstance()->getAllExpressionDependenciesRecursive(expressionsDeps);
    for (std::set<NodePtr>::iterator it = expressionsDeps.begin(); it != expressionsDeps.end(); ++it) {
        const NodePtr& dep = *it;
        if (!dep || !dep->isNodeCreated() || !dep->getEffectInstance()) {
            continue;
        }
        FindDependenciesNode n;
        n.recursed = false;
        n.visitCounter = 0;
        finalNodes.insert(std::make_pair(dep, n));
    }

    return true;
}

/**
 * @brief Builds a list with all nodes upstream of the given node (including this node) and all its dependencies through expressions as well (which
 * also may be recursive)
 **/
static void
getAllUpstreamNodesRecursiveWithDependencies_internal(const NodePtr& root,
                                                      FindDependenciesMap& finalNodes)
{
    // Iterative pre-order walk: a chain of tens of thousands of nodes must not grow the scheduler thread's stack.
    struct Frame {
        NodePtr node;
        int nextInput;
        int maxInputs;
        bool extrasListed;
        std::vector<NodePtr> extras;
        std::size_t nextExtra;
    };
    std::vector<Frame> stack;

    if (!enterUpstreamDependencyNode(root, finalNodes)) {
        return;
    }
    stack.push_back(Frame { root, 0, root->getNInputs(), false, std::vector<NodePtr>(), 0 });

    while (!stack.empty()) {
        NodePtr child;
        {
            Frame& top = stack.back();
            if (top.nextInput < top.maxInputs) {
                child = top.node->getInput(top.nextInput);
                ++top.nextInput;
                if (!child) {
                    continue;
                }
            } else if (!top.extrasListed) {
                top.extrasListed = true;
                const EffectInstancePtr effect = top.node->getEffectInstance();
                if (!effect) {
                    continue;
                }
                // An identity of an internal source renders it in place of any input, so the source needs
                // the frame args its inputs get.
                const EffectInstancePtr internalSource = effect->getInternalIdentitySource();
                if (internalSource) {
                    top.extras.push_back(internalSource->getNode());
                }
                effect->appendExtraRenderTreeNodes(&top.extras);
                continue;
            } else if (top.nextExtra < top.extras.size()) {
                child = top.extras[top.nextExtra];
                ++top.nextExtra;
                if (!child) {
                    continue;
                }
            } else {
                stack.pop_back();
                continue;
            }
        }
        if (enterUpstreamDependencyNode(child, finalNodes)) {
            stack.push_back(Frame { child, 0, child->getNInputs(), false, std::vector<NodePtr>(), 0 });
        }
    }
} // getAllUpstreamNodesRecursiveWithDependencies_internal

ParallelRenderArgsSetter::ParallelRenderArgsSetter(double time,
                                                   ViewIdx view,
                                                   bool isRenderUserInteraction,
                                                   bool isSequential,
                                                   const AbortableRenderInfoPtr& abortInfo,
                                                   const NodePtr& treeRoot,
                                                   int textureIndex,
                                                   const TimeLine* timeline,
                                                   const NodePtr& activeRotoPaintNode,
                                                   bool isAnalysis,
                                                   bool draftMode,
                                                   const RenderStatsPtr& stats,
                                                   bool setUpstreamArgs)
    : argsMap()
{
    assert(treeRoot);

    ArgsInstallSequence installSequence;
    buildArgsMap(time, view, isRenderUserInteraction, isSequential, abortInfo, treeRoot, textureIndex, timeline,
                 activeRotoPaintNode, isAnalysis, draftMode, stats, setUpstreamArgs, &_installedArgs, &installSequence, &nodes);
    FrameArgsToken::Pushes pushes;
    pushes.reserve(installSequence.size());
    for (ArgsInstallSequence::const_iterator it = installSequence.begin(); it != installSequence.end(); ++it) {
        pushes.push_back(std::make_pair(it->first->getEffectInstance().get(), it->second));
    }
    _tokens.push_back(FrameArgsToken(pushes));
}

void
ParallelRenderArgsSetter::buildArgsMap(double time,
                                       ViewIdx view,
                                       bool isRenderUserInteraction,
                                       bool isSequential,
                                       const AbortableRenderInfoPtr& abortInfo,
                                       const NodePtr& treeRoot,
                                       int textureIndex,
                                       const TimeLine* timeline,
                                       const NodePtr& activeRotoPaintNode,
                                       bool isAnalysis,
                                       bool draftMode,
                                       const RenderStatsPtr& stats,
                                       bool setUpstreamArgs,
                                       std::map<NodePtr, ParallelRenderArgsPtr>* out,
                                       ArgsInstallSequence* installSequence,
                                       NodesList* collectedNodes)
{
    assert(treeRoot);
    assert(out);

    // The metadata derived below runs before any of these args is installed, so on a thread that
    // is no AbortableThread an action it calls (an identity check that composes a scene) would
    // otherwise see no abort until it returns.
    std::optional<EffectInstance::InheritedAbortScope> abortScope;
    if (abortInfo) {
        abortScope.emplace(isRenderUserInteraction, abortInfo, treeRoot->getEffectInstance());
    }

    FindDependenciesMap dependenciesMap;
    if (setUpstreamArgs) {
        getAllUpstreamNodesRecursiveWithDependencies_internal(treeRoot, dependenciesMap);
    } else if (treeRoot->isNodeCreated()) {
        FindDependenciesNode n;
        n.recursed = true;
        n.visitCounter = 1;
        dependenciesMap.insert(std::make_pair(treeRoot, n));
    }

    auto add = [out, installSequence](const NodePtr& node, const ParallelRenderArgsPtr& args) {
        (*out)[node] = args;
        if (installSequence) {
            installSequence->push_back(std::make_pair(node, args));
        }
    };

    // Only nodes the render pulls through inputs get the frame-varying value and a snapshot: walking upstream of an
    // expression dependency, or of the lone root when upstream args are skipped, would visit nodes this setter never
    // collected.
    std::set<NodePtr> renderedNodes;
    if (setUpstreamArgs) {
        for (FindDependenciesMap::iterator it = dependenciesMap.begin(); it != dependenciesMap.end(); ++it) {
            if (!it->second.recursed) {
                continue;
            }
            renderedNodes.insert(it->first);
            RotoContextPtr roto = it->first->getRotoContext();
            if (roto) {
                NodesList rotoPaintNodes;
                roto->getRotoPaintTreeNodes(&rotoPaintNodes);
                renderedNodes.insert(rotoPaintNodes.begin(), rotoPaintNodes.end());
            }
        }
    }
    const std::vector<NodePtr> order = upstreamFirstOrder(renderedNodes);
    // Cold, a node's time-invariant metadata derives its inputs' first, recursing the depth of the graph; the
    // frame-varying walk below reads it for every node it reaches.
    for (std::vector<NodePtr>::const_iterator it = order.begin(); it != order.end(); ++it) {
        const EffectInstancePtr effect = (*it)->getEffectInstance();
        if (effect) {
            ignore_result(effect->getTimeInvariantMetadata());
        }
    }

    std::map<const EffectInstance*, bool> frameVaryingMemo;
    for (FindDependenciesMap::iterator it = dependenciesMap.begin(); it != dependenciesMap.end(); ++it) {

        const NodePtr& node = it->first;
        if (collectedNodes) {
            collectedNodes->push_back(node);
        }

        EffectInstancePtr liveInstance = node->getEffectInstance();
        assert(liveInstance);
        bool duringPaintStrokeCreation = activeRotoPaintNode && node->isDuringPaintStrokeCreation();
        RenderSafetyEnum safety = node->getCurrentRenderThreadSafety();
        PluginOpenGLRenderSupport glSupport = node->getCurrentOpenGLRenderSupport();
        NodesList rotoPaintNodes;
        RotoContextPtr roto = node->getRotoContext();
        if (roto) {
            roto->getRotoPaintTreeNodes(&rotoPaintNodes);
        }

        ParallelRenderArgsPtr nodeArgs;
        {
            U64 nodeHash = node->getHashValue();
            nodeArgs = liveInstance->createParallelRenderArgs(time, view, isRenderUserInteraction, isSequential, nodeHash,
                                                              abortInfo, treeRoot, it->second.visitCounter, NodeFrameRequestPtr(), textureIndex, timeline, isAnalysis, duringPaintStrokeCreation, rotoPaintNodes, safety, glSupport, draftMode, stats);
            add(node, nodeArgs);
        }
        if (setUpstreamArgs && it->second.recursed) {
            nodeArgs->isFrameVaryingOrAnimated = liveInstance->isFrameVaryingOrAnimated_Recursive(&frameVaryingMemo);
            nodeArgs->frameVaryingComputed = true;
        }
        for (NodesList::iterator it2 = rotoPaintNodes.begin(); it2 != rotoPaintNodes.end(); ++it2) {
            U64 nodeHash = (*it2)->getHashValue();

            // For rotopaint nodes, since the tree internally is always the same for all renders (it doesn't depend where the viewer is connected) the visits count is the  number of output nodes
            NodesWList outputs;
            (*it2)->getOutputs_mt_safe(outputs);
            int visitsCounter = (int)outputs.size();

            add(*it2, (*it2)->getEffectInstance()->createParallelRenderArgs(time, view, isRenderUserInteraction, isSequential, nodeHash, abortInfo, treeRoot, visitsCounter, NodeFrameRequestPtr(), textureIndex, timeline, isAnalysis, activeRotoPaintNode && (*it2)->isDuringPaintStrokeCreation(), NodesList(), (*it2)->getCurrentRenderThreadSafety(), (*it2)->getCurrentOpenGLRenderSupport(), draftMode, stats));
        }

        if ( node->isMultiInstance() ) {
            ///If the node has children, set the thread-local storage on them too, even if they do not render, it can be useful for expressions
            ///on parameters.
            NodesList children;
            node->getChildrenMultiInstance(&children);
            for (NodesList::iterator it2 = children.begin(); it2 != children.end(); ++it2) {
                U64 nodeHash = (*it2)->getHashValue();

                assert(*it2);
                EffectInstancePtr childLiveInstance = (*it2)->getEffectInstance();
                assert(childLiveInstance);
                RenderSafetyEnum childSafety = (*it2)->getCurrentRenderThreadSafety();
                PluginOpenGLRenderSupport childGlSupport = (*it2)->getCurrentOpenGLRenderSupport();
                add(*it2, childLiveInstance->createParallelRenderArgs(time, view, isRenderUserInteraction, isSequential, nodeHash, abortInfo, treeRoot, 1, NodeFrameRequestPtr(), textureIndex, timeline, isAnalysis, false, NodesList(), childSafety, childGlSupport, draftMode, stats));
            }
        }
    }

    // Only for a frame that renders upstream: the setters giving args to the root alone do not
    // render it through these args, and a query they make is answered live.
    if (setUpstreamArgs && !renderedNodes.empty()) {
        std::vector<NodePtr> moved;
        snapshotMetadata(time, view, order, *out, &moved);
        for (int retry = 0; !moved.empty() && (retry < kMaxMetadataSnapshotRetries); ++retry) {
            for (std::map<NodePtr, ParallelRenderArgsPtr>::const_iterator it = out->begin(); it != out->end(); ++it) {
                it->second->nodeHash = it->first->getHashValue();
            }
            snapshotMetadata(time, view, order, *out, &moved);
        }
        if (!moved.empty()) {
            // Still edited: the frame is aborted, as the edits abort it, rather than rendered from
            // answers of states it was not set up with. A render that cannot be aborted reads
            // those nodes live instead, as before snapshots; their args keep no answer of a
            // state other than nodeHash's.
            if (abortInfo && abortInfo->canAbort()) {
                abortInfo->setAborted();
            }
            for (std::vector<NodePtr>::const_iterator it = moved.begin(); it != moved.end(); ++it) {
                (*out)[*it]->metadata.reset();
            }
        }
    }
} // ParallelRenderArgsSetter::buildArgsMap

void
ParallelRenderArgsSetter::updateNodesRequest(const FrameRequestMap& request)
{
    std::set<NodePtr> updated;
    FrameArgsToken::Pushes pushes;
    const auto update = [&](const NodePtr& node) {
        FrameRequestMap::const_iterator foundRequest = request.find(node);
        if ((foundRequest == request.end()) || !updated.insert(node).second) {
            return;
        }
        const EffectInstancePtr effect = node->getEffectInstance();
        const ParallelRenderArgsPtr current = effect ? effect->getFrameArgs() : ParallelRenderArgsPtr();
        if (!current) {
            return;
        }
        ParallelRenderArgsPtr copy = copyFrameArgs(current);
        copy->request = foundRequest->second;
        // The map holds the args the constructor installed: args pushed over them since, like the viewer input's,
        // take the request without entering it.
        std::map<NodePtr, ParallelRenderArgsPtr>::iterator installed = _installedArgs.find(node);
        if ((installed != _installedArgs.end()) && (installed->second == current)) {
            installed->second = copy;
        }
        pushes.push_back(std::make_pair(effect.get(), copy));
    };

    for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
        update(*it);

        NodesList rotoPaintNodes;
        RotoContextPtr roto = (*it)->getRotoContext();
        if (roto) {
            roto->getRotoPaintTreeNodes(&rotoPaintNodes);
        }
        for (NodesList::iterator it2 = rotoPaintNodes.begin(); it2 != rotoPaintNodes.end(); ++it2) {
            update(*it2);
        }

        if ( (*it)->isMultiInstance() ) {
            ///If the node has children, set the thread-local storage on them too, even if they do not render, it can be useful for expressions
            ///on parameters.
            NodesList children;
            (*it)->getChildrenMultiInstance(&children);
            for (NodesList::iterator it2 = children.begin(); it2 != children.end(); ++it2) {
                update(*it2);
            }
        }
    }
    if (!pushes.empty()) {
        _tokens.push_back(FrameArgsToken(pushes));
    }

    request.installContextArgs([](const NodePtr& node) {
        const EffectInstancePtr effect = node->getEffectInstance();

        return effect ? effect->getFrameArgs() : ParallelRenderArgsPtr();
    });

    // A root below a Set has a nonzero key even under the empty context, so the pass planned it
    // there and not under key 0: rendered directly, it would otherwise key its output by its
    // context-free hash, without the stamps of the files read at the overridden paths.
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        const NodePtr& node = *it;
        const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        const ParallelRenderArgsPtr current = effect ? effect->getFrameArgs() : ParallelRenderArgsPtr();
        if (!current || (current->treeRoot != node) || (request.find(NodeCtxKey(node)) != request.end())) {
            continue;
        }
        const U64 rootKey = restrictContextToNode(RenderContextPtr(), node, nullptr);
        const ParallelRenderArgsPtr planned = request.getContextArgs(NodeCtxKey(node, rootKey));
        if (!planned) {
            continue;
        }
        std::map<NodePtr, ParallelRenderArgsPtr>::iterator installed = _installedArgs.find(node);
        if ((installed != _installedArgs.end()) && (installed->second == current)) {
            installed->second = planned;
        }
        _tokens.push_back(FrameArgsToken(FrameArgsToken::Pushes(1, std::make_pair(effect.get(), planned))));
        break;
    }
}

ParallelRenderArgsSetter::ParallelRenderArgsSetter(const std::shared_ptr<std::map<NodePtr, ParallelRenderArgsPtr>>& args)
    : argsMap(args)
{
    if (args) {
        FrameArgsToken::Pushes pushes;
        pushes.reserve(argsMap->size());
        for (std::map<NodePtr, ParallelRenderArgsPtr>::iterator it = argsMap->begin(); it != argsMap->end(); ++it) {
            pushes.push_back(std::make_pair(it->first->getEffectInstance().get(), it->second));
        }
        _tokens.push_back(FrameArgsToken(pushes));
    }
}

void
ParallelRenderArgsSetter::pushArgs(const EffectInstance* effect,
                                   const ParallelRenderArgsPtr& args)
{
    _tokens.push_back(FrameArgsToken(effect, args));
}

ParallelRenderArgsSetter::~ParallelRenderArgsSetter()
{
    while (!_tokens.empty()) {
        _tokens.pop_back();
    }
}

ParallelRenderArgs::ParallelRenderArgs()
    : time(0)
    , timeline(0)
    , nodeHash(0)
    , request()
    , view(0)
    , abortInfo()
    , treeRoot()
    , visitsCount(0)
    , rotoPaintNodes()
    , stats()
    , textureIndex(0)
    , currentThreadSafety(eRenderSafetyInstanceSafe)
    , currentOpenglSupport(ePluginOpenGLRenderSupportNone)
    , isRenderResponseToUserInteraction(false)
    , isSequentialRender(false)
    , isAnalysis(false)
    , isInstanceChangedAction(false)
    , isDuringPaintStrokeCreation(false)
    , draftMode(false)
    , tilesSupported(false)
    , isFrameVaryingOrAnimated(false)
    , frameVaryingComputed(false)
{
}

bool
ParallelRenderArgs::isCurrentFrameRenderNotAbortable() const
{
    AbortableRenderInfoPtr info = abortInfo.lock();

    return isRenderResponseToUserInteraction && ( !info || !info->canAbort() );
}

NATRON_NAMESPACE_EXIT
