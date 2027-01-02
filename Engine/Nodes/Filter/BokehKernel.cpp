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

#include "BokehKernel.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <utility>

#include "Engine/Nodes/Filter/LensTable.h"

NATRON_NAMESPACE_ENTER

namespace {
// Samples per side of an edge pixel's supersampling grid.
const int kEdgeSamples = 16;

// A radius beyond which no kernel grows, which keeps the extents' integer conversions finite.
const double kMaxRadius = 1e5;

// The shape in coordinates where the circumscribed circle has radius 1.
struct ShapeTest {
    bool polygon = false;
    int blades = 0;
    double roundness = 1.;
    double angle0 = 0.;
    double apothem = 1.;
    double sector = 0.;
    // The largest radius the shape contains whole in every direction.
    double inner = 1.;

    bool inside(double u,
                double v) const
    {
        const double rho = std::sqrt(u * u + v * v);
        if (!polygon) {
            return rho <= 1.;
        }
        double phi = std::atan2(v, u) - angle0;
        phi -= sector * std::floor(phi / sector);
        const double edge = apothem / std::cos(phi - sector / 2.);
        // At roundness 1 this is exactly 1, so the shape is exactly the disc.
        const double boundary = (1. - roundness) * edge + roundness;

        return rho <= boundary;
    }
};

ShapeTest
makeShapeTest(const BokehShapeParams& params)
{
    ShapeTest test;

    if (params.shape != BokehShape::Blades) {
        return test;
    }
    test.polygon = true;
    test.blades = std::max(3, params.blades);
    test.roundness = std::min(1., std::max(0., std::isfinite(params.roundness) ? params.roundness : 0.));
    test.sector = 2. * M_PI / test.blades;
    test.apothem = std::cos(M_PI / test.blades);
    // A corner points up at rotation 0.
    test.angle0 = M_PI / 2. + (std::isfinite(params.rotation) ? params.rotation : 0.) * M_PI / 180.;
    test.inner = (1. - test.roundness) * test.apothem + test.roundness;

    return test;
}

// The distance from 0 to the nearest and to the farthest point of [a, b].
void
intervalDistances(double a,
                  double b,
                  double* nearest,
                  double* farthest)
{
    *nearest = (a > 0.) ? a : ((b < 0.) ? -b : 0.);
    *farthest = std::max(std::fabs(a), std::fabs(b));
}

double
clampRadius(double r)
{
    return std::isfinite(r) ? std::min(kMaxRadius, std::max(0.5, r)) : 0.5;
}

float
kernelValue(float v)
{
    return (std::isfinite(v) && (v > 0.f)) ? v : 0.f;
}

double
finiteOr(double v,
         double fallback)
{
    return std::isfinite(v) ? v : fallback;
}

double
clamp01(double v,
        double fallback)
{
    return std::min(1., std::max(0., finiteOr(v, fallback)));
}

// The clip disc in the coordinates of ShapeTest.
struct ClipTest {
    bool active = false;
    double cx = 0.;
    double cy = 0.;
    double radius = 0.;

    bool inside(double u,
                double v) const
    {
        const double du = u - cx;
        const double dv = v - cy;

        return du * du + dv * dv <= radius * radius;
    }

    // How much of the box [u0, u1] x [v0, v1] the clip covers: 0 none, 2 all, 1 part of it.
    int classify(double u0,
                 double u1,
                 double v0,
                 double v1) const
    {
        if (!active) {
            return 2;
        }
        double nearU, farU, nearV, farV;
        intervalDistances(u0 - cx, u1 - cx, &nearU, &farU);
        intervalDistances(v0 - cy, v1 - cy, &nearV, &farV);
        if (nearU * nearU + nearV * nearV >= radius * radius) {
            return 0;
        }

        return (farU * farU + farV * farV <= radius * radius) ? 2 : 1;
    }
};

// A clip that holds the disc of radius reach about 0 changes nothing, and is left out.
ClipTest
makeClipTest(const BokehClip& clip,
             double reach)
{
    ClipTest test;

    if (std::isnan(clip.radius) || !std::isfinite(clip.offsetX) || !std::isfinite(clip.offsetY)) {
        return test;
    }
    if (std::isfinite(clip.radius) && (std::hypot(clip.offsetX, clip.offsetY) + reach > clip.radius)) {
        test.active = true;
        test.cx = clip.offsetX;
        test.cy = clip.offsetY;
        test.radius = std::max(0., clip.radius);
    }

    return test;
}

// The texture over the shape: rho is the radius in ShapeTest's coordinates, s the radius as a
// fraction of the shape's boundary in that direction.
struct Texture {
    bool active = false;
    bool gaussian = false;
    bool hole = false;
    double holeRadius = 0.;
    bool ring = false;
    double ringInner = 0.;
    double ringOuter = 0.;
    double ringBrightness = 1.;
    double spherical = 0.;
    double discMix = 1.;
    double gaussianScale = 0.;

    double value(double rho,
                 double s) const
    {
        if (hole && (rho <= holeRadius)) {
            return 0.;
        }
        double t = 1.;
        if (ring) {
            if (s <= ringInner) {
                t = ringBrightness;
            } else if (s < ringOuter) {
                t = ringBrightness + (1. - ringBrightness) * (s - ringInner) / (ringOuter - ringInner);
            }
        }
        if (spherical != 0.) {
            t *= std::max(0., 1. + spherical * (2. * rho * rho - 1.));
        }

        return t;
    }

    double gauss(double rho) const
    {
        return std::exp(-rho * rho * gaussianScale);
    }

    // Whether the texture has an edge or a kink between radii rho0 and rho1, or s0 and s1.
    bool changesWithin(double rho0,
                       double rho1,
                       double s0,
                       double s1) const
    {
        const auto straddles = [](double a, double b, double e) {
            return (a < e) && (b > e);
        };

        return (hole && straddles(rho0, rho1, holeRadius))
            || (ring && (straddles(s0, s1, ringInner) || straddles(s0, s1, ringOuter)));
    }
};

// The Gaussian's standard deviation as a fraction of the radius: 3 sigma reaches the rim.
const double kGaussianSigma = 1. / 3.;

Texture
makeTexture(const BokehShapeParams& params)
{
    Texture tex;

    tex.discMix = clamp01(params.filterShape, 1.);
    tex.gaussian = (tex.discMix < 1.);
    tex.gaussianScale = 1. / (2. * kGaussianSigma * kGaussianSigma);
    tex.hole = params.catadioptric && (finiteOr(params.catadioptricSize, 0.) > 0.);
    tex.holeRadius = tex.hole ? clamp01(params.catadioptricSize, 0.) : 0.;
    const double brightness = std::max(0., finiteOr(params.innerBrightness, 1.));
    tex.ring = (brightness != 1.);
    if (tex.ring) {
        const double size = clamp01(params.innerSize, 0.8);
        const double feather = clamp01(params.innerFeather, 0.5);
        tex.ringBrightness = brightness;
        tex.ringInner = (feather < 0.5) ? 2. * feather * size : size;
        tex.ringOuter = (feather > 0.5) ? size + (2. * feather - 1.) * (1. - size) : size;
    }
    tex.spherical = std::min(1., std::max(-1., finiteOr(params.sphericalAberration, 0.)));
    tex.active = tex.hole || tex.ring || (tex.spherical != 0.);

    return tex;
}

// The radius of (u, v) as a fraction of the shape's boundary in its direction.
double
shapeRadius(const ShapeTest& test,
            double u,
            double v)
{
    const double rho = std::sqrt(u * u + v * v);

    if (!test.polygon) {
        return rho;
    }
    double phi = std::atan2(v, u) - test.angle0;
    phi -= test.sector * std::floor(phi / test.sector);
    const double edge = test.apothem / std::cos(phi - test.sector / 2.);

    return rho / ((1. - test.roundness) * edge + test.roundness);
}

// The kernel weights of shaped(), unnormalised; false when they sum to 0.
bool
shapeWeights(const ShapeTest& test,
             const ClipTest& clip,
             const Texture& tex,
             double rx,
             double ry,
             int hx,
             int hy,
             std::vector<float>* out)
{
    const int w = 2 * hx + 1;
    const int h = 2 * hy + 1;
    const bool plain = !clip.active && !tex.active && !tex.gaussian;
    std::vector<float>& weights = *out;
    weights.assign((std::size_t)w * h, 0.f);
    std::vector<double> gaussWeights;
    if (tex.gaussian) {
        gaussWeights.assign((std::size_t)w * h, 0.);
    }
    double sum = 0.;
    double gaussSum = 0.;

    for (int dy = -hy; dy <= hy; ++dy) {
        const double v0 = (dy - 0.5) / ry;
        const double v1 = (dy + 0.5) / ry;
        double nearV, farV;
        intervalDistances(v0, v1, &nearV, &farV);
        for (int dx = -hx; dx <= hx; ++dx) {
            const double u0 = (dx - 0.5) / rx;
            const double u1 = (dx + 0.5) / rx;
            double nearU, farU;
            intervalDistances(u0, u1, &nearU, &farU);
            const std::size_t index = (std::size_t)(dy + hy) * w + (dx + hx);
            if (nearU * nearU + nearV * nearV >= 1.) {
                // The shape lies within the unit circle.
                continue;
            }
            const int clipCover = clip.classify(u0, u1, v0, v1);
            if (clipCover == 0) {
                continue;
            }
            const double rhoNear = std::sqrt(nearU * nearU + nearV * nearV);
            const double rhoFar = std::sqrt(farU * farU + farV * farV);
            const bool whole = (rhoFar <= test.inner) && (clipCover == 2);
            if (plain) {
                float coverage;
                if (whole) {
                    coverage = 1.f;
                } else {
                    // Offsets from the pixel's centre, symmetric bit for bit, so that a symmetric
                    // shape gives a symmetric kernel.
                    int count = 0;
                    for (int j = 0; j < kEdgeSamples; ++j) {
                        const double v = (dy + ((j + 0.5) / kEdgeSamples - 0.5)) / ry;
                        for (int i = 0; i < kEdgeSamples; ++i) {
                            const double u = (dx + ((i + 0.5) / kEdgeSamples - 0.5)) / rx;
                            if (test.inside(u, v)) {
                                ++count;
                            }
                        }
                    }
                    coverage = (float)count / (float)(kEdgeSamples * kEdgeSamples);
                }
                weights[index] = coverage;
                sum += coverage;
                continue;
            }
            // The fraction of the boundary is at least rho and at most rho over the inner radius.
            if (whole && !tex.changesWithin(rhoNear, rhoFar, rhoNear, rhoFar / test.inner)) {
                // Smooth over the pixel: its centre stands for it.
                const double u = dx / rx;
                const double v = dy / ry;
                const double rho = std::sqrt(u * u + v * v);
                const double t = tex.active ? tex.value(rho, shapeRadius(test, u, v)) : 1.;
                weights[index] = (float)t;
                sum += (float)t;
                if (tex.gaussian) {
                    gaussWeights[index] = t * tex.gauss(rho);
                    gaussSum += gaussWeights[index];
                }
                continue;
            }
            double acc = 0.;
            double gaussAcc = 0.;
            for (int j = 0; j < kEdgeSamples; ++j) {
                const double v = (dy + ((j + 0.5) / kEdgeSamples - 0.5)) / ry;
                for (int i = 0; i < kEdgeSamples; ++i) {
                    const double u = (dx + ((i + 0.5) / kEdgeSamples - 0.5)) / rx;
                    if (!test.inside(u, v) || ((clipCover == 1) && !clip.inside(u, v))) {
                        continue;
                    }
                    const double rho = std::sqrt(u * u + v * v);
                    const double t = tex.active ? tex.value(rho, shapeRadius(test, u, v)) : 1.;
                    acc += t;
                    if (tex.gaussian) {
                        gaussAcc += t * tex.gauss(rho);
                    }
                }
            }
            const double samples = (double)(kEdgeSamples * kEdgeSamples);
            weights[index] = (float)(acc / samples);
            sum += weights[index];
            if (tex.gaussian) {
                gaussWeights[index] = gaussAcc / samples;
                gaussSum += gaussWeights[index];
            }
        }
    }
    if (!(sum > 0.)) {
        return false;
    }
    if (tex.gaussian && (gaussSum > 0.)) {
        // Each normalised on its own, so that the dissolve keeps both at full strength.
        for (std::size_t i = 0; i < weights.size(); ++i) {
            weights[i] = (float)(tex.discMix * weights[i] / sum + (1. - tex.discMix) * gaussWeights[i] / gaussSum);
        }
    }

    return true;
} // shapeWeights

// The aperture's grating, scratches, dust and iris as a transmission over the shape's circumscribed
// circle, the unit disc: size x size samples over [-1, 1], y up; times the aperture map's channel,
// where there is one. Empty when it has neither.
struct ApertureExtras {
    Optics::ApertureFrame frame;
    std::shared_ptr<const std::vector<float>> transmission;
    const BokehApertureMap* map = nullptr;
    int channel = 1;
    // The front filter, where the kernel is traced. A stop point's ray crosses the front element at
    // its footprint, in the lookup's frame, which (c, sn) turns into the image's. feetX and feetY
    // hold the footprint of each mesh vertex when the lens kept them.
    const BokehFrontFilter* filter = nullptr;
    const std::vector<double>* feetX = nullptr;
    const std::vector<double>* feetY = nullptr;
    double c = 1.;
    double sn = 0.;
    double parallaxX = 0.;
    double parallaxY = 0.;

    bool active() const
    {
        return transmission || map || filter;
    }

    void setFilter(const BokehFrontFilter& f,
                   double slopeX,
                   double slopeY,
                   double cosine,
                   double sine)
    {
        if (!f.active()) {
            return;
        }
        filter = &f;
        c = cosine;
        sn = sine;
        if (!f.atStop) {
            const double k = -2. * f.parallax / std::max(f.size, 1e-6);
            parallaxX = k * slopeX;
            parallaxY = k * slopeY;
        }
    }

    // The filter's transmission where a ray crosses the front element at (hx, hy), or the stop when
    // the filter sits there. The filter's size is its extent relative to the element's clear
    // diameter, so a larger filter covers more of the element's footprint.
    double frontAt(double hx,
                   double hy) const
    {
        const double ix = c * hx - sn * hy;
        const double iy = sn * hx + c * hy;
        const double scale = 1. / std::max(filter->size, 1e-6);

        return filter->at(ix * scale + parallaxX, iy * scale + parallaxY);
    }

    double at(double qx,
              double qy) const
    {
        const double x = std::min(1., std::max(-1., qx));
        const double y = std::min(1., std::max(-1., qy));
        double v = 1.;
        if (transmission) {
            v = Optics::sampleApertureAtStop(transmission->data(), frame, x, y);
        }
        if (map && (v > 0.)) {
            Optics::ApertureFrame mapFrame;
            mapFrame.width = BokehApertureMap::kSize;
            mapFrame.height = BokehApertureMap::kSize;
            v *= Optics::sampleApertureAtStop(map->planes[channel].data(), mapFrame, x, y);
        }

        return v;
    }
};

// Below this share of a sample the disc the extras are drawn in covers, the extras read as clear.
const float kApertureCoverFloor = 1e-3f;

// What the transmission of p's layers over size x size samples depends on, with p's own size,
// shape, rotation and image already set aside.
typedef std::array<uint64_t, 24> ApertureTransmissionKey;

ApertureTransmissionKey
apertureTransmissionKey(const Optics::ApertureParams& p,
                        int size)
{
    const double values[22] = {
        p.irisSize,
        p.irisSoftness,
        p.gratingStrength,
        p.gratingDensity,
        p.gratingLength,
        p.gratingWidth,
        p.gratingSoftness,
        p.scratchesStrength,
        p.scratchesDensity,
        p.scratchesLength,
        p.scratchesWidth,
        p.scratchesRotation,
        p.scratchesRotationVariation,
        p.scratchesSoftness,
        p.scratchesParallaxX,
        p.scratchesParallaxY,
        p.dustStrength,
        p.dustDensity,
        p.dustRadius,
        p.dustSoftness,
        p.dustParallaxX,
        p.dustParallaxY,
    };
    ApertureTransmissionKey key = {};
    for (int i = 0; i < 22; ++i) {
        key[i] = std::bit_cast<uint64_t>(values[i]);
    }
    key[22] = (uint64_t)(uint32_t)p.blades;
    key[23] = (uint64_t)(uint32_t)size;

    return key;
}

// Every kernel of a frame at one size shares its layers' transmission, and a frame of traced
// kernels builds thousands: rasterising the dust's specks for each would dominate their build.
class ApertureTransmissionCache {
public:
    static ApertureTransmissionCache& global()
    {
        static ApertureTransmissionCache cache;

        return cache;
    }

    std::shared_ptr<const std::vector<float>> find(const ApertureTransmissionKey& key)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
            if (it->key == key) {
                _entries.splice(_entries.begin(), _entries, it);

                return _entries.front().value;
            }
        }

        return std::shared_ptr<const std::vector<float>>();
    }

    void insert(const ApertureTransmissionKey& key,
                const std::shared_ptr<const std::vector<float>>& value)
    {
        const std::size_t bytes = value->size() * sizeof(float);
        if (bytes > kBudgetBytes) {
            return;
        }
        std::lock_guard<std::mutex> lock(_mutex);
        for (const Entry& e : _entries) {
            if (e.key == key) {
                return;
            }
        }
        _entries.push_front(Entry { key, value });
        _bytes += bytes;
        while (_bytes > kBudgetBytes) {
            _bytes -= _entries.back().value->size() * sizeof(float);
            _entries.pop_back();
        }
    }

private:
    struct Entry {
        ApertureTransmissionKey key;
        std::shared_ptr<const std::vector<float>> value;
    };

    static constexpr std::size_t kBudgetBytes = std::size_t(64) << 20;

    std::mutex _mutex;
    std::list<Entry> _entries;
    std::size_t _bytes = 0;
};

ApertureExtras
makeApertureExtras(const BokehShapeParams& shape,
                   int size)
{
    ApertureExtras extras;

    if (shape.activeMask() && (shape.shape != BokehShape::Image)) {
        extras.map = shape.mask.get();
        extras.channel = std::clamp(shape.maskChannel, 0, 3);
    }
    if (shape.shape != BokehShape::Image) {
        extras.setFilter(shape.frontFilter, shape.filterSlopeX, shape.filterSlopeY, 1., 0.);
    }
    if (!bokehApertureHasLayers(shape.aperture) || (shape.shape == BokehShape::Image)) {
        return extras;
    }
    // The model's own shape, a disc of the iris's circumscribed circle, is divided out again, so
    // that only the iris's edge antialiases the kernel's.
    Optics::ApertureParams p = shape.aperture;
    p.sizeX = 1.;
    p.sizeY = 1.;
    p.roundness = 1.;
    p.softness = 0.;
    p.rotation = 0.;
    p.imageStrength = 0.;
    extras.frame.width = size;
    extras.frame.height = size;
    ApertureTransmissionCache& cache = ApertureTransmissionCache::global();
    const ApertureTransmissionKey key = apertureTransmissionKey(p, size);
    extras.transmission = cache.find(key);
    if (extras.transmission) {
        return extras;
    }
    Optics::ApertureParams clear = p;
    clear.gratingStrength = 0.;
    clear.scratchesStrength = 0.;
    clear.dustStrength = 0.;
    clear.irisSize = 1.;
    clear.irisSoftness = 0.;
    const std::size_t n = (std::size_t)size * size;
    std::vector<float> masked(n, 0.f);
    std::vector<float> open(n, 0.f);
    const Optics::ApertureImage noImage;
    if (!Optics::rasteriseApertureRows(Optics::buildApertureTables(p, extras.frame, 0, 0), noImage, 0, size, masked.data(), (std::size_t)size)
        || !Optics::rasteriseApertureRows(Optics::buildApertureTables(clear, extras.frame, 0, 0), noImage, 0, size, open.data(), (std::size_t)size)) {
        return extras;
    }
    std::shared_ptr<std::vector<float>> transmission = std::make_shared<std::vector<float>>(n);
    for (std::size_t i = 0; i < n; ++i) {
        (*transmission)[i] = (open[i] > kApertureCoverFloor) ? std::min(1.f, std::max(0.f, masked[i] / open[i])) : 1.f;
    }
    extras.transmission = transmission;
    cache.insert(key, extras.transmission);

    return extras;
}

// The extras sampled at the resolution of a kernel of halo hx x hy, or finer.
int
apertureExtrasSize(int hx,
                   int hy)
{
    return std::max(64, 2 * std::max(hx, hy) + 2);
}

// Scales weights, w x h from (-hx, -hy), by the extras at toQ(dx, dy); false, leaving them as they
// were, when nothing would be left.
template <typename ToQ>
bool
applyApertureExtras(const ApertureExtras& extras,
                    int hx,
                    int hy,
                    ToQ toQ,
                    std::vector<float>* weights,
                    double o = 1.,
                    double c = 1.,
                    double sn = 0.)
{
    const int w = 2 * hx + 1;
    std::vector<float> scaled(*weights);
    double sum = 0.;

    for (int dy = -hy; dy <= hy; ++dy) {
        for (int dx = -hx; dx <= hx; ++dx) {
            float& v = scaled[(std::size_t)(dy + hy) * w + (dx + hx)];
            if (v == 0.f) {
                continue;
            }
            double qx;
            double qy;
            toQ(dx, dy, &qx, &qy);
            double t = extras.at(qx, qy);
            if (extras.filter && (t > 0.)) {
                // The stop point whose ray lands on iris point q: q = o R s. Without the mesh there
                // is no footprint, so the filter is read at the stop point.
                t *= extras.frontAt(o * (c * qx + sn * qy), o * (-sn * qx + c * qy));
            }
            v = (float)(v * t);
            sum += v;
        }
    }
    if (!(sum > 0.)) {
        return false;
    }
    weights->swap(scaled);

    return true;
}

// Near a line focus (astigmatism) a traced kernel is a long thin line; thinner than this, in pixels,
// it would fall between the sample points, and pixels a little nearer the line focus would vanish
// next to neighbours drawn at full length.
const double kTracedMinThickness = 0.33;

// Cuts weights, rows of 2 *hx + 1 from dy = -*hy, to the offsets |dx| <= capX and |dy| <= capY.
void
cropWeights(int capX,
            int capY,
            int* hx,
            int* hy,
            std::vector<float>* weights)
{
    const int cx = std::clamp(capX, 0, *hx);
    const int cy = std::clamp(capY, 0, *hy);
    if ((cx == *hx) && (cy == *hy)) {
        return;
    }
    const std::size_t width = (std::size_t)(2 * *hx + 1);
    const std::size_t cropped = (std::size_t)(2 * cx + 1);
    std::vector<float> out(cropped * (std::size_t)(2 * cy + 1));
    for (int dy = -cy; dy <= cy; ++dy) {
        const float* row = weights->data() + (std::size_t)(dy + *hy) * width + (std::size_t)(*hx - cx);
        std::copy(row, row + cropped, out.data() + (std::size_t)(dy + cy) * cropped);
    }
    weights->swap(out);
    *hx = cx;
    *hy = cy;
}

// A traced kernel in the iris's coordinates q, image-aligned with the iris's circumscribed circle of
// radius 1: q is inv applied to a pixel offset less (offX, offY), inv row by row.
struct TracedShape {
    double inv[4] = { 1., 0., 0., 1. };
    double offX = 0.;
    double offY = 0.;
    // What the lens's other rims cut out of the stop, null when nothing. A stop point s is drawn at
    // q = o R s / ch, R the rotation by (rimC, rimS) to the field's direction: the cut fades with
    // the character by growing away from the iris.
    const LensTrace::RimOutline* rim = nullptr;
    double rimO = 1.;
    double rimC = 1.;
    double rimS = 0.;
    double rimCh = 1.;
    double rimMin = 0.;
    double rimMax = 0.;
    double rimSlope = 0.;
    // The rim's feather width, in q.
    double soft = 0.;
    double character = 1.;
    int nRings = 0;
    const double* ringScale = nullptr;
    const double* ringWeight = nullptr;

    // The profile at fraction s of the iris's boundary: the lens's nested rings, blended with the
    // flat ideal lens by the character.
    double density(double s) const
    {
        double d = 0.;
        for (int i = 0; i < nRings; ++i) {
            if (s <= ringScale[i]) {
                d += ringWeight[i];
            }
        }

        return character * std::max(0., d) + (1. - character);
    }

    // Whether a ring's edge lies strictly between s0 and s1; the outermost, at the iris's own
    // boundary, is the iris's edge.
    bool ringEdgeWithin(double s0,
                        double s1) const
    {
        for (int i = 0; i < nRings; ++i) {
            if ((ringWeight[i] != 0.) && (ringScale[i] < 1.) && (ringScale[i] > s0) && (ringScale[i] < s1)) {
                return true;
            }
        }

        return false;
    }

    void setRim(const LensTrace::RimOutline& outline,
                double o,
                double c,
                double s,
                double ch)
    {
        rim = &outline;
        rimO = o;
        rimC = c;
        rimS = s;
        rimCh = ch;
        rimMin = outline.inner();
        rimMax = outline.outer();
        rimSlope = outline.slope();
    }

    // The rim outline's edge() at q, in q: positive inside. *dist gets q's distance from its centre.
    double rimEdge(double qx,
                   double qy,
                   double* dist = nullptr) const
    {
        const double x = rimCh * rimO * (rimC * qx + rimS * qy);
        const double y = rimCh * rimO * (-rimS * qx + rimC * qy);
        if (dist) {
            *dist = std::hypot(x - rim->cx, y - rim->cy) / rimCh;
        }

        return rim->edge(x, y) / rimCh;
    }

    double clipValue(double qx,
                     double qy) const
    {
        const double e = rimEdge(qx, qy);
        if (soft <= 0.) {
            return (e >= 0.) ? 1. : 0.;
        }

        return std::min(1., std::max(0., 0.5 + e / soft));
    }

    // Bounds on rimEdge() within reach of q.
    void rimEdgeWithin(double qx,
                       double qy,
                       double reach,
                       double* lo,
                       double* hi) const
    {
        double d;
        const double e = rimEdge(qx, qy, &d);
        *lo = rimMin / rimCh - (d + reach);
        *hi = rimMax / rimCh - std::max(0., d - reach);
        if (d > reach) {
            // Along the outline's angle the radius changes by at most rimSlope per radian.
            const double v = reach * (1. + rimSlope / (rimCh * (d - reach)));
            *lo = std::max(*lo, e - v);
            *hi = std::min(*hi, e + v);
        }
    }
};

// The traced kernel's weights, unnormalised, as shapeWeights() gives a procedural one; false when
// they sum to 0. Pixels whose footprint crosses no edge of the iris, the rim outline, a ring or the
// texture take their centre's value.
bool
tracedWeights(const ShapeTest& test,
              const TracedShape& k,
              bool clips,
              const Texture& tex,
              int hx,
              int hy,
              std::vector<float>* out)
{
    const int w = 2 * hx + 1;
    const int h = 2 * hy + 1;
    std::vector<float>& weights = *out;
    weights.assign((std::size_t)w * h, 0.f);
    std::vector<double> gaussWeights;
    if (tex.gaussian) {
        gaussWeights.assign((std::size_t)w * h, 0.);
    }
    // How far from its centre, in q, a pixel reaches; the fraction of the boundary changes by at
    // most 1 / inner per unit of q.
    const double reach = 0.5 * (std::hypot(k.inv[0], k.inv[2]) + std::hypot(k.inv[1], k.inv[3]));
    const double sReach = reach / std::max(1e-6, test.inner);
    const bool clip = clips && k.rim;
    const double half = 0.5 * k.soft;
    double sum = 0.;
    double gaussSum = 0.;

    for (int dy = -hy; dy <= hy; ++dy) {
        for (int dx = -hx; dx <= hx; ++dx) {
            const double px = dx - k.offX;
            const double py = dy - k.offY;
            const double qx = k.inv[0] * px + k.inv[1] * py;
            const double qy = k.inv[2] * px + k.inv[3] * py;
            const double rho = std::sqrt(qx * qx + qy * qy);
            if (rho - reach >= 1.) {
                continue;
            }
            const double s = shapeRadius(test, qx, qy);
            const double s0 = std::max(0., s - sReach);
            const double s1 = s + sReach;
            if (s0 >= 1.) {
                continue;
            }
            bool smooth = (s1 <= 1.) && !k.ringEdgeWithin(s0, s1) && !tex.changesWithin(std::max(0., rho - reach), rho + reach, s0, s1);
            if (clip) {
                double lo, hi;
                k.rimEdgeWithin(qx, qy, reach, &lo, &hi);
                if (hi <= -half) {
                    continue;
                }
                const auto straddles = [lo, hi](double e) {
                    return (lo < e) && (hi > e);
                };
                if (straddles(-half) || ((half > 0.) && straddles(half))) {
                    smooth = false;
                }
            }
            const std::size_t index = (std::size_t)(dy + hy) * w + (dx + hx);
            if (smooth) {
                double v = k.density(s) * (tex.active ? tex.value(rho, s) : 1.);
                if (clip) {
                    v *= k.clipValue(qx, qy);
                }
                weights[index] = (float)v;
                sum += weights[index];
                if (tex.gaussian) {
                    gaussWeights[index] = v * tex.gauss(rho);
                    gaussSum += gaussWeights[index];
                }
                continue;
            }
            double acc = 0.;
            double gaussAcc = 0.;
            for (int j = 0; j < kEdgeSamples; ++j) {
                const double sy = py + ((j + 0.5) / kEdgeSamples - 0.5);
                for (int i = 0; i < kEdgeSamples; ++i) {
                    const double sx = px + ((i + 0.5) / kEdgeSamples - 0.5);
                    const double ux = k.inv[0] * sx + k.inv[1] * sy;
                    const double uy = k.inv[2] * sx + k.inv[3] * sy;
                    if (!test.inside(ux, uy)) {
                        continue;
                    }
                    const double r = std::sqrt(ux * ux + uy * uy);
                    const double f = shapeRadius(test, ux, uy);
                    double v = k.density(f) * (tex.active ? tex.value(r, f) : 1.);
                    if (clip && (v > 0.)) {
                        v *= k.clipValue(ux, uy);
                    }
                    acc += v;
                    if (tex.gaussian) {
                        gaussAcc += v * tex.gauss(r);
                    }
                }
            }
            const double samples = (double)(kEdgeSamples * kEdgeSamples);
            weights[index] = (float)(acc / samples);
            sum += weights[index];
            if (tex.gaussian) {
                gaussWeights[index] = gaussAcc / samples;
                gaussSum += gaussWeights[index];
            }
        }
    }
    if (!(sum > 0.)) {
        return false;
    }
    if (tex.gaussian && (gaussSum > 0.)) {
        for (std::size_t i = 0; i < weights.size(); ++i) {
            weights[i] = (float)(tex.discMix * weights[i] / sum + (1. - tex.discMix) * gaussWeights[i] / gaussSum);
        }
    }

    return true;
} // tracedWeights

// Finer than this, in pixels, the stop is splatted through a spot mesh, so that the samples' tent
// footprints overlap and a smooth spot shows no moire.
const double kMeshSplatStep = 0.5;

// Blocks of a mesh cell whose image misses the window are integrated only for the share of the light
// the window cuts, with about this many samples a side per cell rather than the splat's spacing.
const int kFarCellSamples = 32;

// Slack, in pixels, on a block's image bounds for the rounding of the samples' bilinear positions.
const double kWindowSlack = 1e-3;

// Slack, in the iris's coordinates, on the bounds that let a block of samples skip their weights.
const double kUniformSlack = 1e-9;

// Samples a side of the blocks a mesh cell's samples are classified in.
const int kMeshBlockSide = 16;

// What meshWeights() does with a block of a cell's samples: nothing; splat them, testing each's
// weight or not; or only add them to the sums.
enum class BlockMode {
    Skip,
    Splat,
    UniformSplat,
    Sum,
    UniformSum,
};

// The weights of a kernel a square spot mesh draws, unnormalised, within offsets hx and hy; false
// when they sum to 0. vx and vy hold each mesh vertex's pixel offset, NaN where the mesh has none; a
// stop point s takes the iris at q = o R s, R the rotation by (c, sn). *clipped, when set, takes the
// fraction of the kernel's weight that falls outside hx and hy. Unless exact, light that lands
// outside the window is integrated coarsely, or not at all when neither *clipped nor a Gaussian mix
// needs the whole stop's sum; the weights within the window are the same either way.
bool
meshWeights(const ShapeTest& test,
            const TracedShape& k,
            bool clips,
            const Texture& tex,
            const ApertureExtras* extras,
            const std::vector<double>& vx,
            const std::vector<double>& vy,
            double o,
            double c,
            double sn,
            int hx,
            int hy,
            std::vector<float>* out,
            double* clipped,
            bool exact = false)
{
    const int n = (int)std::lround(std::sqrt((double)vx.size()));
    const double step = 2. / (n - 1);
    const int w = 2 * hx + 1;
    const int h = 2 * hy + 1;
    std::vector<double> acc((std::size_t)w * h, 0.);
    std::vector<double> gaussAcc;
    if (tex.gaussian) {
        gaussAcc.assign(acc.size(), 0.);
    }
    const bool clip = clips && k.rim;
    const auto splat = [w, h, hx, hy](std::vector<double>& to, double x, double y, double v) {
        const double fx = std::floor(x);
        const double fy = std::floor(y);
        const double ax = x - fx;
        const double ay = y - fy;
        const int ix = (int)fx + hx;
        const int iy = (int)fy + hy;
        const double wx[2] = { 1. - ax, ax };
        const double wy[2] = { 1. - ay, ay };
        for (int j = 0; j < 2; ++j) {
            for (int i = 0; i < 2; ++i) {
                if ((ix + i >= 0) && (ix + i < w) && (iy + j >= 0) && (iy + j < h)) {
                    to[(std::size_t)(iy + j) * w + ix + i] += v * wx[i] * wy[j];
                }
            }
        }
    };
    // The stop's weight at s, each sample standing for weight; *rho takes the iris radius there.
    const auto stopValue = [&test, &tex, &k, clip, extras, o, c, sn](double sx, double sy, double gx, double gy, double weight, double* rho) {
        const double qx = o * (c * sx - sn * sy);
        const double qy = o * (sn * sx + c * sy);
        if (!test.inside(qx, qy)) {
            return 0.;
        }
        double v = weight;
        *rho = std::sqrt(qx * qx + qy * qy);
        if (tex.active) {
            v *= tex.value(*rho, shapeRadius(test, qx, qy));
        }
        if (clip && (v > 0.)) {
            v *= k.clipValue(qx, qy);
        }
        if (extras && (v > 0.)) {
            v *= extras->at(qx, qy);
            if (extras->filter) {
                v *= extras->frontAt(gx, gy);
            }
        }

        return v;
    };
    // A splat at x reaches the window when -hx - 1 < x < hx + 1.
    const double left = -hx - 1. - kWindowSlack;
    const double right = hx + 1. + kWindowSlack;
    const double bottom = -hy - 1. - kWindowSlack;
    const double top = hy + 1. + kWindowSlack;
    double sum = 0.;
    double farSum = 0.;
    double gaussSum = 0.;
    bool approximate = false;
    std::vector<BlockMode> modes;

    for (int cj = 0; cj + 1 < n; ++cj) {
        for (int ci = 0; ci + 1 < n; ++ci) {
            const double x0 = -1. + ci * step;
            const double y0 = -1. + cj * step;
            const double nx = std::min(std::max(0., x0 + step), std::max(x0, 0.));
            const double ny = std::min(std::max(0., y0 + step), std::max(y0, 0.));
            if (nx * nx + ny * ny > 1.) {
                continue;
            }
            const std::size_t id[4] = { (std::size_t)cj * n + ci, (std::size_t)cj * n + ci + 1, (std::size_t)(cj + 1) * n + ci, (std::size_t)(cj + 1) * n + ci + 1 };
            bool valid = true;
            for (std::size_t i : id) {
                valid = valid && !std::isnan(vx[i]) && !std::isnan(vy[i]);
            }
            if (!valid) {
                continue;
            }
            double edge = 0.;
            const int pairs[6][2] = { { 0, 1 }, { 2, 3 }, { 0, 2 }, { 1, 3 }, { 0, 3 }, { 1, 2 } };
            for (const auto& e : pairs) {
                edge = std::max(edge, std::hypot(vx[id[e[0]]] - vx[id[e[1]]], vy[id[e[0]]] - vy[id[e[1]]]));
            }
            const int m = std::min(1024, std::max(1, (int)std::ceil(edge / kMeshSplatStep)));
            // Each sample stands for an equal share of the stop's area.
            const double area = 1. / ((double)m * m);
            const auto foot = [&](double al, double be, double sx, double sy, double* gx, double* gy) {
                if (!extras || !extras->feetX || !extras->filter || extras->filter->atStop) {
                    *gx = sx;
                    *gy = sy;

                    return;
                }
                const double w00 = (1. - al) * (1. - be);
                const double w10 = al * (1. - be);
                const double w01 = (1. - al) * be;
                const double w11 = al * be;
                const std::vector<double>& fx = *extras->feetX;
                const std::vector<double>& fy = *extras->feetY;
                *gx = w00 * fx[id[0]] + w10 * fx[id[1]] + w01 * fx[id[2]] + w11 * fx[id[3]];
                *gy = w00 * fy[id[0]] + w10 * fy[id[1]] + w01 * fy[id[2]] + w11 * fy[id[3]];
            };
            const auto at = [&vx, &vy, &id](double al, double be, double* px, double* py) {
                const double w00 = (1. - al) * (1. - be);
                const double w10 = al * (1. - be);
                const double w01 = (1. - al) * be;
                const double w11 = al * be;
                *px = w00 * vx[id[0]] + w10 * vx[id[1]] + w01 * vx[id[2]] + w11 * vx[id[3]];
                *py = w00 * vy[id[0]] + w10 * vy[id[1]] + w01 * vy[id[2]] + w11 * vy[id[3]];
            };
            // The cell's samples are classified in square blocks. Where a block's image misses the
            // window its samples are not splatted. Where its part of the stop lies wholly outside the
            // iris or the rim's cut its samples weigh nothing, and well inside both they weigh their
            // area alone, so neither needs testing sample by sample. A Gaussian mix normalises by
            // the whole stop's sums, so its far samples are all taken, in the order a full splat
            // takes them.
            const int stride = (exact || tex.gaussian) ? 1 : (m + kFarCellSamples - 1) / kFarCellSamples;
            const int side = std::min(m, std::max(kMeshBlockSide, stride));
            const int blocks = (m + side - 1) / side;
            modes.resize((std::size_t)blocks);
            for (int b0 = 0; b0 < m; b0 += side) {
                const int b1 = std::min(m, b0 + side);
                for (int i = 0; i < blocks; ++i) {
                    const int a0 = i * side;
                    const int a1 = std::min(m, a0 + side);
                    BlockMode& mode = modes[(std::size_t)i];
                    mode = BlockMode::Splat;
                    if (!exact) {
                        // A bilinear patch lies within the hull of its corners.
                        double minX = std::numeric_limits<double>::infinity();
                        double maxX = -minX;
                        double minY = minX;
                        double maxY = -minX;
                        for (int corner = 0; corner < 4; ++corner) {
                            double px, py;
                            at((double)((corner & 1) ? a1 : a0) / m, (double)((corner & 2) ? b1 : b0) / m, &px, &py);
                            minX = std::min(minX, px);
                            maxX = std::max(maxX, px);
                            minY = std::min(minY, py);
                            maxY = std::max(maxY, py);
                        }
                        if ((maxX < left) || (minX > right) || (maxY < bottom) || (minY > top)) {
                            mode = (clipped || tex.gaussian) ? BlockMode::Sum : BlockMode::Skip;
                            approximate = approximate || (mode == BlockMode::Skip);
                        }
                    }
                    const double sx0 = x0 + (double)a0 / m * step;
                    const double sx1 = x0 + (double)a1 / m * step;
                    const double sy0 = y0 + (double)b0 / m * step;
                    const double sy1 = y0 + (double)b1 / m * step;
                    double nearX, farX, nearY, farY;
                    intervalDistances(sx0, sx1, &nearX, &farX);
                    intervalDistances(sy0, sy1, &nearY, &farY);
                    if (std::hypot(nearX, nearY) > 1. + kUniformSlack) {
                        mode = BlockMode::Skip;
                        continue;
                    }
                    bool uniform = !tex.active && !extras && (std::hypot(farX, farY) < test.inner - kUniformSlack);
                    if (clip && (mode != BlockMode::Skip)) {
                        const double cx = 0.5 * (sx0 + sx1);
                        const double cy = 0.5 * (sy0 + sy1);
                        double lo, hi;
                        k.rimEdgeWithin(o * (c * cx - sn * cy), o * (sn * cx + c * cy), 0.5 * std::hypot(sx1 - sx0, sy1 - sy0) + kUniformSlack, &lo, &hi);
                        if (hi < -0.5 * k.soft - kUniformSlack) {
                            mode = BlockMode::Skip;
                            continue;
                        }
                        uniform = uniform && (lo > 0.5 * k.soft + kUniformSlack);
                    }
                    if ((mode == BlockMode::Sum) && (stride > 1)) {
                        // Only the share of the light the window cuts needs these, so a sample per
                        // stride a side will do.
                        mode = BlockMode::Skip;
                        approximate = true;
                        const int ca = (a1 - a0 + stride - 1) / stride;
                        const int cb = (b1 - b0 + stride - 1) / stride;
                        const double weight = area * ((double)(a1 - a0) * (b1 - b0) / ((double)ca * cb));
                        for (int y = 0; y < cb; ++y) {
                            const double be = (b0 + (y + 0.5) * (b1 - b0) / cb) / m;
                            for (int x = 0; x < ca; ++x) {
                                const double al = (a0 + (x + 0.5) * (a1 - a0) / ca) / m;
                                double rho = 0.;
                                const double fsx = x0 + al * step, fsy = y0 + be * step;
                                double gx, gy;
                                foot(al, be, fsx, fsy, &gx, &gy);
                                const double v = stopValue(fsx, fsy, gx, gy, weight, &rho);
                                if (v > 0.) {
                                    farSum += v;
                                }
                            }
                        }
                        continue;
                    }
                    if (uniform) {
                        mode = (mode == BlockMode::Sum) ? BlockMode::UniformSum : BlockMode::UniformSplat;
                    }
                }
                for (int bb = b0; bb < b1; ++bb) {
                    const double be = (bb + 0.5) / m;
                    for (int i = 0; i < blocks; ++i) {
                        const BlockMode mode = modes[(std::size_t)i];
                        if (mode == BlockMode::Skip) {
                            continue;
                        }
                        const bool uniform = (mode == BlockMode::UniformSplat) || (mode == BlockMode::UniformSum);
                        const bool draw = (mode == BlockMode::Splat) || (mode == BlockMode::UniformSplat);
                        const int a1 = std::min(m, (i + 1) * side);
                        for (int a = i * side; a < a1; ++a) {
                            const double al = (a + 0.5) / m;
                            const double sx = x0 + al * step;
                            const double sy = y0 + be * step;
                            double rho = 0.;
                            double v = area;
                            if (!uniform) {
                                double gx, gy;
                                foot(al, be, sx, sy, &gx, &gy);
                                v = stopValue(sx, sy, gx, gy, area, &rho);
                            } else if (tex.gaussian) {
                                const double qx = o * (c * sx - sn * sy);
                                const double qy = o * (sn * sx + c * sy);
                                rho = std::sqrt(qx * qx + qy * qy);
                            }
                            if (!(v > 0.)) {
                                continue;
                            }
                            double px = 0.;
                            double py = 0.;
                            if (draw) {
                                at(al, be, &px, &py);
                                splat(acc, px, py, v);
                            }
                            sum += v;
                            if (tex.gaussian) {
                                const double g = v * tex.gauss(rho);
                                if (draw) {
                                    splat(gaussAcc, px, py, g);
                                }
                                gaussSum += g;
                            }
                        }
                    }
                }
            }
        }
    }
    if (approximate && !(sum > 0.)) {
        // With nothing kept, whether the stop passes any light at all decides between an empty kernel
        // and fromTraced()'s next fallback, so that is counted exactly.
        return meshWeights(test, k, clips, tex, extras, vx, vy, o, c, sn, hx, hy, out, clipped, true);
    }
    sum += farSum;
    if (!(sum > 0.)) {
        return false;
    }
    std::vector<float>& weights = *out;
    weights.assign(acc.size(), 0.f);
    const bool mix = tex.gaussian && (gaussSum > 0.);
    double kept = 0.;
    for (std::size_t i = 0; i < acc.size(); ++i) {
        const double v = mix ? tex.discMix * acc[i] / sum + (1. - tex.discMix) * gaussAcc[i] / gaussSum : acc[i] / sum;
        kept += v;
        weights[i] = mix ? (float)v : (float)acc[i];
    }
    if (clipped) {
        *clipped = std::max(0., 1. - kept);
    }

    return true;
} // meshWeights
} // anonymous namespace

BokehKernel::BokehKernel()
    : _haloX(0)
    , _haloY(0)
    , _weights(1, 1.f)
{
}

std::shared_ptr<const BokehApertureMap>
BokehApertureMap::make(const Optics::ApertureParams& p,
                       const float* image,
                       int width,
                       int height,
                       int channels,
                       int maxThreads)
{
    Optics::ApertureImage source;
    source.pixels = image;
    source.width = width;
    source.height = height;
    source.channels = channels;
    if (source.empty()) {
        return std::shared_ptr<const BokehApertureMap>();
    }
    // Only the map: a polygon whose inscribed circle is past the mask's corners as the shape, so that
    // nothing but the image multiplies the mask. The map's square spans the mask when its fit is 1.
    Optics::ApertureParams q;
    q.sizeX = 4.;
    q.sizeY = 4.;
    q.roundness = 0.;
    q.imageStrength = 1.;
    q.imageSizeX = 1.;
    q.imageSizeY = 1.;
    q.imageBlack = 0.;
    q.imageWhite = 1.;
    q.imageFit = p.imageFit;
    q.imageRotation = p.imageRotation;
    q.imageFitLongerSide = true;
    Optics::ApertureFrame frame;
    frame.width = kSize;
    frame.height = kSize;
    const std::size_t n = (std::size_t)kSize * kSize;
    std::vector<float> rgb(3 * n, 0.f);
    if (!Optics::rasteriseApertureRgb(q, frame, source, rgb.data(), maxThreads)) {
        return std::shared_ptr<const BokehApertureMap>();
    }
    std::shared_ptr<BokehApertureMap> map = std::make_shared<BokehApertureMap>();
    for (int c = 0; c < 4; ++c) {
        map->planes[c].resize(n);
    }
    double sum[4] = { 0., 0., 0., 0. };
    // Open is decided from the image rather than the planes: the rasteriser fades the image's outer
    // half texel into the black beyond it, so even a white map fitted exactly to the circle leaves
    // planes below 1 at its rim. A map is open when its fitted extent holds the circle and every texel
    // the circle's bilinear reads touch is white; rotation turns the image about the circle's centre,
    // so neither test depends on it.
    bool open[4] = { true, true, true, true };
    {
        const double fit = std::max(std::isfinite(p.imageFit) ? p.imageFit : 1., 0.);
        const double longer = (double)std::max(width, height);
        const double halfW = fit * width / longer;
        const double halfH = fit * height / longer;
        const bool holds = (halfW >= 1.) && (halfH >= 1.);
        const double stepX = 2. * halfW / width;
        const double stepY = 2. * halfH / height;
        for (int c = 0; c < 4; ++c) {
            open[c] = holds;
        }
        for (int y = 0; y < height && holds; ++y) {
            const double ny = std::max(0., std::fabs((y + 0.5) * stepY - halfH) - stepY);
            for (int x = 0; x < width; ++x) {
                const double nx = std::max(0., std::fabs((x + 0.5) * stepX - halfW) - stepX);
                if (nx * nx + ny * ny >= 1.) {
                    continue;
                }
                const float* texel = image + ((std::size_t)y * width + x) * channels;
                for (int c = 0; c < 3; ++c) {
                    const bool white = (texel[(channels == 3) ? c : 0] >= 1.f);
                    open[c] = open[c] && white;
                    open[3] = open[3] && white;
                }
            }
        }
    }
    std::size_t inside = 0;
    uint64_t hash = 1469598103934665603ull;
    for (int y = 0; y < kSize; ++y) {
        const double fy = -1. + 2. * (y + 0.5) / kSize;
        for (int x = 0; x < kSize; ++x) {
            const double fx = -1. + 2. * (x + 0.5) / kSize;
            const bool in = (fx * fx + fy * fy <= 1.);
            inside += in ? 1 : 0;
            const std::size_t i = (std::size_t)y * kSize + x;
            for (int c = 0; c < 3; ++c) {
                const float v = std::min(1.f, std::max(0.f, rgb[3 * i + c]));
                map->planes[c][i] = v;
                sum[c] += in ? v : 0.;
                hash = (hash ^ std::bit_cast<uint32_t>(v)) * 1099511628211ull;
            }
            const float m = (map->planes[0][i] + map->planes[1][i] + map->planes[2][i]) / 3.f;
            map->planes[3][i] = m;
            sum[3] += in ? m : 0.;
        }
    }
    for (int c = 0; c < 4; ++c) {
        map->blocked[c] = !(sum[c] > 0.);
        map->open[c] = open[c];
        map->mean[c] = (inside > 0) ? sum[c] / (double)inside : 1.;
    }
    map->hash = hash;

    return map;
}

BokehKernel
BokehKernel::lightless()
{
    return BokehKernel(1, 1, std::vector<float>(9, 0.f));
}

BokehKernel::BokehKernel(int haloX,
                         int haloY,
                         std::vector<float> weights)
    : _haloX(haloX)
    , _haloY(haloY)
    , _weights(std::move(weights))
{
}

int
BokehKernel::extent(double radius)
{
    if (!std::isfinite(radius) || (radius < 0.5)) {
        return 0;
    }
    radius = std::min(radius, kMaxRadius);

    // The pixel at offset d spans [d - 0.5, d + 0.5], so it overlaps the radius while d - 0.5 < r.
    return std::max(0, (int)std::ceil(radius + 0.5) - 1);
}

bool
BokehKernel::isIdentityRadius(double radiusX,
                              double radiusY)
{
    const bool x = std::isfinite(radiusX) && (radiusX >= 0.5);
    const bool y = std::isfinite(radiusY) && (radiusY >= 0.5);

    return !x && !y;
}

bool
BokehKernel::isIdentity() const
{
    return (_haloX == 0) && (_haloY == 0);
}

float
BokehKernel::at(int dx,
                int dy) const
{
    if ((dx < -_haloX) || (dx > _haloX) || (dy < -_haloY) || (dy > _haloY)) {
        return 0.f;
    }

    return _weights[(std::size_t)(dy + _haloY) * width() + (dx + _haloX)];
}

bool
BokehKernel::normalise()
{
    double sum = 0.;

    for (float w : _weights) {
        sum += w;
    }
    if (!(sum > 0.) || !std::isfinite(sum)) {
        return false;
    }
    for (float& w : _weights) {
        w = (float)(w / sum);
    }

    return true;
}

BokehKernel
BokehKernel::shaped(const BokehShapeParams& shape,
                    double radiusX,
                    double radiusY)
{
    if (isIdentityRadius(radiusX, radiusY)) {
        return BokehKernel();
    }
    if ((shape.shape != BokehShape::Image) && shape.mask && shape.mask->blocked[std::clamp(shape.maskChannel, 0, 3)]) {
        return lightless();
    }
    // A radius under half a pixel on one axis only reads as half a pixel, so that the shape still
    // covers a row or column of sample points.
    const double rx = clampRadius(radiusX);
    const double ry = clampRadius(radiusY);
    const int hx = extent(rx);
    const int hy = extent(ry);
    const ShapeTest test = makeShapeTest(shape);
    const ClipTest clip = makeClipTest(shape.clip, 1.);
    const Texture tex = makeTexture(shape);
    std::vector<float> weights;

    bool filled = shapeWeights(test, clip, tex, rx, ry, hx, hy, &weights);
    if (!filled && clip.active) {
        filled = shapeWeights(test, ClipTest(), tex, rx, ry, hx, hy, &weights);
    }
    if (!filled && (tex.active || tex.gaussian)) {
        filled = shapeWeights(test, ClipTest(), Texture(), rx, ry, hx, hy, &weights);
    }
    if (!filled) {
        return BokehKernel();
    }
    const ApertureExtras extras = makeApertureExtras(shape, apertureExtrasSize(hx, hy));
    if (extras.active()) {
        const auto toQ = [rx, ry](int dx, int dy, double* qx, double* qy) {
            *qx = dx / rx;
            *qy = dy / ry;
        };
        applyApertureExtras(extras, hx, hy, toQ, &weights);
    }
    BokehKernel kernel(hx, hy, std::move(weights));
    if (!kernel.normalise()) {
        return BokehKernel();
    }

    return kernel;
} // BokehKernel::shaped

bool
BokehKernel::isTextured(const BokehShapeParams& shape)
{
    if (shape.shape == BokehShape::Image) {
        return false;
    }
    const Texture tex = makeTexture(shape);

    return tex.active || tex.gaussian || hasApertureExtras(shape);
}

bool
BokehKernel::hasApertureExtras(const BokehShapeParams& shape)
{
    if (shape.shape == BokehShape::Image) {
        return false;
    }

    return bokehApertureHasLayers(shape.aperture) || (shape.activeMask() != nullptr) || shape.frontFilter.active();
}

BokehKernel
BokehKernel::gatherKernel(const BokehShapeParams& shape,
                          double radiusX,
                          double radiusY)
{
    const BokehKernel kernel = shaped(shape, radiusX, radiusY);

    return isTextured(shape) ? kernel.quantised(kTextureLevels) : kernel;
}

BokehKernel
BokehKernel::quantised(int levels) const
{
    if ((levels < 1) || isIdentity()) {
        return *this;
    }
    float peak = 0.f;
    for (float w : _weights) {
        peak = std::max(peak, w);
    }
    if (!(peak > 0.f)) {
        return *this;
    }
    const double step = (double)peak / levels;
    std::vector<float> weights(_weights.size());
    for (std::size_t i = 0; i < weights.size(); ++i) {
        weights[i] = (float)(std::round(_weights[i] / step) * step);
    }
    BokehKernel kernel(_haloX, _haloY, std::move(weights));
    if (!kernel.normalise()) {
        return *this;
    }

    return kernel;
}

using namespace BokehTracedRounding;

namespace {

struct WeightMoments {
    double x = 0.;
    double y = 0.;
    double spread = 0.;
};

// Weights held as rows of a window at offsets (ox + i, oy + j) from the kernel's centre. The
// rounding only works inside the box of a kernel's nonzero weights: a weight outside it adds nothing
// to a sum, and the box's weights are taken in the order of the whole window's, so that every sum
// below comes out to the same bits as over the whole window.
struct WeightWindow {
    const float* data = nullptr;
    int stride = 0;
    int columns = 0;
    int rows = 0;
    int ox = 0;
    int oy = 0;

    const float* row(int j) const
    {
        return data + (std::size_t)j * stride;
    }
};

WeightMoments
weightMoments(const WeightWindow& weights)
{
    double sum = 0., mx = 0., my = 0., mrr = 0.;

    for (int j = 0; j < weights.rows; ++j) {
        const float* row = weights.row(j);
        const int dy = weights.oy + j;
        for (int i = 0; i < weights.columns; ++i) {
            const double v = row[i];
            const int dx = weights.ox + i;
            sum += v;
            mx += v * dx;
            my += v * dy;
            mrr += v * ((double)dx * dx + (double)dy * dy);
        }
    }
    WeightMoments m;
    if (sum > 0.) {
        m.x = mx / sum;
        m.y = my / sum;
        m.spread = mrr / sum - m.x * m.x - m.y * m.y;
    }

    return m;
}

// The angular harmonics m = 2 .. kTracedHarmonics of weights about (cx, cy), of the weights
// normalised to sum to 1: h[m] sums w z^m, reach[m] sums w |z|^m, when withReach.
struct WeightHarmonics {
    std::complex<double> h[kTracedHarmonics + 1];
    double reach[kTracedHarmonics + 1] = {};
};

WeightHarmonics
weightHarmonics(const WeightWindow& weights,
                double cx,
                double cy,
                bool withReach)
{
    WeightHarmonics out;
    double sum = 0.;

    for (int j = 0; j < weights.rows; ++j) {
        const float* row = weights.row(j);
        const int dy = weights.oy + j;
        for (int i = 0; i < weights.columns; ++i) {
            const double v = row[i];
            if (v == 0.) {
                continue;
            }
            const int dx = weights.ox + i;
            sum += v;
            const std::complex<double> z((double)dx - cx, (double)dy - cy);
            std::complex<double> zm = z;
            if (withReach) {
                const double r = std::abs(z);
                double rm = r;
                for (int m = 2; m <= kTracedHarmonics; ++m) {
                    zm *= z;
                    rm *= r;
                    out.h[m] += v * zm;
                    out.reach[m] += v * rm;
                }
            } else {
                for (int m = 2; m <= kTracedHarmonics; ++m) {
                    zm *= z;
                    out.h[m] += v * zm;
                }
            }
        }
    }
    if (sum > 0.) {
        for (int m = 2; m <= kTracedHarmonics; ++m) {
            out.h[m] /= sum;
            out.reach[m] /= sum;
        }
    }

    return out;
}

// The runs BokehKernel::runs() would give for the weights, none of them in the window's margin.
std::size_t
runCount(const WeightWindow& weights)
{
    std::size_t n = 0;

    for (int j = 0; j < weights.rows; ++j) {
        const float* row = weights.row(j);
        for (int k = 0; k < weights.columns; ++k) {
            const float v = row[k];
            if ((v != 0.f) && ((k == 0) || (v != row[k - 1]))) {
                ++n;
            }
        }
    }

    return n;
}

// The octave of weight w under peak, as octaveRounded() steps it before clamping.
int
weightOctave(float peak,
             float w)
{
    return std::ilogb((double)peak / (double)w);
}

// Each weight rounded to steps steps per octave below peak, the octave of weights more than octaves
// octaves under it taking the steps of the last. No step is coarser than linear's: the moments the
// choice checks see a spot's shape only to its sixth harmonic, and a few steps across its bright
// octaves band a lobed or elliptical spot into contours the grid squares off.
std::vector<float>
octaveRounded(const WeightWindow& weights,
              float peak,
              int steps,
              int octaves,
              int linear)
{
    std::vector<float> out((std::size_t)weights.columns * weights.rows, 0.f);
    const double linearStep = (double)peak / linear;

    for (int j = 0; j < weights.rows; ++j) {
        const float* row = weights.row(j);
        float* dst = &out[(std::size_t)j * weights.columns];
        for (int i = 0; i < weights.columns; ++i) {
            const float w = row[i];
            if (!(w > 0.f)) {
                continue;
            }
            const int octave = std::clamp(weightOctave(peak, w), 0, octaves);
            const double step = std::min(linearStep, std::ldexp((double)peak / steps, -(octave + 1)));
            dst[i] = (float)(std::round(w / step) * step);
        }
    }

    return out;
}

// Divides octaveRounded() weights by their sum, which is exact so that the device, summing in another
// order, normalises to the same bits. Each rounded weight is a float no finer than peak * 2^-46, so
// in units of 2^-48 of peak's binade every weight is an integer below 2^50.
bool
normaliseRounded(std::vector<float>* weights,
                 float peak)
{
    const int peakBinade = std::max(1, (int)((std::bit_cast<std::uint32_t>(peak) >> 23) & 0xFFu));
    unsigned __int128 units = 0;

    for (float w : *weights) {
        if (!(w > 0.f)) {
            continue;
        }
        const std::uint32_t bits = std::bit_cast<std::uint32_t>(w);
        const int binade = (int)((bits >> 23) & 0xFFu);
        const std::uint32_t mantissa = (bits & 0x7FFFFFu) | ((binade > 0) ? 0x800000u : 0u);
        const int shift = std::min(71, std::max(1, binade) - peakBinade + 25);
        if (shift >= 0) {
            units += (unsigned __int128)mantissa << shift;
        } else if (shift > -32) {
            units += mantissa >> -shift;
        }
    }
    if (units == 0) {
        return false;
    }
    const double sum = std::ldexp((double)units, peakBinade - 127 - 48);
    if (!(sum > 0.) || !std::isfinite(sum)) {
        return false;
    }
    for (float& w : *weights) {
        w = (float)(w / sum);
    }

    return true;
}
thread_local std::uint64_t tracedRoundingNsOnThread = 0;

} // anonymous namespace

std::uint64_t
BokehKernel::tracedRoundingNs()
{
    return tracedRoundingNsOnThread;
}

BokehKernel
BokehKernel::roundedTraced(bool fast) const
{
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    BokehKernel rounded = fast ? quantised(kTextureLevels) : tracedQuantised();
    tracedRoundingNsOnThread += (std::uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();

    return rounded;
}

BokehKernel
BokehKernel::tracedQuantised() const
{
    return tracedQuantised(nullptr);
}

BokehTracedChoice
BokehKernel::tracedChoice() const
{
    BokehTracedChoice choice;
    (void)tracedQuantised(&choice);

    return choice;
}

BokehKernel
BokehKernel::tracedQuantised(BokehTracedChoice* choice) const
{
    if (choice) {
        *choice = BokehTracedChoice();
    }
    if (isIdentity()) {
        return *this;
    }
    const int w = width();
    const int h = 2 * _haloY + 1;
    float peak = 0.f;
    int x0 = w;
    int x1 = -1;
    int y0 = h;
    int y1 = -1;
    for (int y = 0; y < h; ++y) {
        const float* row = &_weights[(std::size_t)y * w];
        for (int x = 0; x < w; ++x) {
            const float v = row[x];
            peak = std::max(peak, v);
            if (v != 0.f) {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
        }
    }
    if (!(peak > 0.f)) {
        return *this;
    }
    WeightWindow box;
    box.data = &_weights[(std::size_t)y0 * w + x0];
    box.stride = w;
    box.columns = x1 - x0 + 1;
    box.rows = y1 - y0 + 1;
    box.ox = x0 - _haloX;
    box.oy = y0 - _haloY;
    const auto boxOf = [&box](const std::vector<float>& weights) {
        WeightWindow out = box;
        out.data = weights.data();
        out.stride = box.columns;

        return out;
    };

    // Past the deepest octave of the weights a longer ladder of octaves rounds them the same way, so
    // the candidates after the first that reaches it repeat it and cannot change the choice.
    int deepest = 0;
    for (int j = 0; j < box.rows; ++j) {
        const float* row = box.row(j);
        for (int i = 0; i < box.columns; ++i) {
            if (row[i] > 0.f) {
                deepest = std::max(deepest, std::clamp(weightOctave(peak, row[i]), 0, kTracedOctaves[std::size(kTracedOctaves) - 1]));
            }
        }
    }
    int ladders = 0;
    while (ladders < (int)std::size(kTracedOctaves)) {
        if (kTracedOctaves[ladders++] >= deepest) {
            break;
        }
    }

    const WeightMoments exact = weightMoments(box);
    const double shiftTolerance = kTracedShiftKept * std::hypot(exact.x, exact.y) + kTracedShiftFloorPx;
    const double spreadTolerance = kTracedSpreadKept * exact.spread;
    const WeightHarmonics exactShape = weightHarmonics(box, exact.x, exact.y, true);
    const auto keeps = [&](const std::vector<float>& weights) {
        const WeightWindow window = boxOf(weights);
        const WeightMoments m = weightMoments(window);
        if ((std::hypot(m.x - exact.x, m.y - exact.y) > shiftTolerance) || (std::abs(m.spread - exact.spread) > spreadTolerance)) {
            return false;
        }
        const WeightHarmonics shape = weightHarmonics(window, exact.x, exact.y, false);
        for (int m = 2; m <= kTracedHarmonics; ++m) {
            if (std::abs(shape.h[m] - exactShape.h[m]) > kTracedShapeKept * exactShape.reach[m]) {
                return false;
            }
        }

        return true;
    };

    struct Candidate {
        bool made = false;
        bool normalised = false;
        std::vector<float> weights;
        std::size_t runs = 0;
    };
    std::vector<float> best;
    std::size_t bestRuns = runCount(box);
    for (const int steps : kTracedStepsPerOctave) {
        Candidate candidates[std::size(kTracedOctaves)];
        const auto make = [&](int i) -> const Candidate& {
            Candidate& c = candidates[i];
            if (!c.made) {
                c.made = true;
                c.weights = octaveRounded(box, peak, steps, kTracedOctaves[i], kTextureLevels);
                c.normalised = normaliseRounded(&c.weights, peak);
                if (c.normalised) {
                    c.runs = runCount(boxOf(c.weights));
                }
            }

            return c;
        };
        // The first candidate of a ladder that keeps the shape ends it, and is chosen only with fewer
        // runs than the best so far: one with no fewer matters only as the end of the ladder, which
        // needs its checks only while a later candidate could still be chosen.
        for (int i = 0; i < ladders; ++i) {
            const Candidate& c = make(i);
            if (!c.normalised) {
                continue;
            }
            if (c.runs >= bestRuns) {
                bool later = false;
                for (int j = i + 1; (j < ladders) && !later; ++j) {
                    const Candidate& next = make(j);
                    later = next.normalised && (next.runs < bestRuns);
                }
                if (!later) {
                    break;
                }
            }
            if (!keeps(c.weights)) {
                continue;
            }
            if (c.runs < bestRuns) {
                best = std::move(candidates[i].weights);
                bestRuns = c.runs;
                if (choice) {
                    choice->stepsPerOctave = steps;
                    choice->octaves = kTracedOctaves[i];
                }
            }
            break;
        }
    }
    if (best.empty()) {
        return *this;
    }
    std::vector<float> out(_weights.size(), 0.f);
    for (int j = 0; j < box.rows; ++j) {
        std::copy(&best[(std::size_t)j * box.columns], &best[(std::size_t)j * box.columns] + box.columns, &out[(std::size_t)(y0 + j) * w + x0]);
    }

    return BokehKernel(_haloX, _haloY, std::move(out));
}

BokehKernel
BokehKernel::fromTraced(const LensTrace::KernelLookup& lens,
                        double radiusX,
                        double radiusY,
                        const BokehShapeParams& iris,
                        const BokehTracedParams& traced,
                        double* clipped)
{
    return buildTraced(lens, radiusX, radiusY, iris, traced, clipped, false);
}

BokehKernel
BokehKernel::fromTracedExact(const LensTrace::KernelLookup& lens,
                             double radiusX,
                             double radiusY,
                             const BokehShapeParams& iris,
                             const BokehTracedParams& traced,
                             double* clipped)
{
    return buildTraced(lens, radiusX, radiusY, iris, traced, clipped, true);
}

BokehKernel
BokehKernel::buildTraced(const LensTrace::KernelLookup& lens,
                         double radiusX,
                         double radiusY,
                         const BokehShapeParams& iris,
                         const BokehTracedParams& traced,
                         double* clipped,
                         bool exact)
{
    if (clipped) {
        *clipped = 0.;
    }
    if ((iris.shape != BokehShape::Image) && iris.mask && iris.mask->blocked[std::clamp(iris.maskChannel, 0, 3)]) {
        return lightless();
    }
    if (lens.dark) {
        return lightless();
    }
    BokehShapeParams plain = iris;
    plain.clip = BokehClip();
    plain.sphericalAberration = 0.;
    const double ch = clamp01(traced.character, 1.);
    if (ch <= 0.) {
        plain.frontFilter = traced.frontFilter;
        plain.filterSlopeX = traced.chiefSlopeX;
        plain.filterSlopeY = traced.chiefSlopeY;

        return exact ? shaped(plain, radiusX, radiusY) : gatherKernel(plain, radiusX, radiusY);
    }
    plain.frontFilter = BokehFrontFilter();
    if (!std::isfinite(radiusX) || !std::isfinite(radiusY)) {
        return BokehKernel();
    }
    const double rx = std::min(kMaxRadius, std::abs(radiusX));
    const double ry = std::min(kMaxRadius, std::abs(radiusY));

    double c = 1.;
    double s = 0.;
    const double field = std::hypot(finiteOr(traced.fieldX, 0.), finiteOr(traced.fieldY, 0.));
    if (field > 1e-9) {
        c = traced.fieldX / field;
        s = traced.fieldY / field;
    }
    const double o = traced.beyondFocus ? -1. : 1.;
    bool rimFinite = std::isfinite(lens.rim.cx) && std::isfinite(lens.rim.cy);
    for (int i = 0; i < LensTrace::RimOutline::kSamples; ++i) {
        rimFinite = rimFinite && std::isfinite(lens.rim.r[i]) && std::isfinite(lens.rim.rLow[i]);
    }
    const auto addClips = [&lens, &traced, rimFinite, o, c, s, ch](TracedShape* k) {
        k->soft = std::max(0., finiteOr(traced.clipSoftness, 0.));
        if (lens.rim.cuts && rimFinite) {
            k->setRim(lens.rim, o, c, s, ch);
        }
    };
    const double infX = finiteOr(traced.radiusAtInfinityX, 0.);
    const double infY = finiteOr(traced.radiusAtInfinityY, 0.);
    if (lens.useMesh && (infX != 0.) && (infY != 0.)) {
        const int n = std::clamp(lens.meshSize, 2, LensTrace::TracedKernel::kMeshMax);
        const double step = 2. / (n - 1);
        std::vector<double> vx((std::size_t)n * n), vy((std::size_t)n * n);
        double reachX = 0.;
        double reachY = 0.;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                const std::size_t v = (std::size_t)j * n + i;
                const double mx = lens.mesh[2 * v];
                const double my = lens.mesh[2 * v + 1];
                if (!std::isfinite(mx) || !std::isfinite(my)) {
                    vx[v] = vy[v] = std::numeric_limits<double>::quiet_NaN();
                    continue;
                }
                const double sx = -1. + i * step;
                const double sy = -1. + j * step;
                vx[v] = (1. - ch) * rx * o * (c * sx - s * sy) + ch * infX * (c * mx - s * my);
                vy[v] = (1. - ch) * ry * o * (s * sx + c * sy) + ch * infY * (s * mx + c * my);
                reachX = std::max(reachX, std::abs(vx[v]));
                reachY = std::max(reachY, std::abs(vy[v]));
            }
        }
        if (!(std::max(reachX, reachY) >= 0.5)) {
            return BokehKernel();
        }
        // Past the caller's halo the mesh's outlying vertices carry next to none of the light, so
        // they neither shrink the kernel to kMaxRadius nor widen the window splatted.
        const double drawn = std::min(std::max(reachX, reachY), (double)std::max(traced.maxHaloX, traced.maxHaloY));
        const double cap = drawn > kMaxRadius ? kMaxRadius / drawn : 1.;
        for (std::size_t v = 0; v < vx.size(); ++v) {
            vx[v] *= cap;
            vy[v] *= cap;
        }
        const int fullX = (int)std::ceil(reachX * cap);
        const int fullY = (int)std::ceil(reachY * cap);
        const int hx = std::clamp(traced.maxHaloX, 0, fullX);
        const int hy = std::clamp(traced.maxHaloY, 0, fullY);
        TracedShape k;
        addClips(&k);
        const ShapeTest test = makeShapeTest(plain);
        const Texture tex = makeTexture(plain);
        ApertureExtras extras = makeApertureExtras(plain, apertureExtrasSize(fullX, fullY));
        extras.setFilter(traced.frontFilter, traced.chiefSlopeX, traced.chiefSlopeY, c, s);
        std::vector<double> feetX, feetY;
        if (extras.filter && !extras.filter->atStop && lens.useFootprint) {
            feetX.resize(vx.size());
            feetY.resize(vx.size());
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    const std::size_t v = (std::size_t)j * n + i;
                    const double qx = lens.footprint[2 * v];
                    const double qy = lens.footprint[2 * v + 1];
                    const bool known = std::isfinite(qx) && std::isfinite(qy);
                    feetX[v] = known ? qx : -1. + i * step;
                    feetY[v] = known ? qy : -1. + j * step;
                }
            }
            extras.feetX = &feetX;
            extras.feetY = &feetY;
        }
        const ApertureExtras* ex = extras.active() ? &extras : nullptr;
        std::vector<float> weights;
        bool filled = meshWeights(test, k, true, tex, ex, vx, vy, o, c, s, hx, hy, &weights, clipped);
        if (!filled && k.rim) {
            filled = meshWeights(test, k, false, tex, ex, vx, vy, o, c, s, hx, hy, &weights, clipped);
        }
        if (!filled && (tex.active || tex.gaussian)) {
            filled = meshWeights(test, k, false, Texture(), ex, vx, vy, o, c, s, hx, hy, &weights, clipped);
        }
        if (!filled && ex) {
            filled = meshWeights(test, k, false, Texture(), nullptr, vx, vy, o, c, s, hx, hy, &weights, clipped);
        }
        if (!filled) {
            return BokehKernel();
        }
        if (traced.flipInternals) {
            std::reverse(weights.begin(), weights.end());
        }
        BokehKernel kernel(hx, hy, std::move(weights));
        if (!kernel.normalise()) {
            return BokehKernel();
        }

        return exact ? kernel : kernel.roundedTraced(traced.fastRounding);
    }
    // The lens's map relative to the ideal lens, whose stop image is the iris as drawn; the stop's
    // inversion through focus is folded into the sign of the rims' side, o.
    double l[4];
    for (int i = 0; i < 4; ++i) {
        const double ideal = ((i == 0) || (i == 3)) ? 1. : 0.;
        l[i] = (1. - ch) * ideal - ch * finiteOr(lens.a[i], -ideal);
    }
    // R l R^T, from the field's frame (x towards the frame edge) to the image's.
    const double t0 = c * l[0] - s * l[2];
    const double t1 = c * l[1] - s * l[3];
    const double t2 = s * l[0] + c * l[2];
    const double t3 = s * l[1] + c * l[3];
    double p[4] = {
        rx * (t0 * c - t1 * s),
        rx * (t0 * s + t1 * c),
        ry * (t2 * c - t3 * s),
        ry * (t2 * s + t3 * c),
    };

    // The map's singular values, from the eigenvalues of p p^T.
    const double e00 = p[0] * p[0] + p[1] * p[1];
    const double e01 = p[0] * p[2] + p[1] * p[3];
    const double e11 = p[2] * p[2] + p[3] * p[3];
    const double mean = 0.5 * (e00 + e11);
    const double spread = std::hypot(0.5 * (e00 - e11), e01);
    const double sMax = std::sqrt(std::max(0., mean + spread));
    const double sMin = std::sqrt(std::max(0., mean - spread));
    if (!(sMax >= 0.5)) {
        return BokehKernel();
    }
    if (sMin < kTracedMinThickness) {
        // The left singular vector of the thin axis, then its right one; for a map flattened to a
        // line that is any direction across the long one.
        double ux = -e01;
        double uy = e00 - (mean + spread);
        if (std::hypot(ux, uy) < 1e-12 * std::max(1., e00)) {
            ux = e11 - (mean + spread);
            uy = -e01;
        }
        if (std::hypot(ux, uy) < 1e-12 * std::max(1., e11)) {
            ux = 0.;
            uy = 1.;
        }
        // (ux, uy) is the long axis's; the thin one is across it.
        const double ul = std::hypot(ux, uy);
        const double ax = -uy / ul;
        const double ay = ux / ul;
        double vx = p[0] * ax + p[2] * ay;
        double vy = p[1] * ax + p[3] * ay;
        if (sMin > 1e-9) {
            vx /= sMin;
            vy /= sMin;
        } else {
            const double lx = p[0] * ux + p[2] * uy;
            const double ly = p[1] * ux + p[3] * uy;
            const double ll = std::max(1e-300, std::hypot(lx, ly));
            vx = -ly / ll;
            vy = lx / ll;
        }
        const double add = kTracedMinThickness - sMin;
        p[0] += add * ax * vx;
        p[1] += add * ax * vy;
        p[2] += add * ay * vx;
        p[3] += add * ay * vy;
    }
    const double det = p[0] * p[3] - p[1] * p[2];
    if (!(std::abs(det) > 0.) || !std::isfinite(det)) {
        return BokehKernel();
    }

    TracedShape k;
    k.inv[0] = p[3] / det;
    k.inv[1] = -p[1] / det;
    k.inv[2] = -p[2] / det;
    k.inv[3] = p[0] / det;
    // The shift is in the field direction's frame: turned by (c, s) like the map, then scaled per axis.
    const double sign = (traced.beyondFocus ? 1. : -1.) * ch;
    const double shiftX = sign * finiteOr(lens.shiftX, 0.);
    const double shiftY = sign * finiteOr(lens.shiftY, 0.);
    k.offX = rx * shiftX * c - rx * shiftY * s;
    k.offY = ry * shiftX * s + ry * shiftY * c;
    k.character = ch;
    addClips(&k);
    if ((lens.nRings > 0) && lens.ringScale && lens.ringWeight) {
        k.nRings = lens.nRings;
        k.ringScale = lens.ringScale;
        k.ringWeight = lens.ringWeight;
    }

    const int hx = extent(std::hypot(p[0], p[1]) + std::abs(k.offX));
    const int hy = extent(std::hypot(p[2], p[3]) + std::abs(k.offY));
    const ShapeTest test = makeShapeTest(plain);
    const Texture tex = makeTexture(plain);
    std::vector<float> weights;
    bool filled = tracedWeights(test, k, true, tex, hx, hy, &weights);
    if (!filled && k.rim) {
        filled = tracedWeights(test, k, false, tex, hx, hy, &weights);
    }
    if (!filled && (tex.active || tex.gaussian)) {
        filled = tracedWeights(test, k, false, Texture(), hx, hy, &weights);
    }
    if (!filled) {
        return BokehKernel();
    }
    ApertureExtras extras = makeApertureExtras(plain, apertureExtrasSize(hx, hy));
    extras.setFilter(traced.frontFilter, traced.chiefSlopeX, traced.chiefSlopeY, c, s);
    if (extras.active()) {
        const auto toQ = [&k](int dx, int dy, double* qx, double* qy) {
            const double px = dx - k.offX;
            const double py = dy - k.offY;
            *qx = k.inv[0] * px + k.inv[1] * py;
            *qy = k.inv[2] * px + k.inv[3] * py;
        };
        applyApertureExtras(extras, hx, hy, toQ, &weights, o, c, s);
    }
    double full = 0.;
    for (const float w : weights) {
        full += w;
    }
    int cropX = hx;
    int cropY = hy;
    cropWeights(traced.maxHaloX, traced.maxHaloY, &cropX, &cropY, &weights);
    if (clipped) {
        double kept = 0.;
        for (const float w : weights) {
            kept += w;
        }
        *clipped = full > 0. ? std::max(0., 1. - kept / full) : 0.;
    }
    if (traced.flipInternals) {
        std::reverse(weights.begin(), weights.end());
    }
    BokehKernel kernel(cropX, cropY, std::move(weights));
    if (!kernel.normalise()) {
        return BokehKernel();
    }

    return exact ? kernel : kernel.roundedTraced(traced.fastRounding);
} // BokehKernel::buildTraced

double
BokehKernel::frontFilterMean(const LensTrace::KernelLookup& lens,
                             const BokehFrontFilter& filter,
                             double fieldX,
                             double fieldY,
                             double slopeX,
                             double slopeY)
{
    if (!filter.active() || !lens.useMesh || (!filter.atStop && !lens.useFootprint)) {
        return 1.;
    }
    double c = 1.;
    double s = 0.;
    const double field = std::hypot(finiteOr(fieldX, 0.), finiteOr(fieldY, 0.));
    if (field > 1e-9) {
        c = fieldX / field;
        s = fieldY / field;
    }
    ApertureExtras extras;
    extras.setFilter(filter, slopeX, slopeY, c, s);
    const int n = std::clamp(lens.meshSize, 2, LensTrace::TracedKernel::kMeshMax);
    const double step = 2. / (n - 1);
    double sum = 0.;
    int count = 0;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const std::size_t v = (std::size_t)j * n + i;
            const double x = -1. + i * step;
            const double y = -1. + j * step;
            if ((x * x + y * y > 1.) || !std::isfinite(lens.mesh[2 * v]) || !std::isfinite(lens.mesh[2 * v + 1])) {
                continue;
            }
            if (lens.rim.cuts && (lens.rim.edge(x, y) < 0.)) {
                continue;
            }
            double gx = x;
            double gy = y;
            if (!filter.atStop) {
                gx = lens.footprint[2 * v];
                gy = lens.footprint[2 * v + 1];
                if (!std::isfinite(gx) || !std::isfinite(gy)) {
                    continue;
                }
            }
            sum += extras.frontAt(gx, gy);
            ++count;
        }
    }

    return count > 0 ? sum / count : 1.;
}

int
BokehKernel::tracedExtent(double radius,
                          double lensReach,
                          double character)
{
    // A stop point s, |s| <= 1, lands at (1 - ch) r s plus ch times its lens offset. A map's offset
    // is within lensReach for every s. A mesh's is not: below full character the rims cut less, and
    // the vignetted rays they let through can land far out, so the lens's reach only holds its
    // offsets at ch to within lensReach (1 - (1 - ch) / sqrt(2)) / ch (see meshEnergyReach()).
    // That factor is above 1 below full character, so the blend of the two reaches is no bound
    // there. The thin-line fix widens a map by up to kTracedMinThickness.
    const double ch = clamp01(character, 1.);
    const double r = std::abs(finiteOr(radius, 0.));
    const double lens = std::abs(finiteOr(lensReach, kMaxRadius));
    double reach;
    if (ch <= 0.) {
        reach = std::sqrt(2.) * r;
    } else if (ch >= 1.) {
        reach = lens;
    } else {
        reach = (1. - ch) * r + (1. - (1. - ch) / std::sqrt(2.)) * lens;
    }

    return (int)std::ceil(std::min(kMaxRadius, reach) + kTracedMinThickness);
}

BokehKernel
BokehKernel::fromImage(const float* values,
                       int width,
                       int height,
                       double radiusX,
                       double radiusY,
                       bool* empty,
                       const BokehClip& clip)
{
    if (empty) {
        *empty = false;
    }
    if (isIdentityRadius(radiusX, radiusY)) {
        return BokehKernel();
    }
    if (!values || (width <= 0) || (height <= 0)) {
        if (empty) {
            *empty = true;
        }

        return BokehKernel();
    }
    const double rx = clampRadius(radiusX);
    const double ry = clampRadius(radiusY);
    const int hx = extent(rx);
    const int hy = extent(ry);
    const int kw = 2 * hx + 1;
    const int kh = 2 * hy + 1;
    const double longer = (double)std::max(width, height);
    // An image pixel spans stepX kernel pixels from x0 + i * stepX, the image centred on 0.
    const double stepX = 2. * rx / longer;
    const double stepY = 2. * ry / longer;
    const double x0 = -width * rx / longer;
    const double y0 = -height * ry / longer;

    // overlap(k, i): how much of kernel pixel k the image pixel i covers, along one axis.
    struct Span {
        int first = 0;
        std::vector<double> overlap;
    };
    const auto spans = [](int halo, int count, double origin, double step) {
        std::vector<Span> out((std::size_t)(2 * halo + 1));
        for (int k = 0; k < 2 * halo + 1; ++k) {
            const double a = (k - halo) - 0.5;
            const double b = a + 1.;
            const int first = std::max(0, (int)std::floor((a - origin) / step));
            const int last = std::min(count - 1, (int)std::ceil((b - origin) / step));
            Span& span = out[(std::size_t)k];
            span.first = first;
            for (int i = first; i <= last; ++i) {
                const double lo = std::max(a, origin + i * step);
                const double hi = std::min(b, origin + (i + 1) * step);
                span.overlap.push_back(std::max(0., hi - lo));
            }
        }

        return out;
    };
    const std::vector<Span> spansX = spans(hx, width, x0, stepX);
    const std::vector<Span> spansY = spans(hy, height, y0, stepY);

    // Resampled along x first, one image row at a time.
    std::vector<double> rows((std::size_t)height * kw, 0.);
    for (int j = 0; j < height; ++j) {
        const float* src = values + (std::size_t)j * width;
        for (int k = 0; k < kw; ++k) {
            const Span& span = spansX[(std::size_t)k];
            double sum = 0.;
            for (std::size_t n = 0; n < span.overlap.size(); ++n) {
                sum += span.overlap[n] * kernelValue(src[span.first + (int)n]);
            }
            rows[(std::size_t)j * kw + k] = sum;
        }
    }
    std::vector<float> weights((std::size_t)kw * kh, 0.f);
    for (int k = 0; k < kh; ++k) {
        const Span& span = spansY[(std::size_t)k];
        for (int c = 0; c < kw; ++c) {
            double sum = 0.;
            for (std::size_t n = 0; n < span.overlap.size(); ++n) {
                sum += span.overlap[n] * rows[(std::size_t)(span.first + (int)n) * kw + c];
            }
            weights[(std::size_t)k * kw + c] = (float)sum;
        }
    }
    // The image reaches the corners of [-width, width] x [-height, height] / longer.
    const ClipTest clipTest = makeClipTest(clip, std::hypot(width / longer, height / longer));
    if (clipTest.active) {
        std::vector<float> clipped(weights);
        double clippedSum = 0.;
        for (int dy = -hy; dy <= hy; ++dy) {
            const double v0 = (dy - 0.5) / ry;
            const double v1 = (dy + 0.5) / ry;
            for (int dx = -hx; dx <= hx; ++dx) {
                float& weight = clipped[(std::size_t)(dy + hy) * kw + (dx + hx)];
                if (weight == 0.f) {
                    continue;
                }
                const int cover = clipTest.classify((dx - 0.5) / rx, (dx + 0.5) / rx, v0, v1);
                if (cover == 0) {
                    weight = 0.f;
                } else if (cover == 1) {
                    int count = 0;
                    for (int j = 0; j < kEdgeSamples; ++j) {
                        const double v = (dy + ((j + 0.5) / kEdgeSamples - 0.5)) / ry;
                        for (int i = 0; i < kEdgeSamples; ++i) {
                            const double u = (dx + ((i + 0.5) / kEdgeSamples - 0.5)) / rx;
                            if (clipTest.inside(u, v)) {
                                ++count;
                            }
                        }
                    }
                    weight *= (float)count / (float)(kEdgeSamples * kEdgeSamples);
                }
                clippedSum += weight;
            }
        }
        if (clippedSum > 0.) {
            weights = std::move(clipped);
        }
    }
    BokehKernel kernel(hx, hy, std::move(weights));
    if (!kernel.normalise()) {
        if (empty) {
            *empty = true;
        }

        return BokehKernel();
    }

    return kernel;
} // BokehKernel::fromImage

std::vector<BokehRun>
BokehKernel::runs() const
{
    std::vector<BokehRun> out;
    const int w = width();

    for (int dy = -_haloY; dy <= _haloY; ++dy) {
        const float* row = &_weights[(std::size_t)(dy + _haloY) * w];
        int k = 0;
        while (k < w) {
            const float weight = row[k];
            if (weight == 0.f) {
                ++k;
                continue;
            }
            const int start = k;
            while ((k < w) && (row[k] == weight)) {
                ++k;
            }
            BokehRun run;
            run.dy = dy;
            run.dx0 = start - _haloX;
            run.length = k - start;
            run.weight = weight;
            out.push_back(run);
        }
    }

    return out;
}

void
bokehPrefixRow(const float* src,
               int width,
               double* table)
{
    double sum = 0.;

    table[0] = 0.;
    for (int x = 0; x < width; ++x) {
        // As on the GPU, so that a NaN or an infinity neither spreads along the row nor differs
        // between the two.
        if (std::isfinite(src[x])) {
            sum += src[x];
        }
        table[x + 1] = sum;
    }
}

void
bokehGatherRow(const double* tables,
               int width,
               int height,
               const std::vector<BokehRun>& runs,
               int y,
               int x1,
               int x2,
               EdgeMode edgeMode,
               double* acc,
               float* dst,
               const int* moveX)
{
    const int n = x2 - x1;
    if (n <= 0) {
        return;
    }
    std::fill(acc, acc + n, 0.);
    const std::size_t stride = (std::size_t)width + 1;
    const bool stretch = (edgeMode == EdgeMode::Stretch) && (width > 0) && (height > 0);
    for (const BokehRun& run : runs) {
        int yy = y - run.dy;
        if ((yy < 0) || (yy >= height)) {
            if (!stretch) {
                continue;
            }
            yy = std::min(std::max(yy, 0), height - 1);
        }
        const double* table = tables + (std::size_t)yy * stride;
        const double weight = run.weight;
        // Pixel x sums the source over [x - dx0 - length + 1, x - dx0 + 1).
        const int lo = run.dx0 + run.length - 1;
        const int hi = run.dx0 - 1;
        if (moveX) {
            for (int i = 0; i < n; ++i) {
                const int x = x1 + i - moveX[i];
                const int a = std::min(width, std::max(0, x - lo));
                const int b = std::min(width, std::max(0, x - hi));
                if (a < b) {
                    acc[i] += weight * (table[b] - table[a]);
                }
            }
        } else {
            for (int i = 0; i < n; ++i) {
                const int x = x1 + i;
                const int a = std::min(width, std::max(0, x - lo));
                const int b = std::min(width, std::max(0, x - hi));
                if (a < b) {
                    acc[i] += weight * (table[b] - table[a]);
                }
            }
        }
        if (!stretch) {
            continue;
        }
        // The table's own differences, so that a value that is not finite counts as 0 here too.
        const double first = table[1] - table[0];
        const double last = table[width] - table[width - 1];
        for (int i = 0; i < n; ++i) {
            const int x = x1 + i - (moveX ? moveX[i] : 0);
            const int start = x - lo;
            const int end = x - hi;
            double edges = 0.;
            if (start < 0) {
                edges += (double)(std::min(end, 0) - start) * first;
            }
            if (end > width) {
                edges += (double)(end - std::max(start, width)) * last;
            }
            if (edges != 0.) {
                acc[i] += weight * edges;
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        dst[i] = (float)acc[i];
    }
}

NATRON_NAMESPACE_EXIT
