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

#include "LensDistortion.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <utility>
#include <vector>

#include <QMetaObject>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/InverseWarpChain.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels3DE.h"
#include "Engine/Nodes/Transform/LensModelsGpu.h"
#include "Engine/Nodes/Transform/WarpGpu.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/TimeLine.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

using namespace LensModelParams;

namespace {

void
setSecretAndDisabled(const KnobIPtr& knob,
                     bool secret)
{
    if (!knob) {
        return;
    }
    knob->setSecret(secret);
    knob->setAllDimensionsEnabled(!secret);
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

ExtentPolicy
lensDistortionExtentPolicy()
{
    ExtentPolicy policy;

    policy.defaultExtent = ExtentKnobs::eExtentDefault;
    policy.reformatToggle = false;
    policy.overlayFollowsExtent = true;
    policy.recenterOnSource = true;
    policy.frameRange = false;

    return policy;
}

// Points along the edges of rect, 11 per edge, mapped by model in direction; the bounding box of
// those the model maps. False when it maps none. complete is false when some point has no image:
// a solved direction fails where the Source is pushed past any finite bound, so the box of the
// remaining points falls short of where the Source lands.
bool
mappedBoundingBox(const LensModels::Model& model,
                  LensModels::Direction direction,
                  const RectD& rect,
                  RectD* box,
                  bool* complete)
{
    const int steps = 10;
    bool any = false;
    *complete = true;
    const auto add = [&](double x, double y) {
        LensModels::Sample s;
        if (!model.map(direction, x, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
            *complete = false;

            return;
        }
        if (!any) {
            *box = RectD(s.x, s.y, s.x, s.y);
            any = true;
        } else {
            box->x1 = std::min(box->x1, s.x);
            box->y1 = std::min(box->y1, s.y);
            box->x2 = std::max(box->x2, s.x);
            box->y2 = std::max(box->y2, s.y);
        }
    };
    for (int i = 0; i <= steps; ++i) {
        const double x = rect.x1 + (rect.x2 - rect.x1) * i / steps;
        add(x, rect.y1);
        add(x, rect.y2);
    }
    for (int i = 1; i < steps; ++i) {
        const double y = rect.y1 + (rect.y2 - rect.y1) * i / steps;
        add(rect.x1, y);
        add(rect.x2, y);
    }

    return any;
}

// The model as one entry of a warp chain: points in the output's pixels at scale to the Source's.
class LensInverseWarpMap
    : public InverseWarpMap {
public:
    // A point outside crop, the output's region of definition in pixels at scale, is read the way
    // a consumer reads the rendered output there: no source under a black edge, else the nearest
    // point inside.
    LensInverseWarpMap(const RenderScale& scale,
                       double par,
                       const LensModels::Model& model,
                       LensModels::Direction direction,
                       double toSourceX,
                       const RectI& crop,
                       EdgeMode edgeMode)
        : InverseWarpMap(scale, par)
        , _model(model)
        , _direction(direction)
        , _toSourceX(toSourceX)
        , _crop(crop)
        , _edgeMode(edgeMode)
    {
    }

    virtual void mapRow(std::size_t n,
                        double* sx,
                        double* sy,
                        double* J) const OVERRIDE FINAL
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const OfxPointD s = getScale().toOfxPointD();
        for (std::size_t i = 0; i < n; ++i) {
            if (std::isnan(sx[i]) || std::isnan(sy[i])) {
                continue;
            }
            double x = sx[i];
            double y = sy[i];
            if (!((x >= _crop.x1) && (x <= _crop.x2) && (y >= _crop.y1) && (y <= _crop.y2))) {
                if ((_edgeMode == EdgeMode::Black) || _crop.isNull()) {
                    sx[i] = nan;
                    sy[i] = nan;
                    continue;
                }
                x = std::min(std::max(x, _crop.x1 + 0.5), _crop.x2 - 0.5);
                y = std::min(std::max(y, _crop.y1 + 0.5), _crop.y2 - 0.5);
            }
            LensModels::Sample lens;
            if (!_model.map(_direction, x / s.x, y / s.y, &lens) || !std::isfinite(lens.x) || !std::isfinite(lens.y)) {
                sx[i] = nan;
                sy[i] = nan;
                continue;
            }
            sx[i] = productOrInfinity(productOrInfinity(lens.x, _toSourceX), s.x);
            sy[i] = productOrInfinity(lens.y, s.y);
            if (J) {
                // D, the model's derivative in pixels at scale, as renderOp() samples with it.
                const double d0 = productOrInfinity(lens.J[0], _toSourceX);
                const double d1 = quotientOrInfinity(productOrInfinity(productOrInfinity(lens.J[1], _toSourceX), s.x), s.y);
                const double d2 = quotientOrInfinity(productOrInfinity(lens.J[2], s.y), s.x);
                const double d3 = lens.J[3];
                double* j = &J[i * 4];
                const double j0 = j[0], j1 = j[1], j2 = j[2], j3 = j[3];
                j[0] = d0 * j0 + d1 * j2;
                j[1] = d0 * j1 + d1 * j3;
                j[2] = d2 * j0 + d3 * j2;
                j[3] = d2 * j1 + d3 * j3;
            }
        }
    }

    // The block warpchain.slang's warpChainLens() reads.
    virtual uint32_t packGpu(std::vector<uint32_t>* words) const OVERRIDE FINAL
    {
        const OfxPointD s = getScale().toOfxPointD();
        const std::size_t start = words->size();
        words->push_back(InverseWarpChain::kGpuCropFlag | ((_edgeMode == EdgeMode::Black) ? InverseWarpChain::kGpuEdgeBlackFlag : 0u));
        words->push_back((uint32_t)_crop.x1);
        words->push_back((uint32_t)_crop.y1);
        words->push_back((uint32_t)_crop.x2);
        words->push_back((uint32_t)_crop.y2);
        words->push_back((uint32_t)_direction);
        InverseWarp::pushGpuDouble(words, s.x);
        InverseWarp::pushGpuDouble(words, s.y);
        InverseWarp::pushGpuDouble(words, _toSourceX);
        assert(words->size() - start == 12);
        Q_UNUSED(start);
        const LensModelGpu model = packLensModelGpu(_model);
        const std::size_t n = sizeof(model) / sizeof(uint32_t);
        const std::size_t at = words->size();
        words->resize(at + n);
        std::memcpy(&(*words)[at], &model, sizeof(model));

        return InverseWarpChain::kGpuTagLens;
    }

private:
    LensModels::Model _model;
    LensModels::Direction _direction;
    double _toSourceX;
    RectI _crop;
    EdgeMode _edgeMode;
};
} // namespace

namespace {
// The map renders read under the Direction knob's value: each output pixel reads the Source where
// the opposite direction sends it.
SceneLensMaps::Direction
renderMapDirection(LensModels::Direction direction)
{
    return (direction == LensModels::eDirectionDistort) ? SceneLensMaps::eDirectionRedistort : SceneLensMaps::eDirectionUndistort;
}

/**
 * @brief Where map, whose format spans frame, sends the lens pixel position (x, y), as a fraction
 * of frame, interpolated between texels. False outside the lens, where the map holds no image or
 * alpha 0; *p is then the nearest texels' all the same.
 **/
bool
lensMapPosition(const SceneLensMaps::Map& map,
                const LensModels::Frame& frame,
                double x,
                double y,
                double p[2])
{
    const RectI& format = map.window.format;
    const RectI& window = map.window.window;
    const int width = map.buffer->getWidth();
    const int height = map.buffer->getHeight();
    // Texel coordinates, whole at texel centres.
    double g[2] = {
        format.x1 + (x - frame.x1) / (frame.x2 - frame.x1) * format.width() - window.x1 - 0.5,
        format.y1 + (y - frame.y1) / (frame.y2 - frame.y1) * format.height() - window.y1 - 0.5,
    };
    const int size[2] = { width, height };
    bool inside = true;
    int i0[2];
    int i1[2];
    double f[2];
    for (int k = 0; k < 2; ++k) {
        // Rounding must not blend in a neighbour, whose alpha may be 0, at a texel's own centre.
        const double nearest = std::floor(g[k] + 0.5);
        if (std::abs(g[k] - nearest) < 1e-6) {
            g[k] = nearest;
        }
        if (!(g[k] >= -0.5) || !(g[k] < size[k] - 0.5)) {
            inside = false;
        }
        g[k] = std::isfinite(g[k]) ? std::clamp(g[k], 0., (double)(size[k] - 1)) : 0.;
        i0[k] = (int)std::floor(g[k]);
        i1[k] = std::min(i0[k] + 1, size[k] - 1);
        f[k] = g[k] - i0[k];
    }
    p[0] = 0.;
    p[1] = 0.;
    for (int corner = 0; corner < 4; ++corner) {
        const bool right = corner & 1;
        const bool top = corner & 2;
        const double weight = (right ? f[0] : 1. - f[0]) * (top ? f[1] : 1. - f[1]);
        if (weight == 0.) {
            continue;
        }
        const float* texel = map.buffer->getRow(top ? i1[1] : i0[1]) + (std::size_t)4 * (right ? i1[0] : i0[0]);
        p[0] += weight * texel[0];
        p[1] += weight * texel[1];
        inside = inside && (texel[3] > 0.f);
    }

    return inside && std::isfinite(p[0]) && std::isfinite(p[1]);
}

// A lens's map on the pixel grid of a render, as STMap's UV input would hold it: three floats per
// pixel, the position in the Source format as a fraction of it, and 1 inside the lens or 0.
struct LensMapPlane {
    RectI bounds;
    std::vector<float> texels;

    const float* at(int x,
                    int y) const
    {
        return &texels[((std::size_t)(y - bounds.y1) * bounds.width() + (x - bounds.x1)) * 3];
    }

    // Covers window and the pixels around it, which the differences between neighbours read.
    void fill(const SceneLensMaps::Map& map,
              const LensModels::Frame& frame,
              const RectD& sourceFormat,
              double toSourceX,
              const RectI& window,
              double scaleX,
              double scaleY,
              int nThreads,
              RenderCancellation& cancel)
    {
        bounds = RectI(window.x1 - 1, window.y1 - 1, window.x2 + 1, window.y2 + 1);
        const int width = bounds.width();
        texels.resize((std::size_t)width * bounds.height() * 3);
        PassExec::forEachLineChunk(bounds.height(), (std::size_t)width, nThreads, cancel, [&](int first, int end) {
            for (int j = first; j < end; ++j) {
                float* texel = &texels[(std::size_t)j * width * 3];
                const double y = (bounds.y1 + j + 0.5) / scaleY;
                for (int i = 0; i < width; ++i, texel += 3) {
                    double p[2];
                    const bool inside = lensMapPosition(map, frame, (bounds.x1 + i + 0.5) / scaleX, y, p);
                    const double sourceX = (frame.x1 + p[0] * (frame.x2 - frame.x1)) * toSourceX;
                    const double sourceY = frame.y1 + p[1] * (frame.y2 - frame.y1);
                    texel[0] = knobValueAsFloat((sourceX - sourceFormat.x1) / sourceFormat.width());
                    texel[1] = knobValueAsFloat((sourceY - sourceFormat.y1) / sourceFormat.height());
                    texel[2] = inside ? 1.f : 0.f;
                }
            }
        });
    }
};

// The point under a lens's maps, forward as Distort (or else Undistort) moves the Source; pending
// while one of them is loaded for owner.
OverlayPointMap::PreparedLegConstPtr
mappedOverlayLeg(const EffectInstancePtr& owner,
                 const SceneLensMaps::Request& maps,
                 const LensModels::Frame& aperture,
                 bool distort,
                 double formatPar)
{
    // Distorts, then undistorts.
    const SceneLensMaps::Direction directions[2] = { SceneLensMaps::eDirectionUndistort, SceneLensMaps::eDirectionRedistort };
    SceneLensMaps::MapConstPtr loaded[2];
    for (int k = 0; k < 2; ++k) {
        loaded[k] = SceneLensMaps::findLoaded(maps, directions[k]);
    }
    if (!loaded[0] && !loaded[1]) {
        const int wanted = distort ? 0 : 1;
        std::vector<SceneLensMaps::MapConstPtr> held;
        const OverlayPointMap::Result result = SceneLensMaps::loadForOverlay(owner, { { maps, directions[wanted] } }, &held);
        if (result == OverlayPointMap::eMapped) {
            loaded[wanted] = held.front();
        } else {
            const bool pending = result == OverlayPointMap::ePending;

            return OverlayPointMap::resultLeg(pending ? OverlayPointMap::ePending : OverlayPointMap::eUnmappable, !pending);
        }
    }
    const SceneLensMaps::MapConstPtr distorts = loaded[0];
    const SceneLensMaps::MapConstPtr undistorts = loaded[1];
    const double par = (formatPar > 0.) ? formatPar : 1.;

    const LensModels::Frame distortsFrame = distorts ? SceneLensMaps::getFormatFrame(maps, distorts->window, aperture) : aperture;
    const LensModels::Frame undistortsFrame = undistorts ? SceneLensMaps::getFormatFrame(maps, undistorts->window, aperture) : aperture;

    return OverlayPointMap::makePreparedLeg([distorts, undistorts, distortsFrame, undistortsFrame, distort, par](OverlayPointMap::Direction direction, const Point& in, Point* out) {
        const bool distorting = (direction == OverlayPointMap::eDirectionForward) ? distort : !distort;
        const SceneLensMaps::MapConstPtr& wanted = distorting ? distorts : undistorts;
        const SceneLensMaps::MapConstPtr& map = wanted ? wanted : (distorting ? undistorts : distorts);
        const LensModels::Frame& frame = (map == distorts) ? distortsFrame : undistortsFrame;
        const OverlayPointMap::PointFn apply = [&map, &frame, par](const Point& p, Point* q) {
            double position[2];
            if (!lensMapPosition(*map, frame, p.x / par, p.y, position)) {
                return OverlayPointMap::eUnmappable;
            }
            q->x = (frame.x1 + position[0] * (frame.x2 - frame.x1)) * par;
            q->y = frame.y1 + position[1] * (frame.y2 - frame.y1);

            return OverlayPointMap::eMapped;
        };
        if (wanted) {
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
        options.seedRegion = RectD(frame.x1 * par, frame.y1, frame.x2 * par, frame.y2);
        options.seedStep = std::max(options.seedRegion.width(), options.seedRegion.height()) / 16.;

        return OverlayPointMap::invertNumerically(apply, in, seed, out, options);
    });
}

} // namespace

LensDistortion::LensDistortion(NodePtr node)
    : StagedImageEffect(node)
    , _extentKnobs(this, lensDistortionExtentPolicy())
    , _sceneRefreshPending(false)
{
    _sceneRefresh.setRerun([this]() { return refreshScene(); });
}

LensDistortion::~LensDistortion()
{
}

const NodeSpec*
LensDistortion::nodeSpec() const
{
    return staticNodeSpec<kLensDistortionNodeSpec>();
}

const ImagePipelineSpec&
LensDistortion::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kLensDistortionPipeline, kLensDistortionNodeSpec>();
}

std::string
LensDistortion::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kLensDistortionInputSource:
        return tr("The image to distort or undistort. Its format is the default reference format.").toStdString();
    case kLensDistortionInputMask:
        return tr("The mask limiting where the distortion applies.").toStdString();
    case kLensDistortionInputScene:
        return tr("The scene whose camera lens gives the model when Model Source is Scene.").toStdString();
    default:
        break;
    }

    return std::string();
}

void
LensDistortion::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    _extentKnobs.createKnobs(page);

    KnobDoublePtr overscan = createKnob<KnobDouble>(tr("Overscan"));
    overscan->setName(kLensDistortionParamOverscan);
    overscan->setHintToolTip(tr("How much larger than the reference format the output format is, in percent of its width and "
                                "height, split evenly between opposite sides. The lens model stays defined over the reference "
                                "format; the overscan holds what distortion moves outside of it."));
    overscan->setDefaultValue(0.);
    overscan->setMinimum(0.);
    overscan->setDisplayMinimum(0.);
    overscan->setDisplayMaximum(50.);
    overscan->setAnimationEnabled(false);
    overscan->setIsMetadataSlave(true);
    page->addKnob(overscan);
    _overscan = overscan;

    KnobChoicePtr modelSource = createKnob<KnobChoice>(tr("Model Source"));
    modelSource->setName(kLensDistortionParamModelSource);
    modelSource->setHintToolTip(tr("Where the model and its parameters come from."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensDistortionModelSourceKnobs, "Knobs", tr("The Model knob and the parameters below.").toStdString()));
        options.push_back(ChoiceOption(kLensDistortionModelSourceScene, "Scene", tr("The lens Lens picks on the camera Camera Path names in the Scene input, read at each frame over the reference format. A lens with lens maps and no model warps through its maps. The model knobs then show its values and cannot be edited.").toStdString()));
        modelSource->populateChoices(options);
    }
    modelSource->setDefaultValue(0);
    modelSource->setAnimationEnabled(false);
    page->addKnob(modelSource);
    _modelSource = modelSource;

    _camera.create(this, page, kLensDistortionParamCamera, kLensDistortionParamCameraPath,
                   tr("The cameras of the Scene input: picking one sets Camera Path to it."),
                   tr("The path of the camera whose lens gives the model when Model Source is Scene. Empty, the "
                      "first camera of the Scene input is used."));

    KnobChoicePtr lens = createKnob<KnobChoice>(tr("Lens"));
    lens->setName(kLensDistortionParamLens);
    lens->setHintToolTip(tr("The lens of the camera that gives the model when Model Source is Scene. Default is the "
                            "camera's first lens; None distorts nothing and passes the Source through."));
    lens->setMatchesExactID(true);
    lens->setAnimationEnabled(false);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(SceneLensSource::defaultLensId(), "Default", ""));
        options.push_back(ChoiceOption(SceneLensSource::noneLensId(), "None", ""));
        lens->populateChoices(options);
    }
    lens->setDefaultValue(0);
    page->addKnob(lens);
    _lens = lens;

    KnobChoicePtr model = createKnob<KnobChoice>(tr("Model"));
    model->setName(kLensDistortionParamModel);
    model->setHintToolTip(tr("Choice of the distortion model, i.e. the function that goes from distorted to undistorted image "
                             "coordinates."));
    {
        std::vector<ChoiceOption> options;
        for (const LensModelParams::ModelOption& option : LensModelParams::modelOptions()) {
            options.push_back(ChoiceOption(option.id, option.label, tr(option.hint).toStdString()));
        }
        model->populateChoices(options);
    }
    model->setDefaultValue((int)LensModels::eModelNuke);
    model->setAnimationEnabled(false);
    page->addKnob(model);
    _model = model;

    KnobChoicePtr direction = createKnob<KnobChoice>(tr("Direction"));
    direction->setName(kLensDistortionParamDirection);
    direction->setHintToolTip(tr("Should the output correspond to applying or to removing distortion."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensDistortionDirectionDistort, "Distort", tr("The output corresponds to applying distortion.").toStdString()));
        options.push_back(ChoiceOption(kLensDistortionDirectionUndistort, "Undistort", tr("The output corresponds to removing distortion.").toStdString()));
        direction->populateChoices(options);
    }
    direction->setDefaultValue((int)LensModels::eDirectionDistort);
    direction->setAnimationEnabled(false);
    page->addKnob(direction);
    _direction = direction;

    KnobChoicePtr outputMode = createKnob<KnobChoice>(tr("Output Mode"));
    outputMode->setName(kLensDistortionParamOutputMode);
    outputMode->setHintToolTip(tr("Choice of the output, which may be either a distorted/undistorted image, or a "
                                  "distortion/undistortion STMap."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensDistortionOutputImage, "Image", tr("The output is the distorted/undistorted Source.").toStdString()));
        options.push_back(ChoiceOption(kLensDistortionOutputSTMap, "STMap", tr("The output is a distortion/undistortion STMap: red and green hold the normalized position in the Source format each pixel reads, alpha is 1 where the model has a solution inside the Source format and 0 elsewhere, so that STMap, with UV Alpha checked, gives black there as the Image output does. It is recommended to insert a FrameHold node at the Source input so that the STMap is computed only once if the parameters are not animated.").toStdString()));
        outputMode->populateChoices(options);
    }
    outputMode->setDefaultValue(0);
    outputMode->setAnimationEnabled(false);
    outputMode->setIsMetadataSlave(true);
    page->addKnob(outputMode);
    _outputMode = outputMode;

    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        if (def.param == eParamPFC3) {
            KnobFilePtr pfFile = createKnob<KnobFile>(tr("File"));
            pfFile->setName(kLensDistortionParamPFFile);
            pfFile->setHintToolTip(tr("The location of the PFBarrel .pfb file to use. Choosing a file sets C3, C5, Center and "
                                      "Squeeze from it, keyframed when the file holds more than one key."));
            pfFile->setAnimationEnabled(false);
            page->addKnob(pfFile);
            _pfFile = pfFile;
        }
        KnobDoublePtr knob = createKnob<KnobDouble>(tr(def.label), def.dimensions);
        knob->setName(def.name);
        knob->setHintToolTip(tr(def.hint));
        for (int d = 0; d < def.dimensions; ++d) {
            knob->setDefaultValue(def.defaultValue[d], d);
            knob->setDisplayMinimum(def.displayMin, d);
            knob->setDisplayMaximum(def.displayMax, d);
        }
        if (def.param == eParamPFSqueeze) {
            knob->setMinimum(0.);
        }
        page->addKnob(knob);
        _params[def.param] = knob;
    }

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
    page->addKnob(filter);
    _filter = filter;

    KnobBoolPtr clamp = createKnob<KnobBool>(tr(kResamplerParamFilterClampLabel));
    clamp->setName(kResamplerParamFilterClamp);
    clamp->setHintToolTip(tr(kResamplerParamFilterClampHint));
    clamp->setDefaultValue(false);
    clamp->setAddNewLine(false);
    clamp->setSpacingBetweenItems(1);
    page->addKnob(clamp);
    _clamp = clamp;

    _filterKnobs.create(this, page, filter, clamp);

    KnobBoolPtr cropToFormat = createKnob<KnobBool>(tr("Crop To Format"));
    cropToFormat->setName(kLensDistortionParamCropToFormat);
    cropToFormat->setHintToolTip(tr("If the source is inside its format and the distortion extends it outside of the output "
                                    "format, crop it there to avoid unnecessary calculations. To avoid unwanted crops, only the "
                                    "borders that were inside of the format in the Source are cropped."));
    cropToFormat->setDefaultValue(true);
    cropToFormat->setAddNewLine(false);
    cropToFormat->setSpacingBetweenItems(1);
    page->addKnob(cropToFormat);
    _cropToFormat = cropToFormat;

    KnobBoolPtr useRoD = createKnob<KnobBool>(tr("Use Source ROD"));
    useRoD->setName(kLensDistortionParamUseRoD);
    useRoD->setHintToolTip(tr("Use the region of definition of the Source as the Source format: the default reference format, "
                              "and the box STMap output normalizes against."));
    useRoD->setDefaultValue(false);
    useRoD->setAnimationEnabled(false);
    useRoD->setIsMetadataSlave(true);
    page->addKnob(useRoD);
    _useRoD = useRoD;

    addStageKnobs(page);
    _extentKnobs.finishKnobs();
    updateModelVisibility();
    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
} // LensDistortion::initializeKnobs

void
LensDistortion::updateModelVisibility()
{
    KnobChoicePtr model = _model.lock();
    const int type = model ? model->getValue() : 0;
    const unsigned bit = 1u << (unsigned)std::max(0, type);
    const bool fromScene = modelFromScene(getCurrentTime(), ViewIdx(0));

    for (int i = 0; i < eParamCount; ++i) {
        const KnobDoublePtr knob = _params[i].lock();
        setSecretAndDisabled(knob, !(LensModelParams::paramModels(i) & bit));
        if (knob && fromScene) {
            knob->setAllDimensionsEnabled(false);
        }
    }
    const KnobFilePtr pfFile = _pfFile.lock();
    setSecretAndDisabled(pfFile, !(LensModelParams::kPFBarrel & bit));
    if (pfFile && fromScene) {
        pfFile->setAllDimensionsEnabled(false);
    }
    if (model) {
        model->setAllDimensionsEnabled(!fromScene);
    }
}

void
LensDistortion::onKnobsLoaded()
{
    _extentKnobs.updateVisibility();
    updateModelVisibility();
    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
    scheduleSceneRefresh();
}

void
LensDistortion::onInputChanged(int inputNo)
{
    StagedImageEffect::onInputChanged(inputNo);
    if (inputNo == kLensDistortionInputScene) {
        scheduleSceneRefresh();
    }
}

void
LensDistortion::onNodeHashChanged(U64 hash)
{
    StagedImageEffect::onNodeHashChanged(hash);
    _sceneMaps = false;
    scheduleSceneRefresh();
}

void
LensDistortion::quitBackgroundWork(bool blocking)
{
    _sceneRefresh.quit(blocking);
}

void
LensDistortion::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                                  double time)
{
    StagedImageEffect::refreshExtraStateAfterTimeChanged(isPlayback, time);
    // Writing knobs during playback would only slow it down; the knobs catch up when it stops.
    if (!isPlayback && modelFromScene(time, ViewIdx(0)) && getInput(kLensDistortionInputScene)) {
        scheduleSceneRefresh();
    }
}

void
LensDistortion::scheduleSceneRefresh()
{
    if (_sceneRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _sceneRefreshPending = false;
        refreshScene(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
LensDistortion::refreshScene()
{
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = _sceneRefresh.getContext(this, &noViewer);
    const EffectInstancePtr input = getInput(kLensDistortionInputScene);
    const double time = getCurrentTime();
    const std::string cameraPath = _camera.getPath();
    SceneEvaluationContext context = viewerContext;
    if (input) {
        context = SceneLensSource::menuContext(viewerContext, cameraPath);
        if (!context.hasSameLoadSet(viewerContext)) {
            context.id = _sceneRefresh.getMappedContextId();
        }
        context.reach = std::make_shared<SceneLoadReach>();
    }
    Geometry geometry;
    getGeometry(time, ViewIdx(0), false, &geometry);
    const LensModels::Frame frame = { geometry.reference.x1, geometry.reference.y1, geometry.reference.x2, geometry.reference.y2, geometry.par };
    const KnobChoicePtr lens = _lens.lock();
    std::string lensId = lens ? lens->getActiveEntry().id : std::string();
    if (lensId.empty()) {
        lensId = SceneLensSource::defaultLensId();
    }
    const AppInstancePtr app = getApp();
    const double framesPerSecond = app ? app->getProjectFrameRate() : 0.;
    const SceneMenuRefresh::WorkFunc work = SceneLensSource::menuWork(EffectInstanceWPtr(input), time, framesPerSecond, context, cameraPath, lensId, frame);

    return _sceneRefresh.start(this, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { applyScene(job); });
}

bool
LensDistortion::applyScene(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_sceneRefresh.take(job)) {
        return false;
    }
    const SceneMenuJob::Result result = job->getResult();
    const SceneLensSource::MenuFound found = SceneLensSource::readMenuResult(result);
    _camera.refreshMenu(found.cameras, false, result.unsearched, job->hasNoViewer());

    SceneLensSource::applyLensMenu(_lens.lock(), found.lensIds, found.lensLabels,
                                   tr("The camera has no lens of this name: the Source passes through until it has one.").toStdString());

    if (found.resolved && modelFromScene(getCurrentTime(), ViewIdx(0))) {
        showSceneValues(found);
    }

    return true;
} // LensDistortion::applyScene

void
LensDistortion::showSceneValues(const SceneLensSource::MenuFound& found)
{
    KnobChoicePtr model = _model.lock();
    std::vector<KnobIPtr> knobs;
    if (model) {
        knobs.push_back(model);
    }
    for (int i = 0; i < eParamCount; ++i) {
        if (KnobDoublePtr knob = _params[i].lock()) {
            knobs.push_back(knob);
        }
    }
    // The render reads the scene, not these knobs, so writing them must not start one.
    std::vector<bool> evaluates;
    for (const KnobIPtr& knob : knobs) {
        evaluates.push_back(knob->getEvaluateOnChange());
        knob->setEvaluateOnChange(false);
    }
    beginChanges();
    if (model && (model->getValue() != (int)found.type)) {
        model->setValue((int)found.type, ViewSpec::all(), 0, true);
    }
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        KnobDoublePtr knob = _params[def.param].lock();
        if (!knob) {
            continue;
        }
        for (int d = 0; d < std::min(def.dimensions, knob->getDimension()); ++d) {
            // Keys stay as the user set them; only an unkeyed knob shows the scene's value.
            if (knob->isAnimated(d) || !knob->getExpression(d).empty()) {
                continue;
            }
            const double value = found.params[def.param][d];
            if (knob->getValue(d) != value) {
                knob->setValue(value, ViewSpec::all(), d, true);
            }
        }
    }
    endChanges();
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        knobs[i]->setEvaluateOnChange(evaluates[i]);
    }
} // LensDistortion::showSceneValues

bool
LensDistortion::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool /*originatedFromMainThread*/)
{
    if (_extentKnobs.onKnobChanged(k, reason, time)) {
        return true;
    }
    if (reason != eValueChangedReasonTimeChanged) {
        bool menuStale = false;
        if (_camera.knobChanged(k, reason, &menuStale)) {
            if (menuStale) {
                scheduleSceneRefresh();
            }

            return true;
        }
        KnobChoicePtr modelSource = _modelSource.lock();
        KnobChoicePtr lens = _lens.lock();
        if ((modelSource && (k == modelSource.get())) || (lens && (k == lens.get()))) {
            updateModelVisibility();
            scheduleSceneRefresh();

            return true;
        }
    }
    KnobChoicePtr model = _model.lock();
    if (model && (k == model.get())) {
        updateModelVisibility();

        return true;
    }
    KnobChoicePtr filter = _filter.lock();
    if (filter && (k == filter.get())) {
        _filterKnobs.updateVisibility(time, (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view));

        return true;
    }
    KnobFilePtr pfFile = _pfFile.lock();
    if (pfFile && (k == pfFile.get())) {
        // Only a user's choice of file loads it, so that loading a project keeps the keys it saved.
        if (reason == eValueChangedReasonUserEdited) {
            loadPFBarrelFile();
        }

        return true;
    }

    return false;
}

bool
LensDistortion::loadPFBarrelFile()
{
    KnobFilePtr pfFile = _pfFile.lock();
    if (!pfFile) {
        return false;
    }
    const std::string path = pfFile->getFileName(0, ViewIdx(0));
    if (path.empty()) {
        return false;
    }
    std::ifstream stream(path.c_str());
    if (!stream) {
        message(eMessageTypeError, tr("Error reading file \"%1\": cannot open it.").arg(QString::fromStdString(path)).toStdString());

        return false;
    }
    std::stringstream text;
    text << stream.rdbuf();
    LensModels::PFBarrelFile file;
    std::string error;
    if (!LensModels::parsePFBarrelFile(text.str(), &file, &error)) {
        message(eMessageTypeError, tr("Error reading file \"%1\": %2").arg(QString::fromStdString(path)).arg(QString::fromStdString(error)).toStdString());

        return false;
    }

    KnobDoublePtr c3 = _params[eParamPFC3].lock();
    KnobDoublePtr c5 = _params[eParamPFC5].lock();
    KnobDoublePtr center = _params[eParamPFP].lock();
    KnobDoublePtr squeeze = _params[eParamPFSqueeze].lock();
    if (!c3 || !c5 || !center || !squeeze) {
        return false;
    }
    beginChanges();
    static_cast<KnobI*>(c3.get())->removeAnimation(ViewSpec::all(), 0);
    static_cast<KnobI*>(c5.get())->removeAnimation(ViewSpec::all(), 0);
    static_cast<KnobI*>(center.get())->removeAnimation(ViewSpec::all(), 0);
    static_cast<KnobI*>(center.get())->removeAnimation(ViewSpec::all(), 1);
    static_cast<KnobI*>(squeeze.get())->removeAnimation(ViewSpec::all(), 0);
    // Squeeze is file-global; coefficients and center may be keyed.
    squeeze->setValue(file.squeeze);
    if (file.keys.size() == 1) {
        const LensModels::PFBarrelKey& key = file.keys[0];
        c3->setValue(key.c3);
        c5->setValue(key.c5);
        center->setValue(key.centerX, ViewSpec::all(), 0);
        center->setValue(key.centerY, ViewSpec::all(), 1);
    } else {
        // A low-order file holds no C5; parsePFBarrelFile() gives 0 for it.
        for (const LensModels::PFBarrelKey& key : file.keys) {
            c3->setValueAtTime(key.frame, key.c3, ViewSpec::all(), 0);
            c5->setValueAtTime(key.frame, key.c5, ViewSpec::all(), 0);
            center->setValueAtTime(key.frame, key.centerX, ViewSpec::all(), 0);
            center->setValueAtTime(key.frame, key.centerY, ViewSpec::all(), 1);
        }
    }
    endChanges();

    return true;
} // LensDistortion::loadPFBarrelFile

void
LensDistortion::readSettings(double time,
                             ViewIdx view,
                             Settings* settings) const
{
    KnobChoicePtr direction = _direction.lock();
    if (direction) {
        settings->direction = (direction->getValueAtTime(time, 0, view) == 1) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort;
    }
    KnobChoicePtr outputMode = _outputMode.lock();
    if (outputMode) {
        settings->stmap = (outputMode->getValueAtTime(time, 0, view) == 1);
    }
    settings->filter = _filterKnobs.read(time, view);
    KnobBoolPtr clamp = _clamp.lock();
    if (clamp) {
        settings->clamp = clamp->getValueAtTime(time, 0, view);
    }
    settings->edgeMode = resolvedEdgeMode(time, view);
}

double
LensDistortion::paramValue(ModelParam param,
                           double time,
                           ViewIdx view,
                           int dimension) const
{
    KnobDoublePtr knob = _params[param].lock();
    if (!knob) {
        for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
            if (def.param == param) {
                return def.defaultValue[dimension];
            }
        }

        return 0.;
    }

    return knob->getValueAtTime(time, dimension, view);
}

void
LensDistortion::getGeometry(double time,
                            ViewIdx view,
                            bool derivingMetadata,
                            Geometry* geometry)
{
    *geometry = Geometry();

    EffectInstancePtr source = getInput(kLensDistortionInputSource);
    KnobBoolPtr useRoDKnob = _useRoD.lock();
    const bool useRoD = useRoDKnob && useRoDKnob->getValueAtTime(time, 0, view);
    NodeMetadataConstPtr sourceMetadata;
    if (source) {
        sourceMetadata = derivingMetadata ? getInputMetadataAt(kLensDistortionInputSource, time, view) : source->getRenderMetadata(time, view);
    }
    if (sourceMetadata) {
        geometry->sourcePar = sourceMetadata->getPixelAspectRatio(-1);
        if (geometry->sourcePar <= 0.) {
            geometry->sourcePar = 1.;
        }
        const RectI format = sourceMetadata->getOutputFormat();
        RectD rod;
        if (!useRoD && !format.isNull()) {
            geometry->sourceFormat = RectD(format.x1, format.y1, format.x2, format.y2);
        } else if (inputRegion(source, time, view, RenderScale::identity, &rod) && !rod.isNull()) {
            geometry->sourceFormat = RectD(rod.x1 / geometry->sourcePar, rod.y1, rod.x2 / geometry->sourcePar, rod.y2);
        }
    }

    // The reference format in canonical coordinates, or directly in lens pixels for the Source format.
    RectD canonical;
    double par = 1.;
    bool inPixels = false;
    switch (_extentKnobs.getExtent()) {
    case ExtentKnobs::eExtentFormat: {
        KnobIntPtr formatSize = _extentKnobs.getFormatSizeKnob();
        KnobDoublePtr formatPar = _extentKnobs.getFormatParKnob();
        par = formatPar ? formatPar->getValueAtTime(time, 0, view) : 1.;
        geometry->reference = RectD(0., 0., formatSize ? formatSize->getValue(0) : 0, formatSize ? formatSize->getValue(1) : 0);
        inPixels = true;
        break;
    }
    case ExtentKnobs::eExtentSize: {
        KnobDoublePtr size = _extentKnobs.getSizeKnob();
        KnobDoublePtr bottomLeft = _extentKnobs.getBottomLeftKnob();
        if (source) {
            par = geometry->sourcePar;
        } else {
            _extentKnobs.getProjectExtentRect(&par);
        }
        if (size && bottomLeft) {
            canonical.x1 = bottomLeft->getValueAtTime(time, 0, view);
            canonical.y1 = bottomLeft->getValueAtTime(time, 1, view);
            canonical.x2 = canonical.x1 + size->getValueAtTime(time, 0, view);
            canonical.y2 = canonical.y1 + size->getValueAtTime(time, 1, view);
        }
        break;
    }
    case ExtentKnobs::eExtentProject:
        canonical = _extentKnobs.getProjectExtentRect(&par);
        break;
    case ExtentKnobs::eExtentDefault:
        if (!geometry->sourceFormat.isNull()) {
            geometry->reference = geometry->sourceFormat;
            par = geometry->sourcePar;
            inPixels = true;
        } else {
            canonical = _extentKnobs.getProjectExtentRect(&par);
        }
        break;
    }
    if (!(par > 0.)) {
        par = 1.;
    }
    geometry->par = par;
    if (!inPixels) {
        geometry->reference = RectD(canonical.x1 / par, canonical.y1, canonical.x2 / par, canonical.y2);
    }

    KnobDoublePtr overscanKnob = _overscan.lock();
    const double overscan = overscanKnob ? std::max(0., overscanKnob->getValueAtTime(time, 0, view)) : 0.;
    const RectD& reference = geometry->reference;
    const int padX = (int)std::floor(reference.width() * overscan / 200. + 0.5);
    const int padY = (int)std::floor(reference.height() * overscan / 200. + 0.5);
    geometry->output = RectI((int)std::floor(reference.x1 + 0.5) - padX,
                             (int)std::floor(reference.y1 + 0.5) - padY,
                             (int)std::floor(reference.x2 + 0.5) + padX,
                             (int)std::floor(reference.y2 + 0.5) + padY);
} // LensDistortion::getGeometry

OverlayPointMap::PreparedLegConstPtr
LensDistortion::prepareOverlayMap(double time,
                                  ViewIdx view,
                                  int inputNb)
{
    if ((inputNb != kLensDistortionInputSource) || !getInput(kLensDistortionInputSource) || (getMixValue(time, view) == 0.)) {
        return OverlayPointMap::identityLeg();
    }
    Settings settings;
    readSettings(time, view, &settings);
    if (settings.stmap) {
        return OverlayPointMap::identityLeg();
    }
    Geometry geometry;
    getGeometry(time, view, false, &geometry);
    LensModels::Model model;
    if (modelFromScene(time, view)) {
        const SceneLensSource::Resolved resolved = sceneModel(time, view, geometry);
        if (resolved.status == SceneLensSource::Resolved::eStatusPassThrough) {
            return OverlayPointMap::identityLeg();
        }
        if (resolved.status == SceneLensSource::Resolved::eStatusModel) {
            model = resolved.model;
        }
        if (resolved.status == SceneLensSource::Resolved::eStatusMaps) {
            return mappedOverlayLeg(shared_from_this(), resolved.maps, resolved.frame, settings.direction == LensModels::eDirectionDistort, geometry.par);
        }
    } else {
        model = buildModel(time, view, geometry);
    }
    if (!model.valid) {
        return OverlayPointMap::resultLeg(OverlayPointMap::eUnmappable, true);
    }
    const LensModels::Direction forward = settings.direction;
    const LensModels::Direction inverse = (forward == LensModels::eDirectionDistort) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort;
    const double par = (geometry.par > 0.) ? geometry.par : 1.;

    return OverlayPointMap::makePreparedLeg([model, forward, inverse, par](OverlayPointMap::Direction direction, const Point& in, Point* out) {
        const LensModels::Direction lens = (direction == OverlayPointMap::eDirectionForward) ? forward : inverse;
        LensModels::Sample s;
        if (!model.map(lens, in.x / par, in.y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
            return OverlayPointMap::eUnmappable;
        }
        out->x = s.x * par;
        out->y = s.y;

        return OverlayPointMap::eMapped;
    });
} // LensDistortion::prepareOverlayMap

OverlayPointMap::Kind
LensDistortion::overlayMapKind(double time,
                               ViewIdx view)
{
    if (!getInput(kLensDistortionInputSource) || (getMixValue(time, view) == 0.)) {
        return OverlayPointMap::eKindNone;
    }
    Settings settings;
    readSettings(time, view, &settings);

    return settings.stmap ? OverlayPointMap::eKindNone : OverlayPointMap::eKindNonLinear;
}

LensModels::Model
LensDistortion::buildModel(double time,
                           ViewIdx view,
                           const Geometry& geometry) const
{
    const LensModels::Frame frame = { geometry.reference.x1, geometry.reference.y1, geometry.reference.x2, geometry.reference.y2, geometry.par };
    KnobChoicePtr modelKnob = _model.lock();
    const int type = modelKnob ? modelKnob->getValueAtTime(time, 0, view) : 0;

    return LensModelParams::buildModel((LensModels::ModelType)type, frame, [&](ModelParam param, int dimension) {
        return paramValue(param, time, view, dimension);
    });
}

LensModels::Model
LensDistortion::modelAt(double time,
                        ViewIdx view)
{
    Geometry geometry;
    getGeometry(time, view, false, &geometry);

    return buildModel(time, view, geometry);
}

bool
LensDistortion::modelFromScene(double time,
                               ViewIdx view) const
{
    KnobChoicePtr modelSource = _modelSource.lock();

    return modelSource && (modelSource->getValueAtTime(time, 0, view) == 1);
}

SceneLensSource::Resolved
LensDistortion::sceneModel(double time,
                           ViewIdx view,
                           const Geometry& geometry)
{
    const LensModels::Frame frame = { geometry.reference.x1, geometry.reference.y1, geometry.reference.x2, geometry.reference.y2, geometry.par };
    KnobChoicePtr lens = _lens.lock();
    std::string lensId = lens ? lens->getActiveEntry().id : std::string();
    if (lensId.empty()) {
        lensId = SceneLensSource::defaultLensId();
    }
    const AppInstancePtr app = getApp();
    const double framesPerSecond = app ? app->getProjectFrameRate() : 0.;
    const SceneLensSource::Resolved resolved = SceneLensSource::resolveInput(getInput(kLensDistortionInputScene), time, view, framesPerSecond,
                                                                             _camera.getPath(), lensId, frame, &_sceneCache, [this]() { return aborted(); });
    switch (resolved.status) {
    case SceneLensSource::Resolved::eStatusModel:
        postSceneMessage(eMessageTypeWarning, resolved.message);
        break;
    case SceneLensSource::Resolved::eStatusMaps:
        // Posting here would withdraw the error of a map that could not be read.
        _sceneMaps = true;
        break;
    case SceneLensSource::Resolved::eStatusPassThrough: {
        const QString why = getInput(kLensDistortionInputScene) ? QString::fromStdString(resolved.message)
                                                                : tr("Model Source is Scene, but the Scene input is not connected.");
        postSceneMessage(eMessageTypeWarning, tr("%1 The Source passes through.").arg(why).toStdString());
        break;
    }
    case SceneLensSource::Resolved::eStatusError:
        // An aborted evaluation has no message: the render replacing it posts its own.
        if (!resolved.message.empty()) {
            postSceneMessage(eMessageTypeError, resolved.message);
        }
        break;
    }

    return resolved;
}

bool
LensDistortion::renderModel(double time,
                            ViewIdx view,
                            const Geometry& geometry,
                            RenderLens* lens)
{
    *lens = RenderLens();
    if (!modelFromScene(time, view)) {
        postSceneMessage(eMessageTypeWarning, std::string());
        lens->model = buildModel(time, view, geometry);

        return true;
    }
    const SceneLensSource::Resolved resolved = sceneModel(time, view, geometry);
    if (resolved.status == SceneLensSource::Resolved::eStatusModel) {
        lens->model = resolved.model;
    } else if (resolved.status == SceneLensSource::Resolved::eStatusMaps) {
        lens->mapped = true;
        lens->maps = resolved.maps;
        lens->frame = resolved.frame;
        lens->message = resolved.message;
    }

    return resolved.status != SceneLensSource::Resolved::eStatusError;
}

bool
LensDistortion::loadLensMap(LensModels::Direction direction,
                            RenderLens* lens)
{
    std::string error;
    switch (SceneLensMaps::load(lens->maps, renderMapDirection(direction), [this]() { return aborted(); }, &lens->map, &error)) {
    case SceneLensMaps::eStatusLoaded:
        postSceneMessage(eMessageTypeWarning, lens->message);

        return true;
    case SceneLensMaps::eStatusFailed:
        postSceneMessage(eMessageTypeError, error.empty() ? tr("The lens map could not be read.").toStdString() : error);
        break;
    case SceneLensMaps::eStatusAborted:
        break;
    }

    return false;
}

bool
LensDistortion::offersRenderContinuation() const
{
    return _sceneMaps;
}

bool
LensDistortion::supportsRenderContinuationOnGpu() const
{
    return true;
}

bool
LensDistortion::getRenderContinuation(const RenderContinuationArgs& args,
                                      RenderContinuation* continuation)
{
    if (!_sceneMaps || !modelFromScene(args.time, args.view) || !getInput(kLensDistortionInputSource)) {
        return false;
    }
    Settings settings;
    readSettings(args.time, args.view, &settings);
    Geometry geometry;
    getGeometry(args.time, args.view, false, &geometry);
    RenderLens lens;
    if (!renderModel(args.time, args.view, geometry, &lens) || !lens.mapped) {
        return false;
    }
    const StatusEnum status = loadLensMap(settings.direction, &lens) ? eStatusOK : eStatusFailed;
    const SceneLensMaps::MapConstPtr map = lens.map;
    continuation->continuation = [map, status]() {
        (void)map;

        return status;
    };

    return true;
}

void
LensDistortion::postSceneMessage(MessageTypeEnum type,
                                 const std::string& message)
{
    // Held through the node update too: concurrent frames would otherwise post in another order
    // than they recorded, leaving shown a message the record no longer names.
    std::lock_guard<std::mutex> lock(_sceneMessageLock);
    if (message == _postedSceneMessage) {
        return;
    }
    std::string posted;
    posted.swap(_postedSceneMessage);
    _postedSceneMessage = message;
    NodePtr node = getNode();
    // Only the message posted here is withdrawn; another one stays the user's to read.
    if (!posted.empty() && node) {
        QString current;
        int currentType = 0;
        node->getPersistentMessage(&current, &currentType, false);
        if (current == QString::fromUtf8(posted.c_str())) {
            node->clearPersistentMessage(false);
        }
    }
    // A post made while the identity rule asks its metadata question is dropped; recording it as
    // posted would make the render that follows skip the very message it should show.
    if (!message.empty() && !setPersistentMessage(type, message)) {
        _postedSceneMessage.clear();
    }
}

Route
LensDistortion::route(double time,
                      ViewIdx view)
{
    if (!getInput(kLensDistortionInputSource)) {
        return Route::black();
    }
    if (modelFromScene(time, view)) {
        Geometry geometry;
        getGeometry(time, view, false, &geometry);
        if (sceneModel(time, view, geometry).status == SceneLensSource::Resolved::eStatusPassThrough) {
            return Route::input(kLensDistortionInputSource, time);
        }
    }

    return Route::none();
}

FramesNeededMap
LensDistortion::getFramesNeeded(double time,
                                ViewIdx view)
{
    FramesNeededMap frames = StagedImageEffect::getFramesNeeded(time, view);

    frames.erase(kLensDistortionInputScene);

    return frames;
}

void
LensDistortion::addInputLayersNeeded(double time,
                                     ViewIdx view,
                                     const std::list<ImageLayerDesc>& producedPlanes,
                                     EffectInstance::ComponentsNeededMap* comps)
{
    StagedImageEffect::addInputLayersNeeded(time, view, producedPlanes, comps);
    comps->erase(kLensDistortionInputScene);
}

StatusEnum
LensDistortion::getPreferredMetadataAt(double time,
                                       ViewIdx view,
                                       NodeMetadata& metadata)
{
    Geometry geometry;
    getGeometry(time, view, true, &geometry);
    if (!geometry.output.isNull()) {
        metadata.setDerivedOutputFormat(geometry.output);
    }
    metadata.setPixelAspectRatio(-1, geometry.par);

    KnobChoicePtr outputMode = _outputMode.lock();
    if (outputMode && (outputMode->getValueAtTime(time, 0, view) == 1)) {
        metadata.setNComps(-1, 4);
    } else if (getInput(kLensDistortionInputSource)) {
        metadata.setNComps(-1, metadata.getNComps(kLensDistortionInputSource));
    }
    metadata.setEdgeMode(resolvedEdgeMode(time, view));

    return eStatusOK;
}

StatusEnum
LensDistortion::getRegionOfDefinition(U64 /*hash*/,
                                      double time,
                                      const RenderScale& scale,
                                      ViewIdx view,
                                      RectD* rod)
{
    regionOfDefinition(time, scale, view, nullptr, rod);

    return eStatusOK;
}

void
LensDistortion::regionOfDefinition(double time,
                                   const RenderScale& scale,
                                   ViewIdx view,
                                   const LensModels::Model* model,
                                   RectD* rod)
{
    EffectInstancePtr source = getInput(kLensDistortionInputSource);
    if (!source) {
        rod->clear();

        return;
    }

    Geometry geometry;
    getGeometry(time, view, false, &geometry);
    Settings settings;
    readSettings(time, view, &settings);
    const double par = geometry.par;
    const RectD outputFormat(geometry.output.x1 * par, geometry.output.y1, geometry.output.x2 * par, geometry.output.y2);

    RectD sourceRoD;
    const bool hasSourceRoD = inputRegion(source, time, view, scale, &sourceRoD) && !sourceRoD.isNull();

    if (settings.stmap) {
        // Every output pixel holds a coordinate, or alpha 0.
        *rod = outputFormat;
    } else if (!hasSourceRoD) {
        rod->clear();
    } else {
        // Where the edges of the Source land, in lens pixels; a scene lens that cannot be used
        // maps nothing, which leaves the output format.
        RenderLens lens;
        if (model) {
            lens.model = *model;
        } else if (!renderModel(time, view, geometry, &lens)) {
            lens = RenderLens();
        }
        const RectD sourceLens(sourceRoD.x1 / par, sourceRoD.y1, sourceRoD.x2 / par, sourceRoD.y2);
        const RectD outputLens(geometry.output.x1, geometry.output.y1, geometry.output.x2, geometry.output.y2);
        RectD box;
        bool complete = true;
        if (lens.mapped) {
            // The region is asked for on threads that must not load the map, and must not depend
            // on whether it is loaded.
            box = outputLens;
            box.merge(sourceLens);
        } else if (!mappedBoundingBox(lens.model, settings.direction, sourceLens, &box, &complete)) {
            box = outputLens;
        } else if (!complete) {
            // Part of the Source edge has no image, so the Source reaches past the output format.
            box.merge(outputLens);
        }
        const double margin = (settings.edgeMode == EdgeMode::Black ? 1. : 0.) + 2.;
        *rod = RectD((box.x1 - margin) * par, box.y1 - margin, (box.x2 + margin) * par, box.y2 + margin);

        KnobBoolPtr cropToFormat = _cropToFormat.lock();
        if (cropToFormat && cropToFormat->getValueAtTime(time, 0, view) && !geometry.sourceFormat.isNull()) {
            // Only the sides where the Source stayed inside its format are cropped.
            const double sourcePar = geometry.sourcePar;
            const RectD sourceFormat(geometry.sourceFormat.x1 * sourcePar, geometry.sourceFormat.y1, geometry.sourceFormat.x2 * sourcePar, geometry.sourceFormat.y2);
            if (sourceRoD.x1 >= sourceFormat.x1) {
                rod->x1 = std::max(rod->x1, outputFormat.x1);
            }
            if (sourceRoD.y1 >= sourceFormat.y1) {
                rod->y1 = std::max(rod->y1, outputFormat.y1);
            }
            if (sourceRoD.x2 <= sourceFormat.x2) {
                rod->x2 = std::min(rod->x2, outputFormat.x2);
            }
            if (sourceRoD.y2 <= sourceFormat.y2) {
                rod->y2 = std::min(rod->y2, outputFormat.y2);
            }
            if ((rod->x2 <= rod->x1) || (rod->y2 <= rod->y1)) {
                rod->clear();
            }
        }
    }

    // Under a mask or a partial mix the Source shows through outside the distorted region.
    if (hasSourceRoD && (isMaskApplied() || (getMixValue(time, view) != 1.))) {
        if (rod->isNull()) {
            *rod = sourceRoD;
        } else {
            rod->merge(sourceRoD);
        }
    }
} // LensDistortion::regionOfDefinition

void
LensDistortion::getRegionsOfInterest(double time,
                                     const RenderScale& scale,
                                     const RectD& outputRoD,
                                     const RectD& renderWindow,
                                     ViewIdx view,
                                     RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);
    EffectInstancePtr scene = getInput(kLensDistortionInputScene);
    if (scene) {
        ret->erase(scene);
    }

    Settings settings;
    readSettings(time, view, &settings);
    EffectInstancePtr source = getInput(kLensDistortionInputSource);
    if (!source || settings.stmap) {
        return;
    }
    // The Source is read wherever the model sends a pixel, and at the window for the blend.
    RectD sourceRoI = renderWindow;
    RectD sourceRoD;
    if (inputRegion(source, time, view, scale, &sourceRoD) && !sourceRoD.isNull()) {
        sourceRoI.merge(sourceRoD);
    }
    (*ret)[source] = sourceRoI;
}

bool
LensDistortion::canChainSource(double time,
                               ViewIdx view) const
{
    EffectInstancePtr source = getInput(kLensDistortionInputSource);
    if (!source) {
        return false;
    }
    Settings settings;
    readSettings(time, view, &settings);
    if (settings.stmap) {
        return false;
    }
    const ResampleRegionStages stages = getResampleRegionStages(time, view);
    if (stages.doMasking || (stages.mix != 1.) || stages.readsUnprocessed) {
        return false;
    }
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const NodeMetadataConstPtr sourceMetadata = source->getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const double sourcePar = sourceMetadata ? sourceMetadata->getPixelAspectRatio(-1) : 1.;

    return par == sourcePar;
}

bool
LensDistortion::canOfferInverseWarp(double time,
                                    ViewIdx view,
                                    bool /*draftRender*/,
                                    int* inputNb) const
{
    if (!canChainSource(time, view)) {
        return false;
    }
    if (modelFromScene(time, view)) {
        // A chain step evaluates a model. A lens that is mapped, cannot be resolved or passes the
        // Source through is no step: the error stays what an unchained render fails with, and a
        // pass-through node is left to route() so the chain reads what the node outputs.
        LensDistortion* const self = const_cast<LensDistortion*>(this);
        Geometry geometry;
        self->getGeometry(time, view, false, &geometry);
        if (self->sceneModel(time, view, geometry).status != SceneLensSource::Resolved::eStatusModel) {
            return false;
        }
    }
    if (inputNb) {
        *inputNb = kLensDistortionInputSource;
    }

    return true;
}

InverseWarpMapConstPtr
LensDistortion::getInverseWarpMap(double time,
                                  ViewIdx view,
                                  const RenderScale& scale,
                                  bool draftRender,
                                  const RectD& window)
{
    // A scene lens that passes the Source through still renders, with no model to map through.
    if (modelFromScene(time, view)) {
        const InverseWarpChain::MapFactory factory = getInverseWarpMapFactory(time, view, scale, draftRender);

        return factory ? factory(window) : InverseWarpMapConstPtr();
    }
    Geometry geometry;
    getGeometry(time, view, false, &geometry);
    RenderLens lens;
    if (!renderModel(time, view, geometry, &lens) || lens.mapped) {
        return InverseWarpMapConstPtr();
    }
    RectD rod;
    bool isProjectFormat = false;
    if (getRegionOfDefinition_public(getRenderHash(), time, scale, view, &rod, &isProjectFormat) != eStatusOK) {
        rod.clear();
    }

    return inverseWarpMap(time, view, scale, geometry, lens.model, rod);
}

InverseWarpChain::MapFactory
LensDistortion::getInverseWarpMapFactory(double time,
                                         ViewIdx view,
                                         const RenderScale& scale,
                                         bool draftRender)
{
    if (!modelFromScene(time, view)) {
        return EffectInstance::getInverseWarpMapFactory(time, view, scale, draftRender);
    }
    // Resolving the scene again when the chain is prepared could give another status than the one
    // the step was offered on, and a chain with no map there renders black instead of failing as an
    // unchained render does, so the map and its crop are built on the model resolved here.
    Geometry geometry;
    getGeometry(time, view, false, &geometry);
    const SceneLensSource::Resolved resolved = sceneModel(time, view, geometry);
    if (resolved.status != SceneLensSource::Resolved::eStatusModel) {
        return InverseWarpChain::MapFactory();
    }
    const std::weak_ptr<LensDistortion> provider = std::dynamic_pointer_cast<LensDistortion>(shared_from_this());
    const LensModels::Model model = resolved.model;
    RectD rod;
    regionOfDefinition(time, scale, view, &model, &rod);

    return InverseWarpChain::MapFactory([provider, time, view, scale, geometry, model, rod](const RectD& /*window*/) {
        const std::shared_ptr<LensDistortion> effect = provider.lock();

        return effect ? effect->inverseWarpMap(time, view, scale, geometry, model, rod) : InverseWarpMapConstPtr();
    });
}

InverseWarpMapConstPtr
LensDistortion::inverseWarpMap(double time,
                               ViewIdx view,
                               const RenderScale& scale,
                               const Geometry& geometry,
                               const LensModels::Model& model,
                               const RectD& rod)
{
    Settings settings;
    readSettings(time, view, &settings);
    const LensModels::Direction inverse = (settings.direction == LensModels::eDirectionDistort) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort;
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : geometry.par;
    const RectI crop = rod.isNull() ? RectI() : rod.toPixelEnclosing(scale, par);

    return std::make_shared<const LensInverseWarpMap>(scale, par, model, inverse, geometry.par / geometry.sourcePar, crop, settings.edgeMode);
}

bool
LensDistortion::acceptsInverseWarpChain(int inputNb,
                                        double time,
                                        ViewIdx view) const
{
    return (inputNb == kLensDistortionInputSource) && canChainSource(time, view);
}

double
LensDistortion::getInverseWarpChainFilterSupport(int /*inputNb*/,
                                                 double time,
                                                 ViewIdx view) const
{
    return Resampler::filterRoIExpansion(_filterKnobs.read(time, view)) + 0.5;
}

std::optional<EdgeMode>
LensDistortion::getConcatenationEdgeMode(double time,
                                         ViewIdx view) const
{
    return resolvedEdgeMode(time, view);
}

bool
LensDistortion::isOpIdentity(double /*time*/,
                             const RenderScale& /*scale*/,
                             const RectI& /*roi*/,
                             ViewIdx /*view*/)
{
    return false;
}

StatusEnum
LensDistortion::renderOp(const RenderActionArgs& args,
                         const StagePlan& plan)
{
    Settings settings;
    readSettings(args.time, args.view, &settings);
    if (args.draftMode) {
        settings.filter = Resampler::eFilterImpulse;
    }
    const bool jacobians = (settings.filter.filter != Resampler::eFilterImpulse);

    Geometry geometry;
    getGeometry(args.time, args.view, false, &geometry);
    // Built here, on the calling thread; the band threads only read it.
    RenderLens lens;
    if (!renderModel(args.time, args.view, geometry, &lens) || (lens.mapped && !loadLensMap(settings.direction, &lens))) {
        return eStatusFailed;
    }
    const LensModels::Model& model = lens.model;
    // Each output pixel reads the Source where the opposite direction sends it.
    const LensModels::Direction inverse = (settings.direction == LensModels::eDirectionDistort) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort;

    const double scaleX = args.mappedScale.toOfxPointD().x;
    const double scaleY = args.mappedScale.toOfxPointD().y;
    // Lens pixels to Source pixels along x: both are canonical x over a pixel aspect ratio.
    const double toSourceX = geometry.par / geometry.sourcePar;
    const RectD sourceFormat = geometry.sourceFormat;
    const bool stmap = settings.stmap;

    LensMapPlane mapPlane;
    if (lens.mapped && !sourceFormat.isNull()) {
        RenderCancellation cancel(this);
        mapPlane.fill(*lens.map, SceneLensMaps::getFormatFrame(lens.maps, lens.map->window, lens.frame), sourceFormat, toSourceX, args.roi, scaleX, scaleY, appPTR->getNCPUsAvailableForEffect(), cancel);
        if (aborted()) {
            return eStatusOK;
        }
    }
    const bool mapped = !mapPlane.texels.empty();

    // With warps concatenated into the Source, the image fetched is upstream of them and every
    // Source coordinate the model gives is taken on through them.
    const NodeMetadataConstPtr metadata = getRenderMetadata(args.time, args.view);
    const double outputPar = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const InverseWarpChainConstPtr chain = stmap ? InverseWarpChainConstPtr() : getPreparedWarpChain(kLensDistortionInputSource, args.time, args.view, args.mappedScale, PassExec::toCanonical(args.roi, args.mappedScale, outputPar));
    if (chain && chain->hasError()) {
        return eStatusFailed;
    }

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (!it->second) {
            continue;
        }
        const int nComps = (int)it->second->getComponentsCount();

        ImagePtr src;
        ImageLayerDesc sourceLayer;
        if (!stmap && (model.valid || mapped) && resolveInputPlaneForRender(kLensDistortionInputSource, args.time, args.view, &sourceLayer, NULL)) {
            RectI sourceRoI;
            // Mapped to the clip's components, which is the layout the output plane is rendered in.
            src = getImage(kLensDistortionInputSource, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
        }
        if (src && !PassExec::isFloatImage(src)) {
            return eStatusFailed;
        }

        // The whole Source in the output plane's layout, locked here, on the calling thread.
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
                    if ((((y - srcBounds.y1) % PassExec::kAbortCheckLines) == 0) && aborted()) {
                        return eStatusOK;
                    }
                    PassExec::readSourceRow(src.get(), srcAccess.get(), srcBounds, srcNComps, srcBounds.x1, y, width, nComps, &converted[(std::size_t)(y - srcBounds.y1) * width * nComps]);
                }
                source = Resampler::SourceImage(&converted[0], srcBounds, nComps);
            }
            if (chain && src) {
                source = source.cropped(chain->getSourcePixels(src->getPixelAspectRatio()));
            }
        }
        const bool sampled = (bool)src;

        const auto row = [&](const RowIO& io) {
            std::vector<float> out((std::size_t)io.width * io.nComps, 0.f);
            if (stmap && mapped) {
                const float* texel = mapPlane.at(io.x0, io.y);
                for (int i = 0; i < io.width; ++i, texel += 3) {
                    if (!(texel[2] > 0.f)) {
                        continue;
                    }
                    const bool inside = (texel[0] >= 0.f) && (texel[0] < 1.f) && (texel[1] >= 0.f) && (texel[1] < 1.f);
                    const float values[4] = { texel[0], texel[1], 0.f, inside ? 1.f : 0.f };
                    float* pixel = &out[(std::size_t)i * io.nComps];
                    if (io.nComps == 1) {
                        pixel[0] = values[3];
                    } else {
                        std::copy(values, values + io.nComps, pixel);
                    }
                }
            } else if (stmap && model.valid && !sourceFormat.isNull()) {
                // (u, v, 0, valid), the first io.nComps of them; a single channel is alpha. Valid
                // is where Image output samples the Source, so that STMap, honouring the map's
                // alpha, renders black where Image output does.
                const double y = (io.y + 0.5) / scaleY;
                for (int i = 0; i < io.width; ++i) {
                    LensModels::Sample s;
                    const double x = (io.x0 + i + 0.5) / scaleX;
                    if (!model.map(inverse, x, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
                        continue;
                    }
                    const double u = (productOrInfinity(s.x, toSourceX) - sourceFormat.x1) / sourceFormat.width();
                    const double v = (s.y - sourceFormat.y1) / sourceFormat.height();
                    const bool inside = (u >= 0.) && (u < 1.) && (v >= 0.) && (v < 1.);
                    const float values[4] = {
                        knobValueAsFloat(u),
                        knobValueAsFloat(v),
                        0.f,
                        inside ? 1.f : 0.f,
                    };
                    float* pixel = &out[(std::size_t)i * io.nComps];
                    if (io.nComps == 1) {
                        pixel[0] = values[3];
                    } else {
                        for (int c = 0; c < io.nComps; ++c) {
                            pixel[c] = values[c];
                        }
                    }
                }
            } else if (sampled && mapped) {
                // As STMap reads its UV input: Jacobians from the differences between the
                // coordinates of neighbouring pixels.
                const int n = io.width + 2;
                std::vector<float> sx((std::size_t)3 * n);
                std::vector<float> sy((std::size_t)3 * n);
                for (int r = 0; r < 3; ++r) {
                    const float* texel = mapPlane.at(io.x0 - 1, io.y - 1 + r);
                    for (int i = 0; i < n; ++i, texel += 3) {
                        sx[(std::size_t)r * n + i] = knobValueAsFloat((sourceFormat.x1 + (double)texel[0] * sourceFormat.width()) * scaleX);
                        sy[(std::size_t)r * n + i] = knobValueAsFloat((sourceFormat.y1 + (double)texel[1] * sourceFormat.height()) * scaleY);
                    }
                }
                std::vector<float> jacobian;
                if (jacobians) {
                    jacobian.resize((std::size_t)4 * n);
                    Resampler::coordJacobians(&sx[0], &sx[n], &sx[2 * n], &sy[0], &sy[n], &sy[2 * n], n, &jacobian[0]);
                }
                const float* const J = jacobians ? &jacobian[4] : 0;
                if (chain) {
                    Resampler::ChainRowScratch chainRow;
                    chainRow.resize((std::size_t)io.width, jacobians);
                    for (int i = 0; i < io.width; ++i) {
                        chainRow.x[i] = sx[n + 1 + i];
                        chainRow.y[i] = sy[n + 1 + i];
                    }
                    chainRow.loadJacobians((std::size_t)io.width, J);
                    Resampler::sampleRowThroughChain(*chain, (std::size_t)io.width, &chainRow, source, settings.filter, settings.clamp, settings.edgeMode, &out[0], io.nComps);
                } else {
                    Resampler::resampleRowFromCoords(source, &sx[n + 1], &sy[n + 1], J, io.width,
                                                     settings.filter, settings.clamp, settings.edgeMode, Resampler::eWrapNone, Resampler::eWrapNone,
                                                     &out[0], io.nComps);
                }
                const float* texel = mapPlane.at(io.x0, io.y);
                for (int i = 0; i < io.width; ++i, texel += 3) {
                    if (!(texel[2] > 0.f)) {
                        std::fill_n(&out[(std::size_t)i * io.nComps], io.nComps, 0.f);
                    }
                }
            } else if (sampled) {
                // Source pixel coordinates at the render scale, NaN where the model has no
                // solution, which the resampler reads as black.
                const double nan = std::numeric_limits<double>::quiet_NaN();
                const std::size_t width = (std::size_t)io.width;
                std::vector<double> mx(width);
                std::vector<double> my(width);
                std::vector<double> mj(jacobians ? 4 * width : 0);
                const double y = (io.y + 0.5) / scaleY;
                for (std::size_t i = 0; i < width; ++i) {
                    LensModels::Sample s;
                    const double x = (io.x0 + (int)i + 0.5) / scaleX;
                    if (!model.map(inverse, x, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
                        mx[i] = nan;
                        my[i] = nan;
                        if (jacobians) {
                            std::fill(&mj[4 * i], &mj[4 * i + 4], 0.);
                        }
                        continue;
                    }
                    mx[i] = productOrInfinity(productOrInfinity(s.x, toSourceX), scaleX);
                    my[i] = productOrInfinity(s.y, scaleY);
                    if (jacobians) {
                        // d(source at scale) / d(output at scale), from the model's full-resolution one.
                        double* J = &mj[4 * i];
                        J[0] = productOrInfinity(s.J[0], toSourceX);
                        J[1] = quotientOrInfinity(productOrInfinity(productOrInfinity(s.J[1], toSourceX), scaleX), scaleY);
                        J[2] = quotientOrInfinity(productOrInfinity(s.J[2], scaleY), scaleX);
                        J[3] = s.J[3];
                    }
                }
                if (chain) {
                    chain->mapRow(width, mx.data(), my.data(), jacobians ? mj.data() : NULL);
                }
                std::vector<float> sx(width);
                std::vector<float> sy(width);
                std::vector<float> jacobian(mj.size());
                for (std::size_t i = 0; i < width; ++i) {
                    sx[i] = knobValueAsFloat(mx[i]);
                    sy[i] = knobValueAsFloat(my[i]);
                }
                for (std::size_t k = 0; k < mj.size(); ++k) {
                    jacobian[k] = knobValueAsFloat(mj[k]);
                }
                Resampler::resampleRowFromCoords(source, &sx[0], &sy[0], jacobians ? &jacobian[0] : 0, io.width,
                                                 settings.filter, settings.clamp, settings.edgeMode, Resampler::eWrapNone, Resampler::eWrapNone,
                                                 &out[0], io.nComps);
            }
            for (int c = 0; c < io.nComps; ++c) {
                if (!io.channels[pixelKernelChannelBit(io.nComps, c)]) {
                    continue;
                }
                for (int i = 0; i < io.width; ++i) {
                    io.dst[(std::size_t)i * io.nComps + c] = out[(std::size_t)i * io.nComps + c];
                }
            }
        };

        EffectInstance::RenderActionArgs planeArgs = args;
        planeArgs.outputLayers.clear();
        planeArgs.outputLayers.push_back(*it);
        const StatusEnum status = runStagesCpu(*this, plan, planeArgs, StageRowFn(row));
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
} // LensDistortion::renderOp

namespace {
// The parameter block of Engine/Gpu/Kernels/lensdistortion.slang, word for word: the settings, then
// the packed model. A double is carried as a float pair, hi and lo, whose sum the kernel computes
// with.
struct LensDistortionGpuParams {
    uint32_t filter = 0;
    uint32_t flags = 0;
    uint32_t direction = 0;
    uint32_t reserved = 0;
    float scaleX[2] = { 1.f, 0.f };
    float scaleY[2] = { 1.f, 0.f };
    float toSourceX[2] = { 1.f, 0.f };
    float sourceX1[2] = { 0.f, 0.f };
    float sourceY1[2] = { 0.f, 0.f };
    float sourceWidth[2] = { 1.f, 0.f };
    float sourceHeight[2] = { 1.f, 0.f };
    uint32_t pad[2] = { 0, 0 };
    LensModelGpu model;
    int32_t lobes = 4;
    float bicubicB = 1.f / 3.f;
    float bicubicC = 1.f / 3.f;
};

// lensdistortion.slang's kLensDistortionModelBase and kLensDistortionLobesWord.
static_assert(offsetof(LensDistortionGpuParams, model) == 20 * 4, "lensdistortion.slang reads the model from word 20");
static_assert(offsetof(LensDistortionGpuParams, lobes) == 120 * 4, "lensdistortion.slang reads lobes, B and C from word 120");
static_assert(sizeof(LensDistortionGpuParams) == 123 * 4, "lensdistortion.slang reads 123 words");

const uint32_t kLensDistortionGpuClamp = 1;
const uint32_t kLensDistortionGpuJacobian = 4;
const uint32_t kLensDistortionGpuSample = 8;
const uint32_t kLensDistortionGpuSTMap = 16;
const uint32_t kLensDistortionGpuChain = 32;
} // namespace

bool
LensDistortion::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    const StagePlan plan = resolveGpuPlan(query);
    if ((query.bitDepth != eImageBitDepthFloat) || !canRunStagesGpu(plan, query)) {
        return false;
    }
    if (modelFromScene(query.time, query.view)) {
        // Resolved here in every mode, so that offersRenderContinuation() knows of the lens's maps.
        LensDistortion* const self = const_cast<LensDistortion*>(this);
        Settings settings;
        readSettings(query.time, query.view, &settings);
        Geometry geometry;
        self->getGeometry(query.time, query.view, false, &geometry);
        RenderLens lens;
        if (self->renderModel(query.time, query.view, geometry, &lens) && lens.mapped && settings.stmap) {
            return false;
        }
    }
    if (!query.hasConcatenatedInput) {
        return true;
    }
    // The finishing stages blend against the Source fetched, which is upstream of the
    // concatenated nodes.
    if (plan.applyMask || (plan.mix != 1.) || (query.mix != 1.) || !plan.processChannels.all()) {
        return false;
    }
    // An STMap output reads no Source pixel, so the CPU takes the Source unconcatenated.
    Settings settings;
    readSettings(query.time, query.view, &settings);
    if (settings.stmap) {
        return false;
    }

    return query.concatenatedStepsWithin(InverseWarpChain::eGpuStepMatrix | InverseWarpChain::eGpuStepSplineWarp | InverseWarpChain::eGpuStepLens);
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
LensDistortion::getOpGpuInputLayer(int inputNb,
                                   const ImageLayerDesc& plane,
                                   double time,
                                   ViewIdx view,
                                   ImageLayerDesc* layer) const
{
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

    return true;
}

RectI
LensDistortion::getOpGpuInputRoI(int inputNb,
                                 double time,
                                 ViewIdx view,
                                 const RectI& outputRect,
                                 const RenderScale& scale) const
{
    if (inputNb == kLensDistortionInputSource) {
        Settings settings;
        readSettings(time, view, &settings);
        // As getRegionsOfInterest: the whole Source when it is sampled, the window for the blend.
        if (!settings.stmap) {
            return warpGpuInputRoI(*this, inputNb, kLensDistortionInputSource, -1, time, view, outputRect, scale);
        }
    }

    return StagedImageEffect::getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
}

bool
LensDistortion::readsGpuInput(int inputNb,
                              const ImageLayerDesc& /*plane*/,
                              double /*time*/,
                              ViewIdx /*view*/) const
{
    return inputNb != kLensDistortionInputScene;
}

StatusEnum
LensDistortion::renderMapGpu(const GpuRenderArgs& args,
                             const Settings& settings,
                             const Geometry& geometry,
                             const RenderLens& lens)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    // getRenderContinuation() loaded it. A miss leaves the region to the CPU, which loads it again.
    const SceneLensMaps::MapConstPtr map = SceneLensMaps::findLoaded(lens.maps, renderMapDirection(settings.direction));
    if (!map) {
        return eStatusFailed;
    }
    const double scaleX = query.mappedScale.toOfxPointD().x;
    const double scaleY = query.mappedScale.toOfxPointD().y;
    const RectD& sourceFormat = geometry.sourceFormat;

    WarpGpuParams params;
    const Resampler::FilterSpec spec(settings.filter);
    params.filter = (uint32_t)spec.filter;
    params.lobes = spec.lobes;
    params.bicubicB = (float)spec.B;
    params.bicubicC = (float)spec.C;
    params.flags = ((settings.clamp && Resampler::filterHonoursClamp(settings.filter.filter)) ? kWarpGpuClamp : 0u)
        | ((settings.edgeMode == EdgeMode::Black) ? kWarpGpuEdgeBlack : 0u)
        | ((settings.filter.filter != Resampler::eFilterImpulse) ? kWarpGpuJacobian : 0u)
        | kWarpGpuUVEdgeBlack;
    params.wrapU = (uint32_t)Resampler::eWrapNone;
    params.wrapV = (uint32_t)Resampler::eWrapNone;

    // As renderOpGpu(): the Source as the CPU fetches it is both sampled and blended.
    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    const bool sourceStaged = (sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size());
    if (sourceStaged && !stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
        return eStatusFailed;
    }

    // The UV input, the Map input stmap.slang also reads, which this node does not have, and the chain.
    GpuImageView views[3];
    if (sourceStaged && cropped.inputs[sourceInput].buffer && !sourceFormat.isNull()) {
        params.flags |= kWarpGpuSample;
        LensMapPlane plane;
        RenderCancellation cancel(this);
        plane.fill(*map, SceneLensMaps::getFormatFrame(lens.maps, map->window, lens.frame), sourceFormat, geometry.par / geometry.sourcePar, args.outputRect, scaleX, scaleY, appPTR->getNCPUsAvailableForEffect(), cancel);
        if (aborted()) {
            return eStatusFailed;
        }
        GpuImageView& uv = views[0];
        uv.buffer = uploadGpuScratch(args, std::as_bytes(std::span<const float>(plane.texels)));
        if (!uv.buffer) {
            return eStatusFailed;
        }
        uv.byteOffset = 0;
        uv.bounds = plane.bounds;
        uv.rowStrideFloats = 3 * plane.bounds.width();
        uv.nComps = 3;
        params.uvOffset = 0;
        params.uvStride = (uint32_t)uv.rowStrideFloats;
        params.uvX1 = uv.bounds.x1;
        params.uvY1 = uv.bounds.y1;
        params.uvX2 = uv.bounds.x2;
        params.uvY2 = uv.bounds.y2;
        params.uvComps = 3;
        params.uComponent = 0;
        params.vComponent = 1;
        params.alphaComponent = 2;
        setWarpGpuDouble(1., params.uScale);
        setWarpGpuDouble(1., params.vScale);
        setWarpGpuDouble(sourceFormat.x1 * scaleX, params.originX);
        setWarpGpuDouble(sourceFormat.y1 * scaleY, params.originY);
        setWarpGpuDouble(sourceFormat.width() * scaleX, params.width);
        setWarpGpuDouble(sourceFormat.height() * scaleY, params.height);
        if (!stageGpuChainView(args, sourceInput, std::vector<uint32_t>(), &views[2])) {
            return eStatusFailed;
        }
        if (views[2].buffer) {
            params.flags |= kWarpGpuChain;
        } else if (query.concatenatedStepsOf(sourceInput)) {
            return eStatusFailed;
        }
    }

    PixelKernelGpu op;
    op.kernel = (int)(views[2].buffer ? gpu::GpuKernelId::stmap_chain : gpu::GpuKernelId::stmap);
    op.setParams(params);

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>(views, 3));
#else
    Q_UNUSED(args);
    Q_UNUSED(settings);
    Q_UNUSED(geometry);
    Q_UNUSED(lens);

    return eStatusFailed;
#endif
} // LensDistortion::renderMapGpu

StatusEnum
LensDistortion::renderOpGpu(const GpuRenderArgs& args)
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
    Geometry geometry;
    getGeometry(query.time, query.view, false, &geometry);
    RenderLens lens;
    if (!renderModel(query.time, query.view, geometry, &lens)) {
        return eStatusFailed;
    }
    if (lens.mapped) {
        return renderMapGpu(args, settings, geometry, lens);
    }
    const LensModels::Model& model = lens.model;

    LensDistortionGpuParams params;
    const Resampler::FilterSpec spec(settings.filter);
    params.filter = (uint32_t)spec.filter;
    params.lobes = spec.lobes;
    params.bicubicB = (float)spec.B;
    params.bicubicC = (float)spec.C;
    params.flags = ((settings.clamp && Resampler::filterHonoursClamp(settings.filter.filter)) ? kLensDistortionGpuClamp : 0u) | (settings.edgeMode == EdgeMode::Black ? kWarpGpuEdgeBlack : 0u) | ((settings.filter.filter != Resampler::eFilterImpulse) ? kLensDistortionGpuJacobian : 0u);
    if (model.valid) {
        if (!settings.stmap) {
            params.flags |= kLensDistortionGpuSample;
        } else if (!geometry.sourceFormat.isNull()) {
            params.flags |= kLensDistortionGpuSTMap;
        }
    }
    // Each output pixel reads the Source where the opposite direction sends it.
    params.direction = (uint32_t)((settings.direction == LensModels::eDirectionDistort) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort);
    setLensModelGpuDouble(query.mappedScale.toOfxPointD().x, params.scaleX);
    setLensModelGpuDouble(query.mappedScale.toOfxPointD().y, params.scaleY);
    setLensModelGpuDouble(geometry.par / geometry.sourcePar, params.toSourceX);
    if (!geometry.sourceFormat.isNull()) {
        setLensModelGpuDouble(geometry.sourceFormat.x1, params.sourceX1);
        setLensModelGpuDouble(geometry.sourceFormat.y1, params.sourceY1);
        setLensModelGpuDouble(geometry.sourceFormat.width(), params.sourceWidth);
        setLensModelGpuDouble(geometry.sourceFormat.height(), params.sourceHeight);
    }
    params.model = packLensModelGpu(model);

    // The Source cropped to its region of definition, as the CPU fetches it, is both sampled and
    // blended under the mask and mix.
    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    const bool sourceStaged = (sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size());
    if (sourceStaged && !stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
        return eStatusFailed;
    }
    if (!sourceStaged || !cropped.inputs[sourceInput].buffer) {
        params.flags &= ~kLensDistortionGpuSample;
    }
    GpuImageView chainView;
    if (params.flags & kLensDistortionGpuSample) {
        if (!stageGpuChainView(args, sourceInput, std::vector<uint32_t>(), &chainView)) {
            return eStatusFailed;
        }
        if (chainView.buffer) {
            params.flags |= kLensDistortionGpuChain;
        } else if (query.concatenatedStepsOf(sourceInput)) {
            return eStatusFailed;
        }
    }

    PixelKernelGpu op;
    op.kernel = (int)(chainView.buffer ? gpu::GpuKernelId::lensdistortion_chain : gpu::GpuKernelId::lensdistortion);
    op.setParams(params);

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>(&chainView, 1));
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // LensDistortion::renderOpGpu

NATRON_NAMESPACE_EXIT
