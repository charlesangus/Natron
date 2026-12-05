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
#include <functional>
#include <span>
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
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"
#include "Engine/ScenePayload.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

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
    // The box of the centres of the motion blur samples.
    double minX = 0.;
    double maxX = 0.;
    double minY = 0.;
    double maxY = 0.;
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

double
depthOf(const ParticleRenderCamera& camera,
        double x,
        double y,
        double z)
{
    return x * camera.worldToDepth[0] + y * camera.worldToDepth[1] + z * camera.worldToDepth[2] + camera.worldToDepth[3];
}

// Where the world point lands on the frame, in canonical coordinates; false behind the camera.
bool
frameOf(const ParticleRenderCamera& camera,
        double x,
        double y,
        double z,
        double* fx,
        double* fy)
{
    if (!(depthOf(camera, x, y, z) > 0.)) {
        return false;
    }
    const std::array<double, 16>& m = camera.worldToFrame;
    double clip[4];
    for (int c = 0; c < 4; ++c) {
        clip[c] = x * m[(std::size_t)c] + y * m[(std::size_t)(4 + c)] + z * m[(std::size_t)(8 + c)] + m[(std::size_t)(12 + c)];
    }
    if (!(clip[3] > 0.)) {
        return false;
    }
    *fx = clip[0] / clip[3] * camera.frameWidth;
    *fy = clip[1] / clip[3] * camera.frameHeight;

    return std::isfinite(*fx) && std::isfinite(*fy);
}

// The centre of the sample at time, in frames from the rendered one, in the pixel space at the
// render scale; false when it is not drawn.
bool
sampleCentre(const ParticleRenderParticle& p,
             const ParticleRenderParams& params,
             double time,
             double* x,
             double* y)
{
    const double seconds = (params.fps > 0.) ? time / params.fps : 0.;

    if (params.useCamera) {
        double fx = 0.;
        double fy = 0.;
        if (!frameOf(params.camera, p.x + p.vx * seconds, p.y + p.vy * seconds, p.z + p.vz * seconds, &fx, &fy)) {
            return false;
        }
        *x = fx * params.scaleX;
        *y = fy * params.scaleY;
    } else {
        *x = (p.x + p.vx * seconds) * params.scaleX;
        *y = (p.y + p.vy * seconds) * params.scaleY;
    }

    return std::isfinite(*x) && std::isfinite(*y);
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
    const auto include = [&](int sample) {
        double x = 0.;
        double y = 0.;
        if (!sampleCentre(p, params, sampleTime(params, sample, samples), &x, &y)) {
            return;
        }
        if (!f.valid) {
            f.minX = f.maxX = x;
            f.minY = f.maxY = y;
            f.valid = true;

            return;
        }
        f.minX = std::min(f.minX, x);
        f.maxX = std::max(f.maxX, x);
        f.minY = std::min(f.minY, y);
        f.maxY = std::max(f.maxY, y);
    };
    // Without a camera the samples lie on a line, so its ends bound them; a projection bends it.
    if (params.useCamera) {
        for (int s = 0; s < samples; ++s) {
            include(s);
        }
    } else {
        include(0);
        include(samples - 1);
    }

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
    return f.valid && pixelsWithin(f.minX, f.maxX, f.minY, f.maxY, f.support, par, clip, out);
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
            // The sprite's longer side, in square pixels, spans the diameter.
            const double spritePar = (sprite->pixelAspect > 0.) ? sprite->pixelAspect : 1.;
            const double spriteWidth = (double)sprite->width * spritePar;
            const double fit = std::max(spriteWidth, (double)sprite->height) / (2. * f.radius);
            fitX = fit / spriteWidth;
            fitY = fit / (double)sprite->height;
        }
        const double support2 = f.support * f.support;

        for (int s = 0; s < samples; ++s) {
            double cx = 0.;
            double cy = 0.;
            RectI sub;
            if (!sampleCentre(p, params, sampleTime(params, s, samples), &cx, &cy) || !pixelsWithin(cx, cx, cy, cy, f.support, par, box, &sub)) {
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

bool
particleRenderCamera(const std::array<double, 16>& cameraToWorld,
                     const std::array<double, 16>& cameraToFrame,
                     double frameWidth,
                     double frameHeight,
                     ParticleRenderCamera* camera)
{
    // cameraToWorld is affine, [x y z 1] * R + t; its inverse takes (p - t) * R^-1.
    const auto r = [&](int row, int col) {
        return cameraToWorld[(std::size_t)(row * 4 + col)];
    };
    const double det = r(0, 0) * (r(1, 1) * r(2, 2) - r(1, 2) * r(2, 1)) - r(0, 1) * (r(1, 0) * r(2, 2) - r(1, 2) * r(2, 0)) + r(0, 2) * (r(1, 0) * r(2, 1) - r(1, 1) * r(2, 0));
    if (!(std::abs(det) > 0.) || !std::isfinite(det)) {
        return false;
    }
    double inverse[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const int j1 = (j + 1) % 3;
            const int j2 = (j + 2) % 3;
            const int i1 = (i + 1) % 3;
            const int i2 = (i + 2) % 3;
            inverse[i][j] = (r(j1, i1) * r(j2, i2) - r(j1, i2) * r(j2, i1)) / det;
        }
    }
    const double t[3] = { r(3, 0), r(3, 1), r(3, 2) };
    double worldToCamera[16];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            worldToCamera[i * 4 + j] = inverse[i][j];
        }
        worldToCamera[i * 4 + 3] = 0.;
    }
    for (int j = 0; j < 3; ++j) {
        worldToCamera[12 + j] = -(t[0] * inverse[0][j] + t[1] * inverse[1][j] + t[2] * inverse[2][j]);
    }
    worldToCamera[15] = 1.;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            double sum = 0.;
            for (int k = 0; k < 4; ++k) {
                sum += worldToCamera[i * 4 + k] * cameraToFrame[(std::size_t)(k * 4 + j)];
            }
            camera->worldToFrame[(std::size_t)(i * 4 + j)] = sum;
        }
    }
    // The camera looks down -Z.
    for (int i = 0; i < 4; ++i) {
        camera->worldToDepth[(std::size_t)i] = -worldToCamera[i * 4 + 2];
    }
    const double length = std::sqrt(r(0, 0) * r(0, 0) + r(0, 1) * r(0, 1) + r(0, 2) * r(0, 2));
    if (!(length > 0.) || !std::isfinite(length)) {
        return false;
    }
    for (int j = 0; j < 3; ++j) {
        camera->right[(std::size_t)j] = r(0, j) / length;
    }
    camera->frameWidth = frameWidth;
    camera->frameHeight = frameHeight;

    return true;
}

namespace {
// Sets p's depth and canonical radius from where the camera sees it: at the rendered frame when it
// is in front of the camera there, otherwise at the first motion blur sample that is. False when
// the camera sees none of them.
bool
projectParticle(ParticleRenderParticle& p,
                const ParticleRenderParams& params)
{
    const ParticleRenderCamera& camera = params.camera;
    const int samples = sampleCount(params);

    for (int s = -1; s < samples; ++s) {
        const double time = (s < 0) ? 0. : sampleTime(params, s, samples);
        const double seconds = (params.fps > 0.) ? time / params.fps : 0.;
        const double x = p.x + p.vx * seconds;
        const double y = p.y + p.vy * seconds;
        const double z = p.z + p.vz * seconds;
        double cx = 0.;
        double cy = 0.;
        if (!frameOf(camera, x, y, z, &cx, &cy)) {
            continue;
        }
        p.depth = depthOf(camera, x, y, z);
        // The size the camera sees a sphere of the radius at: its extent across the frame.
        const double r = (double)p.radius;
        double ex = 0.;
        double ey = 0.;
        if (frameOf(camera, x + r * camera.right[0], y + r * camera.right[1], z + r * camera.right[2], &ex, &ey)) {
            p.radius = (float)std::sqrt((ex - cx) * (ex - cx) + (ey - cy) * (ey - cy));
        } else {
            p.radius = 0.f;
        }

        return true;
    }

    return false;
}
} // namespace

bool
particleRenderProject(std::vector<ParticleRenderParticle>* particles,
                      const ParticleRenderParams& params,
                      RenderCancellation& cancel,
                      int maxThreads)
{
    if (!params.useCamera) {
        return !cancel.check();
    }
    const std::size_t count = particles->size();
    const int blocks = (int)((count + kBinBlock - 1) / kBinBlock);
    std::vector<char> kept(count, 0);

    parallelForCancellable(blocks, maxThreads, cancel, [&](int block) {
        const std::size_t end = std::min(count, ((std::size_t)block + 1) * kBinBlock);
        for (std::size_t i = (std::size_t)block * kBinBlock; i < end; ++i) {
            kept[i] = projectParticle((*particles)[i], params) ? 1 : 0;
        }
    });
    if (cancel.check()) {
        return false;
    }
    std::size_t next = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (!kept[i]) {
            continue;
        }
        if (next != i) {
            (*particles)[next] = (*particles)[i];
        }
        ++next;
    }
    particles->resize(next);

    return !cancel.check();
}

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
    const bool over = (params.blend == eParticleRenderBlendOver);
    const bool byDepth = over && params.useCamera;
    parallelForCancellable(tileCount, maxThreads, cancel, [&](int t) {
        const auto begin = bins->indices.begin() + (std::ptrdiff_t)bins->offsets[(std::size_t)t];
        const auto end = bins->indices.begin() + (std::ptrdiff_t)bins->offsets[(std::size_t)t + 1];
        if (byDepth) {
            std::sort(begin, end, [&](std::size_t a, std::size_t b) {
                if (particles[a].depth != particles[b].depth) {
                    return particles[a].depth > particles[b].depth;
                }

                return (particles[a].id != particles[b].id) ? (particles[a].id < particles[b].id) : (a < b);
            });
        } else if (over) {
            std::sort(begin, end, [&](std::size_t a, std::size_t b) {
                return (particles[a].id != particles[b].id) ? (particles[a].id < particles[b].id) : (a < b);
            });
        } else {
            std::sort(begin, end);
        }
    });

    return !cancel.check();
}

namespace {
// particleRenderSplat() of particles particleRenderProject() has already seen through the camera.
bool
splatProjected(const std::vector<ParticleRenderParticle>& drawn,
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
    if (!particleRenderBin(drawn, params, area, &bins, cancel, maxThreads)) {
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
            drawer.draw(drawn[bins.indices[k]]);
        }
    });

    return !cancel.check();
}
} // namespace

bool
particleRenderSplat(const std::vector<ParticleRenderParticle>& particles,
                    const GeoImageSampler* sprite,
                    const ParticleRenderParams& params,
                    const RectI& window,
                    const ParticleRenderTarget& target,
                    RenderCancellation& cancel,
                    int maxThreads)
{
    if (!params.useCamera) {
        return splatProjected(particles, sprite, params, window, target, cancel, maxThreads);
    }
    std::vector<ParticleRenderParticle> projected(particles);
    if (!particleRenderProject(&projected, params, cancel, maxThreads)) {
        return false;
    }

    return splatProjected(projected, sprite, params, window, target, cancel, maxThreads);
}

#ifdef NATRON_HAVE_GPU
namespace {
// Mirrors ParticleRenderParams in Engine/Gpu/Kernels/particlerender.slang.
struct ParticleRenderGpuParams {
    int32_t areaX1;
    int32_t areaY1;
    uint32_t width;
    uint32_t height;
    uint32_t tilesX;
    uint32_t firstTileRow;
    uint32_t dstOffset;
    uint32_t dstStride;
    uint32_t dstComps;
    uint32_t samples;
    uint32_t flags;
    float shutterOpen;
    float shutterClose;
    float secondsPerFrame;
    float scaleX;
    float scaleY;
    float pixelAspect;
};
static_assert(sizeof(ParticleRenderGpuParams) == 68, "ParticleRenderGpuParams must match the kernel's push constants");
static_assert(offsetof(ParticleRenderGpuParams, flags) == 40, "ParticleRenderGpuParams must match the kernel's push constants");
static_assert(offsetof(ParticleRenderGpuParams, pixelAspect) == 64, "ParticleRenderGpuParams must match the kernel's push constants");

// The kernel's flags.
const uint32_t kGpuGaussian = 1u;
const uint32_t kGpuAdditive = 2u;
const uint32_t kGpuCamera = 4u;

// Floats per particle in the kernel's particle buffer: x, y, z, vx, vy, vz, radius, Cd, Alpha and
// one unused.
const std::size_t kGpuParticleFloats = 12;
// Floats of the kernel's camera buffer: worldToFrame, worldToDepth, frameWidth, frameHeight and
// two unused.
const std::size_t kGpuCameraFloats = 24;

// A scratch buffer holding bytes, at least 4 of them.
template <typename T>
gpu::GpuStatus
uploadScratch(gpu::GpuRecordContext& ctx,
              const std::vector<T>& values,
              gpu::GpuBuffer** out)
{
    static_assert(sizeof(T) == 4);
    const std::span<const std::byte> bytes = std::as_bytes(std::span<const T>(values));
    if (bytes.size() > ctx.maxScratchBytes()) {
        return gpu::GpuStatus { VK_ERROR_OUT_OF_DEVICE_MEMORY, "a particle table is larger than the device binds" };
    }
    gpu::GpuBuffer* buffer = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(std::max<std::size_t>(bytes.size(), 4), buffer); !s) {
        return s;
    }
    const std::size_t kChunk = 65536;
    for (std::size_t offset = 0; offset < bytes.size(); offset += kChunk) {
        if (gpu::GpuStatus s = ctx.updateBuffer(*buffer, offset, bytes.subspan(offset, std::min(kChunk, bytes.size() - offset))); !s) {
            return s;
        }
    }
    *out = buffer;

    return gpu::GpuStatus {};
}
} // namespace
#endif // NATRON_HAVE_GPU

#ifdef NATRON_HAVE_GPU
namespace {
// particleRenderRecordGpu() of particles particleRenderProject() has already seen through the camera.
bool
recordProjected(gpu::GpuRecordContext& context,
                const std::vector<ParticleRenderParticle>& projected,
                const ParticleRenderParams& params,
                const RectI& window,
                const GpuImageView& output,
                RenderCancellation& cancel,
                int maxThreads,
                std::string* errorMessage)
{
    errorMessage->clear();
    const RectI& area = window;
    if (area.isNull()) {
        return !cancel.check();
    }
    if (!output.buffer || (output.nComps < 1) || (output.nComps > 4) || !output.bounds.contains(window)
        || ((output.byteOffset % sizeof(float)) != 0) || (output.rowStrideFloats < output.bounds.width() * output.nComps)) {
        *errorMessage = "the output cannot be drawn into";

        return false;
    }
    const uint64_t base = output.byteOffset / sizeof(float);
    if ((base + (uint64_t)output.bounds.height() * (uint64_t)output.rowStrideFloats) > UINT32_MAX) {
        *errorMessage = "the output is too large to index";

        return false;
    }

    ParticleRenderBins bins;
    if (!particleRenderBin(projected, params, area, &bins, cancel, maxThreads)) {
        return false;
    }
    if ((bins.indices.size() > UINT32_MAX) || (projected.size() > UINT32_MAX / kGpuParticleFloats)) {
        *errorMessage = "too many particles to index on the GPU";

        return false;
    }

    // World positions far from the origin lose their place in float, so through a camera they are
    // packed relative to the stream's centroid, which the camera's matrices take back.
    double origin[3] = { 0., 0., 0. };
    if (params.useCamera && !projected.empty()) {
        for (const ParticleRenderParticle& p : projected) {
            origin[0] += p.x;
            origin[1] += p.y;
            origin[2] += p.z;
        }
        for (double& o : origin) {
            o /= (double)projected.size();
        }
    }
    std::vector<float> packed(projected.size() * kGpuParticleFloats, 0.f);
    for (std::size_t i = 0; i < projected.size(); ++i) {
        const ParticleRenderParticle& p = projected[i];
        float* out = &packed[i * kGpuParticleFloats];
        out[0] = (float)(p.x - origin[0]);
        out[1] = (float)(p.y - origin[1]);
        out[2] = (float)(p.z - origin[2]);
        out[3] = (float)p.vx;
        out[4] = (float)p.vy;
        out[5] = (float)p.vz;
        out[6] = p.radius;
        out[7] = p.colour[0];
        out[8] = p.colour[1];
        out[9] = p.colour[2];
        out[10] = p.alpha;
    }
    std::vector<uint32_t> offsets(bins.offsets.size());
    for (std::size_t t = 0; t < offsets.size(); ++t) {
        offsets[t] = (uint32_t)bins.offsets[t];
    }
    std::vector<uint32_t> indices(bins.indices.size());
    for (std::size_t k = 0; k < indices.size(); ++k) {
        indices[k] = (uint32_t)bins.indices[k];
    }
    std::vector<std::size_t>().swap(bins.indices);
    const std::array<double, 16>& m = params.camera.worldToFrame;
    const std::array<double, 4>& d = params.camera.worldToDepth;
    std::vector<float> camera(kGpuCameraFloats, 0.f);
    for (int i = 0; i < 12; ++i) {
        camera[(std::size_t)i] = (float)m[(std::size_t)i];
    }
    for (int c = 0; c < 4; ++c) {
        camera[(std::size_t)(12 + c)] = (float)(m[(std::size_t)(12 + c)] + origin[0] * m[(std::size_t)c] + origin[1] * m[(std::size_t)(4 + c)] + origin[2] * m[(std::size_t)(8 + c)]);
    }
    for (int i = 0; i < 3; ++i) {
        camera[(std::size_t)(16 + i)] = (float)d[(std::size_t)i];
    }
    camera[19] = (float)(d[3] + origin[0] * d[0] + origin[1] * d[1] + origin[2] * d[2]);
    camera[20] = (float)params.camera.frameWidth;
    camera[21] = (float)params.camera.frameHeight;
    if (cancel.check()) {
        return false;
    }

    gpu::GpuBuffer* particleBuffer = nullptr;
    gpu::GpuBuffer* offsetBuffer = nullptr;
    gpu::GpuBuffer* indexBuffer = nullptr;
    gpu::GpuBuffer* cameraBuffer = nullptr;
    gpu::GpuStatus status = uploadScratch(context, packed, &particleBuffer);
    if (status) {
        status = uploadScratch(context, offsets, &offsetBuffer);
    }
    if (status) {
        status = uploadScratch(context, indices, &indexBuffer);
    }
    if (status) {
        status = uploadScratch(context, camera, &cameraBuffer);
    }
    if (!status) {
        *errorMessage = status.message.empty() ? std::string("the particles could not be uploaded") : status.message;

        return false;
    }

    ParticleRenderGpuParams push {};
    push.areaX1 = area.x1;
    push.areaY1 = area.y1;
    push.width = (uint32_t)area.width();
    push.height = (uint32_t)area.height();
    push.tilesX = (uint32_t)bins.tilesX;
    push.dstOffset = (uint32_t)(base + (uint64_t)(area.y1 - output.bounds.y1) * (uint64_t)output.rowStrideFloats + (uint64_t)(area.x1 - output.bounds.x1) * (uint64_t)output.nComps);
    push.dstStride = (uint32_t)output.rowStrideFloats;
    push.dstComps = (uint32_t)output.nComps;
    push.samples = (uint32_t)std::max(1, params.motionBlurSamples);
    push.flags = ((params.shape == eParticleRenderShapeGaussian) ? kGpuGaussian : 0u) | ((params.blend == eParticleRenderBlendAdditive) ? kGpuAdditive : 0u) | (params.useCamera ? kGpuCamera : 0u);
    push.shutterOpen = (float)params.shutterOpen;
    push.shutterClose = (float)params.shutterClose;
    push.secondsPerFrame = (params.fps > 0.) ? (float)(1. / params.fps) : 0.f;
    push.scaleX = (float)params.scaleX;
    push.scaleY = (float)params.scaleY;
    push.pixelAspect = (float)params.pixelAspect;

    // A row of tiles per dispatch, so that a dense stream runs as submits a cancel can fall between.
    const int tileSize = ParticleRenderBins::kTileSize;
    for (int row = 0; row < bins.tilesY; ++row) {
        if (cancel.check()) {
            return false;
        }
        push.firstTileRow = (uint32_t)row;
        const uint32_t band = (uint32_t)std::min(tileSize, area.height() - row * tileSize);
        status = context.dispatch(gpu::GpuKernelId::particlerender, { particleBuffer, offsetBuffer, indexBuffer, cameraBuffer, output.buffer }, push, { push.width, band, 1u });
        if (!status) {
            break;
        }
        context.computeBarrier();
        const std::size_t first = bins.offsets[(std::size_t)(row * bins.tilesX)];
        const std::size_t last = bins.offsets[(std::size_t)((row + 1) * bins.tilesX)];
        status = context.chargeWork((uint64_t)(last - first + 1) * (uint64_t)(tileSize * tileSize) * (uint64_t)push.samples);
        if (!status) {
            break;
        }
    }
    if (!status) {
        if (!status.aborted) {
            *errorMessage = status.message.empty() ? std::string("the particles could not be drawn") : status.message;
        }

        return false;
    }

    return !cancel.check();
}
} // namespace
#endif // NATRON_HAVE_GPU

bool
particleRenderRecordGpu(gpu::GpuRecordContext& context,
                        const std::vector<ParticleRenderParticle>& particles,
                        const ParticleRenderParams& params,
                        const RectI& window,
                        const GpuImageView& output,
                        RenderCancellation& cancel,
                        int maxThreads,
                        std::string* errorMessage)
{
    errorMessage->clear();
#ifdef NATRON_HAVE_GPU
    if (!params.useCamera) {
        return recordProjected(context, particles, params, window, output, cancel, maxThreads, errorMessage);
    }
    std::vector<ParticleRenderParticle> projected(particles);
    if (!particleRenderProject(&projected, params, cancel, maxThreads)) {
        return false;
    }

    return recordProjected(context, projected, params, window, output, cancel, maxThreads, errorMessage);
#else
    Q_UNUSED(context);
    Q_UNUSED(particles);
    Q_UNUSED(params);
    Q_UNUSED(window);
    Q_UNUSED(output);
    Q_UNUSED(cancel);
    Q_UNUSED(maxThreads);
    *errorMessage = "built without the GPU backend";

    return false;
#endif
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
    {
        const std::vector<std::array<double, 3>> positions = geoPointPositions(detail);
        particles->reserve((std::size_t)detail.pointCount());
        detail.pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
            const std::size_t o = (std::size_t)offset;
            ParticleRenderParticle p;
            p.x = positions[o][0];
            p.y = positions[o][1];
            p.z = positions[o][2];
            p.id = (std::int64_t)index;
            particles->push_back(p);
        });
    }

    // One attribute is held at a time: each is read, applied and released before the next.
    const auto apply = [&](const char* name,
                           const std::function<void(ParticleRenderParticle&, const double*, int)>& set) {
        std::vector<double> values;
        int stride = 0;
        if (!readPointAttribute(detail, name, &values, &stride, errorMessage)) {
            return false;
        }
        if (stride == 0) {
            return true;
        }
        std::size_t k = 0;
        detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
            set((*particles)[k++], values.data() + (std::size_t)offset * (std::size_t)stride, stride);
        });

        return true;
    };
    const bool read = apply(kGeoParticleAttrPscale, [](ParticleRenderParticle& p, const double* v, int) {
                          p.radius = (float)v[0];
                      })
        && apply(kParticleRenderAttrColour, [](ParticleRenderParticle& p, const double* v, int stride) {
                          for (int c = 0; c < 3; ++c) {
                              p.colour[c] = (float)v[(stride >= 3) ? c : 0];
                          }
                      })
        && apply(kParticleRenderAttrAlpha, [](ParticleRenderParticle& p, const double* v, int) {
                          p.alpha = (float)v[0];
                      })
        && apply(kParticleRenderAttrAngle, [](ParticleRenderParticle& p, const double* v, int) {
                          p.angle = (float)v[0];
                      })
        && apply(kGeoParticleAttrVelocity, [](ParticleRenderParticle& p, const double* v, int stride) {
                          if (stride >= 2) {
                              p.vx = v[0];
                              p.vy = v[1];
                          }
                          if (stride >= 3) {
                              p.vz = v[2];
                          }
                      })
        && apply(kGeoParticleAttrId, [](ParticleRenderParticle& p, const double* v, int) {
                          p.id = (std::int64_t)std::llround(v[0]);
                      });
    if (!read) {
        particles->clear();
    }

    return read;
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

    KnobChoicePtr space = createKnob<KnobChoice>(tr("Space").toStdString());
    space->setName(kParticleRenderParamSpace);
    space->setHintToolTip(tr("Where the particles' P is.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("3d", tr("3D").toStdString(),
                                       tr("In world space, seen through the camera on Camera: each particle is "
                                          "drawn where it projects, its pscale a radius in world units, so it "
                                          "shrinks with distance. The nearer particles are over the farther, and "
                                          "those behind the camera are not drawn.")
                                           .toStdString()));
        options.push_back(ChoiceOption("2d", tr("2D").toStdString(),
                                       tr("In canonical image coordinates, x and y in pixels, z ignored, as a "
                                          "ParticleSolverEnd with Space 2D leaves them. Camera is not used.")
                                           .toStdString()));
        space->populateChoices(options);
    }
    space->setDefaultValue((int)eGeoParticleSpace2D);
    space->setAnimationEnabled(false);
    page->addKnob(space);
    _space = space;

    KnobStringPtr cameraPath = createKnob<KnobString>(tr("Camera Path").toStdString());
    cameraPath->setName(kParticleRenderParamCameraPath);
    cameraPath->setDefaultValue(std::string());
    cameraPath->setAnimationEnabled(false);
    cameraPath->setHintToolTip(tr("The path of the camera prim in the scene on the Camera input. Empty uses the "
                                  "scene's first camera.")
                                   .toStdString());
    page->addKnob(cameraPath);
    _cameraPath = cameraPath;

    KnobChoicePtr fitMode = createKnob<KnobChoice>(tr("Fit Mode").toStdString());
    fitMode->setName(kParticleRenderParamFitMode);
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
    fitMode->setHintToolTip(tr("How the camera's aperture is conformed to the Format when their shapes differ.").toStdString());
    page->addKnob(fitMode);
    _fitMode = fitMode;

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
particleRenderReadSprite(const Image& image,
                         GeoImageSampler* sprite,
                         std::string* warning)
{
    *sprite = GeoImageSampler();
    warning->clear();
    if (image.getBitDepth() != eImageBitDepthFloat) {
        return false;
    }
    const RectI bounds = image.getBounds();
    const int nComps = (int)image.getComponentsCount();
    if (bounds.isNull()) {
        return true;
    }
    if ((nComps != 1) && (nComps != 3) && (nComps != 4)) {
        *warning = "The Sprite image has " + std::to_string(nComps) + " channels; a sprite needs 1 (alpha), 3 (RGB) or 4 "
                                                                      "(RGBA), so the Shape is drawn instead.";

        return true;
    }
    sprite->width = bounds.width();
    sprite->height = bounds.height();
    sprite->channels = nComps;
    sprite->originX = bounds.x1;
    sprite->originY = bounds.y1;
    const double par = image.getPixelAspectRatio();
    sprite->pixelAspect = (par > 0.) ? par : 1.;
    const std::size_t rowFloats = (std::size_t)bounds.width() * (std::size_t)nComps;
    sprite->values.resize(rowFloats * (std::size_t)bounds.height());
    Image::ReadAccess access(&image);
    for (int y = 0; y < bounds.height(); ++y) {
        const float* row = (const float*)access.pixelAt(bounds.x1, bounds.y1 + y);
        std::copy(row, row + rowFloats, sprite->values.begin() + (std::ptrdiff_t)(rowFloats * (std::size_t)y));
    }

    return true;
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
    std::string warning;
    if (!particleRenderReadSprite(*image, sprite, &warning)) {
        return false;
    }
    if (!warning.empty()) {
        setPersistentMessage(eMessageTypeWarning, warning);
    }
    *haveSprite = sprite->valid();

    return true;
}

bool
ParticleRender::fetchParticles(double time,
                               ViewIdx view,
                               bool byPassCache,
                               std::vector<ParticleRenderParticle>* particles)
{
    particles->clear();
    const EffectInstancePtr input = getInput(kInputParticles);
    if (!input || !input->producesGeometryData()) {
        return true;
    }
    GeoDetailConstPtr detail;
    std::string error;
    RenderRoIRetCode code = eRenderRoIRetCodeFailed;
    {
        // The geometry renders under the context this node requests it under, as an image input does.
        InputContextArgs inputContext(this, input, kInputParticles, time, view);
        inputContext.install();
        takeLastPullFresh();
        code = input->evaluateGeometry(EvaluateGeometryArgs(time, view, byPassCache), &detail, &error);
        if (takeLastPullFresh()) {
            getNode()->noteInputExecution(kInputParticles);
        }
    }
    if (code == eRenderRoIRetCodeAborted) {
        return false;
    }
    if (code != eRenderRoIRetCodeOk) {
        setPersistentMessage(eMessageTypeError, error.empty() ? tr("The particles could not be evaluated.").toStdString() : error);

        return false;
    }
    if (detail && !particleRenderGather(*detail, particles, &error)) {
        setPersistentMessage(eMessageTypeError, error);

        return false;
    }

    return true;
}

bool
ParticleRender::fetchCamera(double time,
                            ViewIdx view,
                            ParticleRenderParams* params)
{
    const EffectInstancePtr cameraInput = getInput(kInputCamera);
    if (!cameraInput) {
        setPersistentMessage(eMessageTypeError, tr("Space is 3D but nothing is connected to Camera: connect a camera, "
                                                   "or set Space to 2D for particles in image coordinates.")
                                                    .toStdString());

        return false;
    }
    int width = 0;
    int height = 0;
    double par = 1.;
    if (!getFormat(time, view, &width, &height, &par) || (width <= 0) || (height <= 0) || !(par > 0.)) {
        setPersistentMessage(eMessageTypeError, tr("The Format is empty: there is no frame to see the particles on.").toStdString());

        return false;
    }

    std::string error;
    ScenePayload scene;
    std::array<double, 16> cameraToWorld;
    std::array<double, 16> cameraToFrame;
    std::string usedPath;
    const KnobStringPtr cameraPath = _cameraPath.lock();
    const KnobChoicePtr fitMode = _fitMode.lock();
    const double frameWidth = (double)width * par;
    const RenderRoIRetCode code = cameraInput->evaluateScene(EvaluateSceneArgs(time, view), &scene, &error);
    if (code == eRenderRoIRetCodeAborted) {
        return false;
    }
    if ((code != eRenderRoIRetCodeOk)
        || !GeoCameraProjection::cameraMatrices(scene, cameraPath ? cameraPath->getValue() : std::string(), time,
                                                params->fps, frameWidth / (double)height, fitMode ? fitMode->getValue() : 0,
                                                &cameraToWorld, &cameraToFrame, &usedPath, &error)) {
        setPersistentMessage(eMessageTypeError, tr("No camera to see the particles through: %1").arg(QString::fromStdString(error)).toStdString());

        return false;
    }
    if (!particleRenderCamera(cameraToWorld, cameraToFrame, frameWidth, (double)height, &params->camera)) {
        setPersistentMessage(eMessageTypeError, tr("The camera %1 has a degenerate transform.").arg(QString::fromStdString(usedPath)).toStdString());

        return false;
    }
    params->useCamera = true;

    return true;
}

bool
ParticleRender::prepareDraw(double time,
                            ViewIdx view,
                            const RenderScale& scale,
                            bool byPassCache,
                            std::vector<ParticleRenderParticle>* particles,
                            ParticleRenderParams* params)
{
    if (!fetchParticles(time, view, byPassCache, particles)) {
        return false;
    }
    *params = readParams(time, view);
    params->scaleX = scale.toOfxPointD().x;
    params->scaleY = scale.toOfxPointD().y;

    const KnobChoicePtr space = _space.lock();
    const bool in3D = space && (space->getValueAtTime(time, 0, view) == (int)eGeoParticleSpace3D);
    if (in3D) {
        if (!fetchCamera(time, view, params)) {
            return false;
        }
        clearPersistentMessage(false);
    } else if (getInput(kInputCamera)) {
        setPersistentMessage(eMessageTypeInfo, tr("Space is 2D, so the camera on Camera is ignored and the particles "
                                                  "are drawn in image coordinates. Set Space to 3D to see them through "
                                                  "it.")
                                                   .toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return true;
}

StatusEnum
ParticleRender::render(const RenderActionArgs& args)
{
    std::vector<ParticleRenderParticle> particles;
    ParticleRenderParams params;
    if (!prepareDraw(args.time, args.view, args.mappedScale, args.byPassCache, &particles, &params)) {
        return eStatusFailed;
    }

    GeoImageSampler sprite;
    bool haveSprite = false;
    if (!fetchSprite(args, &sprite, &haveSprite)) {
        if (!aborted()) {
            setPersistentMessage(eMessageTypeError, tr("The Sprite image could not be read.").toStdString());
        }

        return eStatusFailed;
    }

    RenderCancellation cancel(this);
    const int threads = appPTR->getNCPUsAvailableForEffect();
    if (!particleRenderProject(&particles, params, cancel, threads)) {
        return eStatusFailed;
    }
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
        if (!splatProjected(drawn, haveSprite ? &sprite : nullptr, params, args.roi, target, cancel, threads)) {
            return eStatusFailed;
        }
    }

    return eStatusOK;
}

std::optional<OpKind>
ParticleRender::opKind() const
{
    return OpKind::Custom;
}

bool
ParticleRender::readsGpuInput(int /*inputNb*/,
                              const ImageLayerDesc& /*plane*/,
                              double /*time*/,
                              ViewIdx /*view*/) const
{
    // The particles and the camera are evaluated by renderGpu() itself; a Sprite keeps the node on
    // the CPU.
    return false;
}

bool
ParticleRender::canRenderOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    if ((query.bitDepth != eImageBitDepthFloat) || query.hasMask || (query.mix != 1.) || query.hasConcatenatedInput) {
        return false;
    }
    if ((query.nComps < 1) || (query.nComps > 4) || (query.plane.getNumComponents() != query.nComps)) {
        return false;
    }

    return !getInput(kInputSprite);
#else
    Q_UNUSED(query);

    return false;
#endif
}

StatusEnum
ParticleRender::renderGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    if (!canRenderOnGpu(query)) {
        return eStatusFailed;
    }
    std::vector<ParticleRenderParticle> particles;
    ParticleRenderParams params;
    if (!prepareDraw(query.time, query.view, query.mappedScale, false, &particles, &params)) {
        return eStatusFailed;
    }
    if (!query.plane.isColorLayer()) {
        particles.clear();
    }
    RenderCancellation cancel(this);
    const int threads = appPTR->getNCPUsAvailableForEffect();
    if (!particleRenderProject(&particles, params, cancel, threads)) {
        return eStatusFailed;
    }
    std::string error;
    // A failure to record is the region engine's to report; the node's message stays about its settings.
    if (!recordProjected(args.context, particles, params, args.outputRect, args.output, cancel, threads, &error)) {
        return eStatusFailed;
    }

    return eStatusOK;
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
}

NATRON_NAMESPACE_EXIT
