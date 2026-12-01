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

#include "USDTexturePaintThroughView.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/PaintThroughProjection.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
template <typename K, typename V>
void
setIfDifferent(const std::shared_ptr<K>& knob,
               const V& value,
               int dimension = 0)
{
    if (knob && (knob->getValue(dimension) != value)) {
        knob->setValue(value, ViewSpec::all(), dimension);
    }
}

/**
 * @brief The Image input over pixels, 4 floats per pixel, row-major and bottom-up. Pixels outside
 * the image are transparent black; a plane without alpha is opaque, and a one-channel one is alpha.
 * False when cancelled.
 **/
bool
packImage(const Image& image,
          const RectI& pixels,
          const std::function<bool()>& cancelled,
          std::vector<float>* rgba)
{
    const int width = pixels.width();
    const int nComps = (int)image.getComponentsCount();
    const RectI bounds = image.getBounds();
    const RectI inside = pixels.intersect(bounds);

    rgba->assign((std::size_t)width * (std::size_t)pixels.height() * 4, 0.f);
    Image::ReadAccess access(&image);
    for (int y = inside.y1; y < inside.y2; ++y) {
        if (cancelled()) {
            return false;
        }
        const float* row = reinterpret_cast<const float*>(access.pixelAt(inside.x1, y));
        if (!row) {
            continue;
        }
        float* out = rgba->data() + ((std::size_t)(y - pixels.y1) * (std::size_t)width + (std::size_t)(inside.x1 - pixels.x1)) * 4;
        for (int x = inside.x1; x < inside.x2; ++x, row += nComps, out += 4) {
            if (nComps == 1) {
                out[3] = row[0];
                continue;
            }
            for (int c = 0; c < std::min(nComps, 4); ++c) {
                out[c] = row[c];
            }
            if (nComps < 4) {
                out[3] = 1.f;
            }
        }
    }

    return true;
}
} // anon namespace

USDTexturePaintThroughView::USDTexturePaintThroughView(NodePtr node)
    : NativeEffectBase(node)
{
}

USDTexturePaintThroughView::~USDTexturePaintThroughView()
{
}

const NodeSpec*
USDTexturePaintThroughView::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDTexturePaintThroughView::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    const SceneRaster::ExplicitCamera defaults;

    KnobDoublePtr cameraToWorld = createKnob<KnobDouble>(tr("Camera To World"), 16);
    cameraToWorld->setName(kUSDTexturePaintThroughViewParamCameraToWorld);
    for (int i = 0; i < 16; ++i) {
        cameraToWorld->setDefaultValue(defaults.cameraToWorld[i], i);
    }
    _cameraToWorld = cameraToWorld;

    KnobDoublePtr viewHeight = createKnob<KnobDouble>(tr("View Height"));
    viewHeight->setName(kUSDTexturePaintThroughViewParamViewHeight);
    viewHeight->setDefaultValue(defaults.viewHeight);
    _viewHeight = viewHeight;

    KnobDoublePtr aspect = createKnob<KnobDouble>(tr("Aspect"));
    aspect->setName(kUSDTexturePaintThroughViewParamAspect);
    aspect->setDefaultValue(defaults.aspect);
    _aspect = aspect;

    KnobBoolPtr orthographic = createKnob<KnobBool>(tr("Orthographic"));
    orthographic->setName(kUSDTexturePaintThroughViewParamOrthographic);
    orthographic->setDefaultValue(defaults.orthographic);
    _orthographic = orthographic;

    KnobDoublePtr nearClip = createKnob<KnobDouble>(tr("Near Clip"));
    nearClip->setName(kUSDTexturePaintThroughViewParamNearClip);
    nearClip->setDefaultValue(defaults.nearClip);
    _nearClip = nearClip;

    KnobDoublePtr farClip = createKnob<KnobDouble>(tr("Far Clip"));
    farClip->setName(kUSDTexturePaintThroughViewParamFarClip);
    farClip->setDefaultValue(defaults.farClip);
    _farClip = farClip;

    KnobStringPtr primPattern = createKnob<KnobString>(tr("Prim Pattern"));
    primPattern->setName(kUSDTexturePaintThroughViewParamPrimPattern);
    primPattern->setDefaultValue("//*");
    _primPattern = primPattern;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kUSDTexturePaintThroughViewParamMode);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("screen", tr("Screen").toStdString(), ""));
        options.push_back(ChoiceOption("camera", tr("Camera").toStdString(), ""));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)PaintThrough::eModeScreen);
    _mode = mode;

    KnobStringPtr cameraPath = createKnob<KnobString>(tr("Camera Path"));
    cameraPath->setName(kUSDTexturePaintThroughViewParamCameraPath);
    _cameraPath = cameraPath;

    KnobChoicePtr fitMode = createKnob<KnobChoice>(tr("Fit Mode"));
    fitMode->setName(kUSDTexturePaintThroughViewParamFitMode);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("fill", tr("Fill").toStdString(), ""));
        options.push_back(ChoiceOption("horizontal", tr("Horizontal").toStdString(), ""));
        options.push_back(ChoiceOption("vertical", tr("Vertical").toStdString(), ""));
        fitMode->populateChoices(options);
    }
    fitMode->setDefaultValue((int)PaintThrough::eFitModeFill);
    _fitMode = fitMode;

    KnobDoublePtr translate = createKnob<KnobDouble>(tr("Translate"), 2);
    translate->setName(kUSDTexturePaintThroughViewParamTranslate);
    translate->setDefaultValue(0., 0);
    translate->setDefaultValue(0., 1);
    _translate = translate;

    KnobDoublePtr rotate = createKnob<KnobDouble>(tr("Rotate"));
    rotate->setName(kUSDTexturePaintThroughViewParamRotate);
    rotate->setDefaultValue(0.);
    _rotate = rotate;

    KnobDoublePtr scale = createKnob<KnobDouble>(tr("Scale"), 2);
    scale->setName(kUSDTexturePaintThroughViewParamScale);
    scale->setDefaultValue(1., 0);
    scale->setDefaultValue(1., 1);
    _scale = scale;

    for (const KnobIPtr& knob : std::vector<KnobIPtr> { cameraToWorld, viewHeight, aspect, orthographic, nearClip, farClip, primPattern, mode, cameraPath, fitMode, translate, rotate, scale }) {
        knob->setAnimationEnabled(false);
        page->addKnob(knob);
    }
} // USDTexturePaintThroughView::initializeKnobs

void
USDTexturePaintThroughView::setCamera(const SceneRaster::ExplicitCamera& camera)
{
    KnobDoublePtr cameraToWorld = _cameraToWorld.lock();

    if (cameraToWorld) {
        for (int i = 0; i < 16; ++i) {
            setIfDifferent(cameraToWorld, camera.cameraToWorld[i], i);
        }
    }
    setIfDifferent(_viewHeight.lock(), camera.viewHeight);
    setIfDifferent(_aspect.lock(), camera.aspect);
    setIfDifferent(_orthographic.lock(), camera.orthographic);
    setIfDifferent(_nearClip.lock(), camera.nearClip);
    setIfDifferent(_farClip.lock(), camera.farClip);
}

void
USDTexturePaintThroughView::setPrimPattern(const std::string& pattern)
{
    setIfDifferent(_primPattern.lock(), pattern);
}

void
USDTexturePaintThroughView::setMode(PaintThrough::ModeEnum mode)
{
    setIfDifferent(_mode.lock(), (int)mode);
}

void
USDTexturePaintThroughView::setCameraPath(const std::string& path)
{
    setIfDifferent(_cameraPath.lock(), path);
}

void
USDTexturePaintThroughView::setFitMode(PaintThrough::FitModeEnum fit)
{
    setIfDifferent(_fitMode.lock(), (int)fit);
}

void
USDTexturePaintThroughView::setPlacement(const PaintThrough::Placement& placement)
{
    for (int d = 0; d < 2; ++d) {
        setIfDifferent(_translate.lock(), placement.translate[d], d);
        setIfDifferent(_scale.lock(), placement.scale[d], d);
    }
    setIfDifferent(_rotate.lock(), placement.rotateDegrees);
}

double
USDTexturePaintThroughView::getAspect() const
{
    KnobDoublePtr aspect = _aspect.lock();

    return aspect ? aspect->getValue() : 1.;
}

StatusEnum
USDTexturePaintThroughView::getPreferredMetadataAt(double /*time*/,
                                                   ViewIdx /*view*/,
                                                   NodeMetadata& metadata)
{
    metadata.setBitDepth(-1, eImageBitDepthFloat);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setNComps(-1, 4);
    metadata.setIsFrameVarying(true);
    const RectD bounds = USDTexturePaintView::paintSpaceBounds(getAspect());
    metadata.setOutputFormat(RectI((int)bounds.x1, (int)bounds.y1, (int)bounds.x2, (int)bounds.y2));
    metadata.setPixelAspectRatio(-1, 1.);

    return eStatusOK;
}

StatusEnum
USDTexturePaintThroughView::getRegionOfDefinition(U64 /*hash*/,
                                                  double /*time*/,
                                                  const RenderScale& /*scale*/,
                                                  ViewIdx /*view*/,
                                                  RectD* rod)
{
    *rod = USDTexturePaintView::paintSpaceBounds(getAspect());

    return eStatusOK;
}

FramesNeededMap
USDTexturePaintThroughView::getFramesNeeded(double time,
                                            ViewIdx view)
{
    FramesNeededMap frames;

    if (getInput(kUSDTexturePaintThroughViewInputImage)) {
        RangeD range;
        range.min = range.max = time;
        FrameRangesMap views;
        views[view] = std::vector<RangeD>(1, range);
        frames[kUSDTexturePaintThroughViewInputImage] = views;
    }

    return frames;
}

bool
USDTexturePaintThroughView::inputRegion(double time,
                                        ViewIdx view,
                                        RectD* region,
                                        std::string* error)
{
    EffectInstancePtr input = getInput(kUSDTexturePaintThroughViewInputImage);

    if (!input) {
        *error = tr("The Image input is not connected.").toStdString();

        return false;
    }
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, RenderScale::identity, view, region, &isProjectFormat) == eStatusFailed) {
        *error = tr("The Image input has no region of definition.").toStdString();

        return false;
    }
    if (region->isInfinite()) {
        AppInstancePtr app = getApp();
        Format format;
        if (app && app->getProject()) {
            app->getProject()->getProjectDefaultFormat(&format);
        }
        *region = format.toCanonicalFormat();
        if (region->isNull()) {
            *error = tr("The Image input is infinite and the project has no format to read it over.").toStdString();

            return false;
        }
    }
    if (region->isNull()) {
        *error = tr("The Image input is empty.").toStdString();

        return false;
    }

    return true;
} // USDTexturePaintThroughView::inputRegion

void
USDTexturePaintThroughView::getRegionsOfInterest(double time,
                                                 const RenderScale& /*scale*/,
                                                 const RectD& /*outputRoD*/,
                                                 const RectD& /*renderWindow*/,
                                                 ViewIdx view,
                                                 RoIMap* ret)
{
    EffectInstancePtr input = getInput(kUSDTexturePaintThroughViewInputImage);
    RectD region;
    std::string error;

    // A projection or a fit can reach any pixel of the input, wherever the output is rendered.
    if (input && inputRegion(time, view, &region, &error)) {
        ret->insert(std::make_pair(input, region));
    }
}

bool
USDTexturePaintThroughView::renderView(double time,
                                       ViewIdx view,
                                       unsigned int mipmapLevel,
                                       const RectI& pixels,
                                       const RectI& window,
                                       const std::vector<float>& image,
                                       int w,
                                       int h,
                                       const RectD& imageRegion,
                                       const std::function<bool()>& cancelled,
                                       std::vector<float>* rgba,
                                       std::string* warning,
                                       std::string* error)
{
    const int width = window.width();
    const double inputAspect = imageRegion.width() / imageRegion.height();
    const double pixelSize = (double)(1u << mipmapLevel);

    rgba->assign((std::size_t)width * (std::size_t)window.height() * 4, 0.f);

    KnobChoicePtr modeKnob = _mode.lock();
    if (!modeKnob || (modeKnob->getValue() != (int)PaintThrough::eModeCamera)) {
        PaintThrough::Placement placement;
        KnobDoublePtr translateKnob = _translate.lock();
        KnobDoublePtr scaleKnob = _scale.lock();
        KnobDoublePtr rotateKnob = _rotate.lock();
        for (int d = 0; d < 2; ++d) {
            placement.translate[d] = translateKnob ? translateKnob->getValue(d) : 0.;
            placement.scale[d] = scaleKnob ? scaleKnob->getValue(d) : 1.;
        }
        placement.rotateDegrees = rotateKnob ? rotateKnob->getValue() : 0.;
        const PaintThrough::Matrix3 m = PaintThrough::placementToPaintSpace(placement, inputAspect, getAspect());
        const double det = m[0] * m[4] - m[1] * m[3];
        if (!(std::abs(det) > 0.)) {
            return true;
        }
        for (int y = window.y1; y < window.y2; ++y) {
            if (cancelled()) {
                return false;
            }
            const double py = (y + 0.5) * pixelSize - m[5];
            float* out = rgba->data() + (std::size_t)(y - window.y1) * (std::size_t)width * 4;
            for (int x = window.x1; x < window.x2; ++x, out += 4) {
                const double px = (x + 0.5) * pixelSize - m[2];
                const double u = (m[4] * px - m[1] * py) / det;
                const double v = (m[0] * py - m[3] * px) / det;
                if ((u >= 0.) && (u <= 1.) && (v >= 0.) && (v <= 1.)) {
                    PaintThrough::sampleBilinear(image.data(), w, h, (float)u, (float)v, out);
                }
            }
        }

        return true;
    }

    EffectInstancePtr input = getInput(kUSDTexturePaintThroughViewInputScene);
    KnobStringPtr cameraPathKnob = _cameraPath.lock();
    std::string cameraPath = cameraPathKnob ? cameraPathKnob->getValue() : std::string();
    if (!input) {
        *warning = tr("No scene to find the camera \"%1\" in.").arg(QString::fromStdString(cameraPath)).toStdString();

        return true;
    }
    ScenePayload scene;
    if (input->evaluateScene(EvaluateSceneArgs(time, view), &scene, error) != eRenderRoIRetCodeOk) {
        if (cancelled()) {
            error->clear();
        } else if (error->empty()) {
            *error = tr("The input scene could not be evaluated.").toStdString();
        }

        return false;
    }
    if (scene.isEmpty()) {
        *warning = tr("No scene to find the camera \"%1\" in.").arg(QString::fromStdString(cameraPath)).toStdString();

        return true;
    }
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, SceneLoadSet::everything(), error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (error->empty()) {
            *error = tr("USD could not compose the input scene.").toStdString();
        }

        return false;
    }
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    const PXR_NS::UsdTimeCode timeCode(SceneOps::frameToTimeCode(scene, time, fps));

    if (cameraPath.empty()) {
        const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
        if (cameras.empty()) {
            *warning = tr("The scene has no camera to project through.").toStdString();

            return true;
        }
        cameraPath = cameras.front().GetString();
    }
    KnobChoicePtr fitKnob = _fitMode.lock();
    const int fitValue = fitKnob ? fitKnob->getValue() : (int)PaintThrough::eFitModeFill;
    PaintThrough::FitModeEnum fit = PaintThrough::eFitModeFill;
    if (fitValue == (int)PaintThrough::eFitModeHorizontal) {
        fit = PaintThrough::eFitModeHorizontal;
    } else if (fitValue == (int)PaintThrough::eFitModeVertical) {
        fit = PaintThrough::eFitModeVertical;
    }
    PaintThrough::Projector projector;
    if (!projector.resolve(stage, cameraPath, timeCode, inputAspect, fit, warning)) {
        return true;
    }

    KnobStringPtr primPattern = _primPattern.lock();
    const std::string pattern = primPattern ? primPattern->getValue() : std::string();
    if (!PrimSelector::validate(pattern, error)) {
        return false;
    }
    std::vector<PXR_NS::SdfPath> selected;
    if (!SceneOps::selectPrims(stage, pattern, &selected, error)) {
        return false;
    }
    // SceneRaster draws every mesh for an empty prim list; selecting nothing must show nothing.
    if (selected.empty()) {
        return true;
    }

    SceneRaster::ExplicitCamera camera;
    KnobDoublePtr cameraToWorld = _cameraToWorld.lock();
    for (int i = 0; i < 16; ++i) {
        camera.cameraToWorld[i] = cameraToWorld ? cameraToWorld->getValue(i) : camera.cameraToWorld[i];
    }
    {
        KnobDoublePtr knob = _viewHeight.lock();
        camera.viewHeight = knob ? knob->getValue() : camera.viewHeight;
    }
    camera.aspect = getAspect();
    {
        KnobBoolPtr knob = _orthographic.lock();
        camera.orthographic = knob ? knob->getValue() : camera.orthographic;
    }
    {
        KnobDoublePtr knob = _nearClip.lock();
        camera.nearClip = knob ? knob->getValue() : camera.nearClip;
    }
    {
        KnobDoublePtr knob = _farClip.lock();
        camera.farClip = knob ? knob->getValue() : camera.farClip;
    }

    SceneRaster::CameraArgs args;
    args.explicitCamera = camera;
    args.time = timeCode;
    args.width = pixels.width();
    args.height = pixels.height();
    args.prims = selected;
    args.cancelled = cancelled;
    SceneRaster::CameraBuffers buffers;
    if (!SceneRaster::renderCamera(stage, args, &buffers, error)) {
        if (cancelled()) {
            error->clear();
        }

        return false;
    }
    if ((buffers.width != pixels.width()) || (buffers.height != pixels.height())) {
        *error = tr("The view was drawn at the wrong size.").toStdString();

        return false;
    }

    const std::size_t viewWidth = (std::size_t)pixels.width();
    for (int y = window.y1; y < window.y2; ++y) {
        if (cancelled()) {
            return false;
        }
        float* out = rgba->data() + (std::size_t)(y - window.y1) * (std::size_t)width * 4;
        for (int x = window.x1; x < window.x2; ++x, out += 4) {
            const std::size_t i = (std::size_t)(y - pixels.y1) * viewWidth + (std::size_t)(x - pixels.x1);
            if (buffers.primIndex[i] < 0) {
                continue;
            }
            const PXR_NS::GfVec3f& p = buffers.worldPosition[i];
            const double world[3] = { p[0], p[1], p[2] };
            double u = 0.;
            double v = 0.;
            if (projector.toInput(world, &u, &v)) {
                PaintThrough::sampleBilinear(image.data(), w, h, (float)u, (float)v, out);
            }
        }
    }

    return true;
} // USDTexturePaintThroughView::renderView

StatusEnum
USDTexturePaintThroughView::render(const RenderActionArgs& args)
{
    // Read on this thread, where the render's abort state lives, and polled from SceneRaster's
    // pool threads too, which have none of their own; once seen, the abort stays seen.
    bool userInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;
    ignore_result(getAbortState(&userInteraction, &abortInfo, &treeRoot));
    const std::shared_ptr<std::atomic<bool>> stopped = std::make_shared<std::atomic<bool>>(false);
    const std::function<bool()> cancelled = [this, stopped, abortInfo]() {
        if (stopped->load(std::memory_order_acquire)) {
            return true;
        }
        if ((abortInfo && abortInfo->isAborted()) || isSequentialRenderBeingAborted()) {
            stopped->store(true, std::memory_order_release);

            return true;
        }

        return false;
    };

    const unsigned int mipmapLevel = args.mappedScale.toMipmapLevel();
    const RectI pixels = USDTexturePaintView::paintSpaceBounds(getAspect()).toPixelEnclosing(mipmapLevel, 1.);
    const RectI window = args.roi.intersect(pixels);
    std::vector<float> rgba((std::size_t)window.width() * (std::size_t)window.height() * 4, 0.f);
    std::string warning;
    std::string error;

    if (pixels.isNull()) {
        setPersistentMessage(eMessageTypeError, tr("The view is empty.").toStdString());

        return eStatusFailed;
    }
    // An unconnected input reveals nothing.
    if (getInput(kUSDTexturePaintThroughViewInputImage) && !window.isNull()) {
        RectD region;
        if (!inputRegion(args.time, args.view, &region, &error)) {
            setPersistentMessage(eMessageTypeError, error);

            return eStatusFailed;
        }
        RectI imagePixels;
        ImagePtr image = fetchInputAt(kUSDTexturePaintThroughViewInputImage, args.time, args, NULL, true, &imagePixels);
        if (!image || imagePixels.isNull()) {
            if (!cancelled()) {
                setPersistentMessage(eMessageTypeError, tr("The Image input could not be rendered.").toStdString());
            }

            return eStatusFailed;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            setPersistentMessage(eMessageTypeError, tr("The Image input is not floating point.").toStdString());

            return eStatusFailed;
        }
        std::vector<float> packed;
        if (!packImage(*image, imagePixels, cancelled, &packed)) {
            return eStatusFailed;
        }
        image.reset();
        if (!renderView(args.time, args.view, mipmapLevel, pixels, window, packed, imagePixels.width(), imagePixels.height(), region, cancelled, &rgba, &warning, &error)) {
            if (!error.empty()) {
                setPersistentMessage(eMessageTypeError, error);
            }

            return eStatusFailed;
        }
    }

    const std::size_t width = (std::size_t)window.width();
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& image = it->second;
        if (!image) {
            continue;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const bool color = it->first.isColorLayer();
        const int nComps = (int)image->getComponentsCount();
        const RectI roi = args.roi.intersect(image->getBounds());
        if (roi.isNull()) {
            continue;
        }
        Image::WriteAccess access(image.get());
        for (int y = roi.y1; y < roi.y2; ++y) {
            float* row = reinterpret_cast<float*>(access.pixelAt(roi.x1, y));
            if (!row) {
                continue;
            }
            for (int x = roi.x1; x < roi.x2; ++x) {
                float* out = row + (std::size_t)(x - roi.x1) * (std::size_t)nComps;
                const bool inside = color && window.contains(x, y);
                const std::size_t index = inside ? (std::size_t)(y - window.y1) * width + (std::size_t)(x - window.x1) : 0;
                for (int c = 0; c < nComps; ++c) {
                    // A one-channel colour plane is alpha.
                    const int channel = (nComps == 1) ? 3 : c;
                    out[c] = (inside && (channel < 4)) ? rgba[index * 4 + (std::size_t)channel] : 0.f;
                }
            }
        }
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    return eStatusOK;
} // USDTexturePaintThroughView::render

NATRON_NAMESPACE_EXIT
