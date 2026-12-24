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
#include <QtCore/QStringList>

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

bool
cardsDrawn(const ParticleRenderParams& params)
{
    return (params.orientation == eParticleRenderOrientationCard) && params.useCamera;
}

// Auto resolved for whether a usable sprite is drawn.
ParticleRenderParams
withResolvedSize(const ParticleRenderParams& params,
                 bool haveSprite)
{
    ParticleRenderParams resolved = params;
    if (resolved.sizeMode == eParticleRenderSizeAuto) {
        resolved.sizeMode = haveSprite ? eParticleRenderSizePscale : eParticleRenderSizePointSize;
    }

    return resolved;
}

// The radius p is drawn at, in canonical units; Auto counts as Point Size.
double
drawnRadius(const ParticleRenderParticle& p,
            const ParticleRenderParams& params)
{
    if (params.sizeMode == eParticleRenderSizePscale) {
        return (double)p.radius;
    }

    return 0.5 * params.pointSize;
}

// A uniform value in [0, 1) that depends only on id.
double
hashUnit(std::int64_t id)
{
    std::uint64_t z = (std::uint64_t)id + 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;

    return (double)(z >> 11) * (1. / 9007199254740992.);
}

double
randomTurn(const ParticleRenderParticle& p,
           const ParticleRenderParams& params)
{
    return (params.rotationRandom != 0.) ? params.rotationRandom * (hashUnit(p.id) - 0.5) : 0.;
}

// The direction p moves on the frame at time, in the pixel space at the render scale, of any
// length; false when it does not move on it.
bool
screenDirection(const ParticleRenderParticle& p,
                const ParticleRenderParams& params,
                double time,
                double* dx,
                double* dy)
{
    if (!params.useCamera) {
        *dx = p.vx * params.scaleX;
        *dy = p.vy * params.scaleY;
    } else {
        const double seconds = (params.fps > 0.) ? time / params.fps : 0.;
        const double at[3] = { p.x + p.vx * seconds, p.y + p.vy * seconds, p.z + p.vz * seconds };
        const double v[3] = { p.vx, p.vy, p.vz };
        const std::array<double, 16>& m = params.camera.worldToFrame;
        double clip[4];
        double rate[4];
        for (std::size_t c = 0; c < 4; ++c) {
            clip[c] = at[0] * m[c] + at[1] * m[4 + c] + at[2] * m[8 + c] + m[12 + c];
            rate[c] = v[0] * m[c] + v[1] * m[4 + c] + v[2] * m[8 + c];
        }
        if (!(clip[3] > 0.)) {
            return false;
        }
        // The derivative of clip / w, less its positive 1 / w^2.
        *dx = (rate[0] * clip[3] - clip[0] * rate[3]) * params.camera.frameWidth * params.scaleX;
        *dy = (rate[1] * clip[3] - clip[1] * rate[3]) * params.camera.frameHeight * params.scaleY;
    }

    return std::isfinite(*dx) && std::isfinite(*dy) && ((*dx != 0.) || (*dy != 0.));
}

// Below this many square pixels a card is edge on.
const double kMinCardArea = 1e-6;

// A card as one motion blur sample projects it: the map from (u, v, 1) on its uv square to
// homogeneous coordinates in the pixel space at the render scale, row by row, its adjugate, and
// the box of its corners.
struct CardMap {
    double h[9];
    double inverse[9];
    double minX = 0.;
    double maxX = 0.;
    double minY = 0.;
    double maxY = 0.;
};

// False when the card is not drawn at that sample: a corner is behind the camera or it is edge on.
bool
cardMapAt(const ParticleRenderParticle& p,
          const ParticleRenderParams& params,
          double time,
          CardMap* map)
{
    const ParticleRenderCamera& camera = params.camera;
    const double seconds = (params.fps > 0.) ? time / params.fps : 0.;
    const double centre[3] = { p.x + p.vx * seconds, p.y + p.vy * seconds, p.z + p.vz * seconds };
    const double signs[4][2] = { { -1., -1. }, { 1., -1. }, { 1., 1. }, { -1., 1. } };
    double corners[4][2];

    for (int k = 0; k < 4; ++k) {
        double world[3];
        for (int c = 0; c < 3; ++c) {
            world[c] = centre[c] + signs[k][0] * p.cardU[c] + signs[k][1] * p.cardV[c];
        }
        double fx = 0.;
        double fy = 0.;
        if (!frameOf(camera, world[0], world[1], world[2], &fx, &fy)) {
            return false;
        }
        corners[k][0] = fx * params.scaleX;
        corners[k][1] = fy * params.scaleY;
    }
    double twiceArea = 0.;
    for (int k = 0; k < 4; ++k) {
        const int n = (k + 1) % 4;
        twiceArea += corners[k][0] * corners[n][1] - corners[n][0] * corners[k][1];
    }
    if (!(0.5 * std::abs(twiceArea) >= kMinCardArea)) {
        return false;
    }

    const std::array<double, 16>& m = camera.worldToFrame;
    const auto clipOf = [&](const double* d, double w, double out[4]) {
        for (std::size_t c = 0; c < 4; ++c) {
            out[c] = d[0] * m[c] + d[1] * m[4 + c] + d[2] * m[8 + c] + w * m[12 + c];
        }
    };
    double a[4];
    double b[4];
    double o[4];
    clipOf(p.cardU, 0., a);
    clipOf(p.cardV, 0., b);
    clipOf(centre, 1., o);
    // (u, v) is at centre + (2u - 1) cardU + (2v - 1) cardV; projection is linear in homogeneous
    // coordinates, so this map is exact.
    const double sx = camera.frameWidth * params.scaleX;
    const double sy = camera.frameHeight * params.scaleY;
    double* h = map->h;
    h[0] = sx * 2. * a[0];
    h[1] = sx * 2. * b[0];
    h[2] = sx * (o[0] - a[0] - b[0]);
    h[3] = sy * 2. * a[1];
    h[4] = sy * 2. * b[1];
    h[5] = sy * (o[1] - a[1] - b[1]);
    h[6] = 2. * a[3];
    h[7] = 2. * b[3];
    h[8] = o[3] - a[3] - b[3];
    double* inv = map->inverse;
    inv[0] = h[4] * h[8] - h[5] * h[7];
    inv[1] = h[2] * h[7] - h[1] * h[8];
    inv[2] = h[1] * h[5] - h[2] * h[4];
    inv[3] = h[5] * h[6] - h[3] * h[8];
    inv[4] = h[0] * h[8] - h[2] * h[6];
    inv[5] = h[2] * h[3] - h[0] * h[5];
    inv[6] = h[3] * h[7] - h[4] * h[6];
    inv[7] = h[1] * h[6] - h[0] * h[7];
    inv[8] = h[0] * h[4] - h[1] * h[3];
    const double det = h[0] * inv[0] + h[1] * inv[3] + h[2] * inv[6];
    if (!(std::abs(det) > 0.) || !std::isfinite(det)) {
        return false;
    }
    map->minX = map->maxX = corners[0][0];
    map->minY = map->maxY = corners[0][1];
    for (int k = 1; k < 4; ++k) {
        map->minX = std::min(map->minX, corners[k][0]);
        map->maxX = std::max(map->maxX, corners[k][0]);
        map->minY = std::min(map->minY, corners[k][1]);
        map->maxY = std::max(map->maxY, corners[k][1]);
    }

    return true;
}

// Pixels past a card's corners that its shape can still reach: a gaussian's tail beyond its
// radius, up to 1.5, and the half pixel of smoothing.
const double kCardSupport = 2.;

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

    if (cardsDrawn(params)) {
        if (!(p.alpha > 0.f) || !std::isfinite(p.alpha)) {
            return f;
        }
        f.support = kCardSupport;
        const int samples = sampleCount(params);
        for (int s = 0; s < samples; ++s) {
            CardMap map;
            if (!cardMapAt(p, params, sampleTime(params, s, samples), &map)) {
                continue;
            }
            if (!f.valid) {
                f.minX = map.minX;
                f.maxX = map.maxX;
                f.minY = map.minY;
                f.maxY = map.maxY;
                f.valid = true;
                continue;
            }
            f.minX = std::min(f.minX, map.minX);
            f.maxX = std::max(f.maxX, map.maxX);
            f.minY = std::min(f.minY, map.minY);
            f.maxY = std::max(f.maxY, map.maxY);
        }

        return f;
    }

    const double radius = drawnRadius(p, params) * params.scaleX;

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

    // Adds the card's coverage at one motion blur sample to the scratch over box.
    void drawCardSample(const ParticleRenderParticle& p,
                        const CardMap& map,
                        const RectI& box,
                        FootprintKindEnum kind,
                        const float premult[3],
                        float weight,
                        double fitU,
                        double fitV)
    {
        const double par = params.pixelAspect;
        const double* inv = map.inverse;
        const double* h = map.h;
        RectI sub;

        if (!pixelsWithin(map.minX, map.maxX, map.minY, map.maxY, kCardSupport, par, box, &sub)) {
            return;
        }
        for (int y = sub.y1; y < sub.y2; ++y) {
            const double py = (double)y + 0.5;
            float* out = scratchAt(sub.x1, y);
            for (int x = sub.x1; x < sub.x2; ++x, out += 4) {
                const double px = ((double)x + 0.5) * par;
                const double ww = inv[6] * px + inv[7] * py + inv[8];
                if (!(ww != 0.)) {
                    continue;
                }
                const double u = (inv[0] * px + inv[1] * py + inv[2]) / ww;
                const double v = (inv[3] * px + inv[4] * py + inv[5]) / ww;
                // The card's plane beyond its edges can run behind the camera, where the map
                // folds back onto the frame.
                if (!((h[6] * u + h[7] * v + h[8]) > 0.) || !std::isfinite(u) || !std::isfinite(v)) {
                    continue;
                }
                const double eu = u - 0.5;
                const double ev = v - 0.5;
                if (sprite) {
                    float texel[4];
                    spriteTexel(*sprite, 0.5 + eu * fitU, 0.5 + ev * fitV, texel);
                    for (int c = 0; c < 3; ++c) {
                        out[c] += texel[c] * premult[c] * weight;
                    }
                    out[3] += texel[3] * p.alpha * weight;
                    continue;
                }
                // The shape is measured in pixels through the map's local scale, so that its edge
                // is smoothed over one pixel however the card is turned.
                const double duX = (inv[0] - u * inv[6]) / ww;
                const double duY = (inv[1] - u * inv[7]) / ww;
                const double dvX = (inv[3] - v * inv[6]) / ww;
                const double dvY = (inv[4] - v * inv[7]) / ww;
                const double rho = std::sqrt(eu * eu + ev * ev);
                double gradient;
                if (rho > 1e-9) {
                    gradient = std::sqrt((eu * duX + ev * dvX) * (eu * duX + ev * dvX) + (eu * duY + ev * dvY) * (eu * duY + ev * dvY)) / rho;
                } else {
                    gradient = std::sqrt(0.5 * (duX * duX + duY * duY + dvX * dvX + dvY * dvY));
                }
                if (!(gradient > 0.) || !std::isfinite(gradient)) {
                    continue;
                }
                const double radius = 0.5 / gradient;
                const double distance = rho / gradient;
                double coverage;
                if (kind == eFootprintGaussian) {
                    const double s0 = radius / 3.;
                    const double sigma2 = s0 * s0 + 0.25;
                    if (distance * distance > 9. * sigma2) {
                        continue;
                    }
                    coverage = s0 * s0 / sigma2 * std::exp(-0.5 * distance * distance / sigma2);
                } else {
                    coverage = std::clamp(radius + 0.5 - distance, 0., 1.);
                }
                const float w = (float)coverage * weight;
                for (int c = 0; c < 3; ++c) {
                    out[c] += premult[c] * w;
                }
                out[3] += p.alpha * w;
            }
        }
    }

    void draw(const ParticleRenderParticle& p)
    {
        const bool card = cardsDrawn(params);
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
        // The sprite's longer side, in square pixels, spans the diameter, or the card's side.
        double longest = 0.;
        double spriteWidth = 1.;
        if (sprite) {
            const double spritePar = (sprite->pixelAspect > 0.) ? sprite->pixelAspect : 1.;
            spriteWidth = (double)sprite->width * spritePar;
            longest = std::max(spriteWidth, (double)sprite->height);
        }

        if (card) {
            const double fitU = longest / spriteWidth;
            const double fitV = sprite ? longest / (double)sprite->height : 1.;
            for (int s = 0; s < samples; ++s) {
                CardMap map;
                if (cardMapAt(p, params, sampleTime(params, s, samples), &map)) {
                    drawCardSample(p, map, box, kind, premult, weight, fitU, fitV);
                }
            }
        } else {
            const double fitX = sprite ? longest / (2. * f.radius) / spriteWidth : 0.;
            const double fitY = sprite ? longest / (2. * f.radius) / (double)sprite->height : 0.;
            const double baseAngle = particleRenderSpriteAngle(p, params);
            const double support2 = f.support * f.support;

            for (int s = 0; s < samples; ++s) {
                const double time = sampleTime(params, s, samples);
                double cx = 0.;
                double cy = 0.;
                RectI sub;
                if (!sampleCentre(p, params, time, &cx, &cy) || !pixelsWithin(cx, cx, cy, cy, f.support, par, box, &sub)) {
                    continue;
                }
                double angle = baseAngle;
                double moveX = 0.;
                double moveY = 0.;
                if (sprite && params.alignToVelocity && screenDirection(p, params, time, &moveX, &moveY)) {
                    angle += std::atan2(moveY, moveX) * 180. / M_PI;
                }
                const double cosA = std::cos(angle * M_PI / 180.);
                const double sinA = std::sin(angle * M_PI / 180.);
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
    const double upLength = std::sqrt(r(1, 0) * r(1, 0) + r(1, 1) * r(1, 1) + r(1, 2) * r(1, 2));
    if (!(upLength > 0.) || !std::isfinite(upLength)) {
        return false;
    }
    for (int j = 0; j < 3; ++j) {
        camera->up[(std::size_t)j] = r(1, j) / upLength;
    }
    camera->frameWidth = frameWidth;
    camera->frameHeight = frameHeight;

    return true;
}

double
particleRenderSpriteAngle(const ParticleRenderParticle& p,
                          const ParticleRenderParams& params)
{
    return (double)p.angle + params.spriteRotation + randomTurn(p, params);
}

namespace {
// Turns p's card axes into its half-axes: its own or the camera's, spun about the card's normal
// by the sprite rotation and the random turn, and of its world radius.
void
setCardHalfAxes(ParticleRenderParticle& p,
                const ParticleRenderParams& params)
{
    double u[3];
    double v[3];
    for (std::size_t c = 0; c < 3; ++c) {
        u[c] = p.hasCardAxes ? p.cardU[c] : params.camera.right[c];
        v[c] = p.hasCardAxes ? p.cardV[c] : params.camera.up[c];
    }
    const double spin = (params.spriteRotation + randomTurn(p, params)) * M_PI / 180.;
    const double cosS = std::cos(spin);
    const double sinS = std::sin(spin);
    const double r = (double)p.radius;
    for (std::size_t c = 0; c < 3; ++c) {
        p.cardU[c] = r * (u[c] * cosS + v[c] * sinS);
        p.cardV[c] = r * (v[c] * cosS - u[c] * sinS);
    }
}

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
        if (cardsDrawn(params)) {
            setCardHalfAxes(p, params);
        }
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

double
particleRenderLongestStreak(const std::vector<ParticleRenderParticle>& particles,
                            const ParticleRenderParams& params)
{
    ParticleRenderParams full = params;
    full.scaleX = 1.;
    full.scaleY = 1.;
    const double par = (params.pixelAspect > 0.) ? params.pixelAspect : 1.;
    double longest = -1.;
    for (const ParticleRenderParticle& p : particles) {
        double x0 = 0.;
        double y0 = 0.;
        double x1 = 0.;
        double y1 = 0.;
        if (!sampleCentre(p, full, params.shutterOpen, &x0, &y0) || !sampleCentre(p, full, params.shutterClose, &x1, &y1)) {
            continue;
        }
        longest = std::max(longest, std::hypot((x1 - x0) / par, y1 - y0));
    }

    return longest;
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
    const GeoImageSampler* usedSprite = isSpriteUsable(sprite) ? sprite : nullptr;
    const ParticleRenderParams drawParams = withResolvedSize(params, usedSprite != nullptr);
    ParticleRenderBins bins;
    if (!particleRenderBin(drawn, drawParams, area, &bins, cancel, maxThreads)) {
        return false;
    }

    parallelForCancellable(bins.tilesX * bins.tilesY, maxThreads, cancel, [&](int t) {
        TileDrawer drawer { drawParams, usedSprite, target, bins.tileRect(t), std::vector<float>() };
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
                const ParticleRenderParams& chosenParams,
                const RectI& window,
                const GpuImageView& output,
                RenderCancellation& cancel,
                int maxThreads,
                std::string* errorMessage)
{
    errorMessage->clear();
    ParticleRenderParams params = withResolvedSize(chosenParams, false);
    params.orientation = eParticleRenderOrientationScreenFacing;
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
        out[6] = (float)drawnRadius(p, params);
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

bool
normalise(double v[3])
{
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(length > 0.) || !std::isfinite(length)) {
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        v[c] /= length;
    }

    return true;
}

void
cross(const double a[3],
      const double b[3],
      double out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

// The card axes of the quaternion (x, y, z, w): its rotation of world X and Y.
void
setAxesFromOrient(ParticleRenderParticle& p,
                  const double* q)
{
    const double length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(length > 0.) || !std::isfinite(length)) {
        return;
    }
    const double x = q[0] / length;
    const double y = q[1] / length;
    const double z = q[2] / length;
    const double w = q[3] / length;
    p.cardU[0] = 1. - 2. * (y * y + z * z);
    p.cardU[1] = 2. * (x * y + w * z);
    p.cardU[2] = 2. * (x * z - w * y);
    p.cardV[0] = 2. * (x * y - w * z);
    p.cardV[1] = 1. - 2. * (x * x + z * z);
    p.cardV[2] = 2. * (y * z + w * x);
    p.hasCardAxes = true;
}

// The card axes of normal and up, up being null when absent.
void
setAxesFromNormal(ParticleRenderParticle& p,
                  const double* normal,
                  const double* up)
{
    double n[3] = { normal[0], normal[1], normal[2] };
    if (!normalise(n)) {
        return;
    }
    double u[3];
    if (up) {
        const double given[3] = { up[0], up[1], up[2] };
        cross(given, n, u);
    }
    if (!up || !normalise(u)) {
        const bool alongY = std::abs(n[1]) > 1. - 1e-9;
        const double fallback[3] = { 0., alongY ? 0. : 1., alongY ? 1. : 0. };
        cross(fallback, n, u);
        if (!normalise(u)) {
            return;
        }
    }
    double v[3];
    cross(n, u, v);
    for (int c = 0; c < 3; ++c) {
        p.cardU[c] = u[c];
        p.cardV[c] = v[c];
    }
    p.hasCardAxes = true;
}
} // namespace

bool
particleRenderGather(const GeoDetail& detail,
                     const ParticleRenderAttributes& attributes,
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
    const auto apply = [&](const std::string& name,
                           const std::function<void(ParticleRenderParticle&, const double*, int)>& set) {
        if (name.empty()) {
            return true;
        }
        std::vector<double> values;
        int stride = 0;
        if (!readPointAttribute(detail, name.c_str(), &values, &stride, errorMessage)) {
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
    // The orient quaternion when there is one, the normal and up otherwise.
    const auto readCardAxes = [&]() {
        const auto present = [&](const std::string& name, int minimumStride) {
            const GeoAttribute* attribute = name.empty() ? nullptr : detail.findAttribute(eGeoAttribClassPoint, name.c_str());
            return attribute && (attribute->tupleSize() >= minimumStride);
        };
        if (present(attributes.orient, 4)) {
            return apply(attributes.orient, [](ParticleRenderParticle& p, const double* v, int) {
                setAxesFromOrient(p, v);
            });
        }
        if (!present(attributes.normal, 3)) {
            return true;
        }
        std::vector<double> normals;
        std::vector<double> ups;
        int normalStride = 0;
        int upStride = 0;
        if (!readPointAttribute(detail, attributes.normal.c_str(), &normals, &normalStride, errorMessage)) {
            return false;
        }
        if (present(attributes.up, 3) && !readPointAttribute(detail, attributes.up.c_str(), &ups, &upStride, errorMessage)) {
            return false;
        }
        std::size_t k = 0;
        detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
            const std::size_t o = (std::size_t)offset;
            const double* up = (upStride >= 3) ? ups.data() + o * (std::size_t)upStride : nullptr;
            setAxesFromNormal((*particles)[k++], normals.data() + o * (std::size_t)normalStride, up);
        });

        return true;
    };
    const bool read = apply(kGeoParticleAttrPscale, [](ParticleRenderParticle& p, const double* v, int) {
                          p.radius = (float)v[0];
                      })
        && apply(kGeoParticleAttrColour, [](ParticleRenderParticle& p, const double* v, int stride) {
                          for (int c = 0; c < 3; ++c) {
                              p.colour[c] = (float)v[(stride >= 3) ? c : 0];
                          }
                      })
        && apply(kGeoParticleAttrAlpha, [](ParticleRenderParticle& p, const double* v, int) {
                          p.alpha = (float)v[0];
                      })
        && apply(attributes.rotation, [](ParticleRenderParticle& p, const double* v, int) {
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
                      })
        && (!attributes.card || readCardAxes());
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
    shape->setHintToolTip(tr("How each particle is drawn when no Sprite is connected, at the size Size Mode gives.")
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

    KnobChoicePtr sizeMode = createKnob<KnobChoice>(tr("Size Mode").toStdString());
    sizeMode->setName(kParticleRenderParamSizeMode);
    sizeMode->setHintToolTip(tr("What sets the size each particle is drawn at. Cards are always their pscale in "
                                "world units.")
                                 .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("auto", tr("Auto").toStdString(),
                                       tr("Point Size without a Sprite, or with one whose channels a sprite cannot "
                                          "use; Pscale with a usable Sprite.")
                                           .toStdString()));
        options.push_back(ChoiceOption("pointSize", tr("Point Size").toStdString(),
                                       tr("Every particle is Point Size pixels across, whatever its pscale and, in "
                                          "3D, its distance.")
                                           .toStdString()));
        options.push_back(ChoiceOption("pscale", tr("Pscale").toStdString(),
                                       tr("Each particle's radius is its pscale: in pixels in 2D, in world units in "
                                          "3D, shrinking with distance.")
                                           .toStdString()));
        sizeMode->populateChoices(options);
    }
    sizeMode->setDefaultValue((int)eParticleRenderSizeAuto);
    sizeMode->setAnimationEnabled(false);
    page->addKnob(sizeMode);
    _sizeMode = sizeMode;

    KnobDoublePtr pointSize = createKnob<KnobDouble>(tr("Point Size").toStdString());
    pointSize->setName(kParticleRenderParamPointSize);
    pointSize->setHintToolTip(tr("The diameter of every particle in Point Size mode, in pixels of the full-resolution "
                                 "image, so it scales with the render scale.")
                                  .toStdString());
    pointSize->setDefaultValue(1.);
    pointSize->setMinimum(0.);
    pointSize->setDisplayMinimum(0.);
    pointSize->setDisplayMaximum(20.);
    page->addKnob(pointSize);
    _pointSize = pointSize;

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
    blend->setDefaultValue((int)eParticleRenderBlendAdditive);
    blend->setAnimationEnabled(false);
    page->addKnob(blend);
    _blend = blend;

    KnobChoicePtr orientation = createKnob<KnobChoice>(tr("Sprite Orientation").toStdString());
    orientation->setName(kParticleRenderParamSpriteOrientation);
    orientation->setHintToolTip(tr("How each particle's sprite or shape faces the camera.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("screenFacing", tr("Screen Facing").toStdString(),
                                       tr("Flat on the image, turned by the rotation controls.").toStdString()));
        options.push_back(ChoiceOption("card", tr("Card").toStdString(),
                                       tr("A square of side twice the pscale in world space, turned in 3D by the "
                                          "Orient Attribute, or else by the Normal Attribute and Up Attribute, or "
                                          "else facing the camera, and seen through it in perspective. Sprite "
                                          "Rotation and Rotation Random spin it about its normal. Cards need Space "
                                          "3D; in 2D the sprites face the screen. Cards are drawn on the CPU.")
                                           .toStdString()));
        orientation->populateChoices(options);
    }
    orientation->setDefaultValue((int)eParticleRenderOrientationScreenFacing);
    orientation->setAnimationEnabled(false);
    page->addKnob(orientation);
    _spriteOrientation = orientation;

    KnobStringPtr rotationAttribute = createKnob<KnobString>(tr("Rotation Attribute").toStdString());
    rotationAttribute->setName(kParticleRenderParamRotationAttribute);
    rotationAttribute->setDefaultValue(std::string(kParticleRenderAttrAngle));
    rotationAttribute->setAnimationEnabled(false);
    rotationAttribute->setHintToolTip(tr("The point attribute holding each screen-facing sprite's angle, in degrees "
                                         "counter-clockwise. Empty, or an attribute the particles lack, turns none.")
                                          .toStdString());
    page->addKnob(rotationAttribute);
    _rotationAttribute = rotationAttribute;

    KnobDoublePtr spriteRotation = createKnob<KnobDouble>(tr("Sprite Rotation").toStdString());
    spriteRotation->setName(kParticleRenderParamSpriteRotation);
    spriteRotation->setHintToolTip(tr("Degrees counter-clockwise added to every sprite's angle, or spun about every "
                                      "card's normal.")
                                       .toStdString());
    spriteRotation->setDefaultValue(0.);
    spriteRotation->setDisplayMinimum(-180.);
    spriteRotation->setDisplayMaximum(180.);
    page->addKnob(spriteRotation);
    _spriteRotation = spriteRotation;

    KnobDoublePtr rotationRandom = createKnob<KnobDouble>(tr("Rotation Random").toStdString());
    rotationRandom->setName(kParticleRenderParamRotationRandom);
    rotationRandom->setHintToolTip(tr("Turns each sprite or card by its own amount, up to half this many degrees "
                                      "either way. The amount comes from the particle's id, so it stays with the "
                                      "particle from frame to frame.")
                                       .toStdString());
    rotationRandom->setDefaultValue(0.);
    rotationRandom->setMinimum(0.);
    rotationRandom->setDisplayMinimum(0.);
    rotationRandom->setDisplayMaximum(360.);
    page->addKnob(rotationRandom);
    _rotationRandom = rotationRandom;

    KnobBoolPtr alignToVelocity = createKnob<KnobBool>(tr("Align To Velocity").toStdString());
    alignToVelocity->setName(kParticleRenderParamAlignToVelocity);
    alignToVelocity->setHintToolTip(tr("Turns each screen-facing sprite further by the direction it moves in on the "
                                       "image, at every motion blur sample, so its x axis points along its motion. "
                                       "A particle that does not move on the image keeps its angle.")
                                        .toStdString());
    alignToVelocity->setDefaultValue(false);
    alignToVelocity->setAnimationEnabled(false);
    page->addKnob(alignToVelocity);
    _alignToVelocity = alignToVelocity;

    KnobStringPtr orientAttribute = createKnob<KnobString>(tr("Orient Attribute").toStdString());
    orientAttribute->setName(kParticleRenderParamOrientAttribute);
    orientAttribute->setDefaultValue(std::string(kParticleRenderAttrOrient));
    orientAttribute->setAnimationEnabled(false);
    orientAttribute->setHintToolTip(tr("The point attribute holding each card's rotation, a quaternion of 4 values "
                                       "x, y, z, w turning the card's x and y axes from world X and Y. Takes "
                                       "precedence over the Normal Attribute.")
                                        .toStdString());
    page->addKnob(orientAttribute);
    _orientAttribute = orientAttribute;

    KnobStringPtr normalAttribute = createKnob<KnobString>(tr("Normal Attribute").toStdString());
    normalAttribute->setName(kParticleRenderParamNormalAttribute);
    normalAttribute->setDefaultValue(std::string(kParticleRenderAttrNormal));
    normalAttribute->setAnimationEnabled(false);
    normalAttribute->setHintToolTip(tr("The point attribute holding the direction each card faces, used when there "
                                       "is no Orient Attribute. Without either, cards face the camera.")
                                        .toStdString());
    page->addKnob(normalAttribute);
    _normalAttribute = normalAttribute;

    KnobStringPtr upAttribute = createKnob<KnobString>(tr("Up Attribute").toStdString());
    upAttribute->setName(kParticleRenderParamUpAttribute);
    upAttribute->setDefaultValue(std::string(kParticleRenderAttrUp));
    upAttribute->setAnimationEnabled(false);
    upAttribute->setHintToolTip(tr("The point attribute holding the direction a card's y axis leans toward, about "
                                   "its normal. Without it, or along the normal, world +Y is up, or +Z for a card "
                                   "facing along Y.")
                                    .toStdString());
    page->addKnob(upAttribute);
    _upAttribute = upAttribute;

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
    if (const KnobChoicePtr sizeMode = _sizeMode.lock()) {
        const int mode = sizeMode->getValueAtTime(time, 0, view);
        p.sizeMode = (mode == (int)eParticleRenderSizePointSize) ? eParticleRenderSizePointSize : ((mode == (int)eParticleRenderSizePscale) ? eParticleRenderSizePscale : eParticleRenderSizeAuto);
    }
    if (const KnobDoublePtr pointSize = _pointSize.lock()) {
        p.pointSize = std::max(0., pointSize->getValueAtTime(time, 0, view));
    }
    if (const KnobDoublePtr spriteRotation = _spriteRotation.lock()) {
        p.spriteRotation = spriteRotation->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr rotationRandom = _rotationRandom.lock()) {
        p.rotationRandom = std::max(0., rotationRandom->getValueAtTime(time, 0, view));
    }
    if (const KnobBoolPtr alignToVelocity = _alignToVelocity.lock()) {
        p.alignToVelocity = alignToVelocity->getValueAtTime(time, 0, view);
    }
    if (cardsChosen(time, view)) {
        p.orientation = eParticleRenderOrientationCard;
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

bool
ParticleRender::cardsChosen(double time,
                            ViewIdx view) const
{
    const KnobChoicePtr orientation = _spriteOrientation.lock();

    return orientation && (orientation->getValueAtTime(time, 0, view) == (int)eParticleRenderOrientationCard);
}

bool
ParticleRender::cardsDrawnAt(double time,
                             ViewIdx view) const
{
    const KnobChoicePtr space = _space.lock();

    return space && (space->getValueAtTime(time, 0, view) == (int)eGeoParticleSpace3D) && cardsChosen(time, view);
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
                            bool* haveSprite,
                            std::string* warning)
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
    if (!particleRenderReadSprite(*image, sprite, warning)) {
        return false;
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
    ParticleRenderAttributes attributes;
    if (const KnobStringPtr rotation = _rotationAttribute.lock()) {
        attributes.rotation = rotation->getValue();
    }
    // Screen-facing sprites never read the card attributes, so a bad one cannot fail them.
    attributes.card = cardsDrawnAt(time, view);
    if (const KnobStringPtr orient = _orientAttribute.lock()) {
        attributes.orient = orient->getValue();
    }
    if (const KnobStringPtr normal = _normalAttribute.lock()) {
        attributes.normal = normal->getValue();
    }
    if (const KnobStringPtr up = _upAttribute.lock()) {
        attributes.up = up->getValue();
    }
    if (detail && !particleRenderGather(*detail, attributes, particles, &error)) {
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
                                                &cameraToWorld, &cameraToFrame, &usedPath, &error,
                                                SceneEvaluationContext::current().loadSet, [this]() { return aborted(); })) {
        if (!aborted()) {
            setPersistentMessage(eMessageTypeError, tr("No camera to see the particles through: %1").arg(QString::fromStdString(error)).toStdString());
        }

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
                            ParticleRenderParams* params,
                            std::string* notes)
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
    } else {
        QStringList said;
        if (getInput(kInputCamera)) {
            said << tr("Space is 2D, so the camera on Camera is ignored and the particles are drawn in image "
                       "coordinates. Set Space to 3D to see them through it.");
        }
        if (params->orientation == eParticleRenderOrientationCard) {
            said << tr("Sprite Orientation is Card, but cards are only seen through a camera in Space 3D, so the "
                       "sprites face the screen.");
        }
        *notes = said.join(QLatin1Char(' ')).toStdString();
    }

    return true;
}

void
ParticleRender::postNotes(const std::string& warning,
                          const std::string& notes,
                          const std::vector<ParticleRenderParticle>& projected,
                          const ParticleRenderParams& params)
{
    QStringList said;
    if (!warning.empty()) {
        said << QString::fromStdString(warning);
    }
    if (!notes.empty()) {
        said << QString::fromStdString(notes);
    }
    if (sampleCount(params) > 1) {
        const double longest = particleRenderLongestStreak(projected, params);
        if ((longest >= 0.) && (longest < 1.)) {
            said << tr("Motion blur is on, but the longest streak is %1 pixels, so blur is not visible at this "
                       "speed. Widen the shutter or speed the particles up to see it.")
                        .arg(longest, 0, 'g', 2);
        }
    }
    if (said.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(warning.empty() ? eMessageTypeInfo : eMessageTypeWarning, said.join(QLatin1Char(' ')).toStdString());
    }
}

StatusEnum
ParticleRender::render(const RenderActionArgs& args)
{
    std::vector<ParticleRenderParticle> particles;
    ParticleRenderParams params;
    std::string notes;
    if (!prepareDraw(args.time, args.view, args.mappedScale, args.byPassCache, &particles, &params, &notes)) {
        return eStatusFailed;
    }

    GeoImageSampler sprite;
    bool haveSprite = false;
    std::string warning;
    if (!fetchSprite(args, &sprite, &haveSprite, &warning)) {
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
    postNotes(warning, notes, particles, params);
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

    if (getInput(kInputSprite)) {
        return false;
    }
    return !cardsDrawnAt(query.time, query.view);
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
    std::string notes;
    if (!prepareDraw(query.time, query.view, query.mappedScale, false, &particles, &params, &notes)) {
        return eStatusFailed;
    }
    RenderCancellation cancel(this);
    const int threads = appPTR->getNCPUsAvailableForEffect();
    if (!particleRenderProject(&particles, params, cancel, threads)) {
        return eStatusFailed;
    }
    postNotes(std::string(), notes, particles, params);
    if (!query.plane.isColorLayer()) {
        particles.clear();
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
