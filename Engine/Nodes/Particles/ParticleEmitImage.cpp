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

#include "ParticleEmitImage.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <list>
#include <span>
#include <string>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/GeoSampler.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {
// Random dimensions of a particle: its pick, its life, its velocity, then its place in the pixel.
constexpr std::uint64_t kDimensionPick = 0;
constexpr std::uint64_t kDimensionLife = 1;
constexpr std::uint64_t kDimensionVelocity = 2;
constexpr std::uint64_t kDimensionJitter = 5;

constexpr std::size_t kAbortCheckRows = 16;

float
emissionValue(const float* rgba,
              ParticleEmitImageEmitFromEnum emitFrom)
{
    if (emitFrom == eParticleEmitImageEmitFromLuminance) {
        return 0.2126f * rgba[0] + 0.7152f * rgba[1] + 0.0722f * rgba[2];
    }

    return rgba[3];
}

// Creates name as desc when absent, filled with neutral; conforms it otherwise.
GeoAttribute*
conformWithNeutral(GeoDetailBuilder& particles,
                   const GeoAttributeDesc& desc,
                   float neutral)
{
    const bool created = !particles.detail().findAttribute(eGeoAttribClassPoint, desc.name);

    geoConformAttribute(particles, eGeoAttribClassPoint, desc);
    GeoAttribute* a = particles.attributeForWriting(eGeoAttribClassPoint, desc.name);
    if (a && created) {
        const std::vector<float> tuple((std::size_t)desc.tupleSize, neutral);
        a->fill<float>(0, a->size(), std::span<const float>(tuple));
    }

    return a;
}
} // anonymous namespace

bool
particleEmitImageBirth(GeoDetailBuilder& particles,
                       const GeoImageSampler& rgba,
                       const GeoImageSampler* vectors,
                       const ParticleEmitImageParams& params,
                       const GeoParticleBirthStep& step,
                       double fps,
                       ParticleEmitImageResult* result,
                       std::string* errorMessage,
                       const std::function<bool()>& aborted)
{
    ParticleEmitImageResult local;
    ParticleEmitImageResult& out = result ? *result : local;
    std::string localError;
    std::string& error = errorMessage ? *errorMessage : localError;

    out = ParticleEmitImageResult();
    const bool noImage = (rgba.width == 0) && (rgba.height == 0) && rgba.values.empty();
    if (!noImage && (!rgba.valid() || (rgba.channels != 4))) {
        error = "ParticleEmitImage: the image is not RGBA.";

        return false;
    }
    const bool withVectors = vectors && vectors->valid() && (vectors->channels >= 2);
    if (withVectors && ((vectors->width != rgba.width) || (vectors->height != rgba.height))) {
        error = "ParticleEmitImage: the velocity layer is not the size of the image.";

        return false;
    }
    try {
        GeoParticleBirth::prepare(particles);
    } catch (const std::exception& e) {
        error = std::string("ParticleEmitImage: ") + e.what();

        return false;
    }

    double carry = 0.;
    const GeoIndex count = GeoParticleBirth::count(particles.detail(), step, params.birthRate, params.impulseCount, &carry);
    if ((count > 0) && noImage) {
        error = "ParticleEmitImage: there is no image to give birth from.";

        return false;
    }

    // The pixels above the threshold and their weights, in pixel order.
    std::vector<std::size_t> pixels;
    std::vector<double> weights;
    if (count > 0) {
        const std::size_t width = (std::size_t)rgba.width;
        for (int y = 0; y < rgba.height; ++y) {
            if (aborted && (((std::size_t)y % kAbortCheckRows) == 0) && aborted()) {
                error = "ParticleEmitImage: aborted.";

                return false;
            }
            for (int x = 0; x < rgba.width; ++x) {
                const std::size_t pixel = (std::size_t)y * width + (std::size_t)x;
                const float value = emissionValue(rgba.values.data() + 4 * pixel, params.emitFrom);
                if (std::isfinite(value) && ((double)value > params.threshold) && (value > 0.f)) {
                    pixels.push_back(pixel);
                    weights.push_back((double)value);
                }
            }
        }
    }
    GeoWeightedPick pick;
    pick.assign(weights);
    const GeoIndex born = ((count > 0) && !pick.empty()) ? count : 0;
    if ((count > 0) && (born == 0)) {
        out.info = "ParticleEmitImage: no pixel of the image is above the threshold.";
    }

    GeoAttributeDesc colourDesc { kGeoParticleAttrColour, eGeoStorageFloat32, 3, eGeoTypeInfoColour, false };
    GeoAttributeDesc alphaDesc { kGeoParticleAttrAlpha, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    GeoAttribute* colour = nullptr;
    GeoAttribute* alpha = nullptr;
    try {
        colour = conformWithNeutral(particles, colourDesc, 1.f);
        if (params.writeAlpha) {
            alpha = conformWithNeutral(particles, alphaDesc, 1.f);
        }
    } catch (const std::exception& e) {
        error = std::string("ParticleEmitImage: ") + e.what();

        return false;
    }

    const GeoParticleRandom random(params.seed, step.frame, step.substep, step.emitter);
    const std::int64_t nextId = GeoParticleBirth::nextId(particles.detail());
    const GeoOffset first = (born > 0) ? particles.appendPoints(born) : 0;
    const GeoParticleBirth::Writer writer(particles, true);
    // Appending may have moved the attributes' storage.
    colour = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrColour);
    alpha = params.writeAlpha ? particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrAlpha) : nullptr;
    GeoAttribute* velocity = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    const double vectorScale = params.velocityScale * fps;

    for (GeoIndex i = 0; i < born; ++i) {
        if (aborted && (((std::size_t)i & 4095) == 0) && aborted()) {
            error = "ParticleEmitImage: aborted.";

            return false;
        }
        const std::uint64_t n = (std::uint64_t)i;
        const std::size_t pixel = pixels[pick.find(((double)i + random(n, kDimensionPick)) / (double)born * pick.total())];
        const int x = (int)(pixel % (std::size_t)rgba.width);
        const int y = (int)(pixel / (std::size_t)rgba.width);
        const double u = ((double)x + random(n, kDimensionJitter)) / (double)rgba.width;
        const double v = ((double)y + random(n, kDimensionJitter + 1)) / (double)rgba.height;
        const GeoOffset point = first + (GeoOffset)i;
        const std::size_t offset = (std::size_t)point;
        const float* rgbaPixel = rgba.values.data() + 4 * pixel;

        particles.setPointPosition(point, rgba.canonicalX(u), rgba.canonicalY(v), 0.);
        writer.write(offset, nextId + i, GeoParticleBirth::lifeOf(params.life, params.lifeVariance, random(n, kDimensionLife)));
        if (colour) {
            // Alpha travels separately and the render premultiplies, so Cd is unpremultiplied.
            const float a = rgbaPixel[3];
            float cd[3] = { rgbaPixel[0], rgbaPixel[1], rgbaPixel[2] };
            if (a > 0.f) {
                for (float& c : cd) {
                    c /= a;
                }
            }
            colour->setTuple<float>(offset, std::span<const float>(cd, 3));
        }
        if (alpha) {
            alpha->set<float>(offset, rgbaPixel[3]);
        }
        if (velocity) {
            double vel[3];
            for (int c = 0; c < 3; ++c) {
                vel[c] = params.initialVelocity[c] + params.velocityVariance[c] * (2. * random(n, kDimensionVelocity + (std::uint64_t)c) - 1.);
            }
            if (withVectors) {
                vel[0] += (double)vectors->at(x, y, 0) * rgba.pixelAspect * vectorScale;
                vel[1] += (double)vectors->at(x, y, 1) * vectorScale;
            }
            const float vf[3] = { (float)vel[0], (float)vel[1], step.planar ? 0.f : (float)vel[2] };
            velocity->setTuple<float>(offset, std::span<const float>(vf, 3));
        }
    }

    GeoParticleBirth::finish(particles, step, carry, nextId + born);
    out.born = born;

    return true;
} // particleEmitImageBirth

ParticleEmitImage::ParticleEmitImage(NodePtr node)
    : NativeEffectBase(node)
{
}

ParticleEmitImage::~ParticleEmitImage()
{
}

const NodeSpec*
ParticleEmitImage::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleEmitImage::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr emitFrom = createKnob<KnobChoice>(tr("Emit From").toStdString());
    emitFrom->setName(kParticleEmitImageParamEmitFrom);
    emitFrom->setHintToolTip(tr("The value of a pixel that decides how many particles it gives birth to.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("alpha", tr("Alpha").toStdString(),
                                       tr("The pixel's alpha.").toStdString()));
        options.push_back(ChoiceOption("luminance", tr("Luminance").toStdString(),
                                       tr("The pixel's luminance, 0.2126 R + 0.7152 G + 0.0722 B.").toStdString()));
        emitFrom->populateChoices(options);
    }
    emitFrom->setDefaultValue((int)eParticleEmitImageEmitFromAlpha);
    emitFrom->setAnimationEnabled(false);
    page->addKnob(emitFrom);
    _emitFrom = emitFrom;

    KnobDoublePtr threshold = createKnob<KnobDouble>(tr("Threshold").toStdString());
    threshold->setName(kParticleEmitImageParamThreshold);
    threshold->setHintToolTip(tr("Only pixels whose value is above this give birth. Above it, a pixel gives birth to "
                                 "as many particles as its value in proportion: twice the value, twice the particles.")
                                  .toStdString());
    threshold->setDefaultValue(0.);
    threshold->setDisplayMinimum(0.);
    threshold->setDisplayMaximum(1.);
    page->addKnob(threshold);
    _threshold = threshold;

    KnobDoublePtr birthRate = createKnob<KnobDouble>(tr("Birth Rate").toStdString());
    birthRate->setName(kParticleEmitImageParamBirthRate);
    birthRate->setHintToolTip(tr("Particles born per second over the whole image. It can be animated; the fraction of a "
                                 "particle each substep leaves over is carried to the next, so the count over a "
                                 "simulation is exact.")
                                  .toStdString());
    birthRate->setDefaultValue(1000.);
    birthRate->setMinimum(0.);
    birthRate->setDisplayMinimum(0.);
    birthRate->setDisplayMaximum(100000.);
    page->addKnob(birthRate);
    _birthRate = birthRate;

    KnobIntPtr impulseCount = createKnob<KnobInt>(tr("Impulse Count").toStdString());
    impulseCount->setName(kParticleEmitImageParamImpulseCount);
    impulseCount->setHintToolTip(tr("Particles born at once on the first substep of every frame, besides Birth Rate. "
                                    "Animate it to give birth to bursts on chosen frames.")
                                     .toStdString());
    impulseCount->setDefaultValue(0);
    impulseCount->setMinimum(0);
    impulseCount->setDisplayMinimum(0);
    impulseCount->setDisplayMaximum(10000);
    page->addKnob(impulseCount);
    _impulseCount = impulseCount;

    KnobIntPtr seed = createKnob<KnobInt>(tr("Seed").toStdString());
    seed->setName(kParticleEmitImageParamSeed);
    seed->setHintToolTip(tr("Changes where particles are born and their random variations. The same seed always "
                            "gives the same particles.")
                             .toStdString());
    seed->setDefaultValue(0);
    page->addKnob(seed);
    _seed = seed;

    KnobDoublePtr life = createKnob<KnobDouble>(tr("Life").toStdString());
    life->setName(kParticleEmitImageParamLife);
    life->setHintToolTip(tr("Seconds each particle lives, written to its life attribute.").toStdString());
    life->setDefaultValue(100.);
    life->setMinimum(0.);
    life->setDisplayMinimum(0.);
    life->setDisplayMaximum(10.);
    page->addKnob(life);
    _life = life;

    KnobDoublePtr lifeVariance = createKnob<KnobDouble>(tr("Life Variance").toStdString());
    lifeVariance->setName(kParticleEmitImageParamLifeVariance);
    lifeVariance->setHintToolTip(tr("Each particle's life is Life plus or minus up to this many seconds, at random, "
                                    "and never below zero.")
                                     .toStdString());
    lifeVariance->setDefaultValue(0.);
    lifeVariance->setMinimum(0.);
    lifeVariance->setDisplayMinimum(0.);
    lifeVariance->setDisplayMaximum(10.);
    page->addKnob(lifeVariance);
    _lifeVariance = lifeVariance;

    KnobDoublePtr initialVelocity = createKnob<KnobDouble>(tr("Initial Velocity").toStdString(), 3);
    initialVelocity->setName(kParticleEmitImageParamInitialVelocity);
    initialVelocity->setHintToolTip(tr("The velocity v each particle is born with, in canonical units (pixels) per "
                                       "second.")
                                        .toStdString());
    const ParticleEmitImageParams defaults;
    for (int i = 0; i < 3; ++i) {
        initialVelocity->setDefaultValue(defaults.initialVelocity[i], i);
        initialVelocity->setDisplayMinimum(-500., i);
        initialVelocity->setDisplayMaximum(500., i);
    }
    page->addKnob(initialVelocity);
    _initialVelocity = initialVelocity;

    KnobDoublePtr velocityVariance = createKnob<KnobDouble>(tr("Velocity Variance").toStdString(), 3);
    velocityVariance->setName(kParticleEmitImageParamVelocityVariance);
    velocityVariance->setHintToolTip(tr("Each component of a particle's initial velocity varies by up to this much either "
                                        "way, at random.")
                                         .toStdString());
    for (int i = 0; i < 3; ++i) {
        velocityVariance->setDefaultValue(0., i);
        velocityVariance->setMinimum(0., i);
        velocityVariance->setDisplayMinimum(0., i);
        velocityVariance->setDisplayMaximum(100., i);
    }
    page->addKnob(velocityVariance);
    _velocityVariance = velocityVariance;

    KnobLayerSelectPtr velocityLayer = createKnob<KnobLayerSelect>(tr("Velocity Layer").toStdString());
    velocityLayer->setName(kParticleEmitImageParamVelocityLayer);
    velocityLayer->setHintToolTip(tr("A layer of the image, such as forward, whose first two channels are added to each "
                                     "particle's initial velocity, read at its pixel as pixels per frame. None adds "
                                     "nothing; a layer the image no longer has is an error.")
                                      .toStdString());
    velocityLayer->setWithChannelButtons(false);
    velocityLayer->setAllowNone(true);
    velocityLayer->setAnimationEnabled(false);
    velocityLayer->setDefaultValue(velocityLayer->encode(std::string(), std::vector<std::string>()));
    page->addKnob(velocityLayer);
    _velocityLayer = velocityLayer;

    KnobDoublePtr velocityScale = createKnob<KnobDouble>(tr("Velocity Scale").toStdString());
    velocityScale->setName(kParticleEmitImageParamVelocityScale);
    velocityScale->setHintToolTip(tr("Multiplies the velocity taken from Velocity Layer.").toStdString());
    velocityScale->setDefaultValue(1.);
    velocityScale->setDisplayMinimum(0.);
    velocityScale->setDisplayMaximum(2.);
    page->addKnob(velocityScale);
    _velocityScale = velocityScale;

    KnobBoolPtr writeAlpha = createKnob<KnobBool>(tr("Write Alpha").toStdString());
    writeAlpha->setName(kParticleEmitImageParamWriteAlpha);
    writeAlpha->setHintToolTip(tr("Writes the pixel's alpha to each particle's Alpha attribute, besides its RGB to Cd.")
                                   .toStdString());
    writeAlpha->setDefaultValue(true);
    writeAlpha->setAnimationEnabled(false);
    page->addKnob(writeAlpha);
    _writeAlpha = writeAlpha;

    if (const NodePtr node = getNode()) {
        node->declareLayerKnob(velocityLayer, 1, LayerKnobSpec::eRoleInputBound);
    }
} // ParticleEmitImage::initializeKnobs

ParticleEmitImageParams
ParticleEmitImage::readParams(double time,
                              ViewIdx view) const
{
    ParticleEmitImageParams p;

    if (const KnobChoicePtr emitFrom = _emitFrom.lock()) {
        p.emitFrom = (emitFrom->getValueAtTime(time, 0, view) == (int)eParticleEmitImageEmitFromLuminance) ? eParticleEmitImageEmitFromLuminance
                                                                                                           : eParticleEmitImageEmitFromAlpha;
    }
    if (const KnobDoublePtr threshold = _threshold.lock()) {
        p.threshold = threshold->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr birthRate = _birthRate.lock()) {
        p.birthRate = birthRate->getValueAtTime(time, 0, view);
    }
    if (const KnobIntPtr impulseCount = _impulseCount.lock()) {
        p.impulseCount = impulseCount->getValueAtTime(time, 0, view);
    }
    if (const KnobIntPtr seed = _seed.lock()) {
        p.seed = seed->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr life = _life.lock()) {
        p.life = life->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr lifeVariance = _lifeVariance.lock()) {
        p.lifeVariance = lifeVariance->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr initialVelocity = _initialVelocity.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.initialVelocity[i] = initialVelocity->getValueAtTime(time, i, view);
        }
    }
    if (const KnobDoublePtr velocityVariance = _velocityVariance.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.velocityVariance[i] = velocityVariance->getValueAtTime(time, i, view);
        }
    }
    if (const KnobLayerSelectPtr velocityLayer = _velocityLayer.lock()) {
        p.velocityLayer = velocityLayer->getLayer();
        if (p.velocityLayer == kNatronLayerSelectAll) {
            p.velocityLayer.clear();
        }
    }
    if (const KnobDoublePtr velocityScale = _velocityScale.lock()) {
        p.velocityScale = velocityScale->getValueAtTime(time, 0, view);
    }
    if (const KnobBoolPtr writeAlpha = _writeAlpha.lock()) {
        p.writeAlpha = writeAlpha->getValueAtTime(time, 0, view);
    }

    return p;
} // ParticleEmitImage::readParams

RenderContextReadSet
ParticleEmitImage::getExtraContextReads() const
{
    RenderContextReadSet reads;

    GeoParticleBirth::addContextReads(&reads);

    return reads;
}

void
ParticleEmitImage::appendNodeContentHash(ContentHasher& h) const
{
    // The full name tells emitters apart and names the detail attribute of the birth carry. The
    // enclosing solver's space flattens births; ParticleSolverEnd::appendExtraHashDependents()
    // makes this node hash again when it changes.
    h.appendString(getFullyQualifiedName());
    h.appendBool(ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D);
}

void
ParticleEmitImage::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    if (const NodePtr node = getNode()) {
        node->markHashDirty();
    }
}

StatusEnum
ParticleEmitImage::getPreferredMetadataAt(double /*time*/,
                                          ViewIdx /*view*/,
                                          NodeMetadata& metadata)
{
    // The image may change from frame to frame, and nothing else tells the geometry so.
    if (getInput(1)) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

bool
ParticleEmitImage::fetchImages(double time,
                               ViewIdx view,
                               const std::string& velocityLayer,
                               const AbortableRenderInfoPtr& abortInfo,
                               GeoImageSampler* rgba,
                               GeoImageSampler* vectors,
                               bool* haveVectors,
                               std::string* errorMessage)
{
    *haveVectors = false;
    const EffectInstancePtr input = getInput(1);
    const NodePtr node = resolveDisabledNode(input ? input->getNode() : NodePtr(), time);
    if (!node) {
        *errorMessage = tr("ParticleEmitImage needs an image on its Image input.").toStdString();

        return false;
    }
    std::list<ImageLayerDesc> layers;
    const ImageLayerDesc* layer = nullptr;
    if (!velocityLayer.empty()) {
        getPresentLayers(time, view, 1, &layers);
        for (const ImageLayerDesc& present : layers) {
            if ((present.getLayerID() == velocityLayer) || (present.getUserFacingLabel() == velocityLayer)) {
                layer = &present;
                break;
            }
        }
        if (!layer || (layer->getNumComponents() < 2)) {
            *errorMessage = node->getFullyQualifiedName() + " has no layer " + velocityLayer + " of two channels or more";

            return false;
        }
    }
    // A render resets the render state of the thread it runs on, and this one is in the middle
    // of the geometry render.
    const auto isAborted = [&abortInfo]() {
        return abortInfo && abortInfo->isAborted();
    };
    const std::string abortMessage = "ParticleEmitImage: aborted.";
    if (isAborted()) {
        *errorMessage = abortMessage;

        return false;
    }
    const bool fetched = geoRunOnOwnThread([&](std::string* failure) {
        if (!geoRenderImage(node, time, view, ImageLayerDesc::getRGBAComponents(), "give birth from", rgba, failure, abortInfo)) {
            return false;
        }
        if (layer) {
            if (isAborted()) {
                return false;
            }
            if (!geoRenderImage(node, time, view, *layer, "read velocity from", vectors, failure, abortInfo)) {
                return false;
            }
            *haveVectors = true;
        }

        return true;
    },
                                           errorMessage);
    if (!fetched && isAborted()) {
        *errorMessage = abortMessage;
    }

    return fetched;
} // ParticleEmitImage::fetchImages

StatusEnum
ParticleEmitImage::renderGeometry(const GeoRenderActionArgs& args,
                                  GeoDetailConstPtr* outputDetail,
                                  std::string* errorMessage)
{
    const ParticleEmitImageParams params = readParams(args.time, args.view);

    // Outside a particle solver a step is a frame, the frame at the time rendered.
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;
    const RenderContextPtr context = getCurrentRenderContext();
    GeoParticleBirthStep step = GeoParticleBirth::stepFromContext(getFullyQualifiedName(), args.time, fps, context.get());
    step.planar = ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D;

    // The birth loops run on the render thread; the render's abort info is also read in case
    // the stop comes from elsewhere.
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();

    // A substep that gives birth to nothing needs no image; the stream is still built, to carry
    // the fraction of a particle on.
    const GeoDetailConstPtr input = args.getInputDetail(0);
    GeoIndex births = 0;
    if (input) {
        births = GeoParticleBirth::count(*input, step, params.birthRate, params.impulseCount, nullptr);
    } else {
        const GeoDetailBuilder empty;
        births = GeoParticleBirth::count(empty.detail(), step, params.birthRate, params.impulseCount, nullptr);
    }
    GeoImageSampler rgba;
    GeoImageSampler vectors;
    bool haveVectors = false;
    if (births > 0) {
        std::string error;
        if (!fetchImages(args.time, args.view, params.velocityLayer, render, &rgba, &vectors, &haveVectors, &error)) {
            if (errorMessage) {
                *errorMessage = error;
            }

            return eStatusFailed;
        }
    }
    const QThread* const renderThread = QThread::currentThread();
    std::atomic<bool> stopped { false };
    const std::function<bool()> isAborted = [this, render, renderThread, &stopped]() {
        if (stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        const bool stop = (render && render->isAborted()) || (QThread::currentThread() == renderThread && aborted());
        if (stop) {
            stopped.store(true, std::memory_order_relaxed);
        }

        return stop;
    };

    ParticleEmitImageResult result;
    const GeoBuildFunc birth = [&](GeoDetailBuilder& particles,
                                   std::string* error) {
        try {
            return particleEmitImageBirth(particles, rgba, haveVectors ? &vectors : nullptr, params, step, fps, &result, error, isAborted) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            *error = std::string("ParticleEmitImage: ") + e.what();

            return eStatusFailed;
        }
    };
    // With nothing on Particles the node starts a stream of its own.
    const StatusEnum status = input ? renderGeometryFromInput(args, 0, birth, outputDetail, errorMessage)
                                    : renderGeometryGenerator(birth, outputDetail, errorMessage);
    if ((status == eStatusOK) && !result.info.empty()) {
        if (const NodePtr infoNode = getNode()) {
            infoNode->setQuietInfoMessage(result.info);
        }
    } else {
        clearPersistentMessage(false);
    }

    return status;
} // ParticleEmitImage::renderGeometry

bool
ParticleEmitImage::gpuEmit(GeoDetailBuilder& particles,
                           const ParticleGpuEmitArgs& args,
                           std::string* error)
{
    const ParticleEmitImageParams params = readParams(args.time, args.view);
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;
    GeoParticleBirthStep step = GeoParticleBirth::stepFromContext(getFullyQualifiedName(), args.time, fps, args.context.get());
    step.planar = ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D;

    const GeoIndex births = GeoParticleBirth::count(particles.detail(), step, params.birthRate, params.impulseCount, nullptr);
    GeoImageSampler rgba;
    GeoImageSampler vectors;
    bool haveVectors = false;
    if ((births > 0) && !fetchImages(args.time, args.view, params.velocityLayer, args.abortInfo, &rgba, &vectors, &haveVectors, error)) {
        return false;
    }

    ParticleEmitImageResult result;
    bool born = false;
    try {
        born = particleEmitImageBirth(particles, rgba, haveVectors ? &vectors : nullptr, params, step, fps, &result, error, args.aborted);
    } catch (const std::exception& e) {
        *error = std::string("ParticleEmitImage: ") + e.what();
    }
    if (born && !result.info.empty()) {
        if (const NodePtr infoNode = getNode()) {
            infoNode->setQuietInfoMessage(result.info);
        }
    } else {
        clearPersistentMessage(false);
    }

    return born;
} // ParticleEmitImage::gpuEmit

NATRON_NAMESPACE_EXIT
