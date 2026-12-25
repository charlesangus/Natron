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

#include "DeepWorldPosition.h"

#include <cmath>
#include <list>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

void
DeepWorldPosition::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobLayerSelectPtr outputLayer = createKnob<KnobLayerSelect>(tr("Output Layer"));
    outputLayer->setName(kDeepWorldPositionParamOutputLayer);
    outputLayer->setWithChannelButtons(false);
    outputLayer->setAllowNone(true);
    outputLayer->setAnimationEnabled(false);
    outputLayer->setIsMetadataSlave(true);
    outputLayer->setDefaultValue(outputLayer->encode("P", std::vector<std::string>()));
    outputLayer->setHintToolTip(tr("The layer the world position is written to, P by default: x, y and z go to its "
                                   "first three channels and any further channel gets 0. A layer the Source lacks is "
                                   "added to the output. A colour layer gets R, G and B and keeps its alpha. None "
                                   "writes nothing. Choosing \"New layer...\" creates a project layer."));
    page->addKnob(outputLayer);
    _outputLayer = outputLayer;

    KnobChoicePtr depthSample = createKnob<KnobChoice>(tr("Depth Sample"));
    depthSample->setName(kDeepWorldPositionParamDepthSample);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("front", tr("Front").toStdString(),
                                       tr("Each sample is placed at its front depth, Z.").toStdString()));
        options.push_back(ChoiceOption("back", tr("Back").toStdString(),
                                       tr("Each sample is placed at its back depth, ZBack.").toStdString()));
        options.push_back(ChoiceOption("average", tr("Average").toStdString(),
                                       tr("Each sample is placed halfway between its front and back depths.").toStdString()));
        depthSample->populateChoices(options);
    }
    depthSample->setDefaultValue((int)eDepthSampleFront);
    depthSample->setHintToolTip(tr("Which depth of a sample with a thickness is unprojected."));
    page->addKnob(depthSample);
    _depthSample = depthSample;

    KnobBoolPtr premultipliedOutput = createKnob<KnobBool>(tr("Premultiplied Output"));
    premultipliedOutput->setName(kDeepWorldPositionParamPremultipliedOutput);
    premultipliedOutput->setDefaultValue(true);
    premultipliedOutput->setHintToolTip(tr("Multiply the position written by the sample's alpha. Off writes the "
                                           "unpremultiplied position."));
    page->addKnob(premultipliedOutput);
    _premultipliedOutput = premultipliedOutput;

    KnobStringPtr cameraPath = createKnob<KnobString>(tr("Camera Path"));
    cameraPath->setName(kDeepWorldPositionParamCameraPath);
    cameraPath->setDefaultValue(std::string());
    cameraPath->setAnimationEnabled(false);
    cameraPath->setHintToolTip(tr("The path of the camera prim in the scene on the Camera input. Empty uses the "
                                  "scene's first camera."));
    page->addKnob(cameraPath);
    _cameraPath = cameraPath;

    KnobChoicePtr fitMode = createKnob<KnobChoice>(tr("Fit Mode"));
    fitMode->setName(kDeepWorldPositionParamFitMode);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("fill", tr("Fill").toStdString(),
                                       tr("The aperture fills the format: the side that does not fit is cropped.").toStdString()));
        options.push_back(ChoiceOption("horizontal", tr("Horizontal").toStdString(),
                                       tr("The aperture's width fills the format's; its height is cropped or extended.").toStdString()));
        options.push_back(ChoiceOption("vertical", tr("Vertical").toStdString(),
                                       tr("The aperture's height fills the format's; its width is cropped or extended.").toStdString()));
        fitMode->populateChoices(options);
    }
    fitMode->setDefaultValue(0);
    fitMode->setAnimationEnabled(false);
    fitMode->setHintToolTip(tr("How the camera's aperture is conformed to the Source's format when their shapes differ."));
    page->addKnob(fitMode);
    _fitMode = fitMode;

    NodePtr node = getNode();
    if (node) {
        node->declareLayerKnob(outputLayer, 0, LayerKnobSpec::eRoleTarget);
    }
} // DeepWorldPosition::initializeKnobs

float
DeepWorldPosition::sampleDepth(DepthSampleEnum mode,
                               float zFront,
                               float zBack)
{
    switch (mode) {
    case eDepthSampleBack:
        return zBack;
    case eDepthSampleAverage:
        return (zFront + zBack) * 0.5f;
    case eDepthSampleFront:
    default:
        return zFront;
    }
}

bool
DeepWorldPosition::unproject(const std::array<double, 16>& cameraToWorld,
                             const std::array<double, 16>& cameraToFrame,
                             double u,
                             double v,
                             double depth,
                             double world[3])
{
    const std::array<double, 16>& m = cameraToFrame;
    // The camera-space point (x, y, -depth, 1) projects to u where its frame x over w equals u,
    // a condition linear in x and y; likewise for v. Two equations, two unknowns.
    double a[4];
    double b[4];
    for (int r = 0; r < 4; ++r) {
        a[r] = m[(std::size_t)(r * 4 + 0)] - u * m[(std::size_t)(r * 4 + 3)];
        b[r] = m[(std::size_t)(r * 4 + 1)] - v * m[(std::size_t)(r * 4 + 3)];
    }
    const double det = a[0] * b[1] - a[1] * b[0];
    if (!(std::abs(det) > 0.) || !std::isfinite(det)) {
        return false;
    }
    const double ra = depth * a[2] - a[3];
    const double rb = depth * b[2] - b[3];
    const double x = (ra * b[1] - a[1] * rb) / det;
    const double y = (a[0] * rb - ra * b[0]) / det;
    const double p[4] = { x, y, -depth, 1. };

    double out[4];
    for (int c = 0; c < 4; ++c) {
        out[c] = 0.;
        for (int r = 0; r < 4; ++r) {
            out[c] += p[r] * cameraToWorld[(std::size_t)(r * 4 + c)];
        }
    }
    if (!(std::abs(out[3]) > 0.) || !std::isfinite(out[3])) {
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        world[c] = out[c] / out[3];
    }

    return true;
} // DeepWorldPosition::unproject

void
DeepWorldPosition::onChannelsSelectorRefreshed()
{
    KnobLayerSelectPtr outputLayer = _outputLayer.lock();
    NodePtr node = getNode();
    AppInstancePtr app = getApp();

    if (!outputLayer || !node || !app) {
        return;
    }
    std::list<ImageLayerDesc> planes;
    node->listLayersForKnob(outputLayer, app->getTimeLine()->currentFrame(), ViewIdx(0), &planes);
    std::string signature;
    for (std::list<ImageLayerDesc>::const_iterator it = planes.begin(); it != planes.end(); ++it) {
        signature += it->getLayerID() + ":" + std::to_string(it->getNumComponents()) + ";";
    }
    {
        std::lock_guard<std::mutex> lock(_registrySignatureMutex);
        if (signature == _registrySignature) {
            return;
        }
        _registrySignature = signature;
    }
    node->markHashDirty();
}

void
DeepWorldPosition::appendNodeContentHash(ContentHasher& h) const
{
    std::lock_guard<std::mutex> lock(_registrySignatureMutex);
    h.appendString(_registrySignature);
}

StatusEnum
DeepWorldPosition::getRegionOfDefinition(U64 /*hash*/,
                                         double time,
                                         const RenderScale& scale,
                                         ViewIdx view,
                                         RectD* rod)
{
    EffectInstancePtr input = getInput(0);

    if (!input) {
        return eStatusReplyDefault;
    }
    bool isProjectFormat = false;

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

StatusEnum
DeepWorldPosition::getPreferredMetadataAt(double /*time*/,
                                          ViewIdx /*view*/,
                                          NodeMetadata& metadata)
{
    // The scene payload is one per layer stack, not per frame, so nothing upstream tells the
    // cache that an animated camera changes the result from frame to frame.
    if (getInput(1)) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

std::vector<std::string>
DeepWorldPosition::outputChannels(double time,
                                  ViewIdx view)
{
    std::vector<std::string> names;
    KnobLayerSelectPtr outputLayer = _outputLayer.lock();
    const std::string layerID = outputLayer ? outputLayer->getLayer() : std::string();

    if (layerID.empty() || (layerID == kNatronLayerSelectAll)) {
        return names;
    }
    if (ImageLayerDesc::isColorViewID(layerID) || ImageLayerDesc::isColorLayer(layerID)) {
        // The colour storage, not the "rgb" colour view: channelName() maps only storage to the
        // bare R, G and B deep channels, and names a view's channels "rgb.R" and so on.
        const ImageLayerDesc& rgb = ImageLayerDesc::getRGBComponents();
        for (int c = 0; c < 3; ++c) {
            names.push_back(DeepLayers::channelName(rgb, c));
        }

        return names;
    }

    ImageLayerDesc desc;
    bool found = false;
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project && project->findLayer(layerID, &desc)) {
        found = true;
    } else {
        std::list<ImageLayerDesc> present;
        getPresentLayers(time, view, 0, &present);
        for (std::list<ImageLayerDesc>::const_iterator it = present.begin(); it != present.end(); ++it) {
            if (it->getLayerID() == layerID) {
                desc = *it;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        return names;
    }
    for (int c = 0; c < desc.getNumComponents(); ++c) {
        const std::string name = DeepLayers::channelName(desc, c);
        if (!name.empty() && (name != "A") && (name != "Z") && (name != "ZBack")) {
            names.push_back(name);
        }
    }

    return names;
} // DeepWorldPosition::outputChannels

void
DeepWorldPosition::getDeepLayers(double time,
                                 ViewIdx view,
                                 std::list<ImageLayerDesc>* layers)
{
    std::list<ImageLayerDesc> fromSource;
    getPresentLayers(time, view, 0, &fromSource);

    std::vector<std::string> names;
    std::set<std::string> seen;
    for (std::list<ImageLayerDesc>::const_iterator it = fromSource.begin(); it != fromSource.end(); ++it) {
        for (int c = 0; c < it->getNumComponents(); ++c) {
            const std::string name = DeepLayers::channelName(*it, c);
            if (!name.empty() && seen.insert(name).second) {
                names.push_back(name);
            }
        }
    }
    if (getInput(1)) {
        const std::vector<std::string> written = outputChannels(time, view);
        for (std::size_t i = 0; i < written.size(); ++i) {
            if (seen.insert(written[i]).second) {
                names.push_back(written[i]);
            }
        }
    }
    if (names.empty()) {
        return;
    }
    DeepLayers::groupDeepChannels(names, layers);
}

StatusEnum
DeepWorldPosition::renderDeep(const DeepRenderActionArgs& args)
{
    const EffectInstancePtr source = getInput(0);
    const DeepImagePtr input = source ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to place: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }

    const EffectInstancePtr cameraInput = getInput(1);
    if (!cameraInput) {
        setPersistentMessage(eMessageTypeError, tr("No camera to unproject through: nothing is connected to Camera. "
                                                   "The deep data passes through unchanged.")
                                                    .toStdString());

        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
    }

    const NodeMetadataConstPtr sourceMetadata = source->getRenderMetadata(args.time, args.view);
    const RectI format = sourceMetadata ? sourceMetadata->getOutputFormat() : RectI();
    const double par = sourceMetadata ? sourceMetadata->getPixelAspectRatio(-1) : 1.;
    if (format.isNull()) {
        setPersistentMessage(eMessageTypeError, tr("The Source has no format to place the camera's frame on. "
                                                   "The deep data passes through, with zeros in the Output Layer channels it lacks.")
                                                    .toStdString());

        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), outputChannels(args.time, args.view));
    }

    std::string error;
    ScenePayload scene;
    std::array<double, 16> cameraToWorld;
    std::array<double, 16> cameraToFrame;
    std::string usedPath;
    const KnobStringPtr cameraPath = _cameraPath.lock();
    const KnobChoicePtr fitMode = _fitMode.lock();
    const double aspect = (double)format.width() * par / (double)format.height();
    if ((cameraInput->evaluateScene(EvaluateSceneArgs(args.time, args.view), &scene, &error) != eRenderRoIRetCodeOk)
        || !GeoCameraProjection::cameraMatrices(scene, cameraPath ? cameraPath->getValue() : std::string(), args.time,
                                                getApp()->getProjectFrameRate(), aspect, fitMode ? fitMode->getValue() : 0,
                                                &cameraToWorld, &cameraToFrame, &usedPath, &error, SceneEvaluationContext::current().loadSet, [this]() { return aborted(); })) {
        if (!aborted()) {
            setPersistentMessage(eMessageTypeError, tr("No camera to unproject through: %1 The deep data passes through, with zeros in the Output Layer channels it lacks.").arg(QString::fromStdString(error)).toStdString());
        }

        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), outputChannels(args.time, args.view));
    }
    clearPersistentMessage(false);

    const std::vector<std::string> channels = outputChannels(args.time, args.view);
    if (channels.empty()) {
        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
    }

    const KnobChoicePtr depthSampleKnob = _depthSample.lock();
    const KnobBoolPtr premultipliedKnob = _premultipliedOutput.lock();
    const DepthSampleEnum depthSample = (DepthSampleEnum)(depthSampleKnob ? depthSampleKnob->getValueAtTime(args.time) : 0);
    const bool premultiplied = premultipliedKnob ? premultipliedKnob->getValueAtTime(args.time) : true;
    const double scale = 1. / (double)(1u << args.mipmapLevel);

    return renderDeepFromInput(args, input, channels, -1, [&cameraToWorld, &cameraToFrame, format, scale, depthSample, premultiplied](int x, int y, const DeepPixelView& in, const MutableDeepPixelView& out) {
        const double u = (((double)x + 0.5) / scale - (double)format.x1) / (double)format.width();
        const double v = (((double)y + 0.5) / scale - (double)format.y1) / (double)format.height();
        const float* alpha = (in.alphaChannelIndex >= 0) ? in.channels[in.alphaChannelIndex] : nullptr;
        for (int s = 0; s < in.numSamples; ++s) {
            const float zFront = in.z[s];
            const float zBack = in.zback ? in.zback[s] : zFront;
            double world[3] = { 0., 0., 0. };
            if (!unproject(cameraToWorld, cameraToFrame, u, v, (double)sampleDepth(depthSample, zFront, zBack), world)) {
                world[0] = world[1] = world[2] = 0.;
            }
            const double weight = (premultiplied && alpha) ? (double)alpha[s] : 1.;
            for (int c = 0; c < out.numChannels; ++c) {
                out.channels[c][s] = (c < 3) ? (float)(world[c] * weight) : 0.f;
            }
        }
    });
} // DeepWorldPosition::renderDeep

NATRON_NAMESPACE_EXIT
