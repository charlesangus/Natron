/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "LensFlareDiagram.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "Engine/Optics/Prescription.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareDiagram {

namespace {

    const Optics::Rgb kGlassColour { 0.1, 0.15, 0.25 };
    const Optics::Rgb kBorderColour { 0.2, 0.25, 0.35 };
    const Optics::Rgb kApertureColour { 0.1, 0.25, 0.1 };
    constexpr double kRayLevel = 0.6;
    // Pixels at render scale 1.
    constexpr double kBorderPixels = 2.;
    constexpr double kStopPixels = 4.;
    constexpr double kRayPixels = 0.8;
    constexpr int kSubsamples = 4;

    // The surface's sag at height r in its y-z section, r clamped to where the profile is real.
    double
    sag(const Optics::Surface& s,
        double r)
    {
        const double c = (s.type == Optics::SurfaceType::CylinderY) ? 0. : s.curvature;
        const double r2 = r * r;
        double z = 0.;
        if (c != 0.) {
            const double root = std::max(0., 1. - (1. + s.conic) * c * c * r2);
            z = c * r2 / (1. + std::sqrt(root));
        }
        if (s.type == Optics::SurfaceType::EvenAsphere || s.type == Optics::SurfaceType::ExtendedAsphere) {
            double power = r2;
            for (std::size_t i = 0; i < s.coefficients.size(); ++i, power *= r2) {
                z += s.coefficients[i] * power;
            }
        } else if (s.type == Optics::SurfaceType::ExtendedOddAsphere) {
            const double a = std::abs(r);
            double power = a;
            for (std::size_t i = 0; i < s.coefficients.size(); ++i, power *= a) {
                z += s.coefficients[i] * power;
            }
        }

        return z;
    }

    // A spherical profile's sag stops at its radius, where the sphere turns back.
    double
    reach(const Optics::Surface& s)
    {
        const double radius = std::abs(s.radius());

        return (s.curvature != 0.) ? std::min(s.semiDiameter, radius) : s.semiDiameter;
    }

    struct Element {
        const Optics::Surface* front = nullptr;
        const Optics::Surface* back = nullptr;
        double frontZ = 0.;
        double backZ = 0.;
        double height = 0.;
        double zMin = 0.;
        double zMax = 0.;

        double frontAt(double y) const { return frontZ + sag(*front, std::min(std::abs(y), reach(*front))); }
        double backAt(double y) const { return backZ + sag(*back, std::min(std::abs(y), reach(*back))); }

        bool inside(double z,
                    double y) const
        {
            return (std::abs(y) <= height) && (z >= frontAt(y)) && (z <= backAt(y));
        }
    };

    struct Bar {
        double z = 0.;
        double yInner = 0.;
        double yOuter = 0.;
    };

    struct Geometry {
        double scale = 1.;
        std::vector<Element> elements;
        std::vector<Bar> bars;
    };

    Geometry
    geometry(const Optics::TraceSystem& system,
             int width)
    {
        Geometry g;
        g.scale = pixelsPerMm(system, width);
        const Optics::Prescription& lens = system.prescription();
        const std::vector<Optics::SurfaceLayout> layout = lens.layout();
        double tallest = 0.;
        for (const Optics::Surface& s : lens.surfaces) {
            tallest = std::max(tallest, s.semiDiameter);
        }
        const double barOuter = tallest * 1.1;
        for (std::size_t i = 0; i < lens.surfaces.size(); ++i) {
            const Optics::Surface& s = lens.surfaces[i];
            if (s.type == Optics::SurfaceType::Stop) {
                g.bars.push_back(Bar { layout[i].vertexZ, s.semiDiameter, barOuter });
                continue;
            }
            if (!s.isGlass() || (i + 1 >= lens.surfaces.size())) {
                continue;
            }
            Element e;
            e.front = &s;
            e.back = &lens.surfaces[i + 1];
            e.frontZ = layout[i].vertexZ;
            e.backZ = layout[i + 1].vertexZ;
            e.height = std::max(s.semiDiameter, e.back->semiDiameter);
            e.zMin = std::min(e.frontZ, e.backZ);
            e.zMax = std::max(e.frontZ, e.backZ);
            const int steps = 64;
            for (int k = 0; k <= steps; ++k) {
                const double y = e.height * k / steps;
                e.zMin = std::min({ e.zMin, e.frontAt(y), e.backAt(y) });
                e.zMax = std::max({ e.zMax, e.frontAt(y), e.backAt(y) });
            }
            g.elements.push_back(e);
        }
        g.bars.push_back(Bar { system.imagePlaneZ(), 0., barOuter });

        return g;
    }

    void
    maxInto(Optics::Rgb* dst,
            const Optics::Rgb& colour,
            double weight)
    {
        for (int c = 0; c < 3; ++c) {
            (*dst)[c] = std::max((*dst)[c], colour[c] * weight);
        }
    }

    // The colour of the lens at (z, y) in millimetres: a border band of border millimetres inside each
    // element's outline, its glass within, and the stop's and sensor's bars.
    Optics::Rgb
    lensSample(const Geometry& g,
               double z,
               double y,
               double border,
               double barHalfWidth)
    {
        Optics::Rgb out { 0., 0., 0. };
        for (const Element& e : g.elements) {
            if ((z < e.zMin) || (z > e.zMax) || !e.inside(z, y)) {
                continue;
            }
            const bool edge = !e.inside(z - border, y) || !e.inside(z + border, y) || !e.inside(z, y - border) || !e.inside(z, y + border);
            maxInto(&out, edge ? kBorderColour : kGlassColour, 1.);
        }
        for (const Bar& bar : g.bars) {
            const double a = std::abs(y);
            if ((std::abs(z - bar.z) <= barHalfWidth) && (a >= bar.yInner) && (a <= bar.yOuter)) {
                maxInto(&out, kApertureColour, 1.);
            }
        }

        return out;
    }

    // The surfaces a ghost's ray meets, in order.
    std::vector<int>
    surfaceSequence(int count,
                    const Optics::GhostPath& path)
    {
        std::vector<int> sequence;
        for (int i = 0; i <= path.bounce1; ++i) {
            sequence.push_back(i);
        }
        for (int i = path.bounce1 - 1; i >= path.bounce2; --i) {
            sequence.push_back(i);
        }
        for (int i = path.bounce2 + 1; i < count; ++i) {
            sequence.push_back(i);
        }

        return sequence;
    }

    Optics::Rgb
    wavelengthColour(const Optics::Matrix3& xyzToWorking,
                     double nm)
    {
        Optics::Rgb rgb = Optics::applyMatrix(xyzToWorking, Optics::colourMatching(nm));
        double peak = 0.;
        for (double& c : rgb) {
            c = std::max(0., c);
            peak = std::max(peak, c);
        }
        for (double& c : rgb) {
            c = (peak > 0.) ? kRayLevel * c / peak : kRayLevel;
        }

        return rgb;
    }

} // namespace

double
pixelsPerMm(const Optics::TraceSystem& system,
            int width)
{
    const double length = std::max(system.imagePlaneZ(), system.prescription().totalTrack()) + 2. * kPaddingMm;

    return (length > 0.) ? width / length : 1.;
}

double
columnOfZ(const Optics::TraceSystem& system,
          int width,
          double z)
{
    return (z + kPaddingMm) * pixelsPerMm(system, width);
}

std::vector<Segment>
raySegments(const Optics::TraceSystem& system,
            const Settings& settings)
{
    std::vector<Segment> segments;
    const Optics::Prescription& lens = system.prescription();
    const std::vector<Optics::GhostPath> ghosts = Optics::enumerateGhosts(lens);
    if ((settings.ghost < 0) || (settings.ghost >= (int)ghosts.size()) || lens.surfaces.empty()) {
        return segments;
    }
    const Optics::GhostPath& path = ghosts[settings.ghost];
    const std::vector<int> sequence = surfaceSequence((int)lens.surfaces.size(), path);
    Optics::Vec3 direction { 0., settings.direction.y, settings.direction.z };
    if (!(direction.z > 0.)) {
        direction = Optics::Vec3 { 0., 0., 1. };
    }
    const int divisions = std::max(1, settings.divisions);
    const double radius = lens.surfaces[0].semiDiameter;
    const std::vector<double>& wavelengths = system.wavelengths();
    for (std::size_t w = 0; w < wavelengths.size(); ++w) {
        const Optics::Rgb colour = wavelengthColour(settings.xyzToWorking, wavelengths[w]);
        for (int k = -divisions; k <= divisions; ++k) {
            const Optics::Ray ray = system.rayAtFrontSurface(0., radius * k / divisions, direction);
            std::vector<Optics::Vec3> points;
            system.traceGhostPath(ray, (int)w, path.bounce1, path.bounce2, &points);
            for (std::size_t p = 1; p < points.size(); ++p) {
                const Optics::Vec3& a = points[p - 1];
                const Optics::Vec3& b = points[p];
                segments.push_back(Segment { a.z, a.y, b.z, b.y, colour });
                const std::size_t surface = p - 1;
                if (surface < sequence.size()) {
                    const Optics::Surface& s = lens.surfaces[sequence[surface]];
                    if ((s.semiDiameter > 0.) && (std::abs(b.y) > s.semiDiameter)) {
                        break;
                    }
                }
            }
        }
    }

    return segments;
}

bool
drawDiagram(const Optics::TraceSystem& system,
            const Settings& settings,
            const LensFlareRaster::PixelWindow& window,
            double renderScale,
            int maxThreads,
            const std::function<bool()>& aborted,
            float* rgb)
{
    const int width = window.width();
    const int height = window.height();
    if ((width == 0) || (height == 0) || !(renderScale > 0.) || (settings.width < 1) || (settings.height < 1)) {
        return !(aborted && aborted());
    }
    const Geometry g = geometry(system, settings.width);
    const std::vector<Segment> segments = raySegments(system, settings);
    // Pixels at render scale 1 for the whole diagram; a pixel here spans 1 / renderScale of them.
    const double pixelSpan = 1. / renderScale;
    const double border = kBorderPixels / g.scale;
    const double barHalfWidth = 0.5 * kStopPixels / g.scale;
    const double halfLine = 0.5 * kRayPixels;
    const double feather = std::max(1., pixelSpan);
    const double middle = 0.5 * settings.height;

    struct Box {
        double u0, v0, u1, v1;
    };
    std::vector<Box> boxes;
    boxes.reserve(segments.size());
    for (const Segment& s : segments) {
        const double u0 = (s.z0 + kPaddingMm) * g.scale;
        const double u1 = (s.z1 + kPaddingMm) * g.scale;
        const double v0 = middle + s.y0 * g.scale;
        const double v1 = middle + s.y1 * g.scale;
        const double grow = halfLine + feather;
        boxes.push_back(Box { std::min(u0, u1) - grow, std::min(v0, v1) - grow, std::max(u0, u1) + grow, std::max(v0, v1) + grow });
    }

    parallelForOnGlobalPool(height, maxThreads, [&](int row) {
        if (aborted && aborted()) {
            return;
        }
        const int py = window.y1 + row;
        const double vCentre = ((double)py + 0.5) * pixelSpan;
        float* dst = rgb + (std::size_t)row * width * 3;
        std::vector<std::size_t> live;
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            if ((vCentre >= boxes[i].v0) && (vCentre <= boxes[i].v1)) {
                live.push_back(i);
            }
        }
        for (int col = 0; col < width; ++col, dst += 3) {
            const int px = window.x1 + col;
            const double uCentre = ((double)px + 0.5) * pixelSpan;
            Optics::Rgb lens { 0., 0., 0. };
            for (int sy = 0; sy < kSubsamples; ++sy) {
                for (int sx = 0; sx < kSubsamples; ++sx) {
                    const double u = ((double)px + (sx + 0.5) / kSubsamples) * pixelSpan;
                    const double v = ((double)py + (sy + 0.5) / kSubsamples) * pixelSpan;
                    const Optics::Rgb sample = lensSample(g, u / g.scale - kPaddingMm, (v - middle) / g.scale, border, barHalfWidth);
                    for (int c = 0; c < 3; ++c) {
                        lens[c] += sample[c];
                    }
                }
            }
            Optics::Rgb out;
            for (int c = 0; c < 3; ++c) {
                out[c] = lens[c] / (kSubsamples * kSubsamples);
            }
            for (const std::size_t i : live) {
                const Box& box = boxes[i];
                if ((uCentre < box.u0) || (uCentre > box.u1)) {
                    continue;
                }
                const Segment& s = segments[i];
                const double u0 = (s.z0 + kPaddingMm) * g.scale;
                const double v0 = middle + s.y0 * g.scale;
                const double du = (s.z1 + kPaddingMm) * g.scale - u0;
                const double dv = middle + s.y1 * g.scale - v0;
                const double length2 = du * du + dv * dv;
                const double t = (length2 > 0.) ? std::clamp(((uCentre - u0) * du + (vCentre - v0) * dv) / length2, 0., 1.) : 0.;
                const double distance = std::hypot(uCentre - (u0 + t * du), vCentre - (v0 + t * dv));
                // A line thinner than the pixel covers it by the share of the pixel's width it spans.
                const double coverage = std::clamp((halfLine + 0.5 * feather - distance) / feather, 0., 1.) * std::min(1., kRayPixels / feather);
                if (coverage > 0.) {
                    maxInto(&out, s.colour, coverage);
                }
            }
            for (int c = 0; c < 3; ++c) {
                dst[c] = (float)out[c];
            }
        }
    });

    return !(aborted && aborted());
} // drawDiagram

} // namespace LensFlareDiagram

NATRON_NAMESPACE_EXIT
