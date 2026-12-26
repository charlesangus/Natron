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

#include "CardProject25D.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointF>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Image.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Transform/LensModelsGpu.h"
#include "Engine/Nodes/Transform/WarpGpu.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

// Displacements in normalized frame units, on a grid of map pixels; NaN where there is no image.
struct CardProject25DMapField {
    int width = 0;
    int height = 0;
    std::vector<float> d;
    U64 key = 0;

    bool lookup(double nx,
                double ny,
                double* dx,
                double* dy) const
    {
        if ((width <= 0) || (height <= 0) || !std::isfinite(nx) || !std::isfinite(ny)) {
            return false;
        }
        // Past the map's edge the displacement stays that of its edge.
        const double gx = std::clamp(nx * width - 0.5, 0., (double)(width - 1));
        const double gy = std::clamp(ny * height - 0.5, 0., (double)(height - 1));
        const int x0 = (int)std::floor(gx);
        const int y0 = (int)std::floor(gy);
        const int x1 = std::min(x0 + 1, width - 1);
        const int y1 = std::min(y0 + 1, height - 1);
        const double fx = gx - x0;
        const double fy = gy - y0;
        double out[2];
        for (int c = 0; c < 2; ++c) {
            const double a = d[((std::size_t)y0 * width + x0) * 2 + c];
            const double b = d[((std::size_t)y0 * width + x1) * 2 + c];
            const double e = d[((std::size_t)y1 * width + x0) * 2 + c];
            const double f = d[((std::size_t)y1 * width + x1) * 2 + c];
            out[c] = (a * (1. - fx) + b * fx) * (1. - fy) + (e * (1. - fx) + f * fx) * fy;
        }
        if (!std::isfinite(out[0]) || !std::isfinite(out[1])) {
            return false;
        }
        *dx = out[0];
        *dy = out[1];

        return true;
    }

    // A canonical point of frame moved by the map; false where the map has no image.
    bool apply(const RectD& frame,
               double* x,
               double* y) const
    {
        const double w = frame.width();
        const double h = frame.height();
        if (!(w > 0.) || !(h > 0.)) {
            return false;
        }
        const double nx = (*x - frame.x1) / w;
        const double ny = (*y - frame.y1) / h;
        double dx = 0.;
        double dy = 0.;
        if (!lookup(nx, ny, &dx, &dy)) {
            return false;
        }
        *x = frame.x1 + (nx + dx) * w;
        *y = frame.y1 + (ny + dy) * h;

        return true;
    }
};

struct CardProject25DScenes {
    ScenePayload render;
    ScenePayload projection;
    // Whether projection comes from the Projection input rather than Render.
    bool separate = false;
};

namespace {

void
appendUnique(const ImageLayerDesc& layer,
             std::list<ImageLayerDesc>* layers)
{
    if (std::find(layers->begin(), layers->end(), layer) == layers->end()) {
        layers->push_back(layer);
    }
}

bool
inputRegion(const EffectInstancePtr& input,
            double time,
            ViewIdx view,
            const RenderScale& scale,
            RectD* rod)
{
    if (!input) {
        return false;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat) != eStatusFailed;
}

RectD
canonicalFormat(const RectI& format,
                double par)
{
    return RectD(format.x1 * par, format.y1, format.x2 * par, format.y2);
}

double
frameAspect(const RectD& frame)
{
    return (frame.height() > 0.) ? frame.width() / frame.height() : 1.;
}

U64
hashBytes(U64 h,
          const void* data,
          std::size_t size)
{
    const unsigned char* bytes = (const unsigned char*)data;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= bytes[i];
        h *= 1099511628211ULL;
    }

    return h;
}

// The projection camera's path: without a Projection input an empty path is the Render camera.
std::string
projectionPathOf(const CardProject25DScenes& scenes,
                 const std::string& projectionPath,
                 const std::string& renderPath)
{
    return (!scenes.separate && projectionPath.empty()) ? renderPath : projectionPath;
}

QString
describePath(const std::string& path)
{
    return path.empty() ? EffectInstance::tr("(first camera)") : QString::fromStdString(path);
}

LensModels::Frame
lensFrame(const RectD& canonical,
          double par)
{
    return LensModels::Frame { canonical.x1 / par, canonical.y1, canonical.x2 / par, canonical.y2, par };
}

// A canonical point of a format whose pixel aspect ratio is par, moved by a lens over that format.
bool
lensMove(const LensModels::Model& model,
         LensModels::Direction direction,
         double par,
         double* x,
         double* y)
{
    LensModels::Sample s;
    if (!model.map(direction, *x / par, *y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
        return false;
    }
    *x = s.x * par;
    *y = s.y;

    return true;
}

std::string
lensSideMessage(const QString& side,
                const std::string& message)
{
    return EffectInstance::tr("%1: %2").arg(side, QString::fromStdString(message)).toStdString();
}

void
appendLine(std::string* text,
           const std::string& line)
{
    if (line.empty() || (text->find(line) != std::string::npos)) {
        return;
    }
    if (!text->empty()) {
        *text += "\n";
    }
    *text += line;
}

void
setEnabledIf(const KnobIPtr& knob,
             bool enabled)
{
    if (knob) {
        knob->setAllDimensionsEnabled(enabled);
    }
}

// On the main thread, a value set while a render runs is queued: getValue() sees it at once, but
// getValueAtTime() of an unanimated dimension reads the render's copy until the queue drains. The
// gizmo adds each drag step to the value, so it must read what the user last set.
double
liveValue(const KnobDoublePtr& knob,
          int dimension,
          double time,
          ViewIdx view)
{
    const QCoreApplication* app = QCoreApplication::instance();
    if (app && (QThread::currentThread() == app->thread()) && !knob->isAnimated(dimension, view) && knob->getExpression(dimension).empty()
        && !knob->hasDrivers() && !knob->getMaster(dimension).second) {
        return knob->getValue(dimension, view);
    }

    return knob->getValueAtTime(time, dimension, view);
}

const char* const kTransformOrders[] = { "SRT", "STR", "RST", "RTS", "TSR", "TRS" };
const char* const kRotateOrders[] = { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" };

} // namespace

CardProject25D::CardProject25D(NodePtr node)
    : StagedImageEffect(node)
{
    _renderMenu.refresh.setRerun([this]() { return refreshCameraMenu(&_renderMenu, false); });
    _projectionMenu.refresh.setRerun([this]() { return refreshCameraMenu(&_projectionMenu, true); });
}

CardProject25D::~CardProject25D()
{
    _gizmoWorker.stop();
}

const NodeSpec*
CardProject25D::nodeSpec() const
{
    return &kCardProject25DNodeSpec;
}

const ImagePipelineSpec&
CardProject25D::imagePipelineSpec() const
{
    return kCardProject25DPipeline;
}

std::string
CardProject25D::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kCardProject25DInputSource:
        return tr("The image projected onto the card.").toStdString();
    case kCardProject25DInputRender:
        return tr("The scene holding the camera the card is rendered through.").toStdString();
    case kCardProject25DInputProjection:
        return tr("Optional: the scene holding the camera the Source projects from. Without it, that camera "
                  "comes from the Render input's scene.")
            .toStdString();
    case kCardProject25DInputUndistort:
        return tr("Optional: a lens map taking the distortion out of the Source before projection.").toStdString();
    case kCardProject25DInputRedistort:
        return tr("Optional: a lens map putting the distortion back into the result.").toStdString();
    default:
        return std::string();
    }
}

void
CardProject25D::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();
    const auto addGroup = [this](const auto& parent, const QString& label, const char* name, bool asTab, bool open) {
        KnobGroupPtr group = createKnob<KnobGroup>(label);
        group->setName(name);
        if (asTab) {
            group->setAsTab();
        }
        group->setDefaultValue(open);
        parent->addKnob(group);

        return group;
    };
    // The shared knob helpers add their knobs to a page, so those knobs are moved into the group once made.
    const auto moveAddedKnobs = [&page](std::size_t first, const KnobGroupPtr& group) {
        const std::vector<KnobIPtr> children = page->getChildren();
        for (std::size_t i = first; i < children.size(); ++i) {
            page->removeKnob(children[i].get());
            group->addKnob(children[i]);
        }
    };

    const auto createLensKnob = [this](const KnobPagePtr& lensPage, const QString& label, const char* name, const QString& hint) {
        KnobChoicePtr lens = createKnob<KnobChoice>(label);
        lens->setName(name);
        lens->setHintToolTip(hint);
        lens->setMatchesExactID(true);
        lens->setAnimationEnabled(false);
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(SceneLensSource::defaultLensId(), "Default", ""));
        options.push_back(ChoiceOption(SceneLensSource::noneLensId(), "None", ""));
        lens->populateChoices(options);
        lens->setDefaultValue(0);
        lensPage->addKnob(lens);

        return KnobChoiceWPtr(lens);
    };

    _renderMenu.knobs.create(this, page, kCardProject25DParamRenderCamera, kCardProject25DParamRenderCameraPath,
                             tr("The cameras of the Render input's scene. Picking one sets Render Camera Path."),
                             tr("The camera the card is rendered through. Empty for the scene's first camera."));
    _renderMenu.knobs.menu.lock()->setLabel(tr("Render Camera"));
    _renderMenu.knobs.path.lock()->setLabel(tr("Render Camera Path"));
    _renderMenu.lens = createLensKnob(page, tr("Render Lens"), kCardProject25DParamRenderLens,
                                      tr("The lens of the Render camera that puts the distortion into the result while the "
                                         "Redistort input is not connected. Default is the camera's first lens; None and a "
                                         "camera with no lens distort nothing."));

    _projectionMenu.knobs.create(this, page, kCardProject25DParamProjectionCamera, kCardProject25DParamProjectionCameraPath,
                                 tr("The cameras of the Projection input's scene, or of the Render input's without one. "
                                    "Picking one sets Projection Camera Path."),
                                 tr("The camera the Source projects from. Empty for the Render camera when the Projection "
                                    "input is not connected, else for the Projection scene's first camera."));
    _projectionMenu.knobs.menu.lock()->setLabel(tr("Projection Camera"));
    _projectionMenu.knobs.path.lock()->setLabel(tr("Projection Camera Path"));
    _projectionMenu.lens = createLensKnob(page, tr("Projection Lens"), kCardProject25DParamProjectionLens,
                                          tr("The lens of the Projection camera that takes the distortion out of the Source "
                                             "while the Undistort input is not connected, read at Projection Frame under "
                                             "Frame Hold. Default is the camera's first lens; None and a camera with no lens "
                                             "distort nothing."));

    const auto length = [&](const char* name, const QString& label, double value, const QString& hint) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label);
        knob->setName(name);
        knob->setDefaultValue(value);
        knob->setMinimum(0.);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(100.);
        knob->setHintToolTip(hint);
        page->addKnob(knob);

        return knob;
    };
    // A 50 mm lens on a 36 mm, 16:9 aperture, 10 units away, as a default camera is.
    _distance = length(kCardProject25DParamDistance, tr("Distance"), 10.,
                       tr("How far in front of the projecting camera Place In Front Of Camera puts the card."));
    _cardWidth = length(kCardProject25DParamCardWidth, tr("Card Width"), 7.2, tr("The card's width in world units, before Scale."));
    _cardHeight = length(kCardProject25DParamCardHeight, tr("Card Height"), 4.05, tr("The card's height in world units, before Scale."));

    KnobButtonPtr place = createKnob<KnobButton>(tr("Place In Front Of Camera"));
    place->setName(kCardProject25DParamPlaceInFrontOfCamera);
    place->setHintToolTip(tr("Sets Translate, Rotate, Scale, Uniform Scale, Card Width and Card Height so the card faces "
                             "the projecting camera at Distance and fills its frame, at Projection Frame with Frame "
                             "Hold on and at the current frame without."));
    page->addKnob(place);
    _placeInFront = place;

    KnobBoolPtr frameHold = createKnob<KnobBool>(tr("Frame Hold"));
    frameHold->setName(kCardProject25DParamFrameHold);
    frameHold->setDefaultValue(true);
    frameHold->setHintToolTip(tr("Holds the projecting camera at Projection Frame. Off, it follows the current frame."));
    page->addKnob(frameHold);
    _frameHold = frameHold;

    KnobDoublePtr projectionFrame = createKnob<KnobDouble>(tr("Projection Frame"));
    projectionFrame->setName(kCardProject25DParamProjectionFrame);
    projectionFrame->setDefaultValue(1.);
    projectionFrame->setIncrement(1.);
    projectionFrame->setHintToolTip(tr("The frame the projecting camera, and with Hold Source the Source, are held at. "
                                       "Set to the current frame when the node is created."));
    page->addKnob(projectionFrame);
    _projectionFrame = projectionFrame;

    KnobBoolPtr holdSource = createKnob<KnobBool>(tr("Hold Source"));
    holdSource->setName(kCardProject25DParamHoldSource);
    holdSource->setDefaultValue(true);
    holdSource->setHintToolTip(tr("With Frame Hold, reads the Source at Projection Frame too."));
    page->addKnob(holdSource);
    _holdSource = holdSource;

    KnobDoublePtr motionBlur = createKnob<KnobDouble>(tr("Motion Blur"));
    motionBlur->setName(kCardProject25DParamMotionBlur);
    motionBlur->setHintToolTip(tr("Quality of motion blur rendering. 0 disables motion blur, 1 is a good value. Increasing this slows down rendering."));
    motionBlur->setMinimum(0.);
    motionBlur->setMaximum(100.);
    motionBlur->setDisplayMinimum(0.);
    motionBlur->setDisplayMaximum(4.);
    motionBlur->setIncrement(0.01);
    motionBlur->setDefaultValue(0.);
    page->addKnob(motionBlur);
    _motionBlur = motionBlur;

    KnobDoublePtr shutter = createKnob<KnobDouble>(tr("Shutter"));
    shutter->setName(kCardProject25DParamShutter);
    shutter->setHintToolTip(tr("Controls how long (in frames) the shutter should remain open."));
    shutter->setMinimum(0.);
    shutter->setMaximum(2.);
    shutter->setDisplayMinimum(0.);
    shutter->setDisplayMaximum(2.);
    shutter->setIncrement(0.01);
    shutter->setDefaultValue(0.5);
    page->addKnob(shutter);
    _shutter = shutter;

    KnobGroupPtr shutterGroup = addGroup(page, tr("Shutter"), "shutterGroup", false, false);

    KnobChoicePtr shutterOffset = createKnob<KnobChoice>(tr(kResamplerParamShutterOffsetLabel));
    shutterOffset->setName(kCardProject25DParamShutterOffset);
    shutterOffset->setHintToolTip(tr(kResamplerParamShutterOffsetHint));
    {
        const std::vector<Resampler::ChoiceOption>& offsets = Resampler::shutterOffsetOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            options.push_back(ChoiceOption(offsets[i].id, offsets[i].label, offsets[i].hint));
        }
        shutterOffset->populateChoices(options);
    }
    shutterOffset->setDefaultValue((int)Resampler::eShutterOffsetStart);
    shutterGroup->addKnob(shutterOffset);
    _shutterOffset = shutterOffset;

    KnobDoublePtr shutterCustomOffset = createKnob<KnobDouble>(tr("Shutter Custom Offset"));
    shutterCustomOffset->setName(kCardProject25DParamShutterCustomOffset);
    shutterCustomOffset->setHintToolTip(tr(kResamplerParamShutterCustomOffsetHint));
    shutterCustomOffset->setMinimum(-1.);
    shutterCustomOffset->setMaximum(1.);
    shutterCustomOffset->setDisplayMinimum(-1.);
    shutterCustomOffset->setDisplayMaximum(1.);
    shutterCustomOffset->setIncrement(0.1);
    shutterCustomOffset->setDefaultValue(0.);
    shutterGroup->addKnob(shutterCustomOffset);
    _shutterCustomOffset = shutterCustomOffset;

    KnobGroupPtr cardTab = addGroup(page, tr("Card"), "card", true, true);

    KnobChoicePtr fitMode = createKnob<KnobChoice>(tr("Fit Mode"));
    fitMode->setName(kCardProject25DParamFitMode);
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
    fitMode->setHintToolTip(tr("How each camera's aperture is conformed to its format when their shapes differ: the "
                               "Source's for the projection camera, the output's for the Render camera."));
    cardTab->addKnob(fitMode);
    _fitMode = fitMode;

    const auto vector3 = [&](const char* name, const QString& label, double value, const QString& hint) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label, 3);
        knob->setName(name);
        for (int i = 0; i < 3; ++i) {
            knob->setDefaultValue(value, i);
        }
        knob->setHintToolTip(hint);
        cardTab->addKnob(knob);

        return knob;
    };
    KnobDoublePtr translate = vector3(kCardProject25DParamTranslate, tr("Translate"), 0., tr("The card's centre in world space."));
    translate->setDefaultValue(-10., 2);
    _translate = translate;
    _rotate = vector3(kCardProject25DParamRotate, tr("Rotate"), 0., tr("The card's rotation in degrees about X, Y and Z, applied in Rotate Order."));
    _scale = vector3(kCardProject25DParamScale, tr("Scale"), 1., tr("The card's scale along X, Y and Z."));

    KnobDoublePtr uniformScale = createKnob<KnobDouble>(tr("Uniform Scale"));
    uniformScale->setName(kCardProject25DParamUniformScale);
    uniformScale->setDefaultValue(1.);
    uniformScale->setDisplayMinimum(0.);
    uniformScale->setDisplayMaximum(10.);
    uniformScale->setHintToolTip(tr("Multiplies Scale on every axis."));
    cardTab->addKnob(uniformScale);
    _uniformScale = uniformScale;

    const auto orderChoice = [&](const char* name, const QString& label, const char* const* ids, const QString& hint) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        std::vector<ChoiceOption> options;
        for (int i = 0; i < 6; ++i) {
            options.push_back(ChoiceOption(ids[i], ids[i], ""));
        }
        knob->populateChoices(options);
        knob->setDefaultValue(0);
        knob->setAnimationEnabled(false);
        knob->setHintToolTip(hint);
        cardTab->addKnob(knob);

        return knob;
    };
    _transformOrder = orderChoice(kCardProject25DParamTransformOrder, tr("Transform Order"), kTransformOrders,
                                  tr("The order scale (S), rotation (R) and translation (T) are applied in, first letter first."));
    _rotateOrder = orderChoice(kCardProject25DParamRotateOrder, tr("Rotate Order"), kRotateOrders,
                               tr("The order the three rotations are applied in: XYZ turns about X first, then Y, then Z."));

    KnobGroupPtr lensMapsTab = addGroup(page, tr("Lens Maps"), "lensMaps", true, true);

    const auto mapKnobs = [&](const KnobGroupPtr& group, MapKnobs* knobs, int inputNb, const QString& prefix, const char* modeName, const char* uName,
                              const char* vName, const char* offsetName, const char* scaleName, const QString& modeHint) {
        KnobChoicePtr mode = createKnob<KnobChoice>(tr("%1 Mode").arg(prefix));
        mode->setName(modeName);
        {
            std::vector<ChoiceOption> options;
            options.push_back(ChoiceOption(kCardProject25DMapModeSTMap, "STMap",
                                           tr("U and V are the position the pixel is read from, 0 to 1 across the frame.").toStdString()));
            options.push_back(ChoiceOption(kCardProject25DMapModeIDistort, "IDistort",
                                           tr("U and V are the offset, in full-resolution pixels, to the position the pixel is read from.").toStdString()));
            mode->populateChoices(options);
        }
        mode->setDefaultValue(0);
        mode->setAnimationEnabled(false);
        mode->setHintToolTip(modeHint);
        group->addKnob(mode);
        knobs->mode = mode;

        KnobChannelSelectPtr channelU = createKnob<KnobChannelSelect>(tr("%1 Channel U").arg(prefix));
        channelU->setName(uName);
        channelU->setAnimationEnabled(false);
        channelU->setDefaultValue(channelU->encode(std::string(kNatronColorViewRGBA) + ".R"));
        channelU->setHintToolTip(tr("The channel of the map holding U. A channel the input does not have, or None, reads 0."));
        group->addKnob(channelU);
        knobs->channelU = channelU;

        KnobChannelSelectPtr channelV = createKnob<KnobChannelSelect>(tr("%1 Channel V").arg(prefix));
        channelV->setName(vName);
        channelV->setAnimationEnabled(false);
        channelV->setDefaultValue(channelV->encode(std::string(kNatronColorViewRGBA) + ".G"));
        channelV->setHintToolTip(tr("The channel of the map holding V. A channel the input does not have, or None, reads 0."));
        group->addKnob(channelV);
        knobs->channelV = channelV;

        KnobDoublePtr uvOffset = createKnob<KnobDouble>(tr("%1 UV Offset").arg(prefix), 2);
        uvOffset->setName(offsetName);
        uvOffset->setDefaultValue(0., 0);
        uvOffset->setDefaultValue(0., 1);
        uvOffset->setHintToolTip(tr("Subtracted from U and V before they are multiplied by the UV Scale."));
        group->addKnob(uvOffset);
        knobs->uvOffset = uvOffset;

        KnobDoublePtr uvScale = createKnob<KnobDouble>(tr("%1 UV Scale").arg(prefix), 2);
        uvScale->setName(scaleName);
        uvScale->setDefaultValue(1., 0);
        uvScale->setDefaultValue(1., 1);
        uvScale->setHintToolTip(tr("Multiplies U and V once the UV Offset is taken off."));
        group->addKnob(uvScale);
        knobs->uvScale = uvScale;

        NodePtr node = getNode();
        if (node) {
            node->declareLayerKnob(channelU, inputNb, LayerKnobSpec::eRoleInputBound);
            node->declareLayerKnob(channelV, inputNb, LayerKnobSpec::eRoleInputBound);
        }
    };
    mapKnobs(addGroup(lensMapsTab, tr("Undistort"), "undistort", false, true), &_undistort, kCardProject25DInputUndistort,
             tr("Undistort"), kCardProject25DParamUndistortMode,
             kCardProject25DParamUndistortChannelU, kCardProject25DParamUndistortChannelV, kCardProject25DParamUndistortUVOffset,
             kCardProject25DParamUndistortUVScale,
             tr("How the Undistort map reads: per position of the undistorted Source, where the Source is read from. "
                "Without it, and with a Redistort map, it is the Redistort map's numerical inverse, which assumes both "
                "cameras share one lens."));
    mapKnobs(addGroup(lensMapsTab, tr("Redistort"), "redistort", false, true), &_redistort, kCardProject25DInputRedistort,
             tr("Redistort"), kCardProject25DParamRedistortMode,
             kCardProject25DParamRedistortChannelU, kCardProject25DParamRedistortChannelV, kCardProject25DParamRedistortUVOffset,
             kCardProject25DParamRedistortUVScale,
             tr("How the Redistort map reads: per output position, where the undistorted result is read from. Without "
                "it, and with an Undistort map, it is the Undistort map's numerical inverse, which assumes both cameras "
                "share one lens."));

    KnobGroupPtr outputTab = addGroup(page, tr("Output"), "output", true, true);

    KnobChoicePtr formatFrom = createKnob<KnobChoice>(tr("Format From"));
    formatFrom->setName(kCardProject25DParamFormatFrom);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kCardProject25DFormatFromSource, tr("Source").toStdString(), tr("The output has the Source's format.").toStdString()));
        options.push_back(ChoiceOption(kCardProject25DFormatFromFormat, tr("Format").toStdString(), tr("The output has the Format below.").toStdString()));
        formatFrom->populateChoices(options);
    }
    formatFrom->setDefaultValue(0);
    formatFrom->setAnimationEnabled(false);
    formatFrom->setHintToolTip(tr("The output format, which the Render camera's frame spans."));
    outputTab->addKnob(formatFrom);
    _formatFrom = formatFrom;

    std::size_t firstAdded = page->getChildren().size();
    const ExtentKnobs::FormatKnobSet formatKnobs = ExtentKnobs::createFormatKnobs(this, page);
    formatKnobs.choice->setHintToolTip(tr("With Format From set to Format, the output format."));
    _format = formatKnobs.choice;
    _formatSize = formatKnobs.size;
    _formatPar = formatKnobs.par;
    moveAddedKnobs(firstAdded, outputTab);

    KnobChoicePtr outside = createKnob<KnobChoice>(tr("Outside"));
    outside->setName(kCardProject25DParamOutside);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kCardProject25DOutsideBlack, tr("Black").toStdString(), tr("Opaque black, alpha 1.").toStdString()));
        options.push_back(ChoiceOption(kCardProject25DOutsideTransparent, tr("Transparent").toStdString(), tr("Every channel 0.").toStdString()));
        outside->populateChoices(options);
    }
    outside->setDefaultValue(0);
    outside->setHintToolTip(tr("The output where the card does not show: off the card, behind either camera, culled, or "
                               "where a lens map has no position."));
    outputTab->addKnob(outside);
    _outside = outside;

    KnobChoicePtr filter = createKnob<KnobChoice>(tr(kResamplerParamFilterTypeLabel));
    filter->setName(kResamplerParamFilterType);
    filter->setHintToolTip(tr(kResamplerParamFilterTypeHint));
    {
        const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            options.push_back(ChoiceOption(filters[i].id, filters[i].label, filters[i].hint));
        }
        filter->populateChoices(options);
    }
    filter->setDefaultValue((int)Resampler::eFilterCubic);
    filter->setAddNewLine(false);
    filter->setSpacingBetweenItems(1);
    outputTab->addKnob(filter);
    _filter = filter;

    KnobBoolPtr clamp = createKnob<KnobBool>(tr(kResamplerParamFilterClampLabel));
    clamp->setName(kResamplerParamFilterClamp);
    clamp->setHintToolTip(tr(kResamplerParamFilterClampHint));
    clamp->setDefaultValue(false);
    clamp->setAddNewLine(false);
    clamp->setSpacingBetweenItems(1);
    outputTab->addKnob(clamp);
    _clamp = clamp;

    firstAdded = page->getChildren().size();
    _filterKnobs.create(this, page, filter, clamp);
    moveAddedKnobs(firstAdded, outputTab);

    KnobBoolPtr backFaceCull = createKnob<KnobBool>(tr("Back Face Cull"));
    backFaceCull->setName(kCardProject25DParamBackFaceCull);
    backFaceCull->setDefaultValue(false);
    backFaceCull->setHintToolTip(tr("Shows nothing of the card when its back faces the Render camera."));
    outputTab->addKnob(backFaceCull);
    _backFaceCull = backFaceCull;

    firstAdded = page->getChildren().size();
    addStageKnobs(page);
    moveAddedKnobs(firstAdded, outputTab);

    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
    updateFrameHoldEnabled();
} // CardProject25D::initializeKnobs

void
CardProject25D::onEffectCreated(bool /*mayCreateFileDialog*/,
                                const CreateNodeArgs& args)
{
    if (args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization)) {
        return;
    }
    KnobDoublePtr projectionFrame = _projectionFrame.lock();
    if (projectionFrame) {
        projectionFrame->setValue(getApp()->getTimeLine()->currentFrame());
    }
    _placementPending = true;
    if (getInput(kCardProject25DInputRender)) {
        placeIfUntouched();
    }
}

void
CardProject25D::quitBackgroundWork(bool blocking)
{
    _renderMenu.refresh.quit(blocking);
    _projectionMenu.refresh.quit(blocking);
    _gizmoWorker.drain(blocking);
}

bool
CardProject25D::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    bool menuStale = false;
    if (_renderMenu.knobs.knobChanged(k, reason, &menuStale) || _projectionMenu.knobs.knobChanged(k, reason, &menuStale)) {
        if (menuStale) {
            scheduleCameraMenuRefresh();
        }

        return true;
    }
    KnobButtonPtr place = _placeInFront.lock();
    if (place && (k == place.get())) {
        std::string error;
        if (placeInFrontOfCamera(&error)) {
            clearPersistentMessage(false);
        } else if (!error.empty()) {
            setPersistentMessage(eMessageTypeWarning, tr("Place In Front Of Camera: %1").arg(QString::fromStdString(error)).toStdString());
        }

        return true;
    }
    KnobBoolPtr frameHold = _frameHold.lock();
    KnobChoicePtr formatFrom = _formatFrom.lock();
    if ((frameHold && (k == frameHold.get())) || (formatFrom && (k == formatFrom.get()))) {
        updateFrameHoldEnabled();

        return true;
    }
    KnobChoicePtr filter = _filter.lock();
    if (filter && (k == filter.get())) {
        _filterKnobs.updateVisibility(time, (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view));

        return true;
    }

    return false;
}

void
CardProject25D::onKnobsLoaded()
{
    StagedImageEffect::onKnobsLoaded();
    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
    updateFrameHoldEnabled();
    scheduleCameraMenuRefresh();
}

void
CardProject25D::onInputChanged(int inputNo)
{
    StagedImageEffect::onInputChanged(inputNo);
    scheduleCameraMenuRefresh();
    if ((inputNo == kCardProject25DInputRender) && _placementPending && getInput(inputNo)) {
        // Queued for the same reason as the menus: the upstream scene has not settled yet.
        QMetaObject::invokeMethod(this, [this]() { placeIfUntouched(); }, Qt::QueuedConnection);
    }
}

void
CardProject25D::onNodeHashChanged(U64 hash)
{
    StagedImageEffect::onNodeHashChanged(hash);
    _sceneMaps = false;
    scheduleCameraMenuRefresh();
}

void
CardProject25D::updateFrameHoldEnabled()
{
    KnobBoolPtr frameHold = _frameHold.lock();
    const bool held = !frameHold || frameHold->getValue();
    setEnabledIf(_projectionFrame.lock(), held);
    setEnabledIf(_holdSource.lock(), held);
    KnobChoicePtr formatFrom = _formatFrom.lock();
    setEnabledIf(_format.lock(), formatFrom && (formatFrom->getValue() == 1));
}

void
CardProject25D::placeIfUntouched()
{
    if (!_placementPending || !getInput(kCardProject25DInputRender)) {
        return;
    }
    const KnobIPtr card[] = { _translate.lock(), _rotate.lock(), _scale.lock(), _uniformScale.lock(), _cardWidth.lock(), _cardHeight.lock() };
    for (const KnobIPtr& knob : card) {
        if (knob && knob->hasModifications()) {
            _placementPending = false;

            return;
        }
    }
    std::string error;
    if (placeInFrontOfCamera(&error)) {
        _placementPending = false;
    }
}

bool
CardProject25D::placeInFrontOfCamera(std::string* error)
{
    const double now = getCurrentTime();
    const ViewIdx view(0);
    Settings settings;
    readSettings(now, view, &settings);
    Frames frames;
    if (!getFrames(now, view, &frames)) {
        *error = tr("There is no Source format to fit the card to.").toStdString();

        return false;
    }
    Scenes scenes;
    if (!evaluateScenes(now, view, &scenes, error)) {
        return false;
    }
    const std::string path = projectionPathOf(scenes, settings.projectionPath, settings.renderPath);
    const double frame = settings.frameHold ? settings.projectionFrame : now;
    CardProjectMath::FrameMatrix cameraToWorld;
    CardProjectMath::FrameMatrix cameraToFrame;
    std::string usedPath;
    std::string cameraError;
    if (!GeoCameraProjection::cameraMatrices(scenes.projection, path, frame, getApp()->getProjectFrameRate(), frameAspect(frames.source),
                                             settings.fitMode, &cameraToWorld, &cameraToFrame, &usedPath, &cameraError)) {
        *error = tr("Projection Camera %1 does not resolve: %2").arg(describePath(path)).arg(QString::fromStdString(cameraError)).toStdString();

        return false;
    }
    KnobDoublePtr distance = _distance.lock();
    KnobChoicePtr transformOrder = _transformOrder.lock();
    KnobChoicePtr rotateOrder = _rotateOrder.lock();
    const GeoTransformOrderEnum tOrder = (GeoTransformOrderEnum)std::clamp(transformOrder ? transformOrder->getValue() : 0, 0, 5);
    const GeoRotateOrderEnum rOrder = (GeoRotateOrderEnum)std::clamp(rotateOrder ? rotateOrder->getValue() : 0, 0, 5);
    CardProjectMath::Placement placement;
    if (!CardProjectMath::placeInFront(cameraToWorld, cameraToFrame, distance ? distance->getValue() : 10., tOrder, rOrder, &placement)) {
        *error = tr("The frame of camera %1 does not reach Distance.").arg(QString::fromStdString(usedPath)).toStdString();

        return false;
    }
    KnobDoublePtr translate = _translate.lock();
    KnobDoublePtr rotate = _rotate.lock();
    KnobDoublePtr scale = _scale.lock();
    KnobDoublePtr uniformScale = _uniformScale.lock();
    KnobDoublePtr cardWidth = _cardWidth.lock();
    KnobDoublePtr cardHeight = _cardHeight.lock();
    if (!translate || !rotate || !scale || !uniformScale || !cardWidth || !cardHeight) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        translate->setValue(placement.translate[i], ViewSpec::all(), i);
        rotate->setValue(placement.rotateDegrees[i], ViewSpec::all(), i);
        scale->setValue(1., ViewSpec::all(), i);
    }
    uniformScale->setValue(1.);
    cardWidth->setValue(placement.width);
    cardHeight->setValue(placement.height);

    return true;
} // CardProject25D::placeInFrontOfCamera

void
CardProject25D::refreshCameraMenus()
{
    refreshCameraMenu(&_renderMenu, false);
    refreshCameraMenu(&_projectionMenu, true);
}

void
CardProject25D::scheduleCameraMenuRefresh()
{
    CameraMenu* const menus[2] = { &_renderMenu, &_projectionMenu };
    for (int i = 0; i < 2; ++i) {
        CameraMenu* menu = menus[i];
        if (menu->pending.exchange(true)) {
            continue;
        }
        // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
        QMetaObject::invokeMethod(this, [this, menu, i]() {
            menu->pending = false;
            refreshCameraMenu(menu, i == 1); }, Qt::QueuedConnection);
    }
}

std::shared_ptr<SceneMenuJob>
CardProject25D::refreshCameraMenu(CameraMenu* menu,
                                  bool projection)
{
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = menu->refresh.getContext(this, &noViewer);
    EffectInstancePtr input = getInput(projection ? kCardProject25DInputProjection : kCardProject25DInputRender);
    // The camera the lens menu lists the lenses of, as resolveLenses() picks it.
    std::string lensPath = menu->knobs.getPath();
    if (!input && projection) {
        input = getInput(kCardProject25DInputRender);
        if (lensPath.empty()) {
            lensPath = _renderMenu.knobs.getPath();
        }
    }
    const double time = getCurrentTime();
    SceneEvaluationContext context = viewerContext;
    if (input) {
        context = SceneNodeAuthoring::getCameraMenuContext(viewerContext, menu->knobs.getPath());
        if (!context.hasSameLoadSet(viewerContext)) {
            context.id = menu->refresh.getMappedContextId();
        }
        context.reach = std::make_shared<SceneLoadReach>();
    }
    SceneMenuRefresh::WorkFunc work = [weakInput = EffectInstanceWPtr(input), time, context, lensPath](const SceneMenuJob& job,
                                                                                                       SceneMenuJob::Result* result) {
        // The cameras, then the ids and labels of the lens menu.
        result->lists.resize(3);
        // The menu lists what the whole stage holds.
        if (context.reach) {
            context.reach->add(std::vector<std::string>(1, std::string("/")));
        }
        ScenePayload scene;
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::borrowMenuScene(weakInput, time, context, job, &scene, &lease)) {
            return;
        }
        for (const PXR_NS::SdfPath& path : HydraRender::cameraPaths(lease.getStage())) {
            result->lists[0].push_back(path.GetString());
        }
        result->unsearched = SceneNodeAuthoring::countMenuUnsearched(lease.getStage(), context);
        std::string camera = lensPath;
        if (camera.empty() && !result->lists[0].empty()) {
            camera = result->lists[0].front();
        }
        const bool validPath = PXR_NS::SdfPath::IsValidPathString(camera) && PXR_NS::SdfPath(camera).IsAbsoluteRootOrPrimPath();
        for (const SceneLens::MenuEntry& entry : SceneLens::menuEntries(lease.getStage(), validPath ? PXR_NS::SdfPath(camera) : PXR_NS::SdfPath())) {
            result->lists[1].push_back(entry.id);
            result->lists[2].push_back(entry.label);
        }
    };
    SceneMenuRefresh::ApplyFunc apply = [menu](const std::shared_ptr<SceneMenuJob>& job) {
        if (!menu->refresh.take(job)) {
            return;
        }
        const SceneMenuJob::Result result = job->getResult();
        const std::vector<std::string> none;
        menu->knobs.refreshMenu(result.lists.empty() ? none : result.lists[0], false, result.unsearched, job->hasNoViewer());
        SceneLensSource::applyLensMenu(menu->lens.lock(), (result.lists.size() > 1) ? result.lists[1] : none, (result.lists.size() > 2) ? result.lists[2] : none,
                                       tr("The camera has no lens of this name: nothing is distorted until it has one.").toStdString());
    };

    return menu->refresh.start(this, context, noViewer, work, apply);
} // CardProject25D::refreshCameraMenu

void
CardProject25D::readSettings(double time,
                             ViewIdx view,
                             Settings* settings) const
{
    settings->renderPath = _renderMenu.knobs.getPath();
    settings->projectionPath = _projectionMenu.knobs.getPath();
    for (const CameraMenu* menu : { &_renderMenu, &_projectionMenu }) {
        KnobChoicePtr lens = menu->lens.lock();
        std::string id = lens ? lens->getActiveEntry().id : std::string();
        if (id.empty()) {
            id = SceneLensSource::defaultLensId();
        }
        (menu == &_renderMenu ? settings->renderLens : settings->projectionLens) = id;
    }
    KnobChoicePtr fitMode = _fitMode.lock();
    settings->fitMode = fitMode ? fitMode->getValue() : 0;
    KnobBoolPtr frameHold = _frameHold.lock();
    settings->frameHold = frameHold ? frameHold->getValueAtTime(time, 0, view) : true;
    KnobDoublePtr projectionFrame = _projectionFrame.lock();
    settings->projectionFrame = projectionFrame ? projectionFrame->getValueAtTime(time, 0, view) : time;
    KnobBoolPtr holdSource = _holdSource.lock();
    settings->holdSource = holdSource ? holdSource->getValueAtTime(time, 0, view) : true;
    KnobChoicePtr outside = _outside.lock();
    settings->transparentOutside = outside && (outside->getValueAtTime(time, 0, view) == 1);
    KnobBoolPtr backFaceCull = _backFaceCull.lock();
    settings->backFaceCull = backFaceCull && backFaceCull->getValueAtTime(time, 0, view);
    settings->filter = _filterKnobs.read(time, view);
    KnobBoolPtr clamp = _clamp.lock();
    settings->clamp = clamp && clamp->getValueAtTime(time, 0, view);
    settings->edgeMode = resolvedEdgeMode(time, view);
    KnobDoublePtr motionBlur = _motionBlur.lock();
    settings->motionBlur = motionBlur ? motionBlur->getValueAtTime(time, 0, view) : 0.;
    KnobDoublePtr shutter = _shutter.lock();
    settings->shutter = shutter ? shutter->getValueAtTime(time, 0, view) : 0.5;
    KnobChoicePtr shutterOffset = _shutterOffset.lock();
    settings->shutterOffset = (Resampler::ShutterOffsetEnum)std::clamp(shutterOffset ? shutterOffset->getValueAtTime(time, 0, view) : (int)Resampler::eShutterOffsetStart, 0, 3);
    KnobDoublePtr shutterCustomOffset = _shutterCustomOffset.lock();
    settings->shutterCustomOffset = shutterCustomOffset ? shutterCustomOffset->getValueAtTime(time, 0, view) : 0.;
}

double
CardProject25D::sourceTime(double time,
                           ViewIdx view) const
{
    KnobBoolPtr frameHold = _frameHold.lock();
    KnobBoolPtr holdSource = _holdSource.lock();
    KnobDoublePtr projectionFrame = _projectionFrame.lock();
    if (frameHold && holdSource && projectionFrame && frameHold->getValueAtTime(time, 0, view) && holdSource->getValueAtTime(time, 0, view)) {
        return projectionFrame->getValueAtTime(time, 0, view);
    }

    return time;
}

bool
CardProject25D::outputFormat(double time,
                             ViewIdx view,
                             RectI* format,
                             double* par)
{
    KnobChoicePtr formatFrom = _formatFrom.lock();
    if (formatFrom && (formatFrom->getValue() == 1)) {
        KnobIntPtr size = _formatSize.lock();
        KnobDoublePtr formatPar = _formatPar.lock();
        if (!size || !formatPar) {
            return false;
        }
        *format = RectI(0, 0, size->getValue(0), size->getValue(1));
        *par = formatPar->getValue();

        return !format->isNull() && (*par > 0.);
    }
    const NodeMetadataConstPtr source = getInputMetadataAt(kCardProject25DInputSource, time, view);
    if (!source) {
        return false;
    }
    *format = source->getOutputFormat();
    *par = source->getPixelAspectRatio(-1);

    return !format->isNull() && (*par > 0.);
}

bool
CardProject25D::getFrames(double time,
                          ViewIdx view,
                          Frames* frames)
{
    RectI output;
    if (!outputFormat(time, view, &output, &frames->outputPar)) {
        return false;
    }
    frames->output = canonicalFormat(output, frames->outputPar);
    const NodeMetadataConstPtr source = getInputMetadataAt(kCardProject25DInputSource, time, view);
    if (!source || source->getOutputFormat().isNull()) {
        return false;
    }
    frames->sourcePar = source->getPixelAspectRatio(-1);
    frames->source = canonicalFormat(source->getOutputFormat(), frames->sourcePar);

    return (frames->sourcePar > 0.) && !frames->source.isNull();
}

double
CardProject25D::sourceAspect(double time,
                             ViewIdx view)
{
    Frames frames;

    return getFrames(time, view, &frames) ? frameAspect(frames.source) : 1.;
}

bool
CardProject25D::evaluateScenes(double time,
                               ViewIdx view,
                               Scenes* scenes,
                               std::string* error)
{
    EffectInstancePtr render = getInput(kCardProject25DInputRender);
    if (!render) {
        *error = tr("Nothing is connected to Render.").toStdString();

        return false;
    }
    std::string sceneError;
    const RenderRoIRetCode renderCode = render->evaluateScene(EvaluateSceneArgs(time, view), &scenes->render, &sceneError);
    if (renderCode != eRenderRoIRetCodeOk) {
        *error = (renderCode == eRenderRoIRetCodeAborted) ? std::string() : tr("The Render scene does not evaluate: %1").arg(QString::fromStdString(sceneError)).toStdString();

        return false;
    }
    EffectInstancePtr projection = getInput(kCardProject25DInputProjection);
    scenes->separate = (bool)projection;
    if (!projection) {
        scenes->projection = scenes->render;

        return true;
    }
    const RenderRoIRetCode projectionCode = projection->evaluateScene(EvaluateSceneArgs(time, view), &scenes->projection, &sceneError);
    if (projectionCode != eRenderRoIRetCodeOk) {
        *error = (projectionCode == eRenderRoIRetCodeAborted) ? std::string() : tr("The Projection scene does not evaluate: %1").arg(QString::fromStdString(sceneError)).toStdString();

        return false;
    }

    return true;
}

CardProjectMath::Card
CardProject25D::readCard(double time,
                         ViewIdx view) const
{
    const auto vector3 = [time, view](const KnobDoublePtr& knob, double fallback) {
        std::array<double, 3> v = { fallback, fallback, fallback };
        for (int i = 0; knob && (i < 3); ++i) {
            v[i] = liveValue(knob, i, time, view);
        }

        return v;
    };
    KnobDoublePtr uniformScale = _uniformScale.lock();
    KnobChoicePtr transformOrder = _transformOrder.lock();
    KnobChoicePtr rotateOrder = _rotateOrder.lock();
    KnobDoublePtr cardWidth = _cardWidth.lock();
    KnobDoublePtr cardHeight = _cardHeight.lock();
    CardProjectMath::Card card;
    card.world = CardProjectMath::cardMatrix(vector3(_translate.lock(), 0.), vector3(_rotate.lock(), 0.), vector3(_scale.lock(), 1.),
                                             uniformScale ? liveValue(uniformScale, 0, time, view) : 1.,
                                             (GeoTransformOrderEnum)std::clamp(transformOrder ? transformOrder->getValue() : 0, 0, 5),
                                             (GeoRotateOrderEnum)std::clamp(rotateOrder ? rotateOrder->getValue() : 0, 0, 5));
    card.width = cardWidth ? liveValue(cardWidth, 0, time, view) : 1.;
    card.height = cardHeight ? liveValue(cardHeight, 0, time, view) : 1.;

    return card;
}

bool
CardProject25D::buildProjection(const Scenes& scenes,
                                const Settings& settings,
                                const Frames& frames,
                                double sampleTime,
                                ViewIdx view,
                                CardProjectMath::Projection* projection,
                                std::string* error)
{
    const double fps = getApp()->getProjectFrameRate();
    const std::function<bool()> isAborted = [this]() { return aborted(); };
    const SceneLoadSetPtr& loadSet = SceneEvaluationContext::current().loadSet;
    std::string usedPath;
    std::string cameraError;
    CardProjectMath::Camera render;
    render.frame = frames.output;
    if (!GeoCameraProjection::worldToFrame(scenes.render, settings.renderPath, sampleTime, fps, frameAspect(frames.output), settings.fitMode,
                                           &render.worldToFrame, &usedPath, &cameraError, loadSet, isAborted)) {
        *error = aborted() ? std::string()
                           : tr("Render Camera %1 does not resolve: %2").arg(describePath(settings.renderPath)).arg(QString::fromStdString(cameraError)).toStdString();

        return false;
    }
    const std::string path = projectionPathOf(scenes, settings.projectionPath, settings.renderPath);
    const double projectionTime = settings.frameHold ? settings.projectionFrame : sampleTime;
    CardProjectMath::Camera projector;
    projector.frame = frames.source;
    if (!GeoCameraProjection::worldToFrame(scenes.projection, path, projectionTime, fps, frameAspect(frames.source), settings.fitMode,
                                           &projector.worldToFrame, &usedPath, &cameraError, loadSet, isAborted)) {
        *error = aborted() ? std::string()
                           : tr("Projection Camera %1 does not resolve: %2").arg(describePath(path)).arg(QString::fromStdString(cameraError)).toStdString();

        return false;
    }
    *projection = CardProjectMath::build(projector, render, readCard(sampleTime, view), settings.backFaceCull);

    return true;
}

bool
CardProject25D::buildSamples(double time,
                             ViewIdx view,
                             const Settings& settings,
                             const Frames& frames,
                             std::vector<CardProjectMath::Projection>* samples,
                             std::string* error,
                             std::vector<SampleLenses>* lenses,
                             std::string* warning)
{
    if (warning) {
        warning->clear();
    }
    Scenes scenes;
    if (!evaluateScenes(time, view, &scenes, error)) {
        return false;
    }
    std::vector<double> times(1, time);
    if ((settings.motionBlur != 0.) && (settings.shutter != 0.)) {
        double tMin = time;
        double tMax = time;
        Resampler::shutterRange(time, settings.shutter, settings.shutterOffset, settings.shutterCustomOffset, &tMin, &tMax);
        const int n = Resampler::motionBlurMinSamples(settings.motionBlur);
        times.resize(n);
        // Stratified: one sample at the middle of each of n equal parts of the shutter.
        for (int i = 0; i < n; ++i) {
            times[i] = tMin + (tMax - tMin) * (i + 0.5) / n;
        }
    }
    samples->resize(times.size());
    if (lenses) {
        lenses->assign(times.size(), SampleLenses());
    }
    for (std::size_t i = 0; i < times.size(); ++i) {
        if (!buildProjection(scenes, settings, frames, times[i], view, &(*samples)[i], error)) {
            return false;
        }
        if (lenses && !resolveLenses(scenes, settings, frames, times[i], &(*lenses)[i], error, warning)) {
            return false;
        }
    }

    return true;
}

bool
CardProject25D::resolveLenses(const Scenes& scenes,
                              const Settings& settings,
                              const Frames& frames,
                              double sampleTime,
                              SampleLenses* lenses,
                              std::string* error,
                              std::string* warning)
{
    *lenses = SampleLenses();
    const double fps = getApp()->getProjectFrameRate();
    struct Side {
        bool mapped;
        const ScenePayload* scene;
        std::string path;
        std::string lensId;
        double time;
        LensModels::Frame frame;
        QString label;
        bool* active;
        LensModels::Model* model;
        LensMap* map;
    };
    const Side sides[2] = {
        { (bool)getInput(kCardProject25DInputUndistort), &scenes.projection, projectionPathOf(scenes, settings.projectionPath, settings.renderPath),
          settings.projectionLens, settings.frameHold ? settings.projectionFrame : sampleTime, lensFrame(frames.source, frames.sourcePar),
          tr("Projection Lens"), &lenses->projection, &lenses->projectionModel, &lenses->projectionMap },
        { (bool)getInput(kCardProject25DInputRedistort), &scenes.render, settings.renderPath, settings.renderLens, sampleTime,
          lensFrame(frames.output, frames.outputPar), tr("Render Lens"), &lenses->render, &lenses->renderModel, &lenses->renderMap },
    };
    for (const Side& side : sides) {
        // A connected map wins over the lens without a word.
        if (side.mapped || (side.lensId == SceneLensSource::noneLensId())) {
            continue;
        }
        const SceneLensSource::Resolved resolved = SceneLensSource::resolveScene(*side.scene, side.time, fps, side.path, side.lensId, side.frame,
                                                                                 settings.fitMode, &_lensCache, [this]() { return aborted(); });
        if (resolved.aborted) {
            error->clear();

            return false;
        }
        switch (resolved.status) {
        case SceneLensSource::Resolved::eStatusModel:
            *side.active = true;
            *side.model = resolved.model;
            if (warning && !resolved.message.empty()) {
                appendLine(warning, lensSideMessage(side.label, resolved.message));
            }
            break;
        case SceneLensSource::Resolved::eStatusMaps:
            *side.active = true;
            side.map->active = true;
            side.map->request = resolved.maps;
            side.map->request.frame = side.time;
            side.map->request.liveTextures = SceneOps::getLiveTextures(*side.scene);
            side.map->span = resolved.frame;
            _sceneMaps = true;
            if (warning && !resolved.message.empty()) {
                appendLine(warning, lensSideMessage(side.label, resolved.message));
            }
            break;
        case SceneLensSource::Resolved::eStatusPassThrough:
            // Most cameras have no lens: only a lens the user named is worth a warning.
            if (warning && (side.lensId != SceneLensSource::defaultLensId())) {
                appendLine(warning, lensSideMessage(side.label, resolved.message));
            }
            break;
        case SceneLensSource::Resolved::eStatusError:
            *error = lensSideMessage(side.label, resolved.message.empty() ? tr("The lens could not be read.").toStdString() : resolved.message);

            return false;
        }
    }

    return true;
} // CardProject25D::resolveLenses

bool
CardProject25D::lensesAt(double time,
                         ViewIdx view,
                         std::vector<SampleLenses>* lenses)
{
    Settings settings;
    readSettings(time, view, &settings);
    Frames frames;
    std::vector<CardProjectMath::Projection> samples;
    std::string error;

    return getFrames(time, view, &frames) && buildSamples(time, view, settings, frames, &samples, &error, lenses);
}

CardProject25D::MapFieldConstPtr
CardProject25D::lensMapField(const SceneLensMaps::MapConstPtr& map)
{
    // The two lenses of a few concurrent frames.
    const std::size_t cacheSize = 8;
    std::lock_guard<std::mutex> lock(_lensMapMutex);
    for (auto it = _lensMapFields.begin(); it != _lensMapFields.end(); ++it) {
        if (it->first == map) {
            _lensMapFields.splice(_lensMapFields.begin(), _lensMapFields, it);

            return _lensMapFields.front().second;
        }
    }
    static std::atomic<U64> nextKey { 1 };
    const int width = map->buffer->getWidth();
    const int height = map->buffer->getHeight();
    const RectI& format = map->window.format;
    const RectI& window = map->window.window;
    std::shared_ptr<CardProject25DMapField> field = std::make_shared<CardProject25DMapField>();
    field->width = width;
    field->height = height;
    field->key = nextKey++;
    field->d.assign((std::size_t)width * height * 2, std::numeric_limits<float>::quiet_NaN());
    for (int j = 0; j < height; ++j) {
        const float* texel = map->buffer->getRow(j);
        float* d = &field->d[(std::size_t)j * width * 2];
        for (int i = 0; i < width; ++i, texel += 4, d += 2) {
            // Alpha 0 is outside the lens.
            if (!(texel[3] > 0.f)) {
                continue;
            }
            // The map's positions are fractions of its format, the field's of the region its pixels cover.
            const double x = ((double)texel[0] * format.width() + format.x1 - window.x1) / window.width();
            const double y = ((double)texel[1] * format.height() + format.y1 - window.y1) / window.height();
            d[0] = (float)(x - (i + 0.5) / width);
            d[1] = (float)(y - (j + 0.5) / height);
        }
    }
    _lensMapFields.push_front(std::make_pair(map, MapFieldConstPtr(field)));
    if (_lensMapFields.size() > cacheSize) {
        _lensMapFields.pop_back();
    }

    return field;
}

bool
CardProject25D::loadLensMaps(bool load,
                             std::vector<SampleLenses>* lenses,
                             std::string* error,
                             const std::vector<SceneLensMaps::MapConstPtr>* held)
{
    std::size_t nHeld = 0;
    error->clear();
    for (SampleLenses& lens : *lenses) {
        struct Side {
            LensMap* map;
            SceneLensMaps::Direction direction;
            double par;
            QString label;
        };
        // The slots of the Undistort and the Redistort input.
        const Side sides[2] = {
            { &lens.projectionMap, SceneLensMaps::eDirectionUndistort, lens.projectionMap.span.par, tr("Projection Lens") },
            { &lens.renderMap, SceneLensMaps::eDirectionRedistort, lens.renderMap.span.par, tr("Render Lens") },
        };
        for (const Side& side : sides) {
            if (!side.map->active) {
                continue;
            }
            SceneLensMaps::MapConstPtr map;
            if (!load) {
                map = (held && (nHeld < held->size())) ? (*held)[nHeld++] : SceneLensMaps::findLoaded(side.map->request, side.direction);
                if (!map) {
                    return false;
                }
            } else {
                std::string failure;
                const SceneLensMaps::Status status = SceneLensMaps::load(side.map->request, side.direction, [this]() { return aborted(); }, &map, &failure);
                if (status == SceneLensMaps::eStatusAborted) {
                    return false;
                }
                if (status != SceneLensMaps::eStatusLoaded) {
                    *error = lensSideMessage(side.label, failure.empty() ? tr("The lens map could not be read.").toStdString() : failure);

                    return false;
                }
            }
            const RectI& format = map->window.format;
            const RectI& window = map->window.window;
            const LensModels::Frame span = SceneLensMaps::getFormatFrame(side.map->request, map->window, side.map->span);
            const double pixelWidth = (span.x2 - span.x1) / format.width();
            const double pixelHeight = (span.y2 - span.y1) / format.height();
            side.map->frame = RectD((span.x1 + (window.x1 - format.x1) * pixelWidth) * side.par,
                                    span.y1 + (window.y1 - format.y1) * pixelHeight,
                                    (span.x1 + (window.x2 - format.x1) * pixelWidth) * side.par,
                                    span.y1 + (window.y2 - format.y1) * pixelHeight);
            side.map->field = lensMapField(map);
        }
    }

    return true;
} // CardProject25D::loadLensMaps

bool
CardProject25D::sameLensMap(const LensMap& a,
                            const LensMap& b)
{
    if (a.active != b.active) {
        return false;
    }
    if (!a.active) {
        return true;
    }

    return SceneLensMaps::isSameLens(a.request, b.request)
        && (a.span.x1 == b.span.x1) && (a.span.y1 == b.span.y1) && (a.span.x2 == b.span.x2) && (a.span.y2 == b.span.y2) && (a.span.par == b.span.par);
}

bool
CardProject25D::gpuTakesLensMaps(const std::vector<SampleLenses>& lenses,
                                 std::uint64_t maxScratchBytes)
{
    if (lenses.empty()) {
        return true;
    }
    const SampleLenses& first = lenses.front();
    for (const SampleLenses& lens : lenses) {
        if (!sameLensMap(first.projectionMap, lens.projectionMap) || !sameLensMap(first.renderMap, lens.renderMap)) {
            return false;
        }
    }
    // A map goes up whole in one scratch buffer. One not loaded yet is checked when it is recorded.
    const LensMap* const maps[2] = { &first.projectionMap, &first.renderMap };
    const SceneLensMaps::Direction directions[2] = { SceneLensMaps::eDirectionUndistort, SceneLensMaps::eDirectionRedistort };
    for (int k = 0; k < 2; ++k) {
        const SceneLensMaps::MapConstPtr map = maps[k]->active ? SceneLensMaps::findLoaded(maps[k]->request, directions[k]) : SceneLensMaps::MapConstPtr();
        if (!map) {
            continue;
        }
        const std::uint64_t values = (std::uint64_t)map->buffer->getWidth() * (std::uint64_t)map->buffer->getHeight() * 2;
        if ((values > (std::uint64_t)INT32_MAX) || (values * sizeof(float) > maxScratchBytes)) {
            return false;
        }
    }

    return true;
}

void
CardProject25D::postRenderMessage(MessageTypeEnum type,
                                  const std::string& message)
{
    // Held through the node update too: concurrent frames would otherwise post in another order
    // than they recorded, leaving shown a message the record no longer names.
    std::lock_guard<std::mutex> lock(_renderMessageLock);
    NodePtr node = getNode();
    QString current;
    int currentType = 0;
    if (node) {
        node->getPersistentMessage(&current, &currentType, false);
    }
    // Anything else may have cleared or replaced the posted message since: only a message still
    // shown needs no posting.
    const bool postedShown = !_postedRenderMessage.empty() && (current == QString::fromUtf8(_postedRenderMessage.c_str()));
    if ((message == _postedRenderMessage) && (message.empty() || postedShown)) {
        return;
    }
    _postedRenderMessage = message;
    if (postedShown && node) {
        node->clearPersistentMessage(false);
    }
    if (!message.empty()) {
        setPersistentMessage(type, message);
    }
}

bool
CardProject25D::anyMapConnected() const
{
    return getInput(kCardProject25DInputUndistort) || getInput(kCardProject25DInputRedistort);
}

bool
CardProject25D::resolveMapChannels(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   ImageLayerDesc* layerU,
                                   int* channelU,
                                   ImageLayerDesc* layerV,
                                   int* channelV)
{
    *channelU = -1;
    *channelV = -1;
    if (!getInput(inputNb)) {
        return false;
    }
    const MapKnobs& knobs = (inputNb == kCardProject25DInputUndistort) ? _undistort : _redistort;
    std::list<ImageLayerDesc> present;
    getPresentLayers(time, view, inputNb, &present);
    const KnobChannelSelectPtr selects[2] = { knobs.channelU.lock(), knobs.channelV.lock() };
    ImageLayerDesc* const layers[2] = { layerU, layerV };
    int* const channels[2] = { channelU, channelV };
    for (int i = 0; i < 2; ++i) {
        if (!selects[i] || selects[i]->isNone() || !selects[i]->resolve(present, layers[i], channels[i])) {
            *channels[i] = -1;
        }
    }

    return (*channelU >= 0) || (*channelV >= 0);
}

bool
CardProject25D::mapGrid(int inputNb,
                        double time,
                        ViewIdx view,
                        const RenderScale& scale,
                        MapGrid* grid) const
{
    EffectInstancePtr input = getInput(inputNb);
    if (!input) {
        return false;
    }
    const NodeMetadataConstPtr metadata = input->getRenderMetadata(time, view);
    RectI format = metadata ? metadata->getOutputFormat() : RectI();
    if (format.isNull()) {
        RectD rod;
        if (!inputRegion(input, time, view, RenderScale::identity, &rod) || rod.isNull()) {
            return false;
        }
        format = rod.toPixelEnclosing(RenderScale::identity, metadata ? metadata->getPixelAspectRatio(-1) : 1.);
    }
    const OfxPointD s = scale.toOfxPointD();
    grid->format = format;
    grid->window = RectI((int)std::floor(format.x1 * s.x), (int)std::floor(format.y1 * s.y),
                         (int)std::ceil(format.x2 * s.x), (int)std::ceil(format.y2 * s.y));
    if (grid->window.isNull()) {
        return false;
    }

    const MapKnobs& knobs = (inputNb == kCardProject25DInputUndistort) ? _undistort : _redistort;
    KnobChoicePtr mode = knobs.mode.lock();
    grid->offsets = mode && (mode->getValueAtTime(time, 0, view) == 1);
    KnobDoublePtr uvOffset = knobs.uvOffset.lock();
    KnobDoublePtr uvScale = knobs.uvScale.lock();
    for (int c = 0; c < 2; ++c) {
        grid->offset[c] = uvOffset ? uvOffset->getValueAtTime(time, c, view) : 0.;
        grid->gain[c] = uvScale ? uvScale->getValueAtTime(time, c, view) : 1.;
    }

    return true;
}

CardProject25D::MapFieldConstPtr
CardProject25D::readMap(int inputNb,
                        double time,
                        ViewIdx view,
                        const RenderScale& scale,
                        const RenderContinuationArgs* probe,
                        StatusEnum* status)
{
    *status = eStatusOK;
    MapGrid grid;
    if (!mapGrid(inputNb, time, view, scale, &grid)) {
        return MapFieldConstPtr();
    }
    const RectI& format = grid.format;
    const RectI& window = grid.window;
    const bool offsets = grid.offsets;
    const double* const offset = grid.offset;
    const double* const gain = grid.gain;

    ImageLayerDesc layers[2];
    int channels[2] = { -1, -1 };
    (void)resolveMapChannels(inputNb, time, view, &layers[0], &channels[0], &layers[1], &channels[1]);
    ImagePtr images[2];
    std::shared_ptr<Image::ReadAccess> access[2];
    for (int c = 0; c < 2; ++c) {
        if (channels[c] < 0) {
            continue;
        }
        if ((c == 1) && (channels[0] >= 0) && (layers[1] == layers[0])) {
            images[1] = images[0];
        } else if (probe) {
            const EffectInstancePtr input = getInput(inputNb);
            const NodeMetadataConstPtr metadata = input ? input->getRenderMetadata(time, view) : NodeMetadataConstPtr();
            const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
            const unsigned int mipmapLevel = scale.toMipmapLevel();
            RenderContinuationRequest request;
            request.node = input ? input->getNode() : NodePtr();
            request.context = probe->context;
            request.time = time;
            request.view = view;
            request.roi = window.toCanonical_noClipping(mipmapLevel, par);
            request.comps.push_back(layers[c]);
            std::map<ImageLayerDesc, ImagePtr> planes;
            // A map that did not render is not a zero map: its inverse would be cached under the map's key.
            if (pullRenderContinuationRequest(request, mipmapLevel, &planes) != eRenderRoIRetCodeOk) {
                *status = eStatusFailed;

                return MapFieldConstPtr();
            }
            std::map<ImageLayerDesc, ImagePtr>::const_iterator found = planes.find(layers[c]);
            images[c] = (found != planes.end()) ? found->second : (planes.empty() ? ImagePtr() : planes.begin()->second);
        } else {
            RectI roi;
            images[c] = getImage(inputNb, time, scale, view, NULL, &layers[c], false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        }
        if (images[c] && !PassExec::isFloatImage(images[c])) {
            *status = eStatusFailed;

            return MapFieldConstPtr();
        }
        if (!images[c] || (channels[c] >= (int)images[c]->getComponentsCount()) || images[c]->getBounds().isNull()) {
            images[c].reset();
            continue;
        }
        access[c] = std::make_shared<Image::ReadAccess>(images[c].get());
    }

    std::shared_ptr<CardProject25DMapField> field = std::make_shared<CardProject25DMapField>();
    const int width = window.width();
    const int height = window.height();
    field->width = width;
    field->height = height;
    field->d.resize((std::size_t)width * height * 2);
    // IDistort offsets are in full-resolution pixels, whatever the scale.
    const double fullSize[2] = { (double)format.width(), (double)format.height() };
    const int size[2] = { width, height };
    std::vector<float> row(width);
    for (int y = window.y1; y < window.y2; ++y) {
        for (int c = 0; c < 2; ++c) {
            if (access[c]) {
                PassExec::readChannelRow(images[c].get(), access[c].get(), images[c]->getBounds(), (int)images[c]->getComponentsCount(),
                                         channels[c], window.x1, y, width, EdgeMode::Stretch, row.data());
            } else {
                std::fill(row.begin(), row.end(), 0.f);
            }
            const int j = y - window.y1;
            for (int i = 0; i < width; ++i) {
                const double value = (row[i] - offset[c]) * gain[c];
                const double centre = (((c == 0) ? i : j) + 0.5) / size[c];
                const double d = offsets ? value / fullSize[c] : value - centre;
                field->d[((std::size_t)j * width + i) * 2 + c] = (float)d;
            }
        }
    }
    field->key = hashMapField(inputNb, time, view, scale, grid, layers, channels);

    return field;
} // CardProject25D::readMap

bool
CardProject25D::mapFieldKey(int inputNb,
                            double time,
                            ViewIdx view,
                            const RenderScale& scale,
                            U64* key)
{
    MapGrid grid;
    if (!mapGrid(inputNb, time, view, scale, &grid)) {
        return false;
    }
    ImageLayerDesc layers[2];
    int channels[2] = { -1, -1 };
    (void)resolveMapChannels(inputNb, time, view, &layers[0], &channels[0], &layers[1], &channels[1]);
    *key = hashMapField(inputNb, time, view, scale, grid, layers, channels);

    return true;
}

U64
CardProject25D::hashMapField(int inputNb,
                             double time,
                             ViewIdx view,
                             const RenderScale& scale,
                             const MapGrid& grid,
                             const ImageLayerDesc layers[2],
                             const int channels[2]) const
{
    const RectI& format = grid.format;
    const RectI& window = grid.window;
    // What the field is made of, not its values: hashing every pixel would cost a pass over the
    // whole map on every render.
    const EffectInstancePtr input = getInput(inputNb);
    U64 key = 1469598103934665603ULL;
    const U64 inputHash = input ? input->getRenderHash() : 0;
    key = hashBytes(key, &inputHash, sizeof(inputHash));
    key = hashBytes(key, &inputNb, sizeof(inputNb));
    key = hashBytes(key, &time, sizeof(time));
    const int viewIndex = (int)view;
    key = hashBytes(key, &viewIndex, sizeof(viewIndex));
    const OfxPointD s = scale.toOfxPointD();
    key = hashBytes(key, &s.x, sizeof(s.x));
    key = hashBytes(key, &s.y, sizeof(s.y));
    const int bounds[8] = { format.x1, format.y1, format.x2, format.y2, window.x1, window.y1, window.x2, window.y2 };
    key = hashBytes(key, bounds, sizeof(bounds));
    const unsigned char offsetsFlag = grid.offsets ? 1 : 0;
    key = hashBytes(key, &offsetsFlag, sizeof(offsetsFlag));
    key = hashBytes(key, grid.offset, 2 * sizeof(double));
    key = hashBytes(key, grid.gain, 2 * sizeof(double));
    for (int c = 0; c < 2; ++c) {
        key = hashBytes(key, &channels[c], sizeof(channels[c]));
        const std::string& layerID = layers[c].getLayerID();
        key = hashBytes(key, layerID.data(), layerID.size() + 1);
    }

    return key;
}

namespace {
// A few keys, so concurrent renders of an animated map at different frames do not evict each
// other's inverse.
constexpr std::size_t kInverseCacheSize = 4;
}

CardProject25D::MapFieldConstPtr
CardProject25D::cachedInverse(U64 key)
{
    std::lock_guard<std::mutex> lock(_inverseMutex);
    for (std::list<MapFieldConstPtr>::iterator it = _inverses.begin(); it != _inverses.end(); ++it) {
        if ((*it)->key == key) {
            _inverses.splice(_inverses.begin(), _inverses, it);

            return _inverses.front();
        }
    }

    return MapFieldConstPtr();
}

StatusEnum
CardProject25D::invertedMap(const MapFieldConstPtr& field,
                            MapFieldConstPtr* inverted)
{
    inverted->reset();
    if (!field) {
        return eStatusOK;
    }
    // One render solves a key while the others needing it wait, each giving up on its own abort;
    // the solve runs without the lock, so renders needing another key never wait on it.
    {
        std::unique_lock<std::mutex> lock(_inverseMutex);
        for (;;) {
            for (std::list<MapFieldConstPtr>::iterator it = _inverses.begin(); it != _inverses.end(); ++it) {
                if ((*it)->key == field->key) {
                    *inverted = *it;
                    _inverses.splice(_inverses.begin(), _inverses, it);

                    return eStatusOK;
                }
            }
            if (std::find(_inverseSolving.begin(), _inverseSolving.end(), field->key) == _inverseSolving.end()) {
                _inverseSolving.push_back(field->key);
                break;
            }
            _inverseReady.wait_for(lock, std::chrono::milliseconds(10));
            // aborted() may take locks of its own.
            lock.unlock();
            const bool abortedWaiting = aborted();
            lock.lock();
            if (abortedWaiting) {
                return eStatusFailed;
            }
        }
    }

    const int width = field->width;
    const int height = field->height;
    std::shared_ptr<CardProject25DMapField> inverse = std::make_shared<CardProject25DMapField>();
    inverse->width = width;
    inverse->height = height;
    inverse->d.assign((std::size_t)width * height * 2, std::numeric_limits<float>::quiet_NaN());
    inverse->key = field->key;

    // Solved in map pixels, so Newton's difference step and tolerance are in pixels.
    const OverlayPointMap::PointFn forward = [&field, width, height](const Point& in, Point* out) {
        double dx = 0.;
        double dy = 0.;
        if (!field->lookup(in.x / width, in.y / height, &dx, &dy)) {
            return OverlayPointMap::eUnmappable;
        }
        out->x = in.x + dx * width;
        out->y = in.y + dy * height;

        return OverlayPointMap::eMapped;
    };
    OverlayPointMap::InvertOptions options;
    options.tolerance = 1e-3;
    options.seedRegion = RectD(0., 0., width, height);
    options.seedStep = std::max(1., std::max(width, height) / 16.);
    const auto endSolving = [this, &field]() {
        {
            std::lock_guard<std::mutex> lock(_inverseMutex);
            _inverseSolving.erase(std::find(_inverseSolving.begin(), _inverseSolving.end(), field->key));
        }
        _inverseReady.notify_all();
    };
    RenderCancellation cancel(this);
    try {
        PassExec::forEachLineChunk(height, (std::size_t)width, appPTR->getNCPUsAvailableForEffect(), cancel, [&](int first, int end) {
            for (int j = first; j < end; ++j) {
                if (cancel.check()) {
                    return;
                }
                for (int i = 0; i < width; ++i) {
                    Point target;
                    target.x = i + 0.5;
                    target.y = j + 0.5;
                    Point seed = target;
                    double dx = 0.;
                    double dy = 0.;
                    if (field->lookup(target.x / width, target.y / height, &dx, &dy)) {
                        seed.x = target.x - dx * width;
                        seed.y = target.y - dy * height;
                    }
                    Point found;
                    if (!OverlayPointMap::isUsable(OverlayPointMap::invertNumerically(forward, target, seed, &found, options))) {
                        continue;
                    }
                    inverse->d[((std::size_t)j * width + i) * 2] = (float)((found.x - target.x) / width);
                    inverse->d[((std::size_t)j * width + i) * 2 + 1] = (float)((found.y - target.y) / height);
                }
            }
        });
    } catch (...) {
        endSolving();
        throw;
    }
    // A partial inverse is never cached; a waiting render that was not aborted solves it anew.
    if (cancel.check()) {
        endSolving();

        return eStatusFailed;
    }
    {
        std::lock_guard<std::mutex> lock(_inverseMutex);
        _inverses.push_front(inverse);
        // An inverse something else still holds is one a probed render has yet to read, which
        // renderOpGpu() cannot solve again; the cache outgrows its size rather than drop it.
        while (_inverses.size() > kInverseCacheSize) {
            std::list<MapFieldConstPtr>::iterator unheld = _inverses.end();
            for (std::list<MapFieldConstPtr>::iterator it = _inverses.begin(); it != _inverses.end(); ++it) {
                if (it->use_count() == 1) {
                    unheld = it;
                }
            }
            if (unheld == _inverses.end()) {
                break;
            }
            _inverses.erase(unheld);
        }
    }
    endSolving();
    *inverted = inverse;

    return eStatusOK;
} // CardProject25D::invertedMap

CardProject25D::SourceRegionEnum
CardProject25D::sourceRegion(double time,
                             ViewIdx view,
                             const RenderScale& scale,
                             const RectD& window,
                             RectD* region)
{
    // A lens map can send any output pixel anywhere in the Source.
    if (anyMapConnected()) {
        return eSourceRegionWhole;
    }
    Settings settings;
    readSettings(time, view, &settings);
    Frames frames;
    if (!getFrames(time, view, &frames)) {
        return eSourceRegionNone;
    }
    std::vector<CardProjectMath::Projection> samples;
    std::vector<SampleLenses> lenses;
    std::string error;
    if (!buildSamples(time, view, settings, frames, &samples, &error, &lenses)) {
        return eSourceRegionNone;
    }
    // A lens can send an output pixel past where the card's homography bounds it.
    for (const SampleLenses& lens : lenses) {
        if (lens.projection || lens.render) {
            return eSourceRegionWhole;
        }
    }
    const OfxPointD s = scale.toOfxPointD();
    const double radius = settings.filter.radius() + 1.;
    // Grown in the output first, so a minified footprint is covered too.
    const RectD grown(window.x1 - radius * frames.outputPar / s.x, window.y1 - radius / s.y,
                      window.x2 + radius * frames.outputPar / s.x, window.y2 + radius / s.y);
    bool any = false;
    RectD bounds;
    for (const CardProjectMath::Projection& p : samples) {
        if (!p.valid) {
            continue;
        }
        RectD b;
        if (!CardProjectMath::windowSourceBounds(p, grown, &b) && !CardProjectMath::cardSourceBounds(p, &b)) {
            return eSourceRegionWhole;
        }
        if (any) {
            bounds.merge(b);
        } else {
            bounds = b;
            any = true;
        }
    }
    if (!any) {
        return eSourceRegionNone;
    }
    *region = RectD(bounds.x1 - radius * frames.sourcePar / s.x, bounds.y1 - radius / s.y,
                    bounds.x2 + radius * frames.sourcePar / s.x, bounds.y2 + radius / s.y);

    return eSourceRegionPart;
} // CardProject25D::sourceRegion

Route
CardProject25D::route(double /*time*/,
                      ViewIdx /*view*/)
{
    if (!getInput(kCardProject25DInputSource) || !getInput(kCardProject25DInputRender)) {
        return Route::black();
    }

    return Route::none();
}

StatusEnum
CardProject25D::getPreferredMetadataAt(double time,
                                       ViewIdx view,
                                       NodeMetadata& metadata)
{
    if (route(time, view).kind == Route::Kind::Black) {
        return StagedImageEffect::getPreferredMetadataAt(time, view, metadata);
    }
    metadata.setNComps(-1, metadata.getNComps(kCardProject25DInputSource));
    RectI format;
    double par = 1.;
    if (outputFormat(time, view, &format, &par)) {
        metadata.setOutputFormat(format);
        metadata.setPixelAspectRatio(-1, par);
    }
    // One scene payload serves every frame, so only a frame-varying output lets cameras animate.
    metadata.setIsFrameVarying(true);
    metadata.setEdgeMode(resolvedEdgeMode(time, view));

    return eStatusOK;
}

StatusEnum
CardProject25D::getRegionOfDefinition(U64 /*hash*/,
                                      double time,
                                      const RenderScale& /*scale*/,
                                      ViewIdx view,
                                      RectD* rod)
{
    RectI format;
    double par = 1.;
    if ((route(time, view).kind == Route::Kind::Black) || !outputFormat(time, view, &format, &par)) {
        rod->clear();

        return eStatusOK;
    }
    *rod = canonicalFormat(format, par);

    return eStatusOK;
}

FramesNeededMap
CardProject25D::getFramesNeeded(double time,
                                ViewIdx view)
{
    FramesNeededMap frames = StagedImageEffect::getFramesNeeded(time, view);
    if ((route(time, view).kind != Route::Kind::None) || !getInput(kCardProject25DInputSource)) {
        return frames;
    }
    RangeD range;
    range.min = range.max = sourceTime(time, view);
    FrameRangesMap viewRanges;
    viewRanges.insert(std::make_pair(view, std::vector<RangeD>(1, range)));
    frames[kCardProject25DInputSource] = viewRanges;

    return frames;
}

std::vector<double>
CardProject25D::getInputReadTimes(int inputNb,
                                  double time,
                                  ViewIdx view) const
{
    if (inputNb == kCardProject25DInputSource) {
        return std::vector<double>(1, sourceTime(time, view));
    }

    return StagedImageEffect::getInputReadTimes(inputNb, time, view);
}

void
CardProject25D::getRegionsOfInterest(double time,
                                     const RenderScale& scale,
                                     const RectD& outputRoD,
                                     const RectD& renderWindow,
                                     ViewIdx view,
                                     RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    EffectInstancePtr source = getInput(kCardProject25DInputSource);
    if (source) {
        RectD region;
        switch (sourceRegion(time, view, scale, renderWindow, &region)) {
        case eSourceRegionWhole:
            if (inputRegion(source, sourceTime(time, view), view, scale, &region)) {
                (*ret)[source] = region;
            }
            break;
        case eSourceRegionPart:
            (*ret)[source] = region;
            break;
        case eSourceRegionNone:
            break;
        }
    }

    // A map is read whole: a single one is inverted over all of it.
    for (int inputNb : { kCardProject25DInputUndistort, kCardProject25DInputRedistort }) {
        EffectInstancePtr map = getInput(inputNb);
        RectD rod;
        if (!map || !inputRegion(map, time, view, scale, &rod)) {
            continue;
        }
        const NodeMetadataConstPtr metadata = map->getRenderMetadata(time, view);
        const RectI format = metadata ? metadata->getOutputFormat() : RectI();
        if (!format.isNull()) {
            rod = canonicalFormat(format, metadata->getPixelAspectRatio(-1));
        }
        RoIMap::iterator found = ret->find(map);
        if (found == ret->end()) {
            ret->insert(std::make_pair(map, rod));
        } else {
            found->second.merge(rod);
        }
    }
} // CardProject25D::getRegionsOfInterest

bool
CardProject25D::getInputLayersRead(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* layers)
{
    if ((inputNb != kCardProject25DInputUndistort) && (inputNb != kCardProject25DInputRedistort)) {
        return false;
    }
    ImageLayerDesc layerU;
    ImageLayerDesc layerV;
    int channelU = -1;
    int channelV = -1;
    if (!resolveMapChannels(inputNb, time, view, &layerU, &channelU, &layerV, &channelV)) {
        return false;
    }
    if (channelU >= 0) {
        appendUnique(layerU, layers);
    }
    if (channelV >= 0) {
        appendUnique(layerV, layers);
    }

    return !layers->empty();
}

bool
CardProject25D::isOpIdentity(double /*time*/,
                             const RenderScale& /*scale*/,
                             const RectI& /*roi*/,
                             ViewIdx /*view*/)
{
    return false;
}

bool
CardProject25D::getCanTransform() const
{
    // Whether this frame qualifies is up to getTransform().
    return true;
}

StatusEnum
CardProject25D::getTransform(double time,
                             const RenderScale& renderScale,
                             bool /*draftRender*/,
                             ViewIdx view,
                             EffectInstancePtr* inputToTransform,
                             Transform::Matrix3x3* transform)
{
    return cardHomography(time, renderScale, view, true, inputToTransform, transform);
}

StatusEnum
CardProject25D::getOverlayTransform(double time,
                                    const RenderScale& renderScale,
                                    bool /*draftRender*/,
                                    ViewIdx view,
                                    EffectInstancePtr* inputToTransform,
                                    Transform::Matrix3x3* transform)
{
    return cardHomography(time, renderScale, view, false, inputToTransform, transform);
}

StatusEnum
CardProject25D::cardHomography(double time,
                               const RenderScale& renderScale,
                               ViewIdx view,
                               bool wholeOutputOnCard,
                               EffectInstancePtr* inputToTransform,
                               Transform::Matrix3x3* transform)
{
    EffectInstancePtr input = getInput(kCardProject25DInputSource);
    if (!input || anyMapConnected() || (route(time, view).kind != Route::Kind::None) || (sourceTime(time, view) != time)) {
        return eStatusReplyDefault;
    }
    Settings settings;
    readSettings(time, view, &settings);
    if ((settings.motionBlur != 0.) && (settings.shutter != 0.)) {
        return eStatusReplyDefault;
    }
    Frames frames;
    std::vector<CardProjectMath::Projection> samples;
    std::vector<SampleLenses> lenses;
    std::string error;
    if (!getFrames(time, view, &frames) || !buildSamples(time, view, settings, frames, &samples, &error, &lenses) || (samples.size() != 1)
        || !samples[0].valid || lenses[0].projection || lenses[0].render) {
        return eStatusReplyDefault;
    }
    // A bare homography knows nothing of the card's edges, the Outside mode or the w <= 0
    // rejection, so it stands in for the render only when every output pixel centre lies on the
    // card in front of both cameras. The card's visible region is convex, so the four corner
    // pixel centres decide; testing centres rather than the format's edges keeps a card that
    // exactly fills the frame from failing on rounding.
    const OfxPointD s = renderScale.toOfxPointD();
    if (wholeOutputOnCard) {
        const RectI pixels = frames.output.toPixelEnclosing(renderScale, frames.outputPar);
        if (pixels.isNull()) {
            return eStatusReplyDefault;
        }
        const double cornerX[4] = { pixels.x1 + 0.5, pixels.x2 - 0.5, pixels.x1 + 0.5, pixels.x2 - 0.5 };
        const double cornerY[4] = { pixels.y1 + 0.5, pixels.y1 + 0.5, pixels.y2 - 0.5, pixels.y2 - 0.5 };
        for (int c = 0; c < 4; ++c) {
            double sx = 0.;
            double sy = 0.;
            if (!CardProjectMath::outputToSource(samples[0], cornerX[c] * frames.outputPar / s.x, cornerY[c] / s.y, &sx, &sy)) {
                return eStatusReplyDefault;
            }
        }
    }
    *transform = TransformMath::toEngineMatrix(TransformMath::forwardToPixel(samples[0].forward, frames.sourcePar, frames.outputPar, s.x, s.y));
    *inputToTransform = input;

    return eStatusOK;
}

namespace {
// A lens map as the render reads it: field, a scene lens's, or the overlay's copy of its input.
struct CardOverlayMap {
    std::shared_ptr<const CardProject25DMapField> field;
    OverlayMapFetch::MapImageConstPtr image;
    int u = -1;
    int v = -1;
    // The map's format in canonical coordinates, and its size in pixels.
    RectD format;
    int size[2] = { 1, 1 };
    bool offsets = false;
    double offset[2] = { 0., 0. };
    double gain[2] = { 1., 1. };

    // The displacement at a normalized frame point, as CardProject25DMapField::lookup gives it.
    bool displacement(double nx,
                      double ny,
                      double* dx,
                      double* dy) const
    {
        if (field) {
            return field->lookup(nx, ny, dx, dy);
        }
        if (!std::isfinite(nx) || !std::isfinite(ny)) {
            return false;
        }
        float values[2] = { 0.f, 0.f };
        if (image && !image->sample(format.x1 + nx * format.width(), format.y1 + ny * format.height(), values, true)) {
            return false;
        }
        const double n[2] = { nx, ny };
        const int index[2] = { u, v };
        double d[2];
        for (int c = 0; c < 2; ++c) {
            const double raw = (image && (index[c] >= 0)) ? values[index[c]] : 0.;
            const double value = (raw - offset[c]) * gain[c];
            // The render's grid stops at the edge pixel centres.
            const double centre = std::clamp(n[c], 0.5 / size[c], 1. - 0.5 / size[c]);
            d[c] = offsets ? value / size[c] : value - centre;
        }
        if (!std::isfinite(d[0]) || !std::isfinite(d[1])) {
            return false;
        }
        *dx = d[0];
        *dy = d[1];

        return true;
    }
};

typedef std::shared_ptr<const CardOverlayMap> CardOverlayMapConstPtr;

// A canonical point of frame moved by map, or by its inverse; no map leaves it in place.
OverlayPointMap::Result
moveByMap(const CardOverlayMapConstPtr& map,
          bool inverse,
          const RectD& frame,
          const Point& in,
          Point* out)
{
    if (!map) {
        *out = in;

        return OverlayPointMap::eMapped;
    }
    const double w = frame.width();
    const double h = frame.height();
    if (!(w > 0.) || !(h > 0.)) {
        return OverlayPointMap::eUnmappable;
    }
    const OverlayPointMap::PointFn apply = [&map, &frame, w, h](const Point& p, Point* q) {
        const double nx = (p.x - frame.x1) / w;
        const double ny = (p.y - frame.y1) / h;
        double dx = 0.;
        double dy = 0.;
        if (!map->displacement(nx, ny, &dx, &dy)) {
            return OverlayPointMap::eUnmappable;
        }
        q->x = frame.x1 + (nx + dx) * w;
        q->y = frame.y1 + (ny + dy) * h;

        return OverlayPointMap::eMapped;
    };
    if (!inverse) {
        return apply(in, out);
    }
    Point seed = in;
    Point moved;
    if (apply(in, &moved) == OverlayPointMap::eMapped) {
        seed.x = 2. * in.x - moved.x;
        seed.y = 2. * in.y - moved.y;
    }
    OverlayPointMap::InvertOptions options;
    options.tolerance = 1e-4;
    options.seedRegion = frame;
    options.seedStep = std::max(w, h) / 16.;
    Point found;
    if (OverlayPointMap::invertNumerically(apply, in, seed, &found, options) != OverlayPointMap::eMapped) {
        return OverlayPointMap::eUnmappable;
    }
    *out = found;

    return OverlayPointMap::eMapped;
}

// A canonical point of a format moved by a lens over it; no lens leaves it in place.
OverlayPointMap::Result
moveByLens(bool active,
           const LensModels::Model& model,
           LensModels::Direction direction,
           double par,
           const Point& in,
           Point* out)
{
    double x = in.x;
    double y = in.y;
    if (active && !lensMove(model, direction, par, &x, &y)) {
        return OverlayPointMap::eUnmappable;
    }
    out->x = x;
    out->y = y;

    return OverlayPointMap::eMapped;
}

// A source point through the card into the output. The homography still answers off the card and
// behind either camera, where the render shows nothing of the point, so those are unmappable.
OverlayPointMap::Result
sourceThroughCard(const CardProjectMath::Projection& projection,
                  const Point& in,
                  Point* out)
{
    const TransformMath::Point3 o = projection.forward * TransformMath::Point3(in.x, in.y, 1.);
    if (!(o.z != 0.) || !std::isfinite(o.z)) {
        return OverlayPointMap::eUnmappable;
    }
    Point p;
    p.x = o.x / o.z;
    p.y = o.y / o.z;
    Point back;
    const double tolerance = 1e-6 * std::max(1., std::max(std::fabs(in.x), std::fabs(in.y)));
    if (!CardProjectMath::outputToSource(projection, p.x, p.y, &back.x, &back.y)
        || (std::fabs(back.x - in.x) > tolerance) || (std::fabs(back.y - in.y) > tolerance)) {
        return OverlayPointMap::eUnmappable;
    }
    *out = p;

    return OverlayPointMap::eMapped;
}

// An output point back onto the source through the card; unmappable off the card.
OverlayPointMap::Result
outputThroughCard(const CardProjectMath::Projection& projection,
                  const Point& in,
                  Point* out)
{
    Point q;
    if (!CardProjectMath::outputToSource(projection, in.x, in.y, &q.x, &q.y)) {
        return OverlayPointMap::eUnmappable;
    }
    *out = q;

    return OverlayPointMap::eMapped;
}
} // anon namespace

OverlayPointMap::PreparedLegConstPtr
CardProject25D::prepareOverlayMap(double time,
                                  ViewIdx view,
                                  int inputNb)
{
    if ((inputNb != kCardProject25DInputSource) || (getMixValue(time, view) == 0.)) {
        return OverlayPointMap::identityLeg();
    }
    if (route(time, view).kind != Route::Kind::None) {
        return OverlayPointMap::resultLeg(OverlayPointMap::eUnmappable, true);
    }
    Settings settings;
    readSettings(time, view, &settings);
    Frames frames;
    Scenes scenes;
    CardProjectMath::Projection projection;
    SampleLenses lenses;
    std::string error;
    if (!getFrames(time, view, &frames) || !evaluateScenes(time, view, &scenes, &error)
        || !buildProjection(scenes, settings, frames, time, view, &projection, &error) || !projection.valid
        || !resolveLenses(scenes, settings, frames, time, &lenses, &error, nullptr)) {
        return OverlayPointMap::resultLeg(OverlayPointMap::eUnmappable, true);
    }
    if (!anyMapConnected() && !lenses.projection && !lenses.render) {
        const OverlayPointMap::LegFn plain = [projection](OverlayPointMap::Direction direction,
                                                          const Point& in,
                                                          Point* out) {
            return (direction == OverlayPointMap::eDirectionInverse) ? outputThroughCard(projection, in, out) : sourceThroughCard(projection, in, out);
        };

        return OverlayPointMap::makePreparedLeg(plain, true, "cardproject");
    }

    const EffectInstancePtr self = shared_from_this();
    // The maps of the projection and the render lens.
    CardOverlayMapConstPtr lensMaps[2];
    {
        std::vector<SampleLenses> loaded(1, lenses);
        if (!loadLensMaps(false, &loaded, &error)) {
            std::vector<std::pair<SceneLensMaps::Request, SceneLensMaps::Direction>> wanted;
            if (lenses.projectionMap.active) {
                wanted.push_back(std::make_pair(lenses.projectionMap.request, SceneLensMaps::eDirectionUndistort));
            }
            if (lenses.renderMap.active) {
                wanted.push_back(std::make_pair(lenses.renderMap.request, SceneLensMaps::eDirectionRedistort));
            }
            std::vector<SceneLensMaps::MapConstPtr> held;
            const OverlayPointMap::Result result = SceneLensMaps::loadForOverlay(self, wanted, &held);
            loaded.assign(1, lenses);
            if ((result != OverlayPointMap::eMapped) || !loadLensMaps(false, &loaded, &error, &held)) {
                const bool pending = result == OverlayPointMap::ePending;

                return OverlayPointMap::resultLeg(pending ? OverlayPointMap::ePending : OverlayPointMap::eUnmappable, !pending);
            }
        }
        lenses = loaded.front();
        const LensMap* const sides[2] = { &lenses.projectionMap, &lenses.renderMap };
        for (int k = 0; k < 2; ++k) {
            if (sides[k]->active) {
                std::shared_ptr<CardOverlayMap> map = std::make_shared<CardOverlayMap>();
                map->field = sides[k]->field;
                lensMaps[k] = map;
            }
        }
    }

    const int inputs[2] = { kCardProject25DInputUndistort, kCardProject25DInputRedistort };
    CardOverlayMapConstPtr maps[2];
    for (int k = 0; k < 2; ++k) {
        MapGrid grid;
        if (!getInput(inputs[k]) || !mapGrid(inputs[k], time, view, RenderScale::identity, &grid)) {
            continue;
        }
        std::shared_ptr<CardOverlayMap> map = std::make_shared<CardOverlayMap>();
        ImageLayerDesc layers[2];
        int indices[2] = { -1, -1 };
        (void)resolveMapChannels(inputs[k], time, view, &layers[0], &indices[0], &layers[1], &indices[1]);
        std::vector<OverlayMapFetch::Channel> channels;
        int* const slots[2] = { &map->u, &map->v };
        for (int c = 0; c < 2; ++c) {
            if (indices[c] < 0) {
                continue;
            }
            OverlayMapFetch::Channel channel;
            channel.layer = layers[c];
            channel.index = indices[c];
            *slots[c] = (int)channels.size();
            channels.push_back(channel);
        }
        if (!channels.empty()) {
            OverlayPointMap::Result fetched = OverlayPointMap::eMapped;
            map->image = OverlayMapFetch::fetch(self, inputs[k], time, view, channels, &fetched);
            if (!map->image) {
                // Only a fetch in flight can still change for this hash.
                return OverlayPointMap::resultLeg(fetched, fetched != OverlayPointMap::ePending);
            }
        }
        const double par = map->image ? map->image->par : 1.;
        map->format = RectD(grid.format.x1 * par, grid.format.y1, grid.format.x2 * par, grid.format.y2);
        map->size[0] = std::max(1, grid.format.width());
        map->size[1] = std::max(1, grid.format.height());
        map->offsets = grid.offsets;
        for (int c = 0; c < 2; ++c) {
            map->offset[c] = grid.offset[c];
            map->gain[c] = grid.gain[c];
        }
        maps[k] = map;
    }

    // As in the render, a lone map stands in for the other through its inverse, unless a lens
    // stands on that side.
    const CardOverlayMapConstPtr undistort = maps[0] ? maps[0] : (lenses.projection ? CardOverlayMapConstPtr() : maps[1]);
    const CardOverlayMapConstPtr redistort = maps[1] ? maps[1] : (lenses.render ? CardOverlayMapConstPtr() : maps[0]);
    const bool undistortInverted = !maps[0] && maps[1];
    const bool redistortInverted = !maps[1] && maps[0];
    const std::shared_ptr<const SampleLenses> lens = std::make_shared<SampleLenses>(lenses);
    const CardOverlayMapConstPtr projectionLensMap = lensMaps[0];
    const CardOverlayMapConstPtr renderLensMap = lensMaps[1];
    // A lens side in the direction the render takes output points, or back.
    const auto moveByProjectionLens = [frames, lens, projectionLensMap](bool back, const Point& in, Point* out) {
        return projectionLensMap ? moveByMap(projectionLensMap, back, lens->projectionMap.frame, in, out)
                                 : moveByLens(lens->projection, lens->projectionModel, back ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort, frames.sourcePar, in, out);
    };
    const auto moveByRenderLens = [frames, lens, renderLensMap](bool back, const Point& in, Point* out) {
        return renderLensMap ? moveByMap(renderLensMap, back, lens->renderMap.frame, in, out)
                             : moveByLens(lens->render, lens->renderModel, back ? LensModels::eDirectionDistort : LensModels::eDirectionUndistort, frames.outputPar, in, out);
    };
    const OverlayPointMap::LegFn fn = [projection, frames, undistort, redistort, undistortInverted, redistortInverted, moveByProjectionLens, moveByRenderLens](OverlayPointMap::Direction direction, const Point& in, Point* out) {
        Point p;
        Point q;
        Point m;
        if (direction == OverlayPointMap::eDirectionInverse) {
            if ((moveByRenderLens(false, in, &m) != OverlayPointMap::eMapped)
                || (moveByMap(redistort, redistortInverted, frames.output, m, &p) != OverlayPointMap::eMapped)
                || (outputThroughCard(projection, p, &q) != OverlayPointMap::eMapped)
                || (moveByProjectionLens(false, q, &m) != OverlayPointMap::eMapped)) {
                return OverlayPointMap::eUnmappable;
            }

            return moveByMap(undistort, undistortInverted, frames.source, m, out);
        }
        if ((moveByMap(undistort, !undistortInverted, frames.source, in, &m) != OverlayPointMap::eMapped)
            || (moveByProjectionLens(true, m, &q) != OverlayPointMap::eMapped)
            || (sourceThroughCard(projection, q, &p) != OverlayPointMap::eMapped)
            || (moveByRenderLens(true, p, &m) != OverlayPointMap::eMapped)) {
            return OverlayPointMap::eUnmappable;
        }

        return moveByMap(redistort, !redistortInverted, frames.output, m, out);
    };

    return OverlayPointMap::makePreparedLeg(fn, true, "cardproject");
} // CardProject25D::prepareOverlayMap

OverlayPointMap::Kind
CardProject25D::overlayMapKind(double time,
                               ViewIdx view)
{
    if (route(time, view).kind != Route::Kind::None) {
        return OverlayPointMap::eKindNone;
    }
    Settings settings;
    readSettings(time, view, &settings);
    const bool motionBlurred = (settings.motionBlur != 0.) && (settings.shutter != 0.);
    if (!anyMapConnected() && !motionBlurred) {
        // A held Source or a failed projection has no matrix for the path to fold, only a leg.
        if (StagedImageEffect::overlayMapKind(time, view) == OverlayPointMap::eKindMatrix) {
            return OverlayPointMap::eKindMatrix;
        }
    }

    return OverlayPointMap::eKindNonLinear;
}

namespace {
// A world point through a camera to output canonical coordinates, with its depth; false behind it.
bool
worldToCanonical(const CardProjectMath::FrameMatrix& worldToFrame,
                 const RectD& frame,
                 const double world[3],
                 Point* out,
                 double* depth)
{
    static const int kOut[3] = { 0, 1, 3 };
    double h[3];

    for (int r = 0; r < 3; ++r) {
        const int j = kOut[r];
        h[r] = worldToFrame[std::size_t(12 + j)];
        for (int i = 0; i < 3; ++i) {
            h[r] += world[i] * worldToFrame[std::size_t(i * 4 + j)];
        }
    }
    if (!(h[2] > 0.)) {
        return false;
    }
    out->x = frame.x1 + h[0] / h[2] * frame.width();
    out->y = frame.y1 + h[1] / h[2] * frame.height();
    *depth = h[2];

    return std::isfinite(out->x) && std::isfinite(out->y);
}

// Keys an animated knob at time, so a drag edits the frame on screen.
void
setGizmoValue(const KnobDoublePtr& knob,
              int dimension,
              double time,
              double value)
{
    if (!knob || !std::isfinite(value)) {
        return;
    }
    if (knob->isAnimated(dimension)) {
        knob->setValueAtTime(time, value, ViewSpec::all(), dimension, eValueChangedReasonPluginEdited, NULL);
    } else {
        knob->setValue(value, ViewSpec::all(), dimension, eValueChangedReasonPluginEdited, NULL);
    }
}
} // anon namespace

CardProject25D::GizmoCameraConstPtr
CardProject25D::gizmoCamera(double time,
                            ViewIdx view)
{
    if (route(time, view).kind != Route::Kind::None) {
        return GizmoCameraConstPtr();
    }
    const std::string renderPath = _renderMenu.knobs.getPath();
    KnobChoicePtr fitMode = _fitMode.lock();
    const int fit = fitMode ? fitMode->getValue() : 0;
    const double frameRate = getApp()->getProjectFrameRate();
    ContentHasher hasher;
    const int inputs[2] = { kCardProject25DInputSource, kCardProject25DInputRender };
    for (int inputNb : inputs) {
        const EffectInstancePtr input = getInput(inputNb);
        hasher.appendU64(input ? input->getNode()->getHashValue() : 0);
    }
    hasher.appendString(renderPath);
    hasher.appendI64(fit);
    hasher.appendDouble(time);
    hasher.appendI64((int)view);
    hasher.appendDouble(frameRate);
    // The output format, which getFrames() reads from these when not from the Source.
    KnobChoicePtr formatFrom = _formatFrom.lock();
    KnobIntPtr formatSize = _formatSize.lock();
    KnobDoublePtr formatPar = _formatPar.lock();
    hasher.appendI64(formatFrom ? formatFrom->getValue() : 0);
    hasher.appendI64(formatSize ? formatSize->getValue(0) : 0);
    hasher.appendI64(formatSize ? formatSize->getValue(1) : 0);
    hasher.appendDouble(formatPar ? formatPar->getValue() : 1.);
    const U64 key = hasher.finalize() | 1;
    GizmoCameraConstPtr shown;
    {
        std::lock_guard<std::mutex> lock(_gizmoMutex);
        shown = _gizmoCamera;
        if ((_gizmoKey == key) || (_gizmoPostedKey == key)) {
            return shown;
        }
        _gizmoPostedKey = key;
    }
    const std::weak_ptr<EffectInstance> weakThis = weak_from_this();
    const auto run = [weakThis, key, time, view, renderPath, fit, frameRate]() {
        EffectInstancePtr effect = weakThis.lock();
        if (CardProject25D* card = dynamic_cast<CardProject25D*>(effect.get())) {
            std::shared_ptr<GizmoCamera> camera = std::make_shared<GizmoCamera>();
            if (!card->evaluateGizmoCamera(time, view, renderPath, fit, frameRate, camera.get())) {
                camera.reset();
            }
            {
                std::lock_guard<std::mutex> lock(card->_gizmoMutex);
                card->_gizmoKey = key;
                card->_gizmoCamera = camera;
            }
            card->invalidateOverlayDrawList();
            if (QCoreApplication::instance()) {
                const auto redraw = [weakThis]() {
                    const EffectInstancePtr self = weakThis.lock();
                    if (self && self->getApp()) {
                        self->redrawOverlayInteract();
                    }
                };
                QMetaObject::invokeMethod(QCoreApplication::instance(), redraw, Qt::QueuedConnection);
            }
        }
        std::shared_ptr<const EffectInstance> held = std::move(effect);
        SceneNodeAuthoring::releaseOnMainThread(&held);
    };
    const auto dropped = [weakThis, key]() {
        EffectInstancePtr effect = weakThis.lock();
        if (CardProject25D* card = dynamic_cast<CardProject25D*>(effect.get())) {
            // Dropped before it ran: the next build posts it again.
            std::lock_guard<std::mutex> lock(card->_gizmoMutex);
            if (card->_gizmoPostedKey == key) {
                card->_gizmoPostedKey = 0;
            }
        }
        std::shared_ptr<const EffectInstance> held = std::move(effect);
        SceneNodeAuthoring::releaseOnMainThread(&held);
    };
    _gizmoWorker.post(getApp(), run, dropped);

    return shown;
} // CardProject25D::gizmoCamera

bool
CardProject25D::evaluateGizmoCamera(double time,
                                    ViewIdx view,
                                    const std::string& renderPath,
                                    int fitMode,
                                    double frameRate,
                                    GizmoCamera* camera)
{
    Frames frames;
    const EffectInstancePtr render = getInput(kCardProject25DInputRender);
    if (!render || !getFrames(time, view, &frames)) {
        return false;
    }
    ScenePayload scene;
    std::string error;
    if (render->evaluateScene(EvaluateSceneArgs(time, view), &scene, &error) != eRenderRoIRetCodeOk) {
        return false;
    }
    std::string usedPath;
    if (!GeoCameraProjection::worldToFrame(scene, renderPath, time, frameRate, frameAspect(frames.output), fitMode, &camera->worldToFrame, &usedPath, &error)) {
        return false;
    }
    camera->output = frames.output;

    return true;
}

bool
CardProject25D::cardGizmo(const GizmoCamera& camera,
                          double time,
                          ViewIdx view,
                          CardGizmo* gizmo) const
{
    const CardProjectMath::FrameMatrix& worldToFrame = camera.worldToFrame;
    const RectD& output = camera.output;
    const CardProjectMath::Card card = readCard(time, view);
    const GeoMatrix4& m = card.world;
    const auto cardPoint = [&m](double u, double v, double* world) {
        for (int i = 0; i < 3; ++i) {
            world[i] = m[std::size_t(i * 4)] * u + m[std::size_t(i * 4 + 1)] * v + m[std::size_t(i * 4 + 3)];
        }
    };
    double origin[3];
    cardPoint(0., 0., origin);
    double originDepth = 0.;
    if (!worldToCanonical(worldToFrame, output, origin, &gizmo->centre, &originDepth)) {
        return false;
    }
    const double hw = 0.5 * card.width;
    const double hh = 0.5 * card.height;
    const double corners[4][2] = { { -hw, -hh }, { hw, -hh }, { hw, hh }, { -hw, hh } };
    for (int k = 0; k < 4; ++k) {
        double world[3];
        double depth = 0.;
        cardPoint(corners[k][0], corners[k][1], world);
        if (!worldToCanonical(worldToFrame, output, world, &gizmo->corners[k], &depth)) {
            return false;
        }
    }
    // Axes half the card's height long scale with the card, whatever the scene's units.
    double top[3];
    cardPoint(0., hh, top);
    const double length = std::sqrt((top[0] - origin[0]) * (top[0] - origin[0]) + (top[1] - origin[1]) * (top[1] - origin[1])
                                    + (top[2] - origin[2]) * (top[2] - origin[2]));
    gizmo->worldLength = (length > 0.) ? length : 1.;
    for (int a = 0; a < 3; ++a) {
        double end[3] = { origin[0], origin[1], origin[2] };
        end[a] += gizmo->worldLength;
        double depth = 0.;
        if (!worldToCanonical(worldToFrame, output, end, &gizmo->axisEnds[a], &depth)) {
            return false;
        }
        gizmo->axisAway[a] = depth > originDepth;
    }

    return true;
} // CardProject25D::cardGizmo

void
CardProject25D::buildOverlay(double time,
                             const RenderScale& /*renderScale*/,
                             ViewIdx view,
                             OverlayDrawList* list)
{
    const GizmoCameraConstPtr camera = _drag.camera ? _drag.camera : gizmoCamera(time, view);
    CardGizmo gizmo;
    if (!camera || !cardGizmo(*camera, time, view, &gizmo)) {
        return;
    }
    typedef OverlayDrawList::Point P;
    std::vector<P> outline;
    for (const Point& c : gizmo.corners) {
        outline.push_back(P { c.x, c.y });
    }
    OverlayDrawList::PrimitiveRef card = list->addPolyline(outline, true);
    if (card) {
        card->deformable = true;
    }
    for (int k = 0; k < 4; ++k) {
        list->addHandle(eCardHandleCorner0 + k, gizmo.corners[k].x, gizmo.corners[k].y);
    }
    const OverlayColor colours[3] = { OverlayColor::fromRGBA(1.f, 0.2f, 0.2f, 1.f), OverlayColor::fromRGBA(0.2f, 1.f, 0.2f, 1.f),
                                      OverlayColor::fromRGBA(0.3f, 0.5f, 1.f, 1.f) };
    const OverlayDrawList::AnchoredShape arrowHead = OverlayDrawList::AnchoredShape::glyphOf({ P { 0., 0. }, P { -10., 4. }, P { -10., -4. } },
                                                                                             OverlayDrawList::eGlyphModePolygon);
    for (int a = 0; a < 3; ++a) {
        const Point& end = gizmo.axisEnds[a];
        list->addLine(gizmo.centre.x, gizmo.centre.y, end.x, end.y, colours[a], 2.f);
        list->addAnchoredShape(end.x, end.y, end.x - gizmo.centre.x, end.y - gizmo.centre.y, arrowHead, colours[a]);
        list->addHandle(eCardHandleAxisX + a, end.x, end.y, colours[a], OverlayDrawList::kDefaultHandleSize, OverlayDrawList::eHandleShapeCircle);
    }
    list->addAnchoredShape(gizmo.centre.x, gizmo.centre.y, OverlayDrawList::AnchoredShape::circle(4.));
}

void
CardProject25D::appendOverlayDrawListSignature(double /*time*/,
                                               ViewIdx /*view*/,
                                               ContentHasher* hasher)
{
    const int inputs[3] = { kCardProject25DInputSource, kCardProject25DInputRender, kCardProject25DInputProjection };
    for (int inputNb : inputs) {
        const EffectInstancePtr input = getInput(inputNb);
        hasher->appendU64(input ? input->getNode()->getHashValue() : 0);
    }
}

void
CardProject25D::onOverlayPenDownModifiers(KeyboardModifiers modifiers)
{
    _overlayControl = modifiers.testFlag(eKeyboardModifierControl);
}

bool
CardProject25D::onOverlayHandlePressed(int id,
                                       double time,
                                       ViewIdx view,
                                       const QPointF& pos)
{
    if ((id < eCardHandleAxisX) || (id > eCardHandleCorner3)) {
        return false;
    }
    const GizmoCameraConstPtr camera = gizmoCamera(time, view);
    CardGizmo gizmo;
    if (!camera || !cardGizmo(*camera, time, view, &gizmo)) {
        return false;
    }
    _drag = CardDrag();
    _drag.camera = camera;
    _drag.id = id;
    _drag.rotate = _overlayControl && (id <= eCardHandleAxisZ);
    _drag.lastAngle = std::atan2(pos.y() - gizmo.centre.y, pos.x() - gizmo.centre.x);
    _drag.startDistance = std::hypot(pos.x() - gizmo.centre.x, pos.y() - gizmo.centre.y);
    KnobDoublePtr uniformScale = _uniformScale.lock();
    _drag.startScale = uniformScale ? liveValue(uniformScale, 0, time, view) : 1.;

    return true;
}

void
CardProject25D::onOverlayHandleDragged(int id,
                                       double time,
                                       ViewIdx view,
                                       const QPointF& pos,
                                       const QPointF& delta)
{
    CardGizmo gizmo;
    if ((id != _drag.id) || !_drag.camera || !cardGizmo(*_drag.camera, time, view, &gizmo)) {
        return;
    }
    if (id >= eCardHandleCorner0) {
        // Absolute from the press, so the corner stays under the pen.
        if (_drag.startDistance > 0.) {
            const double distance = std::hypot(pos.x() - gizmo.centre.x, pos.y() - gizmo.centre.y);
            setGizmoValue(_uniformScale.lock(), 0, time, _drag.startScale * distance / _drag.startDistance);
        }

        return;
    }
    const int axis = id - eCardHandleAxisX;
    if (_drag.rotate) {
        KnobDoublePtr rotate = _rotate.lock();
        const double angle = std::atan2(pos.y() - gizmo.centre.y, pos.x() - gizmo.centre.x);
        double turn = angle - _drag.lastAngle;
        turn = std::remainder(turn, 2. * M_PI);
        _drag.lastAngle = angle;
        // Counter-clockwise on screen is a positive turn about an axis pointing at the camera.
        const double sign = gizmo.axisAway[axis] ? -1. : 1.;
        if (rotate) {
            setGizmoValue(rotate, axis, time, liveValue(rotate, axis, time, view) + sign * turn * 180. / M_PI);
        }

        return;
    }
    const double sx = gizmo.axisEnds[axis].x - gizmo.centre.x;
    const double sy = gizmo.axisEnds[axis].y - gizmo.centre.y;
    const double length2 = sx * sx + sy * sy;
    KnobDoublePtr translate = _translate.lock();
    // An axis seen end-on has no direction on screen to drag along.
    if (!translate || !(length2 > 1e-12)) {
        return;
    }
    const double along = (delta.x() * sx + delta.y() * sy) / length2 * gizmo.worldLength;
    setGizmoValue(translate, axis, time, liveValue(translate, axis, time, view) + along);
}

void
CardProject25D::onOverlayHandleReleased(int /*id*/,
                                        double /*time*/,
                                        ViewIdx /*view*/,
                                        const QPointF& /*pos*/)
{
    _drag = CardDrag();
}

StatusEnum
CardProject25D::renderOp(const RenderActionArgs& args,
                         const StagePlan& plan)
{
    Settings settings;
    readSettings(args.time, args.view, &settings);
    if (args.draftMode) {
        settings.filter = Resampler::eFilterImpulse;
    }
    const bool jacobians = (settings.filter.filter != Resampler::eFilterImpulse);

    Frames frames;
    if (!getFrames(args.time, args.view, &frames)) {
        postRenderMessage(eMessageTypeError, tr("There is no Source format for the projection camera's frame.").toStdString());

        return eStatusFailed;
    }
    std::vector<CardProjectMath::Projection> samples;
    std::vector<SampleLenses> lenses;
    std::string error;
    std::string warning;
    if (!buildSamples(args.time, args.view, settings, frames, &samples, &error, &lenses, &warning)) {
        // An aborted render leaves the message of the last finished one.
        if (!error.empty()) {
            postRenderMessage(eMessageTypeError, error);
        }

        return eStatusFailed;
    }
    bool projectionLens = false;
    bool renderLens = false;
    for (const SampleLenses& lens : lenses) {
        projectionLens = projectionLens || lens.projection;
        renderLens = renderLens || lens.render;
    }

    // The maps are read before any image is locked: fetching renders upstream.
    if (!loadLensMaps(true, &lenses, &error)) {
        if (!error.empty()) {
            postRenderMessage(eMessageTypeError, error);
        }

        return eStatusFailed;
    }
    StatusEnum status = eStatusOK;
    MapFieldConstPtr undistort = readMap(kCardProject25DInputUndistort, args.time, args.view, args.mappedScale, NULL, &status);
    if (status != eStatusOK) {
        return status;
    }
    MapFieldConstPtr redistort = readMap(kCardProject25DInputRedistort, args.time, args.view, args.mappedScale, NULL, &status);
    if (status != eStatusOK) {
        return status;
    }
    // A lone map's inverse stands in for a side with no lens of its own.
    const int inverseOf = inverseMapInput(singleMapInput(), projectionLens, renderLens);
    if ((inverseOf == kCardProject25DInputUndistort) && undistort) {
        status = invertedMap(undistort, &redistort);
    } else if ((inverseOf == kCardProject25DInputRedistort) && redistort) {
        status = invertedMap(redistort, &undistort);
    }
    if (status != eStatusOK) {
        return status;
    }
    postRenderMessage(eMessageTypeWarning, warning);

    const double srcTime = sourceTime(args.time, args.view);
    const OfxPointD s = args.mappedScale.toOfxPointD();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double sampleWeight = 1. / samples.size();
    // Undistorted output points, then distorted Source points; false outside the lens.
    const auto moveByRenderLens = [&frames](const SampleLenses& lens, double* x, double* y) {
        return lens.renderMap.active ? lens.renderMap.field->apply(lens.renderMap.frame, x, y)
                                     : lensMove(lens.renderModel, LensModels::eDirectionUndistort, frames.outputPar, x, y);
    };
    const auto moveByProjectionLens = [&frames](const SampleLenses& lens, double* x, double* y) {
        return lens.projectionMap.active ? lens.projectionMap.field->apply(lens.projectionMap.frame, x, y)
                                         : lensMove(lens.projectionModel, LensModels::eDirectionDistort, frames.sourcePar, x, y);
    };

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (!it->second) {
            continue;
        }
        const int nComps = (int)it->second->getComponentsCount();
        const int alpha = (!settings.transparentOutside && (nComps == 4) && it->first.isColorLayer()) ? 3 : -1;

        ImagePtr src;
        ImageLayerDesc sourceLayer;
        if (resolveInputPlaneForRender(kCardProject25DInputSource, srcTime, args.view, &sourceLayer, NULL)) {
            RectI sourceRoI;
            src = getImage(kCardProject25DInputSource, srcTime, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
        }
        if (src && !PassExec::isFloatImage(src)) {
            return eStatusFailed;
        }
        RectI srcBounds;
        std::shared_ptr<Image::ReadAccess> srcAccess;
        std::vector<float> converted;
        Resampler::SourceImage source((const float*)0, RectI(), nComps);
        if (src) {
            srcBounds = src->getBounds();
            const int srcNComps = (int)src->getComponentsCount();
            srcAccess = std::make_shared<Image::ReadAccess>(src.get());
            if (srcBounds.isNull()) {
                src.reset();
            } else if (srcNComps == nComps) {
                source = Resampler::SourceImage((const float*)srcAccess->pixelAt(srcBounds.x1, srcBounds.y1), srcBounds, nComps);
            } else {
                const int width = srcBounds.width();
                converted.resize((std::size_t)width * srcBounds.height() * nComps);
                for (int y = srcBounds.y1; y < srcBounds.y2; ++y) {
                    PassExec::readSourceRow(src.get(), srcAccess.get(), srcBounds, srcNComps, srcBounds.x1, y, width, nComps, &converted[(std::size_t)(y - srcBounds.y1) * width * nComps]);
                }
                source = Resampler::SourceImage(&converted[0], srcBounds, nComps);
            }
        }
        const bool sampled = (bool)src;

        const auto row = [&](const RowIO& io) {
            const int n = io.width + 2;
            // Rows y - 1, y and y + 1, one pixel wider than the window on each side, so that the
            // Jacobians do not depend on where the window ends.
            std::vector<double> ox((std::size_t)3 * n);
            std::vector<double> oy((std::size_t)3 * n);
            for (int r = 0; r < 3; ++r) {
                const int y = io.y - 1 + r;
                for (int i = 0; i < n; ++i) {
                    double x = (io.x0 - 1 + i + 0.5) * frames.outputPar / s.x;
                    double cy = (y + 0.5) / s.y;
                    if (redistort && !redistort->apply(frames.output, &x, &cy)) {
                        x = nan;
                        cy = nan;
                    }
                    ox[(std::size_t)r * n + i] = x;
                    oy[(std::size_t)r * n + i] = cy;
                }
            }
            std::vector<double> acc((std::size_t)io.width * io.nComps, 0.);
            std::vector<float> out((std::size_t)io.width * io.nComps);
            std::vector<float> sx((std::size_t)3 * n);
            std::vector<float> sy((std::size_t)3 * n);
            std::vector<float> jacobian(jacobians ? (std::size_t)4 * n : 0);
            for (std::size_t si = 0; si < samples.size(); ++si) {
                const CardProjectMath::Projection& projection = samples[si];
                const SampleLenses& lens = lenses[si];
                for (std::size_t k = 0; k < (std::size_t)3 * n; ++k) {
                    double px = ox[k];
                    double py = oy[k];
                    double qx = nan;
                    double qy = nan;
                    // Where Newton finds no solution the pixel is Outside, as in LensDistortion.
                    if (!projection.valid || (lens.render && !moveByRenderLens(lens, &px, &py))
                        || !CardProjectMath::outputToSource(projection, px, py, &qx, &qy)
                        || (lens.projection && !moveByProjectionLens(lens, &qx, &qy))
                        || (undistort && !undistort->apply(frames.source, &qx, &qy))) {
                        sx[k] = std::numeric_limits<float>::quiet_NaN();
                        sy[k] = std::numeric_limits<float>::quiet_NaN();
                        continue;
                    }
                    sx[k] = (float)(qx * s.x / frames.sourcePar);
                    sy[k] = (float)(qy * s.y);
                }
                if (sampled) {
                    if (jacobians) {
                        Resampler::coordJacobians(&sx[0], &sx[n], &sx[2 * n], &sy[0], &sy[n], &sy[2 * n], n, &jacobian[0]);
                    }
                    Resampler::resampleRowFromCoords(source, &sx[n + 1], &sy[n + 1], jacobians ? &jacobian[4] : 0, io.width,
                                                     settings.filter, settings.clamp, settings.edgeMode, Resampler::eWrapNone,
                                                     Resampler::eWrapNone, &out[0], io.nComps);
                    for (std::size_t k = 0; k < acc.size(); ++k) {
                        acc[k] += out[k];
                    }
                }
                if (alpha >= 0) {
                    for (int i = 0; i < io.width; ++i) {
                        if (!std::isfinite(sx[n + 1 + i])) {
                            acc[(std::size_t)i * io.nComps + alpha] += 1.;
                        }
                    }
                }
            }
            for (int c = 0; c < io.nComps; ++c) {
                if (!io.channels[pixelKernelChannelBit(io.nComps, c)]) {
                    continue;
                }
                for (int i = 0; i < io.width; ++i) {
                    io.dst[(std::size_t)i * io.nComps + c] = (float)(acc[(std::size_t)i * io.nComps + c] * sampleWeight);
                }
            }
        };

        EffectInstance::RenderActionArgs planeArgs = args;
        planeArgs.outputLayers.clear();
        planeArgs.outputLayers.push_back(*it);
        status = runStagesCpu(*this, plan, planeArgs, StageRowFn(row));
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
} // CardProject25D::renderOp

#ifdef NATRON_HAVE_GPU
namespace {

// cardproject.slang's CardMap and CardParams, word for word.
struct CardProjectGpuMap {
    uint32_t offset = 0;
    uint32_t stride = 0;
    int32_t bounds[4] = { 0, 0, 0, 0 };
    uint32_t comps = 1;
    int32_t componentU = -1;
    int32_t componentV = -1;
    int32_t origin[2] = { 0, 0 };
    int32_t size[2] = { 0, 0 };
    float offsetU[2] = { 0.f, 0.f };
    float offsetV[2] = { 0.f, 0.f };
    float gainU[2] = { 1.f, 0.f };
    float gainV[2] = { 1.f, 0.f };
    float fullSize[2] = { 1.f, 1.f };
    float frameX1[2] = { 0.f, 0.f };
    float frameY1[2] = { 0.f, 0.f };
    float frameW[2] = { 0.f, 0.f };
    float frameH[2] = { 0.f, 0.f };
};

struct CardProjectGpuParams {
    uint32_t filter = 0;
    uint32_t flags = 0;
    int32_t lobes = 0;
    float bicubicB = 0.f;
    float bicubicC = 0.f;
    uint32_t samples = 0;
    float outScaleX[2] = { 1.f, 0.f };
    float outScaleY[2] = { 1.f, 0.f };
    float srcScaleX[2] = { 1.f, 0.f };
    float srcScaleY[2] = { 1.f, 0.f };
    CardProjectGpuMap redistort;
    CardProjectGpuMap undistort;
    // The pixel aspect ratios that take canonical x to the lenses' pixels.
    float outPar[2] = { 1.f, 0.f };
    float srcPar[2] = { 1.f, 0.f };
};

static_assert(sizeof(CardProjectGpuMap) == 31 * sizeof(uint32_t), "cardproject.slang reads 31 words per map");
static_assert(sizeof(CardProjectGpuParams) == (14 + 2 * 31 + 4) * sizeof(uint32_t), "cardproject.slang's parameter layout");

const uint32_t kCardGpuClamp = 1;
const uint32_t kCardGpuEdgeBlack = 2;
const uint32_t kCardGpuJacobian = 4;
const uint32_t kCardGpuSample = 8;
const uint32_t kCardGpuOutsideAlpha = 16;
const uint32_t kCardGpuRedistort = 32;
const uint32_t kCardGpuUndistort = 64;
const uint32_t kCardGpuRedistortOffsets = 128;
const uint32_t kCardGpuUndistortOffsets = 256;
const uint32_t kCardGpuProjectionLens = 512;
const uint32_t kCardGpuRenderLens = 1024;
// The projection, then the sample's projection and render lens models, whose first word is 0
// where the sample has no such lens.
const std::size_t kCardGpuProjectionLensWord = 48;
const std::size_t kCardGpuRenderLensWord = kCardGpuProjectionLensWord + sizeof(LensModelGpu) / sizeof(uint32_t);
const std::size_t kCardGpuSampleWords = kCardGpuRenderLensWord + sizeof(LensModelGpu) / sizeof(uint32_t);
static_assert(kCardGpuSampleWords == 248, "cardproject.slang reads 248 words per sample");

void
putGpuDouble(double v,
             uint32_t* words)
{
    float pair[2];
    setWarpGpuDouble(v, pair);
    std::memcpy(words, pair, sizeof(pair));
}

// One shutter sample's projection as cardproject.slang's sampleBuf holds it.
void
putGpuProjection(const CardProjectMath::Projection& p,
                 uint32_t* words)
{
    words[0] = p.valid ? 1u : 0u;
    for (int k = 0; k < 9; ++k) {
        putGpuDouble(p.outputToCard.m[k], &words[1 + 2 * k]);
        putGpuDouble(p.cardToSource.m[k], &words[29 + 2 * k]);
    }
    putGpuDouble(p.halfWidth, &words[19]);
    putGpuDouble(p.halfHeight, &words[21]);
    for (int k = 0; k < 3; ++k) {
        putGpuDouble(p.cardToOutput.m[6 + k], &words[23 + 2 * k]);
    }
}

// A field, an inverse or a scene lens's map, uploaded by one member is read by the others recorded
// under its GpuRenderArgs::recordScope. It lives in a scratch buffer of the recorder that uploaded
// it, so it goes with that recorder: the next strip, or a retry, uploads it again.
struct GpuFieldUpload {
    const void* scope = nullptr;
    const void* effect = nullptr;
    U64 key = 0;
    gpu::GpuBuffer* buffer = nullptr;
};

gpu::GpuBuffer*
uploadGpuField(const GpuRenderArgs& args,
               const void* effect,
               int side,
               const std::shared_ptr<const CardProject25DMapField>& field)
{
    static thread_local std::weak_ptr<GpuFieldUpload> lastUploads[2];
    std::weak_ptr<GpuFieldUpload>& lastUpload = lastUploads[side];
    std::shared_ptr<GpuFieldUpload> upload = lastUpload.lock();
    if (upload && (upload->scope == args.recordScope) && (upload->effect == effect) && (upload->key == field->key)) {
        return upload->buffer;
    }
    gpu::GpuBuffer* const buffer = uploadGpuScratch(args, std::as_bytes(std::span<const float>(field->d)));
    if (!buffer) {
        return nullptr;
    }
    upload = std::make_shared<GpuFieldUpload>();
    upload->scope = args.recordScope;
    upload->effect = effect;
    upload->key = field->key;
    upload->buffer = buffer;
    args.context.hold(upload);
    lastUpload = upload;

    return buffer;
}

bool
uploadGpuWords(const GpuRenderArgs& args,
               const std::vector<uint32_t>& words,
               GpuImageView* view)
{
    if (words.size() > (std::size_t)INT32_MAX) {
        return false;
    }
    gpu::GpuBuffer* const buffer = uploadGpuScratch(args, std::as_bytes(std::span<const uint32_t>(words)));
    if (!buffer) {
        return false;
    }
    view->buffer = buffer;
    view->bounds = RectI(0, 0, (int)words.size(), 1);
    view->rowStrideFloats = (int)words.size();
    view->nComps = 1;

    return true;
}

} // anon namespace
#endif

bool
CardProject25D::readsGpuInput(int inputNb,
                              const ImageLayerDesc& /*plane*/,
                              double time,
                              ViewIdx view) const
{
    if ((inputNb == kCardProject25DInputRender) || (inputNb == kCardProject25DInputProjection)) {
        return false;
    }
    if ((inputNb != kCardProject25DInputUndistort) && (inputNb != kCardProject25DInputRedistort)) {
        return true;
    }
    ImageLayerDesc layer;
    int channelU = -1;
    int channelV = -1;

    return getInput(inputNb) && resolveGpuMapLayer(inputNb, time, view, &layer, &channelU, &channelV) && ((channelU >= 0) || (channelV >= 0));
}

bool
CardProject25D::resolveGpuMapLayer(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   ImageLayerDesc* layer,
                                   int* channelU,
                                   int* channelV) const
{
    *layer = ImageLayerDesc();
    ImageLayerDesc layerU;
    ImageLayerDesc layerV;
    (void)const_cast<CardProject25D*>(this)->resolveMapChannels(inputNb, time, view, &layerU, channelU, &layerV, channelV);
    if ((*channelU >= 0) && (*channelV >= 0) && !(layerU == layerV)) {
        return false;
    }
    if ((*channelU < 0) && (*channelV < 0)) {
        return true;
    }
    *layer = (*channelU >= 0) ? layerU : layerV;

    return (layer->getNumComponents() >= 1) && (layer->getNumComponents() <= 4);
}

bool
CardProject25D::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    const StagePlan plan = resolveGpuPlan(query);
    if ((query.bitDepth != eImageBitDepthFloat) || !canRunStagesGpu(plan, query) || query.hasConcatenatedInput
        || (plan.sourceInput != kCardProject25DInputSource)) {
        return false;
    }
    if (!getInput(kCardProject25DInputUndistort) || !getInput(kCardProject25DInputRedistort)) {
        CardProject25D* const self = const_cast<CardProject25D*>(this);
        std::vector<SampleLenses> lenses;
        // Lenses that do not resolve are the render's error to report.
        if (self->lensesAt(query.time, query.view, &lenses) && !self->gpuTakesLensMaps(lenses, query.maxScratchBytes)) {
            return false;
        }
    }
    // A single map's inverse, solved on the CPU, goes up whole in one scratch buffer.
    const int inverseOf = const_cast<CardProject25D*>(this)->inverseMapInputAt(query.time, query.view);
    if (inverseOf >= 0) {
        MapGrid grid;
        if (mapGrid(inverseOf, query.time, query.view, query.mappedScale, &grid)) {
            const uint64_t bytes = (uint64_t)grid.window.width() * (uint64_t)grid.window.height() * 2 * sizeof(float);
            if ((bytes / sizeof(float) > (uint64_t)INT32_MAX) || (bytes > query.maxScratchBytes)) {
                return false;
            }
        }
    }
    for (int inputNb : { kCardProject25DInputUndistort, kCardProject25DInputRedistort }) {
        ImageLayerDesc layer;
        int channelU = -1;
        int channelV = -1;
        if (getInput(inputNb) && !resolveGpuMapLayer(inputNb, query.time, query.view, &layer, &channelU, &channelV)) {
            return false;
        }
    }
    const double srcTime = sourceTime(query.time, query.view);
    if (!getInput(kCardProject25DInputSource) || (srcTime == query.time)) {
        return true;
    }
    if (query.hasMask || (query.mix != 1.) || (query.unPremultChannel >= 0)) {
        return false;
    }
    for (int c = 0; c < std::min(query.nComps, 4); ++c) {
        if (!query.processChannels[pixelKernelChannelBit(query.nComps, c)]) {
            return false;
        }
    }
    for (const GpuInputTimes& times : query.inputTimes) {
        if ((times.inputNb == kCardProject25DInputSource) && (std::find(times.times.begin(), times.times.end(), srcTime) != times.times.end())) {
            return true;
        }
    }

    return false;
#else
    Q_UNUSED(query);

    return false;
#endif
} // CardProject25D::canRenderOpOnGpu

bool
CardProject25D::getOpGpuInputLayer(int inputNb,
                                   const ImageLayerDesc& plane,
                                   double time,
                                   ViewIdx view,
                                   ImageLayerDesc* layer) const
{
    if ((inputNb == kCardProject25DInputUndistort) || (inputNb == kCardProject25DInputRedistort)) {
        int channelU = -1;
        int channelV = -1;
        if (resolveGpuMapLayer(inputNb, time, view, layer, &channelU, &channelV) && (layer->getNumComponents() > 0)) {
            return true;
        }
    }
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

    return true;
}

RectI
CardProject25D::getOpGpuInputRoI(int inputNb,
                                 double time,
                                 ViewIdx view,
                                 const RectI& outputRect,
                                 const RenderScale& scale) const
{
    CardProject25D* self = const_cast<CardProject25D*>(this);
    if ((inputNb == kCardProject25DInputUndistort) || (inputNb == kCardProject25DInputRedistort)) {
        MapGrid grid;

        return mapGrid(inputNb, time, view, scale, &grid) ? grid.window : outputRect;
    }
    if (inputNb != kCardProject25DInputSource) {
        return StagedImageEffect::getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
    }
    // The CPU's region of the Source, and the window that unprocessed channels pass through from.
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double outputPar = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const double sourcePar = metadata ? metadata->getPixelAspectRatio(kCardProject25DInputSource) : 1.;
    const OfxPointD s = scale.toOfxPointD();
    const RectD window(outputRect.x1 * outputPar / s.x, outputRect.y1 / s.y, outputRect.x2 * outputPar / s.x, outputRect.y2 / s.y);
    RectI roi = outputRect;
    RectD region;
    switch (self->sourceRegion(time, view, scale, window, &region)) {
    case eSourceRegionWhole: {
        EffectInstancePtr source = getInput(kCardProject25DInputSource);
        if (source && inputRegion(source, sourceTime(time, view), view, scale, &region) && !region.isNull()) {
            roi.merge(region.toPixelEnclosing(scale, sourcePar));
        }
        break;
    }
    case eSourceRegionPart:
        if (!region.isNull()) {
            roi.merge(region.toPixelEnclosing(scale, sourcePar));
        }
        break;
    case eSourceRegionNone:
        break;
    }

    return roi;
} // CardProject25D::getOpGpuInputRoI

int
CardProject25D::singleMapInput() const
{
    const bool undistort = (bool)getInput(kCardProject25DInputUndistort);
    const bool redistort = (bool)getInput(kCardProject25DInputRedistort);
    if (undistort == redistort) {
        return -1;
    }

    return undistort ? kCardProject25DInputUndistort : kCardProject25DInputRedistort;
}

int
CardProject25D::inverseMapInput(int singleMap,
                                bool projectionLens,
                                bool renderLens)
{
    if (((singleMap == kCardProject25DInputUndistort) && renderLens) || ((singleMap == kCardProject25DInputRedistort) && projectionLens)) {
        return -1;
    }

    return singleMap;
}

int
CardProject25D::inverseMapInputAt(double time,
                                  ViewIdx view)
{
    const int singleMap = singleMapInput();
    if (singleMap < 0) {
        return -1;
    }
    std::vector<SampleLenses> lenses;
    if (!lensesAt(time, view, &lenses)) {
        return -1;
    }
    bool projectionLens = false;
    bool renderLens = false;
    for (const SampleLenses& lens : lenses) {
        projectionLens = projectionLens || lens.projection;
        renderLens = renderLens || lens.render;
    }

    return inverseMapInput(singleMap, projectionLens, renderLens);
}

bool
CardProject25D::offersRenderContinuation() const
{
    return (singleMapInput() >= 0) || _sceneMaps;
}

bool
CardProject25D::supportsRenderContinuationOnGpu() const
{
    return true;
}

bool
CardProject25D::getRenderContinuation(const RenderContinuationArgs& args,
                                      RenderContinuation* continuation)
{
    std::vector<SampleLenses> lenses;
    bool sceneMaps = false;
    if (_sceneMaps && lensesAt(args.time, args.view, &lenses)) {
        for (const SampleLenses& lens : lenses) {
            sceneMaps = sceneMaps || lens.projectionMap.active || lens.renderMap.active;
        }
    }
    if (sceneMaps) {
        std::string error;
        if (!loadLensMaps(true, &lenses, &error)) {
            if (!error.empty()) {
                postRenderMessage(eMessageTypeError, error);
            }
            continuation->continuation = []() { return eStatusFailed; };

            return true;
        }
    }
    const auto holdLensMaps = [&lenses, continuation]() {
        continuation->continuation = [lenses]() {
            (void)lenses;

            return eStatusOK;
        };

        return true;
    };
    const int inputNb = inverseMapInputAt(args.time, args.view);
    if (inputNb < 0) {
        return sceneMaps && holdLensMaps();
    }
    // The scale renderOp() and renderOpGpu() key the map at, or the inverse solved here is not the one they look up.
    const RenderScale scale = RenderScale::fromMipmapLevel((supportsRenderScaleMaybe() == eSupportsYes) ? args.mipmapLevel : 0);
    U64 key = 0;
    if (!mapFieldKey(inputNb, args.time, args.view, scale, &key)) {
        return sceneMaps && holdLensMaps();
    }
    MapFieldConstPtr inverse = cachedInverse(key);
    StatusEnum status = eStatusOK;
    if (!inverse) {
        const MapFieldConstPtr field = readMap(inputNb, args.time, args.view, scale, &args, &status);
        if (status == eStatusOK) {
            status = invertedMap(field, &inverse);
        }
    }
    continuation->continuation = [lenses, inverse, status]() {
        (void)lenses;
        (void)inverse;

        return status;
    };

    return true;
}

StatusEnum
CardProject25D::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    if (!canRenderOpOnGpu(query)) {
        return eStatusFailed;
    }
    Settings settings;
    readSettings(query.time, query.view, &settings);
    if (query.draftMode) {
        settings.filter = Resampler::eFilterImpulse;
    }
    Frames frames;
    if (!getFrames(query.time, query.view, &frames)) {
        postRenderMessage(eMessageTypeError, tr("There is no Source format for the projection camera's frame.").toStdString());

        return eStatusFailed;
    }
    std::vector<CardProjectMath::Projection> samples;
    std::vector<SampleLenses> lenses;
    std::string error;
    std::string warning;
    if (!buildSamples(query.time, query.view, settings, frames, &samples, &error, &lenses, &warning)) {
        // An aborted render leaves the message of the last finished one.
        if (!error.empty()) {
            postRenderMessage(eMessageTypeError, error);
        }

        return eStatusFailed;
    }
    bool projectionLens = false;
    bool renderLens = false;
    for (const SampleLenses& lens : lenses) {
        projectionLens = projectionLens || lens.projection;
        renderLens = renderLens || lens.render;
    }
    // A single map's missing side is its inverse, as on the CPU, which getRenderContinuation()
    // solved before the region started recording. A miss fails the render, which the region then
    // renders on the CPU: reading the map here would render upstream while the region holds its
    // device buffers. A side with a lens of its own needs no inverse.
    const int singleMap = inverseMapInput(singleMapInput(), projectionLens, renderLens);
    // The fields to upload for the sides no input image serves, redistort then undistort, with the
    // region each covers.
    MapFieldConstPtr fields[2];
    RectD fieldFrames[2] = { frames.output, frames.source };
    int inverseSide = -1;
    if (singleMap >= 0) {
        MapFieldConstPtr inverse;
        U64 key = 0;
        if (mapFieldKey(singleMap, query.time, query.view, query.mappedScale, &key)) {
            inverse = cachedInverse(key);
            if (!inverse) {
                return eStatusFailed;
            }
        }
        inverseSide = (singleMap == kCardProject25DInputUndistort) ? 0 : 1;
        fields[inverseSide] = inverse;
    }
    if (!loadLensMaps(false, &lenses, &error)) {
        return eStatusFailed;
    }
    const LensMap* const lensMaps[2] = { &lenses.front().renderMap, &lenses.front().projectionMap };
    for (int k = 0; k < 2; ++k) {
        if (lensMaps[k]->active) {
            fields[k] = lensMaps[k]->field;
            fieldFrames[k] = lensMaps[k]->frame;
        }
    }
    postRenderMessage(eMessageTypeWarning, warning);

    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    if (kCardProject25DInputSource >= (int)cropped.inputs.size()) {
        return eStatusFailed;
    }
    GpuImageView& source = cropped.inputs[kCardProject25DInputSource];
    const double srcTime = sourceTime(query.time, query.view);
    if (srcTime == query.time) {
        if (!stageGpuInputView(*this, args, kCardProject25DInputSource, &source)) {
            return eStatusFailed;
        }
    } else {
        // A held Source: the view of srcTime, cut to its region of definition at srcTime as the CPU's getImage() is.
        const GpuImageView* held = args.inputAt(kCardProject25DInputSource, srcTime);
        EffectInstancePtr input = getInput(kCardProject25DInputSource);
        source = GpuImageView();
        if (held && held->buffer && input) {
            if ((held->nComps < 1) || (held->nComps > 4) || !PassExec::isUsableGpuView(*held, held->nComps)) {
                return eStatusFailed;
            }
            RectD rod;
            const RenderScale inputScale = input->supportsRenderScale() ? query.mappedScale : RenderScale::identity;
            if (inputRegion(input, srcTime, query.view, inputScale, &rod) && !rod.isNull()) {
                const RectI crop = held->bounds.intersect(rod.toPixelEnclosing(query.mappedScale, frames.sourcePar));
                if (!crop.isNull()) {
                    source = PassExec::cropGpuView(*held, crop);
                }
            }
        }
    }

    const OfxPointD s = query.mappedScale.toOfxPointD();
    CardProjectGpuParams params;
    params.filter = (uint32_t)settings.filter.filter;
    params.lobes = settings.filter.lobes;
    params.bicubicB = (float)settings.filter.B;
    params.bicubicC = (float)settings.filter.C;
    params.flags = ((settings.clamp && Resampler::filterHonoursClamp(settings.filter.filter)) ? kCardGpuClamp : 0u)
        | ((settings.edgeMode == EdgeMode::Black) ? kCardGpuEdgeBlack : 0u)
        | ((settings.filter.filter != Resampler::eFilterImpulse) ? kCardGpuJacobian : 0u)
        | (source.buffer ? kCardGpuSample : 0u)
        | ((!settings.transparentOutside && (query.nComps == 4) && query.plane.isColorLayer()) ? kCardGpuOutsideAlpha : 0u)
        | ((projectionLens && !lensMaps[1]->active) ? kCardGpuProjectionLens : 0u)
        | ((renderLens && !lensMaps[0]->active) ? kCardGpuRenderLens : 0u);
    params.samples = (uint32_t)samples.size();
    setWarpGpuDouble(frames.outputPar, params.outPar);
    setWarpGpuDouble(frames.sourcePar, params.srcPar);
    setWarpGpuDouble(frames.outputPar / s.x, params.outScaleX);
    setWarpGpuDouble(1. / s.y, params.outScaleY);
    setWarpGpuDouble(s.x / frames.sourcePar, params.srcScaleX);
    setWarpGpuDouble(s.y, params.srcScaleY);

    std::vector<uint32_t> words(samples.size() * kCardGpuSampleWords, 0u);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        putGpuProjection(samples[i], &words[i * kCardGpuSampleWords]);
        if (lenses[i].projection && !lenses[i].projectionMap.active) {
            const LensModelGpu packed = packLensModelGpu(lenses[i].projectionModel);
            std::memcpy(&words[i * kCardGpuSampleWords + kCardGpuProjectionLensWord], &packed, sizeof(packed));
        }
        if (lenses[i].render && !lenses[i].renderMap.active) {
            const LensModelGpu packed = packLensModelGpu(lenses[i].renderModel);
            std::memcpy(&words[i * kCardGpuSampleWords + kCardGpuRenderLensWord], &packed, sizeof(packed));
        }
    }
    GpuImageView views[3];
    if (!uploadGpuWords(args, words, &views[0])) {
        return eStatusFailed;
    }

    const int mapInputs[2] = { kCardProject25DInputRedistort, kCardProject25DInputUndistort };
    CardProjectGpuMap* const maps[2] = { &params.redistort, &params.undistort };
    const RectD* const mapFrames[2] = { &frames.output, &frames.source };
    const uint32_t applyFlags[2] = { kCardGpuRedistort, kCardGpuUndistort };
    const uint32_t offsetFlags[2] = { kCardGpuRedistortOffsets, kCardGpuUndistortOffsets };
    for (int k = 0; k < 2; ++k) {
        if ((k == inverseSide) || lensMaps[k]->active) {
            const MapFieldConstPtr& field = fields[k];
            if (!field || (field->width <= 0) || (field->height <= 0)) {
                continue;
            }
            GpuImageView& view = views[1 + k];
            view.buffer = uploadGpuField(args, this, k, field);
            if (!view.buffer) {
                return eStatusFailed;
            }
            view.byteOffset = 0;
            view.bounds = RectI(0, 0, field->width, field->height);
            view.rowStrideFloats = 2 * field->width;
            view.nComps = 2;
            // The field already holds normalized displacements: the offsets mode with no offset,
            // unit gain and unit size passes each value through unchanged.
            CardProjectGpuMap& map = *maps[k];
            params.flags |= applyFlags[k] | offsetFlags[k];
            map.offset = 0;
            map.stride = (uint32_t)view.rowStrideFloats;
            map.bounds[2] = field->width;
            map.bounds[3] = field->height;
            map.comps = 2;
            map.componentU = 0;
            map.componentV = 1;
            map.size[0] = field->width;
            map.size[1] = field->height;
            setWarpGpuDouble(fieldFrames[k].x1, map.frameX1);
            setWarpGpuDouble(fieldFrames[k].y1, map.frameY1);
            setWarpGpuDouble(fieldFrames[k].width(), map.frameW);
            setWarpGpuDouble(fieldFrames[k].height(), map.frameH);
            continue;
        }
        MapGrid grid;
        if (!mapGrid(mapInputs[k], query.time, query.view, query.mappedScale, &grid)) {
            continue;
        }
        CardProjectGpuMap& map = *maps[k];
        params.flags |= applyFlags[k] | (grid.offsets ? offsetFlags[k] : 0u);
        map.origin[0] = grid.window.x1;
        map.origin[1] = grid.window.y1;
        map.size[0] = grid.window.width();
        map.size[1] = grid.window.height();
        setWarpGpuDouble(grid.offset[0], map.offsetU);
        setWarpGpuDouble(grid.offset[1], map.offsetV);
        setWarpGpuDouble(grid.gain[0], map.gainU);
        setWarpGpuDouble(grid.gain[1], map.gainV);
        // IDistort offsets are in full-resolution pixels, whatever the scale.
        map.fullSize[0] = (float)grid.format.width();
        map.fullSize[1] = (float)grid.format.height();
        setWarpGpuDouble(mapFrames[k]->x1, map.frameX1);
        setWarpGpuDouble(mapFrames[k]->y1, map.frameY1);
        setWarpGpuDouble(mapFrames[k]->width(), map.frameW);
        setWarpGpuDouble(mapFrames[k]->height(), map.frameH);

        GpuImageView& view = views[1 + k];
        if (!stageGpuInputView(*this, args, mapInputs[k], &view)) {
            return eStatusFailed;
        }
        ImageLayerDesc layer;
        int channelU = -1;
        int channelV = -1;
        if (!view.buffer || !resolveGpuMapLayer(mapInputs[k], query.time, query.view, &layer, &channelU, &channelV)) {
            continue;
        }
        const int channels[2] = { channelU, channelV };
        int32_t* const components[2] = { &map.componentU, &map.componentV };
        for (int c = 0; c < 2; ++c) {
            if ((channels[c] < 0) || (channels[c] >= layer.getNumComponents())) {
                continue;
            }
            const int component = stageGpuMaskViewComponent(layer, channels[c], view.nComps);
            if ((component >= 0) && (component < view.nComps)) {
                *components[c] = component;
            }
        }
        map.offset = (uint32_t)(view.byteOffset / sizeof(float));
        map.stride = (uint32_t)view.rowStrideFloats;
        map.bounds[0] = view.bounds.x1;
        map.bounds[1] = view.bounds.y1;
        map.bounds[2] = view.bounds.x2;
        map.bounds[3] = view.bounds.y2;
        map.comps = (uint32_t)view.nComps;
    }

    PixelKernelGpu op;
    op.kernel = (int)gpu::GpuKernelId::cardproject;
    op.setParams(params);

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>(views, 3));
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // CardProject25D::renderOpGpu

NATRON_NAMESPACE_EXIT
