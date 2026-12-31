/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "LensFlareRaster.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

#include "Engine/Optics/Aperture.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareRaster {

namespace {

    using LensFlareGhosts::GhostMesh;
    using LensFlareGhosts::GhostWavelengthMesh;

    constexpr int64_t kSubpixel = int64_t(1) << kSubpixelBits;
    constexpr int64_t kHalfSubpixel = kSubpixel / 2;
    // Snapped coordinates stay below 2^29 so the edge functions' products fit in 64 bits.
    constexpr double kGuardPixels = double(int64_t(1) << (29 - kSubpixelBits));

    struct Vertex {
        bool ok = false;
        int64_t x = 0;
        int64_t y = 0;
        double px = 0.;
        double py = 0.;
        float intensity = 0.f;
        float reflectance = 0.f;
        float rrel = 0.f;
        double stopX = 0.;
        double stopY = 0.;
    };

    struct Target {
        float* rgb = nullptr;
        int width = 0;
        int height = 0;
    };

    struct Shading {
        const GhostImage* image = nullptr;
        Optics::ApertureFrame frame;
        double stopScale = 1.;
        std::array<float, 3> colour { 0.f, 0.f, 0.f };
    };

    int64_t
    floorDiv(int64_t a,
             int64_t b)
    {
        return a >= 0 ? a / b : -((-a + b - 1) / b);
    }

    int64_t
    ceilDiv(int64_t a,
            int64_t b)
    {
        return -floorDiv(-a, b);
    }

    double
    housingFade(double rrel)
    {
        const double t = std::clamp((rrel - 1.) / (0.95 - 1.), 0., 1.);

        return t * t * (3. - 2. * t);
    }

    void
    shade(const Shading& shading,
          double intensity,
          double reflectance,
          double rrel,
          double stopX,
          double stopY,
          float* pixel)
    {
        const double area = std::max(intensity, 0.);
        const double coating = std::max(reflectance, 0.);
        if (!(area > 0.) || !(coating > 0.)) {
            return;
        }
        double value = housingFade(rrel) * area * coating;
        if (!(value > 0.)) {
            return;
        }
        if (shading.image->pixels) {
            value *= Optics::sampleApertureAtStop(shading.image->pixels, shading.frame, stopX * shading.stopScale, stopY * shading.stopScale);
        }
        const float v = (float)value;
        pixel[0] += v * shading.colour[0];
        pixel[1] += v * shading.colour[1];
        pixel[2] += v * shading.colour[2];
    }

    struct Edge {
        int64_t ax = 0;
        int64_t ay = 0;
        int64_t dx = 0;
        int64_t dy = 0;
        int64_t bias = 0;

        Edge(const Vertex& a,
             const Vertex& b)
            : ax(a.x)
            , ay(a.y)
            , dx(b.x - a.x)
            , dy(b.y - a.y)
        {
            // The interior lies to the left of a -> b; a centre exactly on the edge is inside only for a
            // left edge (interior to its right in x) or a top one (horizontal, interior at higher rows).
            const bool topLeft = dy < 0 || (dy == 0 && dx > 0);
            bias = topLeft ? 0 : -1;
        }

        int64_t at(int64_t x,
                   int64_t y) const
        {
            return dx * (y - ay) - dy * (x - ax);
        }
    };

    void
    fillTriangle(Vertex v0,
                 Vertex v1,
                 Vertex v2,
                 int rowBegin,
                 int rowEnd,
                 const Shading& shading,
                 const Target& target)
    {
        int64_t area = Edge(v0, v1).at(v2.x, v2.y);
        if (area == 0) {
            return;
        }
        if (area < 0) {
            std::swap(v1, v2);
            area = -area;
        }
        const Edge e0(v1, v2);
        const Edge e1(v2, v0);
        const Edge e2(v0, v1);
        const double invArea = 1. / (double)area;

        const int64_t minX = std::min({ v0.x, v1.x, v2.x });
        const int64_t maxX = std::max({ v0.x, v1.x, v2.x });
        const int64_t minY = std::min({ v0.y, v1.y, v2.y });
        const int64_t maxY = std::max({ v0.y, v1.y, v2.y });
        const int64_t colBegin = std::max<int64_t>(0, ceilDiv(minX - kHalfSubpixel, kSubpixel));
        const int64_t colEnd = std::min<int64_t>(target.width, floorDiv(maxX - kHalfSubpixel, kSubpixel) + 1);
        const int64_t rBegin = std::max<int64_t>(rowBegin, ceilDiv(minY - kHalfSubpixel, kSubpixel));
        const int64_t rEnd = std::min<int64_t>(rowEnd, floorDiv(maxY - kHalfSubpixel, kSubpixel) + 1);

        for (int64_t row = rBegin; row < rEnd; ++row) {
            const int64_t cy = row * kSubpixel + kHalfSubpixel;
            float* line = target.rgb + (size_t)row * target.width * 3;
            for (int64_t col = colBegin; col < colEnd; ++col) {
                const int64_t cx = col * kSubpixel + kHalfSubpixel;
                const int64_t w0 = e0.at(cx, cy);
                const int64_t w1 = e1.at(cx, cy);
                const int64_t w2 = e2.at(cx, cy);
                if (w0 + e0.bias < 0 || w1 + e1.bias < 0 || w2 + e2.bias < 0) {
                    continue;
                }
                const double b0 = (double)w0 * invArea;
                const double b1 = (double)w1 * invArea;
                const double b2 = (double)w2 * invArea;
                shade(shading,
                      b0 * v0.intensity + b1 * v1.intensity + b2 * v2.intensity,
                      b0 * v0.reflectance + b1 * v1.reflectance + b2 * v2.reflectance,
                      b0 * v0.rrel + b1 * v1.rrel + b2 * v2.rrel,
                      b0 * v0.stopX + b1 * v1.stopX + b2 * v2.stopX,
                      b0 * v0.stopY + b1 * v1.stopY + b2 * v2.stopY,
                      line + col * 3);
            }
        }
    }

    void
    drawLine(const Vertex& a,
             const Vertex& b,
             int rowBegin,
             int rowEnd,
             const Shading& shading,
             const Target& target)
    {
        const double dx = b.px - a.px;
        const double dy = b.py - a.py;
        const auto plot = [&](int64_t col, int64_t row, double t) {
            if (col < 0 || col >= target.width || row < rowBegin || row >= rowEnd) {
                return;
            }
            const double s = 1. - t;
            shade(shading,
                  s * a.intensity + t * b.intensity,
                  s * a.reflectance + t * b.reflectance,
                  s * a.rrel + t * b.rrel,
                  s * a.stopX + t * b.stopX,
                  s * a.stopY + t * b.stopY,
                  target.rgb + ((size_t)row * target.width + col) * 3);
        };
        // Each pixel centre crossed along the major axis plots one pixel, the end point excluded.
        if (std::fabs(dx) >= std::fabs(dy)) {
            if (dx == 0.) {
                return;
            }
            const double lo = std::min(a.px, b.px);
            const double hi = std::max(a.px, b.px);
            const int64_t begin = std::max<int64_t>(0, (int64_t)std::ceil(lo - 0.5));
            const int64_t end = std::min<int64_t>(target.width, (int64_t)std::ceil(hi - 0.5));
            for (int64_t col = begin; col < end; ++col) {
                const double t = ((double)col + 0.5 - a.px) / dx;
                plot(col, (int64_t)std::floor(a.py + t * dy), t);
            }
        } else {
            const double lo = std::min(a.py, b.py);
            const double hi = std::max(a.py, b.py);
            const int64_t begin = std::max<int64_t>(rowBegin, (int64_t)std::ceil(lo - 0.5));
            const int64_t end = std::min<int64_t>(rowEnd, (int64_t)std::ceil(hi - 0.5));
            for (int64_t row = begin; row < end; ++row) {
                const double t = ((double)row + 0.5 - a.py) / dy;
                plot((int64_t)std::floor(a.px + t * dx), row, t);
            }
        }
    }

    // Linear maps from the sensor's mm to buffer pixels.
    struct FilmMap {
        double sx = 0.;
        double ox = 0.;
        double sy = 0.;
        double oy = 0.;
        // The window's origin in buffer pixels. Vertices are snapped before it is subtracted, so
        // that a vertex snaps the same way in every window and tiles match the whole frame.
        int64_t windowX = 0;
        int64_t windowY = 0;
    };

    void
    prepareVertices(const GhostWavelengthMesh& first,
                    const GhostWavelengthMesh& second,
                    double blend,
                    const FilmMap& map,
                    std::vector<Vertex>* vertices)
    {
        const size_t count = first.position.size();
        vertices->assign(count, Vertex());
        const double keep = 1. - blend;
        for (size_t i = 0; i < count; ++i) {
            Vertex& v = (*vertices)[i];
            const double mx = keep * first.position[i].x + blend * second.position[i].x;
            const double my = keep * first.position[i].y + blend * second.position[i].y;
            const double frameX = map.sx * mx + map.ox;
            const double frameY = map.sy * my + map.oy;
            v.px = frameX - (double)map.windowX;
            v.py = frameY - (double)map.windowY;
            if (!std::isfinite(v.px) || !std::isfinite(v.py) || std::fabs(v.px) >= kGuardPixels || std::fabs(v.py) >= kGuardPixels) {
                continue;
            }
            v.ok = true;
            v.x = std::llround(frameX * (double)kSubpixel) - map.windowX * kSubpixel;
            v.y = std::llround(frameY * (double)kSubpixel) - map.windowY * kSubpixel;
            v.intensity = (float)(keep * first.intensity[i] + blend * second.intensity[i]);
            v.reflectance = (float)(keep * first.reflectance[i] + blend * second.reflectance[i]);
            v.rrel = (float)(keep * first.rrel[i] + blend * second.rrel[i]);
            v.stopX = keep * first.stop[i].x + blend * second.stop[i].x;
            v.stopY = keep * first.stop[i].y + blend * second.stop[i].y;
        }
    }

    // How a mesh's thin triangles widen at one sample.
    struct Widening {
        // The light's angular radius times the film map times GhostMesh::sourceJacobian: the
        // light's disc imaged in target pixels is this map of the unit disc.
        std::array<double, 4> ellipse { 0., 0., 0., 0. };
        // The narrowest a triangle is drawn, in target pixels.
        double footprint = 1.;
        // GhostMesh::triangleArea times the target pixels per mm squared: the light a triangle
        // carries, as its intensity times its area in target pixels.
        double energy = 0.;
        // Target pixels per sensor mm, and what triangleHealthy judges with there.
        double scaleX = 1.;
        double scaleY = 1.;
        double triangleArea = 0.;
        LensFlareGhosts::TriangleSettings triangleSettings;
    };

    bool
    onFold(const GhostMesh& mesh,
           const int* corners,
           int k,
           int next)
    {
        if (mesh.orientations.empty()) {
            return false;
        }
        for (int i = 0; i < 3; ++i) {
            const std::uint32_t bits = mesh.orientations[corners[i]];
            for (int w : { k, next }) {
                if (w < LensFlareGhosts::kOrientationWavelengths && ((bits >> (2 * w)) & 3u) == 3u) {
                    return true;
                }
            }
        }

        return false;
    }

    // The triangle a, b, c widened across its longest edge to the footprint, its centroid kept, at
    // the even intensity that keeps widening.energy; false when it is already that wide, or when
    // triangleHealthy keeps all its light and the light's disc is no wider than one footprint.
    bool
    widen(const Vertex& a,
          const Vertex& b,
          const Vertex& c,
          const Widening& widening,
          std::array<Vertex, 3>* out)
    {
        const Vertex* v[3] = { &a, &b, &c };
        int base = 0;
        double longest = -1.;
        for (int e = 0; e < 3; ++e) {
            const double dx = v[(e + 1) % 3]->px - v[e]->px;
            const double dy = v[(e + 1) % 3]->py - v[e]->py;
            const double squared = dx * dx + dy * dy;
            if (squared > longest) {
                longest = squared;
                base = e;
            }
        }
        const Vertex& p = *v[base];
        const Vertex& q = *v[(base + 1) % 3];
        const Vertex& r = *v[(base + 2) % 3];
        const double length = std::sqrt(longest);
        if (!(length > 0.)) {
            return false;
        }
        double nx = (p.py - q.py) / length;
        double ny = (q.px - p.px) / length;
        double height = (r.px - p.px) * nx + (r.py - p.py) * ny;
        if (height < 0.) {
            nx = -nx;
            ny = -ny;
            height = -height;
        }
        const std::array<double, 4>& e = widening.ellipse;
        const double across = std::hypot(e[0] * nx + e[2] * ny, e[1] * nx + e[3] * ny);
        const double footprint = std::max(widening.footprint, 2. * across);
        if (!(height < footprint)) {
            return false;
        }
        // A healthy mesh already tiles its light. Widening its sub-pixel triangles would overlap
        // them, and the longest edge, which rounding picks between equal edges, would then move
        // light between pixels.
        if (!(2. * across > widening.footprint)) {
            const LensFlareGhosts::Vec2 pq { (q.px - p.px) / widening.scaleX, (q.py - p.py) / widening.scaleY };
            const LensFlareGhosts::Vec2 pr { (r.px - p.px) / widening.scaleX, (r.py - p.py) / widening.scaleY };
            if (LensFlareGhosts::triangleHealthy(LensFlareGhosts::Vec2 { 0., 0. }, pq, pr, widening.triangleArea, widening.triangleSettings)) {
                return false;
            }
        }
        const double grow = footprint - height;
        const float intensity = (float)(widening.energy / (0.5 * length * footprint));
        for (int i = 0; i < 3; ++i) {
            Vertex w = *v[i];
            const double shift = i == (base + 2) % 3 ? 2. * grow / 3. : -grow / 3.;
            w.px += shift * nx;
            w.py += shift * ny;
            if (!(std::fabs(w.px) < kGuardPixels) || !(std::fabs(w.py) < kGuardPixels)) {
                return false;
            }
            w.x = std::llround(w.px * (double)kSubpixel);
            w.y = std::llround(w.py * (double)kSubpixel);
            w.intensity = intensity;
            (*out)[i] = w;
        }

        return true;
    }

    bool
    meshIsComplete(const GhostMesh& mesh)
    {
        if (mesh.indices.empty() || mesh.indices.size() % 3 != 0 || mesh.wavelengths.empty()) {
            return false;
        }
        const size_t count = mesh.wavelengths[0].position.size();
        for (const GhostWavelengthMesh& w : mesh.wavelengths) {
            if (w.position.size() != count || w.intensity.size() != count || w.reflectance.size() != count
                || w.rrel.size() != count || w.stop.size() != count) {
                return false;
            }
        }
        for (int index : mesh.indices) {
            if (index < 0 || (size_t)index >= count) {
                return false;
            }
        }

        return mesh.orientations.empty() || mesh.orientations.size() == count;
    }

} // namespace

int
sampleCount(int wavelengthCount,
            int subWavelengths)
{
    if (wavelengthCount <= 0) {
        return 0;
    }
    if (wavelengthCount == 1) {
        return 1;
    }

    return (wavelengthCount - 1) * std::max(subWavelengths, 1) + 1;
}

std::vector<double>
sampleWavelengths(const std::vector<double>& tracedNm,
                  int subWavelengths)
{
    const int traced = (int)tracedNm.size();
    const int count = sampleCount(traced, subWavelengths);
    const int sub = traced > 1 ? std::max(subWavelengths, 1) : 1;
    std::vector<double> out(count);
    for (int s = 0; s < count; ++s) {
        const int k = s / sub;
        const int next = std::min(k + 1, traced - 1);
        const double blend = (double)(s % sub) / (double)sub;
        out[s] = (1. - blend) * tracedNm[k] + blend * tracedNm[next];
    }

    return out;
}

bool
sampleColours(const std::vector<double>& tracedNm,
              int subWavelengths,
              const std::string& illuminant,
              const Optics::Matrix3& xyzToWorking,
              Optics::SpectralWhite white,
              const Optics::Rgb& tint,
              double intensity,
              std::vector<Optics::Rgb>* out,
              std::string* error)
{
    std::vector<Optics::Rgb> colours;
    if (!Optics::spectralColours(illuminant, sampleWavelengths(tracedNm, subWavelengths), xyzToWorking, white, &colours, error)) {
        return false;
    }
    const double scale = intensity / (Optics::kSpectralMaxNm - Optics::kSpectralMinNm + 1.);
    for (Optics::Rgb& c : colours) {
        for (int k = 0; k < 3; ++k) {
            c[k] *= tint[k] * scale;
        }
    }
    *out = std::move(colours);

    return true;
}

bool
rasteriseGhosts(const std::vector<GhostMesh>& meshes,
                const GhostImage& image,
                const std::vector<Optics::Rgb>& colours,
                const RasterSettings& settings,
                int maxThreads,
                const std::function<bool()>& aborted,
                float* rgb)
{
    const int outWidth = settings.window.width();
    const int outHeight = settings.window.height();
    const double formatWidth = settings.format.x2 - settings.format.x1;
    const double formatHeight = settings.format.y2 - settings.format.y1;
    if (outWidth <= 0 || outHeight <= 0 || !rgb || !(formatWidth > 0.) || !(formatHeight > 0.)
        || !(settings.sensorWidthMm > 0.) || !(settings.renderScale > 0.) || !(settings.pixelAspectRatio > 0.)) {
        return !(aborted && aborted());
    }

    const int factor = settings.supersample ? 2 : 1;
    const double scale = settings.renderScale * factor;
    Target target;
    target.width = outWidth * factor;
    target.height = outHeight * factor;
    std::vector<float> supersampled;
    if (factor > 1) {
        supersampled.assign((size_t)target.width * target.height * 3, 0.f);
        target.rgb = supersampled.data();
    } else {
        target.rgb = rgb;
    }

    const double sensorHeightMm = settings.sensorWidthMm * formatHeight / formatWidth;
    FilmMap map;
    map.sx = scale * formatWidth / (settings.pixelAspectRatio * settings.sensorWidthMm);
    map.ox = scale * (settings.format.x1 + formatWidth / 2.) / settings.pixelAspectRatio;
    map.sy = scale * formatHeight / sensorHeightMm;
    map.oy = scale * (settings.format.y1 + formatHeight / 2.);
    map.windowX = (int64_t)settings.window.x1 * factor;
    map.windowY = (int64_t)settings.window.y1 * factor;

    Shading shading;
    shading.image = &image;
    shading.frame.width = image.width;
    shading.frame.height = image.height;
    shading.stopScale = settings.stopScale;

    const int bandCount = (target.height + kBandRows - 1) / kBandRows;
    std::atomic<bool> stopped(false);
    std::vector<Vertex> vertices;
    std::vector<std::size_t> bandStart(bandCount + 1);
    std::vector<std::size_t> bandFill(bandCount);
    std::vector<int> binned;
    std::vector<int> busyBands;
    std::vector<std::array<int64_t, 2>> triangleRows;
    std::vector<int> widenedSlot;
    std::vector<std::array<Vertex, 3>> widened;

    for (const GhostMesh& mesh : meshes) {
        if (settings.isolateGhost >= 0 && mesh.ghostIndex != settings.isolateGhost) {
            continue;
        }
        if (!meshIsComplete(mesh)) {
            continue;
        }
        const int traced = (int)mesh.wavelengths.size();
        const int sub = traced > 1 ? std::max(settings.subWavelengths, 1) : 1;
        const int samples = sampleCount(traced, sub);
        if ((size_t)samples != colours.size()) {
            continue;
        }
        const int triangleCount = (int)(mesh.indices.size() / 3);
        const bool widening = !settings.wireframe && mesh.triangleArea > 0.;
        Widening shape;
        if (widening) {
            const double size = std::max(settings.lightSize, 0.);
            const std::array<double, 4>& j = mesh.sourceJacobian;
            shape.ellipse = { size * map.sx * j[0], size * map.sx * j[1], size * map.sy * j[2], size * map.sy * j[3] };
            for (double& x : shape.ellipse) {
                if (!std::isfinite(x)) {
                    x = 0.;
                }
            }
            shape.footprint = (double)factor;
            shape.energy = mesh.triangleArea * std::fabs(map.sx * map.sy);
            shape.scaleX = map.sx;
            shape.scaleY = map.sy;
            shape.triangleArea = mesh.triangleArea;
            shape.triangleSettings = mesh.triangleSettings;
        }

        for (int s = 0; s < samples; ++s) {
            if (aborted && aborted()) {
                return false;
            }
            const Optics::Rgb& colour = colours[s];
            if (colour[0] == 0. && colour[1] == 0. && colour[2] == 0.) {
                continue;
            }
            shading.colour = { (float)colour[0], (float)colour[1], (float)colour[2] };
            const int k = s / sub;
            const int next = std::min(k + 1, traced - 1);
            const double blend = (double)(s % sub) / (double)sub;
            prepareVertices(mesh.wavelengths[k], mesh.wavelengths[next], blend, map, &vertices);

            widenedSlot.assign(widening ? triangleCount : 0, -1);
            widened.clear();
            const auto corners = [&](int t, int i) -> const Vertex& {
                const int slot = widening ? widenedSlot[t] : -1;

                return slot >= 0 ? widened[slot][i] : vertices[mesh.indices[3 * t + i]];
            };
            triangleRows.assign(triangleCount, { 0, -1 });
            std::fill(bandStart.begin(), bandStart.end(), 0);
            for (int t = 0; t < triangleCount; ++t) {
                if (!vertices[mesh.indices[3 * t]].ok || !vertices[mesh.indices[3 * t + 1]].ok || !vertices[mesh.indices[3 * t + 2]].ok) {
                    continue;
                }
                if (widening && !onFold(mesh, &mesh.indices[3 * t], k, blend > 0. ? next : k)) {
                    std::array<Vertex, 3> wide;
                    if (widen(vertices[mesh.indices[3 * t]], vertices[mesh.indices[3 * t + 1]], vertices[mesh.indices[3 * t + 2]], shape, &wide)) {
                        widenedSlot[t] = (int)widened.size();
                        widened.push_back(wide);
                    }
                }
                const Vertex& a = corners(t, 0);
                const Vertex& b = corners(t, 1);
                const Vertex& c = corners(t, 2);
                int64_t first;
                int64_t last;
                if (settings.wireframe) {
                    first = (int64_t)std::floor(std::min({ a.py, b.py, c.py }));
                    last = (int64_t)std::floor(std::max({ a.py, b.py, c.py }));
                } else {
                    first = ceilDiv(std::min({ a.y, b.y, c.y }) - kHalfSubpixel, kSubpixel);
                    last = floorDiv(std::max({ a.y, b.y, c.y }) - kHalfSubpixel, kSubpixel);
                }
                first = std::max<int64_t>(first, 0);
                last = std::min<int64_t>(last, target.height - 1);
                if (first > last) {
                    continue;
                }
                triangleRows[t] = { first / kBandRows, last / kBandRows };
                for (int64_t band = triangleRows[t][0]; band <= triangleRows[t][1]; ++band) {
                    ++bandStart[band + 1];
                }
            }
            for (int band = 0; band < bandCount; ++band) {
                bandStart[band + 1] += bandStart[band];
            }
            binned.resize(bandStart[bandCount]);
            std::copy(bandStart.begin(), bandStart.end() - 1, bandFill.begin());
            for (int t = 0; t < triangleCount; ++t) {
                for (int64_t band = triangleRows[t][0]; band <= triangleRows[t][1]; ++band) {
                    binned[bandFill[band]++] = t;
                }
            }
            busyBands.clear();
            for (int band = 0; band < bandCount; ++band) {
                if (bandStart[band + 1] > bandStart[band]) {
                    busyBands.push_back(band);
                }
            }

            parallelForOnGlobalPool((int)busyBands.size(), maxThreads, [&](int i) {
                if (stopped.load(std::memory_order_relaxed)) {
                    return;
                }
                if (aborted && aborted()) {
                    stopped.store(true, std::memory_order_relaxed);
                    return;
                }
                const int band = busyBands[i];
                const int rowBegin = band * kBandRows;
                const int rowEnd = std::min(rowBegin + kBandRows, target.height);
                for (std::size_t j = bandStart[band]; j < bandStart[band + 1]; ++j) {
                    const int t = binned[j];
                    const Vertex& a = corners(t, 0);
                    const Vertex& b = corners(t, 1);
                    const Vertex& c = corners(t, 2);
                    if (settings.wireframe) {
                        drawLine(a, b, rowBegin, rowEnd, shading, target);
                        drawLine(b, c, rowBegin, rowEnd, shading, target);
                        drawLine(c, a, rowBegin, rowEnd, shading, target);
                    } else {
                        fillTriangle(a, b, c, rowBegin, rowEnd, shading, target);
                    }
                }
            });
            if (stopped.load()) {
                return false;
            }
        }
    }

    if (factor > 1) {
        const int outBands = (outHeight + kBandRows - 1) / kBandRows;
        parallelForOnGlobalPool(outBands, maxThreads, [&](int band) {
            if (stopped.load(std::memory_order_relaxed)) {
                return;
            }
            if (aborted && aborted()) {
                stopped.store(true, std::memory_order_relaxed);
                return;
            }
            const int rowEnd = std::min((band + 1) * kBandRows, outHeight);
            for (int y = band * kBandRows; y < rowEnd; ++y) {
                const float* low = supersampled.data() + (size_t)(2 * y) * target.width * 3;
                const float* high = low + (size_t)target.width * 3;
                float* out = rgb + (size_t)y * outWidth * 3;
                for (int x = 0; x < outWidth; ++x) {
                    for (int k = 0; k < 3; ++k) {
                        const size_t left = (size_t)(2 * x) * 3 + k;
                        const size_t right = left + 3;
                        out[(size_t)x * 3 + k] += 0.25f * ((low[left] + low[right]) + (high[left] + high[right]));
                    }
                }
            }
        });
        if (stopped.load()) {
            return false;
        }
    }

    return !(aborted && aborted());
}

} // namespace LensFlareRaster

NATRON_NAMESPACE_EXIT
