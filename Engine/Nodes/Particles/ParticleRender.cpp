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

#include "ParticleRender.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace {
// Particles per task of the binning passes.
const std::size_t kBinBlock = 16384;

// Pixels are drawn in a space of square pixels at the render scale: canonical coordinates times
// the scale, where pixel (i, j) has its centre at ((i + 0.5) * par, j + 0.5).
struct Footprint {
    bool valid = false;
    double radius = 0.;
    double support = 0.;
    double sigma2 = 0.;
    double peak = 0.;
    // Centres at the first and last motion blur samples.
    double x0 = 0.;
    double y0 = 0.;
    double x1 = 0.;
    double y1 = 0.;
};

int
sampleCount(const ParticleRenderParams& params)
{
    return std::max(1, params.motionBlurSamples);
}

double
sampleTime(const ParticleRenderParams& params,
           int sample,
           int samples)
{
    if (samples <= 1) {
        return 0.;
    }

    return params.shutterOpen + (params.shutterClose - params.shutterOpen) * ((double)sample + 0.5) / (double)samples;
}

void
sampleCentre(const ParticleRenderParticle& p,
             const ParticleRenderParams& params,
             double time,
             double* x,
             double* y)
{
    const double seconds = (params.fps > 0.) ? time / params.fps : 0.;
    *x = (p.x + p.vx * seconds) * params.scaleX;
    *y = (p.y + p.vy * seconds) * params.scaleY;
}

enum FootprintKindEnum {
    eFootprintDisc = 0,
    eFootprintGaussian,
    eFootprintSprite,
    // What binning reserves: enough for any of the others.
    eFootprintBound,
};

Footprint
footprintOf(const ParticleRenderParticle& p,
            const ParticleRenderParams& params,
            FootprintKindEnum kind)
{
    Footprint f;
    const double radius = (double)p.radius * params.scaleX;

    if (!(radius > 0.) || !std::isfinite(radius) || !(p.alpha > 0.f) || !std::isfinite(p.alpha)) {
        return f;
    }
    f.radius = radius;
    // The gaussian is widened by half a pixel and lowered to match, so that one smaller than a
    // pixel still lands with the energy of its size instead of falling between pixel centres.
    const double s0 = radius / 3.;
    f.sigma2 = s0 * s0 + 0.25;
    f.peak = s0 * s0 / f.sigma2;
    switch (kind) {
    case eFootprintDisc:
        f.support = radius + 0.5;
        break;
    case eFootprintGaussian:
        f.support = 3. * std::sqrt(f.sigma2);
        break;
    case eFootprintSprite:
        f.support = radius * std::sqrt(2.) + 1.;
        break;
    case eFootprintBound:
        f.support = std::max(radius * std::sqrt(2.) + 1., radius + 1.5);
        break;
    }
    const int samples = sampleCount(params);
    sampleCentre(p, params, sampleTime(params, 0, samples), &f.x0, &f.y0);
    sampleCentre(p, params, sampleTime(params, samples - 1, samples), &f.x1, &f.y1);
    f.valid = std::isfinite(f.x0) && std::isfinite(f.y0) && std::isfinite(f.x1) && std::isfinite(f.y1);

    return f;
}

// The pixels whose centre lies within support of the centres from (minX, minY) to (maxX, maxY),
// inside clip.
bool
pixelsWithin(double minX,
             double maxX,
             double minY,
             double maxY,
             double support,
             double par,
             const RectI& clip,
             RectI* out)
{
    const double x1 = std::max(std::ceil((minX - support) / par - 0.5), (double)clip.x1);
    const double x2 = std::min(std::floor((maxX + support) / par - 0.5) + 1., (double)clip.x2);
    const double y1 = std::max(std::ceil(minY - support - 0.5), (double)clip.y1);
    const double y2 = std::min(std::floor(maxY + support - 0.5) + 1., (double)clip.y2);

    if (!(x1 < x2) || !(y1 < y2)) {
        return false;
    }
    *out = RectI((int)x1, (int)y1, (int)x2, (int)y2);

    return true;
}

bool
footprintPixels(const Footprint& f,
                double par,
                const RectI& clip,
                RectI* out)
{
    return f.valid && pixelsWithin(std::min(f.x0, f.x1), std::max(f.x0, f.x1), std::min(f.y0, f.y1), std::max(f.y0, f.y1), f.support, par, clip, out);
}

bool
isSpriteUsable(const GeoImageSampler* sprite)
{
    return sprite && sprite->valid() && (sprite->width > 0) && (sprite->height > 0) && ((sprite->channels == 1) || (sprite->channels == 3) || (sprite->channels == 4));
}

// RGBA of the sprite at (u, v), 0 outside it. One channel is alpha with matching grey colour.
void
spriteTexel(const GeoImageSampler& sprite,
            double u,
            double v,
            float rgba[4])
{
    if ((u < 0.) || (u > 1.) || (v < 0.) || (v > 1.)) {
        rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0.f;

        return;
    }
    if (sprite.channels == 1) {
        rgba[0] = rgba[1] = rgba[2] = rgba[3] = (float)sprite.sample(u, v, 0);

        return;
    }
    for (int c = 0; c < 3; ++c) {
        rgba[c] = (float)sprite.sample(u, v, c);
    }
    rgba[3] = (sprite.channels == 4) ? (float)sprite.sample(u, v, 3) : 1.f;
}

struct TileDrawer {
    const ParticleRenderParams& params;
    const GeoImageSampler* sprite;
    const ParticleRenderTarget& target;
    RectI tile;
    std::vector<float> scratch;

    float* scratchAt(int x,
                     int y)
    {
        return &scratch[((std::size_t)(y - tile.y1) * (std::size_t)tile.width() + (std::size_t)(x - tile.x1)) * 4];
    }

    float* targetAt(int x,
                    int y) const
    {
        return target.pixels + ((std::size_t)(y - target.bounds.y1) * (std::size_t)target.bounds.width() + (std::size_t)(x - target.bounds.x1)) * (std::size_t)target.nComps;
    }

    void clear()
    {
        for (int y = tile.y1; y < tile.y2; ++y) {
            std::fill(targetAt(tile.x1, y), targetAt(tile.x1, y) + (std::size_t)tile.width() * (std::size_t)target.nComps, 0.f);
        }
    }

    void draw(const ParticleRenderParticle& p)
    {
        const FootprintKindEnum kind = sprite ? eFootprintSprite : ((params.shape == eParticleRenderShapeGaussian) ? eFootprintGaussian : eFootprintDisc);
        const Footprint f = footprintOf(p, params, kind);
        const double par = params.pixelAspect;
        RectI box;

        if (!footprintPixels(f, par, tile, &box)) {
            return;
        }
        for (int y = box.y1; y < box.y2; ++y) {
            std::fill(scratchAt(box.x1, y), scratchAt(box.x1, y) + (std::size_t)box.width() * 4, 0.f);
        }

        const int samples = sampleCount(params);
        const float weight = 1.f / (float)samples;
        const float premult[3] = { p.colour[0] * p.alpha, p.colour[1] * p.alpha, p.colour[2] * p.alpha };
        const double angle = (double)p.angle * M_PI / 180.;
        const double cosA = std::cos(angle);
        const double sinA = std::sin(angle);
        double fitX = 0.;
        double fitY = 0.;
        if (sprite) {
            // The sprite's longer side spans the diameter.
            const double fit = (double)std::max(sprite->width, sprite->height) / (2. * f.radius);
            fitX = fit / (double)sprite->width;
            fitY = fit / (double)sprite->height;
        }
        const double support2 = f.support * f.support;

        for (int s = 0; s < samples; ++s) {
            double cx = 0.;
            double cy = 0.;
            sampleCentre(p, params, sampleTime(params, s, samples), &cx, &cy);
            RectI sub;
            if (!pixelsWithin(cx, cx, cy, cy, f.support, par, box, &sub)) {
                continue;
            }
            for (int y = sub.y1; y < sub.y2; ++y) {
                const double dy = (double)y + 0.5 - cy;
                float* out = scratchAt(sub.x1, y);
                for (int x = sub.x1; x < sub.x2; ++x, out += 4) {
                    const double dx = ((double)x + 0.5) * par - cx;
                    if (sprite) {
                        const double ru = dx * cosA + dy * sinA;
                        const double rv = -dx * sinA + dy * cosA;
                        float texel[4];
                        spriteTexel(*sprite, 0.5 + ru * fitX, 0.5 + rv * fitY, texel);
                        for (int c = 0; c < 3; ++c) {
                            out[c] += texel[c] * premult[c] * weight;
                        }
                        out[3] += texel[3] * p.alpha * weight;
                        continue;
                    }
                    const double d2 = dx * dx + dy * dy;
                    if (d2 > support2) {
                        continue;
                    }
                    double coverage;
                    if (kind == eFootprintGaussian) {
                        coverage = f.peak * std::exp(-0.5 * d2 / f.sigma2);
                    } else {
                        coverage = std::clamp(f.radius + 0.5 - std::sqrt(d2), 0., 1.);
                    }
                    const float w = (float)coverage * weight;
                    for (int c = 0; c < 3; ++c) {
                        out[c] += premult[c] * w;
                    }
                    out[3] += p.alpha * w;
                }
            }
        }

        const bool over = (params.blend == eParticleRenderBlendOver);
        const int nComps = target.nComps;
        for (int y = box.y1; y < box.y2; ++y) {
            const float* src = scratchAt(box.x1, y);
            float* dst = targetAt(box.x1, y);
            for (int x = box.x1; x < box.x2; ++x, src += 4, dst += nComps) {
                const float keep = over ? (1.f - src[3]) : 1.f;
                for (int c = 0; c < nComps; ++c) {
                    const float value = src[(nComps == 1) ? 3 : c];
                    dst[c] = value + dst[c] * keep;
                }
            }
        }
    }
};
} // namespace

RectI
ParticleRenderBins::tileRect(int tile) const
{
    const int tx = tile % std::max(1, tilesX);
    const int ty = tile / std::max(1, tilesX);
    const int x1 = area.x1 + tx * kTileSize;
    const int y1 = area.y1 + ty * kTileSize;

    return RectI(x1, y1, std::min(x1 + kTileSize, area.x2), std::min(y1 + kTileSize, area.y2));
}

bool
particleRenderBin(const std::vector<ParticleRenderParticle>& particles,
                  const ParticleRenderParams& params,
                  const RectI& area,
                  ParticleRenderBins* bins,
                  RenderCancellation& cancel,
                  int maxThreads)
{
    bins->area = area;
    bins->tilesX = area.isNull() ? 0 : (area.width() + ParticleRenderBins::kTileSize - 1) / ParticleRenderBins::kTileSize;
    bins->tilesY = area.isNull() ? 0 : (area.height() + ParticleRenderBins::kTileSize - 1) / ParticleRenderBins::kTileSize;
    const int tileCount = bins->tilesX * bins->tilesY;
    bins->offsets.assign((std::size_t)tileCount + 1, 0);
    bins->indices.clear();
    if ((tileCount == 0) || particles.empty()) {
        return !cancel.check();
    }

    struct TileRange {
        int x1 = 0;
        int y1 = 0;
        // Exclusive; equal to x1 for a culled particle.
        int x2 = 0;
        int y2 = 0;
    };
    const std::size_t count = particles.size();
    const int blocks = (int)((count + kBinBlock - 1) / kBinBlock);
    std::vector<TileRange> ranges(count);
    std::vector<std::atomic<std::size_t>> counts((std::size_t)tileCount);
    const int tileSize = ParticleRenderBins::kTileSize;

    parallelForCancellable(blocks, maxThreads, cancel, [&](int block) {
        const std::size_t end = std::min(count, ((std::size_t)block + 1) * kBinBlock);
        for (std::size_t i = (std::size_t)block * kBinBlock; i < end; ++i) {
            RectI pixels;
            TileRange& range = ranges[i];
            if (!footprintPixels(footprintOf(particles[i], params, eFootprintBound), params.pixelAspect, area, &pixels)) {
                continue;
            }
            range.x1 = (pixels.x1 - area.x1) / tileSize;
            range.y1 = (pixels.y1 - area.y1) / tileSize;
            range.x2 = (pixels.x2 - 1 - area.x1) / tileSize + 1;
            range.y2 = (pixels.y2 - 1 - area.y1) / tileSize + 1;
            for (int ty = range.y1; ty < range.y2; ++ty) {
                for (int tx = range.x1; tx < range.x2; ++tx) {
                    counts[(std::size_t)(ty * bins->tilesX + tx)].fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    });
    if (cancel.check()) {
        return false;
    }

    for (int t = 0; t < tileCount; ++t) {
        bins->offsets[(std::size_t)t + 1] = bins->offsets[(std::size_t)t] + counts[(std::size_t)t].load(std::memory_order_relaxed);
    }
    bins->indices.resize(bins->offsets.back());
    std::vector<std::atomic<std::size_t>> cursors((std::size_t)tileCount);
    for (int t = 0; t < tileCount; ++t) {
        cursors[(std::size_t)t].store(bins->offsets[(std::size_t)t], std::memory_order_relaxed);
    }

    parallelForCancellable(blocks, maxThreads, cancel, [&](int block) {
        const std::size_t end = std::min(count, ((std::size_t)block + 1) * kBinBlock);
        for (std::size_t i = (std::size_t)block * kBinBlock; i < end; ++i) {
            const TileRange& range = ranges[i];
            for (int ty = range.y1; ty < range.y2; ++ty) {
                for (int tx = range.x1; tx < range.x2; ++tx) {
                    const std::size_t slot = cursors[(std::size_t)(ty * bins->tilesX + tx)].fetch_add(1, std::memory_order_relaxed);
                    bins->indices[slot] = i;
                }
            }
        }
    });
    if (cancel.check()) {
        return false;
    }

    // The fill above lands in any order; sorting makes the drawing order, and so the result,
    // the same on every run.
    const bool byId = (params.blend == eParticleRenderBlendOver);
    parallelForCancellable(tileCount, maxThreads, cancel, [&](int t) {
        const auto begin = bins->indices.begin() + (std::ptrdiff_t)bins->offsets[(std::size_t)t];
        const auto end = bins->indices.begin() + (std::ptrdiff_t)bins->offsets[(std::size_t)t + 1];
        if (byId) {
            std::sort(begin, end, [&](std::size_t a, std::size_t b) {
                return (particles[a].id != particles[b].id) ? (particles[a].id < particles[b].id) : (a < b);
            });
        } else {
            std::sort(begin, end);
        }
    });

    return !cancel.check();
}

bool
particleRenderSplat(const std::vector<ParticleRenderParticle>& particles,
                    const GeoImageSampler* sprite,
                    const ParticleRenderParams& params,
                    const RectI& window,
                    const ParticleRenderTarget& target,
                    RenderCancellation& cancel,
                    int maxThreads)
{
    if (!target.pixels || (target.nComps < 1) || (target.nComps > 4)) {
        return !cancel.check();
    }
    const RectI area = window.intersect(target.bounds);
    if (area.isNull()) {
        return !cancel.check();
    }
    ParticleRenderBins bins;
    if (!particleRenderBin(particles, params, area, &bins, cancel, maxThreads)) {
        return false;
    }
    const GeoImageSampler* usedSprite = isSpriteUsable(sprite) ? sprite : nullptr;

    parallelForCancellable(bins.tilesX * bins.tilesY, maxThreads, cancel, [&](int t) {
        TileDrawer drawer { params, usedSprite, target, bins.tileRect(t), std::vector<float>() };
        drawer.scratch.assign((std::size_t)drawer.tile.width() * (std::size_t)drawer.tile.height() * 4, 0.f);
        drawer.clear();
        const std::size_t end = bins.offsets[(std::size_t)t + 1];
        for (std::size_t k = bins.offsets[(std::size_t)t]; k < end; ++k) {
            if (((k & 255) == 0) && cancel.check()) {
                return;
            }
            drawer.draw(particles[bins.indices[k]]);
        }
    });

    return !cancel.check();
}

namespace {
// Every point's tuple of the attribute named, as doubles by offset; empty when absent.
bool
readPointAttribute(const GeoDetail& detail,
                   const char* name,
                   std::vector<double>* values,
                   int* stride,
                   std::string* errorMessage)
{
    values->clear();
    *stride = 0;
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        return true;
    }
    if (!GeoAttribOps::requireNumeric(*attribute, errorMessage)) {
        return false;
    }
    GeoAttribOps::readAll(*attribute, *values);
    *stride = std::max(1, attribute->tupleSize());

    return true;
}
} // namespace

bool
particleRenderGather(const GeoDetail& detail,
                     std::vector<ParticleRenderParticle>* particles,
                     std::string* errorMessage)
{
    particles->clear();
    std::vector<double> pscale, colour, alpha, angle, velocity, id;
    int pscaleStride = 0;
    int colourStride = 0;
    int alphaStride = 0;
    int angleStride = 0;
    int velocityStride = 0;
    int idStride = 0;

    if (!readPointAttribute(detail, kGeoParticleAttrPscale, &pscale, &pscaleStride, errorMessage) || !readPointAttribute(detail, kParticleRenderAttrColour, &colour, &colourStride, errorMessage) || !readPointAttribute(detail, kParticleRenderAttrAlpha, &alpha, &alphaStride, errorMessage) || !readPointAttribute(detail, kParticleRenderAttrAngle, &angle, &angleStride, errorMessage) || !readPointAttribute(detail, kGeoParticleAttrVelocity, &velocity, &velocityStride, errorMessage) || !readPointAttribute(detail, kGeoParticleAttrId, &id, &idStride, errorMessage)) {
        return false;
    }
    const std::vector<std::array<double, 3>> positions = geoPointPositions(detail);

    particles->reserve((std::size_t)detail.pointCount());
    detail.pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        const std::size_t o = (std::size_t)offset;
        ParticleRenderParticle p;
        p.x = positions[o][0];
        p.y = positions[o][1];
        if (pscaleStride > 0) {
            p.radius = (float)pscale[o * (std::size_t)pscaleStride];
        }
        if (colourStride >= 3) {
            for (int c = 0; c < 3; ++c) {
                p.colour[c] = (float)colour[o * (std::size_t)colourStride + (std::size_t)c];
            }
        } else if (colourStride > 0) {
            p.colour[0] = p.colour[1] = p.colour[2] = (float)colour[o * (std::size_t)colourStride];
        }
        if (alphaStride > 0) {
            p.alpha = (float)alpha[o * (std::size_t)alphaStride];
        }
        if (angleStride > 0) {
            p.angle = (float)angle[o * (std::size_t)angleStride];
        }
        if (velocityStride >= 2) {
            p.vx = velocity[o * (std::size_t)velocityStride];
            p.vy = velocity[o * (std::size_t)velocityStride + 1];
        }
        p.id = (idStride > 0) ? (std::int64_t)std::llround(id[o * (std::size_t)idStride]) : (std::int64_t)index;
        particles->push_back(p);
    });

    return true;
}

ParticleRender::ParticleRender(NodePtr node)
    : NativeEffectBase(node)
{
}

ParticleRender::~ParticleRender()
{
}

const NodeSpec*
ParticleRender::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleRender::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    const ExtentKnobs::FormatKnobSet formatKnobs = ExtentKnobs::createFormatKnobs(this, page);
    _formatSize = formatKnobs.size;
    _formatPar = formatKnobs.par;

    KnobChoicePtr shape = createKnob<KnobChoice>(tr("Shape").toStdString());
    shape->setName(kParticleRenderParamShape);
    shape->setHintToolTip(tr("How each particle is drawn when no Sprite is connected. Its radius in pixels is its "
                             "pscale.")
                              .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("disc", tr("Disc").toStdString(),
                                       tr("A solid disc, its edge smoothed over one pixel.").toStdString()));
        options.push_back(ChoiceOption("gaussian", tr("Gaussian").toStdString(),
                                       tr("A soft spot, fading to nearly nothing at the radius.").toStdString()));
        shape->populateChoices(options);
    }
    shape->setDefaultValue((int)eParticleRenderShapeDisc);
    shape->setAnimationEnabled(false);
    page->addKnob(shape);
    _shape = shape;

    KnobChoicePtr blend = createKnob<KnobChoice>(tr("Blend").toStdString());
    blend->setName(kParticleRenderParamBlend);
    blend->setHintToolTip(tr("How overlapping particles combine.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("over", tr("Over").toStdString(),
                                       tr("Each particle is composited over the ones before it, in id order: the "
                                          "higher id is on top.")
                                           .toStdString()));
        options.push_back(ChoiceOption("additive", tr("Additive").toStdString(),
                                       tr("The particles are summed, as light adds up. A sprite's alpha holds "
                                          "nothing out.")
                                           .toStdString()));
        blend->populateChoices(options);
    }
    blend->setDefaultValue((int)eParticleRenderBlendOver);
    blend->setAnimationEnabled(false);
    page->addKnob(blend);
    _blend = blend;

    KnobIntPtr samples = createKnob<KnobInt>(tr("Motion Blur Samples").toStdString());
    samples->setName(kParticleRenderParamMotionBlurSamples);
    samples->setHintToolTip(tr("How many times each particle is drawn along its velocity v over the shutter, each "
                               "at an equal share, so motion blur spreads a particle without changing its total. "
                               "1 draws each particle once, where it is.")
                                .toStdString());
    samples->setDefaultValue(1);
    samples->setMinimum(1);
    samples->setDisplayMinimum(1);
    samples->setDisplayMaximum(64);
    page->addKnob(samples);
    _motionBlurSamples = samples;

    KnobDoublePtr shutterOpen = createKnob<KnobDouble>(tr("Shutter Open").toStdString());
    shutterOpen->setName(kParticleRenderParamShutterOpen);
    shutterOpen->setHintToolTip(tr("When the shutter opens, in frames from the rendered frame.").toStdString());
    shutterOpen->setDefaultValue(-0.25);
    shutterOpen->setDisplayMinimum(-1.);
    shutterOpen->setDisplayMaximum(1.);
    page->addKnob(shutterOpen);
    _shutterOpen = shutterOpen;

    KnobDoublePtr shutterClose = createKnob<KnobDouble>(tr("Shutter Close").toStdString());
    shutterClose->setName(kParticleRenderParamShutterClose);
    shutterClose->setHintToolTip(tr("When the shutter closes, in frames from the rendered frame.").toStdString());
    shutterClose->setDefaultValue(0.25);
    shutterClose->setDisplayMinimum(-1.);
    shutterClose->setDisplayMaximum(1.);
    page->addKnob(shutterClose);
    _shutterClose = shutterClose;
}

ParticleRenderParams
ParticleRender::readParams(double time,
                           ViewIdx view) const
{
    ParticleRenderParams p;

    if (const KnobChoicePtr shape = _shape.lock()) {
        p.shape = (shape->getValueAtTime(time, 0, view) == (int)eParticleRenderShapeGaussian) ? eParticleRenderShapeGaussian : eParticleRenderShapeDisc;
    }
    if (const KnobChoicePtr blend = _blend.lock()) {
        p.blend = (blend->getValueAtTime(time, 0, view) == (int)eParticleRenderBlendAdditive) ? eParticleRenderBlendAdditive : eParticleRenderBlendOver;
    }
    if (const KnobIntPtr samples = _motionBlurSamples.lock()) {
        p.motionBlurSamples = std::max(1, (int)samples->getValueAtTime(time, 0, view));
    }
    if (const KnobDoublePtr shutterOpen = _shutterOpen.lock()) {
        p.shutterOpen = shutterOpen->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr shutterClose = _shutterClose.lock()) {
        p.shutterClose = shutterClose->getValueAtTime(time, 0, view);
    }
    p.fps = projectFps();
    int width = 0;
    int height = 0;
    double par = 1.;
    if (getFormat(time, view, &width, &height, &par) && (par > 0.)) {
        p.pixelAspect = par;
    }

    return p;
}

double
ParticleRender::projectFps() const
{
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;

    return (fps > 0.) ? fps : 24.;
}

void
ParticleRender::appendNodeContentHash(ContentHasher& h) const
{
    // v is per second and the shutter in frames.
    h.appendDouble(projectFps());
}

bool
ParticleRender::getFormat(double time,
                          ViewIdx view,
                          int* width,
                          int* height,
                          double* par) const
{
    KnobIntPtr size = _formatSize.lock();
    KnobDoublePtr parKnob = _formatPar.lock();

    if (!size || !parKnob) {
        return false;
    }
    *width = std::max(0, (int)size->getValueAtTime(time, 0, view));
    *height = std::max(0, (int)size->getValueAtTime(time, 1, view));
    *par = parKnob->getValueAtTime(time, 0, view);

    return true;
}

void
ParticleRender::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

StatusEnum
ParticleRender::getRegionOfDefinition(U64 /*hash*/,
                                      double time,
                                      const RenderScale& /*scale*/,
                                      ViewIdx view,
                                      RectD* rod)
{
    int width = 0;
    int height = 0;
    double par = 1.;

    if (!getFormat(time, view, &width, &height, &par)) {
        return eStatusReplyDefault;
    }
    *rod = RectD(0., 0., width * par, height);

    return eStatusOK;
}

StatusEnum
ParticleRender::getPreferredMetadataAt(double time,
                                       ViewIdx view,
                                       NodeMetadata& metadata)
{
    int width = 0;
    int height = 0;
    double par = 1.;

    if (!getFormat(time, view, &width, &height, &par)) {
        return eStatusFailed;
    }
    metadata.setBitDepth(-1, eImageBitDepthFloat);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setNComps(-1, 4);
    // The particles may move on any frame, and nothing else tells the image so.
    metadata.setIsFrameVarying(true);
    metadata.setOutputFormat(RectI(0, 0, width, height));
    metadata.setPixelAspectRatio(-1, par);

    return eStatusOK;
}

// The Particles and Camera inputs are evaluated by render() itself, not pulled as images.
FramesNeededMap
ParticleRender::getFramesNeeded(double time,
                                ViewIdx view)
{
    FramesNeededMap frames = EffectInstance::getFramesNeeded(time, view);

    frames.erase(kInputParticles);
    frames.erase(kInputCamera);

    return frames;
}

void
ParticleRender::getRegionsOfInterest(double time,
                                     const RenderScale& scale,
                                     const RectD& /*outputRoD*/,
                                     const RectD& /*renderWindow*/,
                                     ViewIdx view,
                                     RoIMap* ret)
{
    EffectInstancePtr sprite = getInput(kInputSprite);
    if (!sprite) {
        return;
    }
    // Every particle draws the whole sprite, wherever the window is.
    RectD rod;
    bool isProjectFormat = false;
    if (sprite->getRegionOfDefinition_public(sprite->getRenderHash(), time, scale, view, &rod, &isProjectFormat) != eStatusOK) {
        return;
    }
    RoIMap::iterator found = ret->find(sprite);
    if (found != ret->end()) {
        found->second.merge(rod);
    } else {
        ret->insert(std::make_pair(sprite, rod));
    }
}

void
ParticleRender::getComponentsNeededAndProduced(double time,
                                               ViewIdx view,
                                               EffectInstance::ComponentsNeededMap* comps,
                                               double* passThroughTime,
                                               int* passThroughView,
                                               int* passThroughInputNb)
{
    EffectInstance::getComponentsNeededAndProduced(time, view, comps, passThroughTime, passThroughView, passThroughInputNb);
    comps->erase(kInputParticles);
    comps->erase(kInputCamera);
    std::list<ImageLayerDesc>& produced = (*comps)[-1];
    produced.clear();
    produced.push_back(ImageLayerDesc::getRGBAComponents());
}

bool
ParticleRender::fetchSprite(const RenderActionArgs& args,
                            GeoImageSampler* sprite,
                            bool* haveSprite)
{
    *haveSprite = false;
    if (!getInput(kInputSprite)) {
        return true;
    }
    RectI roi;
    const ImagePtr image = getImage(kInputSprite, args.time, args.mappedScale, args.view, NULL, NULL, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
    if (!image) {
        return !aborted();
    }
    if (image->getBitDepth() != eImageBitDepthFloat) {
        return false;
    }
    const RectI bounds = image->getBounds();
    const int nComps = (int)image->getComponentsCount();
    if (bounds.isNull() || ((nComps != 1) && (nComps != 3) && (nComps != 4))) {
        return true;
    }
    sprite->width = bounds.width();
    sprite->height = bounds.height();
    sprite->channels = nComps;
    sprite->originX = bounds.x1;
    sprite->originY = bounds.y1;
    const std::size_t rowFloats = (std::size_t)bounds.width() * (std::size_t)nComps;
    sprite->values.resize(rowFloats * (std::size_t)bounds.height());
    Image::ReadAccess access(image.get());
    for (int y = 0; y < bounds.height(); ++y) {
        const float* row = (const float*)access.pixelAt(bounds.x1, bounds.y1 + y);
        std::copy(row, row + rowFloats, sprite->values.begin() + (std::ptrdiff_t)(rowFloats * (std::size_t)y));
    }
    *haveSprite = true;

    return true;
}

StatusEnum
ParticleRender::render(const RenderActionArgs& args)
{
    std::vector<ParticleRenderParticle> particles;
    const EffectInstancePtr input = getInput(kInputParticles);

    if (input && input->producesGeometryData()) {
        GeoDetailConstPtr detail;
        std::string error;
        RenderRoIRetCode code = eRenderRoIRetCodeFailed;
        {
            // The geometry renders under the context this node requests it under, as an image input does.
            InputContextArgs inputContext(this, input, kInputParticles, args.time, args.view);
            inputContext.install();
            takeLastPullFresh();
            code = input->evaluateGeometry(EvaluateGeometryArgs(args.time, args.view, args.byPassCache), &detail, &error);
            if (takeLastPullFresh()) {
                getNode()->noteInputExecution(kInputParticles);
            }
        }
        if (code == eRenderRoIRetCodeAborted) {
            return eStatusFailed;
        }
        if (code != eRenderRoIRetCodeOk) {
            setPersistentMessage(eMessageTypeError, error.empty() ? tr("The particles could not be evaluated.").toStdString() : error);

            return eStatusFailed;
        }
        if (detail && !particleRenderGather(*detail, &particles, &error)) {
            setPersistentMessage(eMessageTypeError, error);

            return eStatusFailed;
        }
    }

    GeoImageSampler sprite;
    bool haveSprite = false;
    if (!fetchSprite(args, &sprite, &haveSprite)) {
        if (!aborted()) {
            setPersistentMessage(eMessageTypeError, tr("The Sprite image could not be read.").toStdString());
        }

        return eStatusFailed;
    }

    ParticleRenderParams params = readParams(args.time, args.view);
    params.scaleX = args.mappedScale.x;
    params.scaleY = args.mappedScale.y;
    RenderCancellation cancel(this);
    const int threads = appPTR->getNCPUsAvailableForEffect();
    const std::vector<ParticleRenderParticle> none;

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& image = it->second;
        if (!image) {
            continue;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const RectI bounds = image->getBounds();
        Image::WriteAccess access(image.get());
        ParticleRenderTarget target;
        target.pixels = bounds.isNull() ? nullptr : (float*)access.pixelAt(bounds.x1, bounds.y1);
        target.bounds = bounds;
        target.nComps = (int)image->getComponentsCount();
        // Only the colour plane has particles; any other comes out black.
        const std::vector<ParticleRenderParticle>& drawn = it->first.isColorLayer() ? particles : none;
        if (!particleRenderSplat(drawn, haveSprite ? &sprite : nullptr, params, args.roi, target, cancel, threads)) {
            return eStatusFailed;
        }
    }
    clearPersistentMessage(false);

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
