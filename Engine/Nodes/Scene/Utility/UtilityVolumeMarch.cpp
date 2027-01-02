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

#include "UtilityVolumeMarch.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include "Engine/Geo/NanoVdbUpload.h"
#include "Engine/Nodes/Scene/Utility/Kernels/FogNoise.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeShadow.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <nanovdb/NanoVDB.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

NATRON_NAMESPACE_ENTER

namespace {
typedef nanovdb::NanoGrid<float> FloatGrid;
typedef FloatGrid::AccessorType FloatAccessor;

const float kPi = 3.14159265358979f;

// The Henyey-Greenstein phase function, per steradian, of the cosine between the direction to the light and the
// ray's direction: positive g scatters onwards along the light's path, so it peaks when the ray looks at the light.
float
utilityVolumeHenyeyGreenstein(float cosine,
                              float g)
{
    g = std::clamp(g, -0.99f, 0.99f);

    const float k = 1.f + g * g - 2.f * g * cosine;

    return (1.f - g * g) / (4.f * kPi * k * std::sqrt(k));
}
// As Kernels/Lights.slang has them.
const float kLightAtInfinity = 3.0e38f;
const std::uint32_t kLightTypeDistant = 0;
const std::uint32_t kLightTypeSphere = 1;
const std::uint32_t kLightTypeRect = 2;
const std::uint32_t kLightTypeDisk = 3;
const std::uint32_t kLightTypeCylinder = 4;
const std::uint32_t kLightTypeDome = 5;
// lightRandom()'s light number for the march's jitter, past the two ShadeSurface.slang keeps for itself.
const std::uint32_t kRandomVolumeJitter = 0xfffffff2u;
// Shadow rays queued before they are traced; each batch is also a poll of the stop flag.
const std::size_t kShadowBatch = 1024;
// Steps along one ray between polls of the stop flag.
const std::uint64_t kStepsPerPoll = 256;

struct Vec3 {
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;

    Vec3() = default;
    Vec3(float ax,
         float ay,
         float az)
        : x(ax)
        , y(ay)
        , z(az)
    {
    }
    explicit Vec3(const float* v)
        : x(v[0])
        , y(v[1])
        , z(v[2])
    {
    }
};

Vec3
operator+(const Vec3& a, const Vec3& b)
{
    return Vec3(a.x + b.x, a.y + b.y, a.z + b.z);
}
Vec3
operator-(const Vec3& a, const Vec3& b)
{
    return Vec3(a.x - b.x, a.y - b.y, a.z - b.z);
}
Vec3
operator-(const Vec3& a)
{
    return Vec3(-a.x, -a.y, -a.z);
}
Vec3
operator*(const Vec3& a, const Vec3& b)
{
    return Vec3(a.x * b.x, a.y * b.y, a.z * b.z);
}
Vec3
operator*(float s, const Vec3& a)
{
    return Vec3(s * a.x, s * a.y, s * a.z);
}
Vec3
operator*(const Vec3& a, float s)
{
    return Vec3(s * a.x, s * a.y, s * a.z);
}
Vec3
operator/(const Vec3& a, float s)
{
    return Vec3(a.x / s, a.y / s, a.z / s);
}
float
dot(const Vec3& a, const Vec3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec3
cross(const Vec3& a, const Vec3& b)
{
    return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
float
length(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}
Vec3
normalize(const Vec3& a)
{
    return a / length(a);
}

float
clampf(float v,
       float lo,
       float hi)
{
    return std::min(hi, std::max(lo, v));
}

float
smoothstep(float e0,
           float e1,
           float x)
{
    const float t = clampf((x - e0) / (e1 - e0), 0.f, 1.f);

    return t * t * (3.f - 2.f * t);
}

struct LightSample {
    Vec3 direction = Vec3(0.f, 0.f, 1.f);
    float distance = 0.f;
    Vec3 weight;
};

// Kernels/Lights.slang's lightRandom().
void
lightRandom(std::uint32_t pixel,
            std::uint32_t light,
            std::uint32_t seed,
            float r[2])
{
    std::uint32_t h = (pixel * 0x9e3779b9u) ^ ((light + 0x7f4a7c15u) * 0x85ebca6bu) ^ (seed * 0xc2b2ae35u);

    h = (h ^ (h >> 16)) * 0x7feb352du;
    h = (h ^ (h >> 15)) * 0x846ca68bu;
    h ^= h >> 16;
    r[0] = static_cast<float>(h >> 8) * (1.f / 16777216.f);
    h = (h ^ 0x68e31da4u) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    h ^= h >> 15;
    r[1] = static_cast<float>(h >> 8) * (1.f / 16777216.f);
}

Vec3
toLight(const KernelLightRecord& light,
        const Vec3& v)
{
    return Vec3(dot(v, Vec3(light.axisX)), dot(v, Vec3(light.axisY)), dot(v, Vec3(light.axisZ)));
}

Vec3
aroundAxis(const Vec3& axis,
           float cosTheta,
           float phi)
{
    const Vec3 helper = std::abs(axis.x) < 0.9f ? Vec3(1.f, 0.f, 0.f) : Vec3(0.f, 1.f, 0.f);
    const Vec3 t = normalize(cross(helper, axis));
    const Vec3 b = cross(axis, t);
    const float sinTheta = std::sqrt(std::max(0.f, 1.f - cosTheta * cosTheta));

    return sinTheta * (std::cos(phi) * t + std::sin(phi) * b) + cosTheta * axis;
}

Vec3
aroundAxisFromVersine(const Vec3& axis,
                      float oneMinusCos,
                      float phi)
{
    const Vec3 helper = std::abs(axis.x) < 0.9f ? Vec3(1.f, 0.f, 0.f) : Vec3(0.f, 1.f, 0.f);
    const Vec3 t = normalize(cross(helper, axis));
    const Vec3 b = cross(axis, t);
    const float sinTheta = std::sqrt(std::max(0.f, oneMinusCos * (2.f - oneMinusCos)));

    return sinTheta * (std::cos(phi) * t + std::sin(phi) * b) + (1.f - oneMinusCos) * axis;
}

float
iesTable(const KernelLightRecord& light,
         const UtilityVolumeLights& lights,
         std::uint32_t theta,
         std::uint32_t phi)
{
    const std::uint32_t thetaCount = light.data[3] & 0xffffu;
    const std::size_t at = static_cast<std::size_t>(light.kind[3]) + static_cast<std::size_t>(phi) * thetaCount + theta;

    return at < lights.dataCount ? lights.data[at] : 0.f;
}

float
lerpf(float a,
      float b,
      float t)
{
    return a + (b - a) * t;
}

float
iesFactor(const KernelLightRecord& light,
          const UtilityVolumeLights& lights,
          const Vec3& local)
{
    const std::uint32_t thetaCount = light.data[3] & 0xffffu;
    const std::uint32_t phiCount = light.data[3] >> 16;
    float theta = std::acos(clampf(-local.z, -1.f, 1.f));
    const float scale = light.shaping[3];

    if (scale > 0.f) {
        theta = theta / scale;
    } else if (scale < 0.f) {
        theta = (theta - kPi) / -scale + kPi;
    }
    if (!(theta >= 0.f) || theta > kPi || thetaCount < 2 || phiCount < 1) {
        return 0.f;
    }

    float phi = std::atan2(local.y, local.x);

    if (phi < 0.f) {
        phi += 2.f * kPi;
    }

    const float x = theta / kPi * static_cast<float>(thetaCount - 1);
    const std::uint32_t t0 = std::min(thetaCount - 2, static_cast<std::uint32_t>(x));
    const float ft = x - static_cast<float>(t0);
    const float y = phi / (2.f * kPi) * static_cast<float>(phiCount);
    const std::uint32_t p0 = std::min(phiCount - 1, static_cast<std::uint32_t>(y));
    const std::uint32_t p1 = (p0 + 1) % phiCount;
    const float fp = phiCount > 1 ? y - static_cast<float>(p0) : 0.f;
    const float a = lerpf(iesTable(light, lights, t0, p0), iesTable(light, lights, t0 + 1, p0), ft);
    const float b = lerpf(iesTable(light, lights, t0, p1), iesTable(light, lights, t0 + 1, p1), ft);

    return lerpf(a, b, fp) * light.focusTint[3];
}

// Kernels/Lights.slang's shapingFactor(), toward emitted, the world direction from the light to the point lit.
Vec3
shapingFactor(const KernelLightRecord& light,
              const UtilityVolumeLights& lights,
              const Vec3& emitted)
{
    const std::uint32_t flags = light.kind[1];
    Vec3 factor(1.f, 1.f, 1.f);
    const Vec3 local = toLight(light, emitted);

    if ((flags & kKernelLightShaped) != 0) {
        const float cosOff = clampf(-local.z, -1.f, 1.f);
        const float off = std::acos(cosOff);
        const float cutoff = light.shaping[0];
        const float softness = clampf(light.shaping[1], 0.f, 1.f);

        if (off > cutoff) {
            return Vec3();
        }
        if (softness > 0.f) {
            factor = factor * (1.f - smoothstep((1.f - softness) * cutoff, cutoff, off));
        }

        const float focus = light.shaping[2];

        if (focus > 0.f) {
            const float f = std::pow(std::abs(cosOff), focus);

            factor = factor * ((1.f - f) * Vec3(light.focusTint) + Vec3(f, f, f));
        }
    }
    if ((flags & kKernelLightIes) != 0) {
        factor = factor * iesFactor(light, lights, local);
    }

    return factor;
}

LightSample
areaSample(const KernelLightRecord& light,
           const UtilityVolumeLights& lights,
           const Vec3& position,
           const Vec3& onLight,
           const Vec3& lightNormal)
{
    const Vec3 toward = onLight - position;
    const float distance = length(toward);

    if (!(distance > 0.f)) {
        return LightSample();
    }

    LightSample s;

    s.direction = toward / distance;
    s.distance = distance;

    const float cosLight = dot(-s.direction, lightNormal);

    if (!(cosLight > 0.f)) {
        return LightSample();
    }
    s.weight = Vec3(light.radiance) * shapingFactor(light, lights, -s.direction) * (light.radiance[3] * cosLight / (distance * distance));

    return s;
}

// Kernels/Lights.slang's sampleLight() for every light but a dome.
LightSample
sampleLight(const KernelLightRecord& light,
            const UtilityVolumeLights& lights,
            const Vec3& position,
            const float u[2])
{
    const std::uint32_t type = light.kind[0];
    const std::uint32_t flags = light.kind[1];
    const Vec3 centre(light.position);
    const Vec3 axisX(light.axisX);
    const Vec3 axisY(light.axisY);
    const Vec3 axisZ(light.axisZ);

    if (type == kLightTypeDistant) {
        const float oneMinusCosMax = light.axisZ[3];
        LightSample s;

        s.distance = kLightAtInfinity;
        if (!(oneMinusCosMax > 0.f)) {
            s.direction = axisZ;
            s.weight = Vec3(light.radiance);

            return s;
        }
        s.direction = aroundAxisFromVersine(axisZ, u[0] * oneMinusCosMax, 2.f * kPi * u[1]);
        s.weight = Vec3(light.radiance) * (2.f * kPi * oneMinusCosMax);

        return s;
    }
    if (type == kLightTypeSphere) {
        const Vec3 toward = centre - position;
        const float d2 = dot(toward, toward);
        const float distance = std::sqrt(d2);
        const float radius = light.position[3];

        if (!(distance > 0.f)) {
            return LightSample();
        }

        LightSample s;
        const Vec3 axis = toward / distance;

        if ((flags & kKernelLightPoint) != 0 || !(radius > 0.f)) {
            s.direction = axis;
            s.distance = distance;
            s.weight = Vec3(light.radiance) * shapingFactor(light, lights, -axis) / d2;

            return s;
        }
        if (distance <= radius) {
            return LightSample();
        }

        const float sin2Max = radius * radius / d2;
        const float cosMax = std::sqrt(std::max(0.f, 1.f - sin2Max));

        s.direction = aroundAxis(axis, 1.f - u[0] * (1.f - cosMax), 2.f * kPi * u[1]);

        const float along = dot(s.direction, toward);

        s.distance = along - std::sqrt(std::max(0.f, radius * radius - (d2 - along * along)));
        s.weight = Vec3(light.radiance) * shapingFactor(light, lights, -s.direction) * (2.f * kPi * (1.f - cosMax));

        return s;
    }
    if (type == kLightTypeRect) {
        const Vec3 onLight = centre + ((2.f * u[0] - 1.f) * light.axisX[3]) * axisX + ((2.f * u[1] - 1.f) * light.axisY[3]) * axisY;

        return areaSample(light, lights, position, onLight, -axisZ);
    }
    if (type == kLightTypeDisk) {
        const float r = std::sqrt(u[0]);
        const float phi = 2.f * kPi * u[1];
        const Vec3 onLight = centre + r * ((std::cos(phi) * light.axisX[3]) * axisX + (std::sin(phi) * light.axisY[3]) * axisY);

        return areaSample(light, lights, position, onLight, -axisZ);
    }
    if (type == kLightTypeCylinder) {
        const float phi = 2.f * kPi * u[1];
        const Vec3 around = std::cos(phi) * axisY + std::sin(phi) * axisZ;
        const Vec3 onLight = centre + ((2.f * u[0] - 1.f) * light.axisX[3]) * axisX + light.position[3] * around;

        return areaSample(light, lights, position, onLight, around);
    }

    return LightSample();
}

const FloatGrid*
floatGridOf(const NanoVdbGrid& grid)
{
    if ((grid.type() != eNanoVdbGridFloat) || grid.words().empty()) {
        return nullptr;
    }

    const FloatGrid* nano = reinterpret_cast<const FloatGrid*>(grid.words().data());

    return (nano->gridType() == nanovdb::GridType::Float) ? nano : nullptr;
}

// The inverse of the row-vector matrix m as the rows of a column-vector affine map; false when m is singular
// or projective.
bool
invertPlacement(const double m[16],
                double rows[3][4])
{
    if (m[3] != 0. || m[7] != 0. || m[11] != 0. || m[15] != 1.) {
        return false;
    }

    // The column-vector form of the placement: world = a * local + b.
    const double a[3][3] = { { m[0], m[4], m[8] }, { m[1], m[5], m[9] }, { m[2], m[6], m[10] } };
    const double b[3] = { m[12], m[13], m[14] };
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
        + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);

    if (!(std::abs(det) > 0.) || !std::isfinite(det)) {
        return false;
    }

    const double inverse[3][3] = {
        { (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det, (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det, (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det },
        { (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det, (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det, (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det },
        { (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det, (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det, (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det },
    };

    for (int r = 0; r < 3; ++r) {
        rows[r][3] = 0.;
        for (int c = 0; c < 3; ++c) {
            rows[r][c] = inverse[r][c];
            rows[r][3] -= inverse[r][c] * b[c];
        }
    }

    return true;
}

// Where a ray o + t d enters and leaves the box, within [tNear, tFar]; false when it misses it there.
bool
clipToBox(const double o[3],
          const double d[3],
          const float boxMin[3],
          const float boxMax[3],
          double tNear,
          double tFar,
          double* t0,
          double* t1)
{
    for (int axis = 0; axis < 3; ++axis) {
        if (d[axis] == 0.) {
            if (o[axis] < boxMin[axis] || o[axis] > boxMax[axis]) {
                return false;
            }
            continue;
        }

        const double inverse = 1. / d[axis];
        double a = (boxMin[axis] - o[axis]) * inverse;
        double b = (boxMax[axis] - o[axis]) * inverse;

        if (a > b) {
            std::swap(a, b);
        }
        tNear = std::max(tNear, a);
        tFar = std::min(tFar, b);
        if (!(tNear < tFar)) {
            return false;
        }
    }
    *t0 = tNear;
    *t1 = tFar;

    return true;
}

// One source along one ray: its samples sit at t0 + (k + jitter) dt, whatever regions are skipped.
struct Cursor {
    const UtilityVolumeSource* source = nullptr;
    std::uint32_t index = 0;
    const FloatGrid* grid = nullptr;
    std::optional<FloatAccessor> accessor;
    double origin[3] = { 0., 0., 0. };
    double direction[3] = { 0., 0., 0. };
    const FloatGrid* emissionGrid = nullptr;
    std::optional<FloatAccessor> emissionAccessor;
    // The ray in the emission grid's index space, along the same t.
    double emissionOrigin[3] = { 0., 0., 0. };
    double emissionDirection[3] = { 0., 0., 0. };
    bool emits = false;
    bool noisy = false;
    bool anisotropic = false;
    bool absorbs = false;
    bool emissionRamp = false;
    // Whether the emission grid's empty space glows, so that it cannot be skipped.
    bool glowsEverywhere = false;
    double t0 = 0.;
    double t1 = 0.;
    double dt = 0.;
    std::uint64_t k = 0;
    // The ray's segment record this source's steps add to now, -1 for none, and which of its equal stretches it is.
    std::int64_t segment = -1;
    std::uint64_t stretch = 0;
    // Per channel, the albedo over the extinction: the share of the extinction that scatters.
    float scatterShare[3] = { 0.f, 0.f, 0.f };
    // The optical depth of the source's last step and what that lets through, grey and, for an absorbing source, per
    // channel, with the transmittance averaged over the step that an emitting source's emission goes by. A uniform box
    // steps the same depth every time, so its steps share these exponentials and divisions.
    float fadeTau = -1.f;
    float fade = 1.f;
    float fadeThrough = 1.f;
    float channelFade[3] = { 1.f, 1.f, 1.f };
    float channelThrough[3] = { 1.f, 1.f, 1.f };
    // The emission ramp's colour at the field value it was last read at; a uniform field reads the same value every step.
    float rampField = std::numeric_limits<float>::quiet_NaN();
    float rampGlow[3] = { 0.f, 0.f, 0.f };

    double sampleT(double jitter) const
    {
        return t0 + (static_cast<double>(k) + jitter) * dt;
    }

    void refreshFades(float tau,
                      const float extinction[3])
    {
        if (tau == fadeTau) {
            return;
        }
        fadeTau = tau;
        fade = std::exp(-tau);
        if (emits) {
            fadeThrough = (tau > 1e-4f) ? (1.f - fade) / tau : 1.f - 0.5f * tau;
        }
        if (!absorbs) {
            return;
        }
        for (int c = 0; c < 3; ++c) {
            const float tauC = tau * extinction[c];

            channelFade[c] = std::exp(-tauC);
            if (emits) {
                channelThrough[c] = (tauC > 1e-4f) ? (1.f - channelFade[c]) / tauC : 1.f - 0.5f * tauC;
            }
        }
    }
};

float
trilinear(const FloatAccessor& accessor,
          const double p[3])
{
    const double fx = std::floor(p[0]);
    const double fy = std::floor(p[1]);
    const double fz = std::floor(p[2]);
    const nanovdb::Coord base(static_cast<int>(fx), static_cast<int>(fy), static_cast<int>(fz));
    const float wx = static_cast<float>(p[0] - fx);
    const float wy = static_cast<float>(p[1] - fy);
    const float wz = static_cast<float>(p[2] - fz);
    float v[2][2][2];

    for (int dz = 0; dz < 2; ++dz) {
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                v[dz][dy][dx] = accessor.getValue(base + nanovdb::Coord(dx, dy, dz));
            }
        }
    }

    const float x00 = lerpf(v[0][0][0], v[0][0][1], wx);
    const float x01 = lerpf(v[0][1][0], v[0][1][1], wx);
    const float x10 = lerpf(v[1][0][0], v[1][0][1], wx);
    const float x11 = lerpf(v[1][1][0], v[1][1][1], wx);

    return lerpf(lerpf(x00, x01, wy), lerpf(x10, x11, wy), wz);
}

/**
 * @brief When p sits in a tile of the grid's tree whose value is not above 0, away enough from its faces that
 * every voxel trilinear() reads there is the tile's, the t at which the ray origin + t direction, in the grid's
 * index space, leaves that part of the tile. Nothing needs sampling before it.
 **/
std::optional<double>
emptyUntil(const FloatAccessor& accessor,
           const double origin[3],
           const double direction[3],
           const double p[3])
{
    const nanovdb::Coord ijk(static_cast<int>(std::floor(p[0])), static_cast<int>(std::floor(p[1])), static_cast<int>(std::floor(p[2])));

    if (accessor.probeLeaf(ijk) || accessor.getValue(ijk) > 0.f) {
        return std::nullopt;
    }

    const int dim = static_cast<int>(accessor.getDim(ijk, 0));

    if (dim < 2) {
        return std::nullopt;
    }

    float lo[3];
    float hi[3];

    for (int axis = 0; axis < 3; ++axis) {
        const int tileOrigin = ijk[axis] & ~(dim - 1);

        if (ijk[axis] > tileOrigin + dim - 2) {
            return std::nullopt;
        }
        lo[axis] = static_cast<float>(tileOrigin);
        hi[axis] = static_cast<float>(tileOrigin + dim - 1);
    }

    double enter = 0.;
    double leave = 0.;

    if (!clipToBox(origin, direction, lo, hi, -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), &enter, &leave)) {
        return std::nullopt;
    }

    return leave;
}

struct PendingShadow {
    std::size_t ray = 0;
    std::uint32_t light = 0;
    float origin[3] = { 0.f, 0.f, 0.f };
    float direction[3] = { 0.f, 0.f, 1.f };
    float tMax = 0.f;
    float time = 0.f;
    float contribution[3] = { 0.f, 0.f, 0.f };
    // The segment's colour the light adds to as well; null for none.
    float* segment = nullptr;
};

class ShadowQueue {
public:
    ShadowQueue(const UtilityVolumeShadowTracer& trace,
                float* color,
                UtilityVolumeMarchStats* stats)
        : _trace(trace)
        , _color(color)
        , _stats(stats)
    {
        _pending.reserve(kShadowBatch);
    }

    bool add(const PendingShadow& shadow)
    {
        _pending.push_back(shadow);

        return _pending.size() < kShadowBatch || flush();
    }

    bool flush()
    {
        const std::size_t n = _pending.size();

        if (n == 0) {
            return true;
        }
        _rays.assign(n * kKernelRayArrays, 0.f);
        _lights.resize(n);
        _contributions.assign(n * 4, 0.f);
        for (std::size_t i = 0; i < n; ++i) {
            const PendingShadow& s = _pending[i];

            for (int c = 0; c < 3; ++c) {
                _rays[c * n + i] = s.origin[c];
                _rays[(3 + c) * n + i] = s.direction[c];
                _contributions[4 * i + c] = s.contribution[c];
            }
            _rays[7 * n + i] = s.tMax;
            _rays[8 * n + i] = s.time;
            _lights[i] = s.light;
        }
        if (_stats) {
            _stats->shadowRays += n;
        }

        const bool traced = !_trace || _trace(_rays.data(), _lights.data(), _contributions.data(), n);

        if (traced) {
            for (std::size_t i = 0; i < n; ++i) {
                float* out = _color + 4 * _pending[i].ray;

                for (int c = 0; c < 3; ++c) {
                    out[c] += _contributions[4 * i + c];
                }
                if (_pending[i].segment) {
                    for (int c = 0; c < 3; ++c) {
                        _pending[i].segment[c] += _contributions[4 * i + c];
                    }
                }
            }
        }
        _pending.clear();

        return traced;
    }

private:
    const UtilityVolumeShadowTracer& _trace;
    float* _color;
    UtilityVolumeMarchStats* _stats;
    std::vector<PendingShadow> _pending;
    std::vector<float> _rays;
    std::vector<std::uint32_t> _lights;
    std::vector<float> _contributions;
};

// The inverse of the affine map whose rows are m; false when it is singular.
bool
invertAffine(const double m[3][4],
             double out[3][4])
{
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);

    if (!(std::abs(det) > 0.) || !std::isfinite(det)) {
        return false;
    }

    const double inverse[3][3] = {
        { (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det, (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det },
        { (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det, (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det },
        { (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det, (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det },
    };

    for (int r = 0; r < 3; ++r) {
        out[r][3] = 0.;
        for (int c = 0; c < 3; ++c) {
            out[r][c] = inverse[r][c];
            out[r][3] -= inverse[r][c] * m[c][3];
        }
    }

    return true;
}

// The affine map a after b.
void
composeAffine(const double a[3][4],
              const double b[3][4],
              double out[3][4])
{
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            double sum = (c == 3) ? a[r][3] : 0.;

            for (int j = 0; j < 3; ++j) {
                sum += a[r][j] * b[j][c];
            }
            out[r][c] = sum;
        }
    }
}

void
applyAffine(const double m[3][4],
            const double p[3],
            double w,
            double out[3])
{
    for (int r = 0; r < 3; ++r) {
        out[r] = m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3] * w;
    }
}

// The optical depth of a uniform box from the local point toward the light s; false where none of it lies between.
bool
uniformSelfDepth(const UtilityVolumeSource& source,
                 const double local[3],
                 const LightSample& s,
                 float* depth)
{
    const float sigma = std::max(0.f, source.uniformDensity) * std::max(0.f, source.shading.density);

    if (!(sigma > 0.f)) {
        return false;
    }

    const double world[3] = { s.direction.x, s.direction.y, s.direction.z };
    double toward[3];
    double t0 = 0.;
    double t1 = 0.;

    applyAffine(source.worldToLocal, world, 0., toward);
    if (!clipToBox(local, toward, source.boundsMin, source.boundsMax, 0., s.distance, &t0, &t1)) {
        return false;
    }
    *depth = sigma * static_cast<float>(t1 - t0);

    return true;
}

// What of the light arriving from s at the local point the source's own density lets through.
float
selfTransmittance(const UtilityVolumeSource& source,
                  std::size_t light,
                  const double local[3],
                  const LightSample& s)
{
    if (!source.grid && !utilityVolumeIsNoisyBox(source)) {
        float depth = 0.f;

        return uniformSelfDepth(source, local, s, &depth) ? std::exp(-depth) : 1.f;
    }
    if (light < source.shadows.size() && source.shadows[light]) {
        return utilityVolumeShadowAt(*source.shadows[light], local);
    }

    return 1.f;
}

// The grey transmittance through a medium, as the channels with their own extinction feel it: exp(-tau) to the power k.
Vec3
tintedShadow(float grey,
             const Vec3& extinction)
{
    return Vec3(std::pow(grey, extinction.x), std::pow(grey, extinction.y), std::pow(grey, extinction.z));
}

// selfTransmittance() per channel, for the channels' own extinction. A uniform box gives each channel exp(-k depth)
// straight from its depth, which spares the grey exponential and the three powers of it a shadow grid needs.
Vec3
tintedSelfTransmittance(const UtilityVolumeSource& source,
                        std::size_t light,
                        const double local[3],
                        const LightSample& s,
                        const Vec3& extinction)
{
    if (!source.grid && !utilityVolumeIsNoisyBox(source)) {
        float depth = 0.f;

        if (!uniformSelfDepth(source, local, s, &depth)) {
            return Vec3(1.f, 1.f, 1.f);
        }

        return Vec3(std::exp(-depth * extinction.x), std::exp(-depth * extinction.y), std::exp(-depth * extinction.z));
    }

    return tintedShadow(selfTransmittance(source, light, local, s), extinction);
}

// Each step of each source draws its own light samples.
std::uint32_t
stepSeed(std::uint32_t seed,
         std::uint64_t k,
         std::uint32_t source)
{
    return seed ^ ((static_cast<std::uint32_t>(k) + 1u) * 0x27d4eb2fu) ^ (source * 0x165667b1u);
}
} // anon namespace

bool
utilityVolumeGridSource(const std::shared_ptr<const NanoVdbGrid>& grid,
                        const double localToWorld[16],
                        UtilityVolumeSource* source)
{
    const FloatGrid* floats = grid ? floatGridOf(*grid) : nullptr;
    double toLocal[3][4];

    if (!floats || !source || !invertPlacement(localToWorld, toLocal)) {
        return false;
    }

    const nanovdb::CoordBBox box = floats->indexBBox();

    if (box.empty()) {
        return false;
    }

    // The grid's own map is affine, so three axes and the origin give it.
    const nanovdb::Vec3d origin = floats->worldToIndex(nanovdb::Vec3d(0., 0., 0.));
    const nanovdb::Vec3d axes[3] = {
        floats->worldToIndex(nanovdb::Vec3d(1., 0., 0.)) - origin,
        floats->worldToIndex(nanovdb::Vec3d(0., 1., 0.)) - origin,
        floats->worldToIndex(nanovdb::Vec3d(0., 0., 1.)) - origin,
    };
    UtilityVolumeSource made;

    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            double sum = (c == 3) ? origin[r] : 0.;

            for (int j = 0; j < 3; ++j) {
                sum += axes[j][r] * toLocal[j][c];
            }
            made.worldToLocal[r][c] = sum;
        }
    }
    made.grid = grid;
    // trilinear() reads the voxel on either side of a point, so the inactive voxel just past an active one still
    // gives part of its value.
    for (int axis = 0; axis < 3; ++axis) {
        made.boundsMin[axis] = static_cast<float>(box.min()[axis] - 1);
        made.boundsMax[axis] = static_cast<float>(box.max()[axis] + 1);
    }
    made.stepUnit = 1.f;
    made.shading = source->shading;
    made.lit = source->lit;
    *source = made;

    return true;
}

bool
utilityVolumeAddEmissionGrid(const std::shared_ptr<const NanoVdbGrid>& grid,
                             const double localToWorld[16],
                             UtilityVolumeSource* source)
{
    UtilityVolumeSource placed;
    double localToWorldRows[3][4];

    if (!source || !utilityVolumeGridSource(grid, localToWorld, &placed) || !invertAffine(source->worldToLocal, localToWorldRows)) {
        return false;
    }

    double localToEmission[3][4];
    double emissionToLocal[3][4];

    composeAffine(placed.worldToLocal, localToWorldRows, localToEmission);
    if (!invertAffine(localToEmission, emissionToLocal)) {
        return false;
    }
    for (int corner = 0; corner < 8; ++corner) {
        const double index[3] = { (corner & 1) ? placed.boundsMax[0] : placed.boundsMin[0], (corner & 2) ? placed.boundsMax[1] : placed.boundsMin[1],
                                  (corner & 4) ? placed.boundsMax[2] : placed.boundsMin[2] };
        double local[3];

        applyAffine(emissionToLocal, index, 1., local);
        for (int axis = 0; axis < 3; ++axis) {
            source->boundsMin[axis] = std::min(source->boundsMin[axis], static_cast<float>(std::floor(local[axis])));
            source->boundsMax[axis] = std::max(source->boundsMax[axis], static_cast<float>(std::ceil(local[axis])));
        }
    }
    std::copy(&localToEmission[0][0], &localToEmission[0][0] + 12, &source->localToEmission[0][0]);
    source->emissionGrid = grid;

    return true;
}

bool
utilityVolumeEmissionSource(const std::shared_ptr<const NanoVdbGrid>& grid,
                            const double localToWorld[16],
                            UtilityVolumeSource* source)
{
    UtilityVolumeSource made;

    if (!source) {
        return false;
    }
    made.shading = source->shading;
    made.lit = source->lit;
    if (!utilityVolumeGridSource(grid, localToWorld, &made)) {
        return false;
    }
    made.emissionGrid = made.grid;
    made.grid.reset();
    made.uniformDensity = 0.f;
    *source = made;

    return true;
}

bool
utilityVolumeBoxSource(const float boxMin[3],
                       const float boxMax[3],
                       float density,
                       float stepLength,
                       const double localToWorld[16],
                       UtilityVolumeSource* source)
{
    double toLocal[3][4];

    if (!source || !(stepLength > 0.f) || !invertPlacement(localToWorld, toLocal)) {
        return false;
    }
    for (int axis = 0; axis < 3; ++axis) {
        if (!(boxMin[axis] < boxMax[axis])) {
            return false;
        }
    }

    UtilityVolumeSource made;

    std::copy(&toLocal[0][0], &toLocal[0][0] + 12, &made.worldToLocal[0][0]);
    std::copy(boxMin, boxMin + 3, made.boundsMin);
    std::copy(boxMax, boxMax + 3, made.boundsMax);
    made.uniformDensity = density;
    made.stepUnit = stepLength;
    made.shading = source->shading;
    made.lit = source->lit;
    *source = made;

    return true;
}

bool
utilityVolumeFogSource(const float boxMin[3],
                       const float boxMax[3],
                       float density,
                       const UtilityVolumeNoise& noise,
                       float worldStep,
                       double divisions,
                       const double localToWorld[16],
                       UtilityVolumeSource* source)
{
    if (!source || !localToWorld) {
        return false;
    }

    float step = worldStep;

    if (!(step > 0.f)) {
        // The diagonal's image under the placement's linear part, m mapping row vectors.
        const double* m = localToWorld;
        const double d[3] = { static_cast<double>(boxMax[0]) - boxMin[0], static_cast<double>(boxMax[1]) - boxMin[1], static_cast<double>(boxMax[2]) - boxMin[2] };
        double world[3];

        for (int c = 0; c < 3; ++c) {
            world[c] = d[0] * m[c] + d[1] * m[4 + c] + d[2] * m[8 + c];
        }

        const double diagonal = std::sqrt(world[0] * world[0] + world[1] * world[1] + world[2] * world[2]);

        step = (divisions > 0.) ? static_cast<float>(diagonal / divisions) : 0.f;
    }
    if (!std::isfinite(step)) {
        return false;
    }

    UtilityVolumeSource made;

    made.shading = source->shading;
    made.lit = source->lit;
    if (!utilityVolumeBoxSource(boxMin, boxMax, density, step, localToWorld, &made)) {
        return false;
    }
    made.stepInWorld = true;
    made.emissionFollowsDensity = true;
    made.noise = noise;
    made.noise.amplitude = std::isfinite(noise.amplitude) ? std::max(0.f, noise.amplitude) : 0.f;
    made.noise.octaves = std::min(kUtilityFogNoiseMaxOctaves, std::max(1, noise.octaves));
    *source = made;

    return true;
}

bool
utilityVolumeIsFloatGrid(const NanoVdbGrid& grid)
{
    return floatGridOf(grid) != nullptr;
}

bool
utilityVolumeIsNoisyBox(const UtilityVolumeSource& source)
{
    return !source.grid && source.noise.amplitude > 0.f && source.uniformDensity > 0.f;
}

float
utilityVolumeBoxDensityAt(const UtilityVolumeSource& source,
                          const double local[3])
{
    if (!utilityVolumeIsNoisyBox(source)) {
        return source.uniformDensity;
    }

    const UtilityVolumeNoise& noise = source.noise;

    return utilityFogNoiseDensity(source.uniformDensity, noise.amplitude, noise.frequency, noise.octaves, noise.offset[0], noise.offset[1], noise.offset[2],
                                  static_cast<float>(local[0]), static_cast<float>(local[1]), static_cast<float>(local[2]));
}

double
utilityVolumeLocalPerWorld(const UtilityVolumeSource& source)
{
    const double (&m)[3][4] = source.worldToLocal;
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);

    return std::cbrt(std::abs(det));
}

double
utilityVolumeOpticalDepth(const UtilityVolumeSource& source,
                          const double origin[3],
                          const double direction[3],
                          double distance,
                          double step,
                          double limit)
{
    const double scale = std::max(0.f, source.shading.density);
    double o[3];
    double d[3];
    double t0 = 0.;
    double t1 = 0.;

    applyAffine(source.worldToLocal, origin, 1., o);
    applyAffine(source.worldToLocal, direction, 0., d);
    if (!(scale > 0.) || !clipToBox(o, d, source.boundsMin, source.boundsMax, 0., distance, &t0, &t1)) {
        return 0.;
    }
    const double localLength = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);

    if (!source.grid) {
        if (!utilityVolumeIsNoisyBox(source)) {
            return scale * std::max(0.f, source.uniformDensity) * (t1 - t0);
        }
        if (!(localLength > 0.) || !(step > 0.)) {
            return 0.;
        }

        const double dt = step / localLength;
        double depth = 0.;

        for (double t = t0; t < t1 && !(depth > limit);) {
            const double end = std::min(t + dt, t1);
            const double mid = 0.5 * (t + end);
            const double p[3] = { o[0] + mid * d[0], o[1] + mid * d[1], o[2] + mid * d[2] };

            depth += scale * utilityVolumeBoxDensityAt(source, p) * (end - t);
            t = end;
        }

        return depth;
    }

    const FloatGrid* grid = floatGridOf(*source.grid);

    if (!grid || !(localLength > 0.) || !(step > 0.)) {
        return 0.;
    }

    const FloatAccessor accessor = grid->getAccessor();
    const double dt = step / localLength;
    double depth = 0.;
    double t = t0;

    while (t < t1 && !(depth > limit)) {
        const double end = std::min(t + dt, t1);
        const double mid = 0.5 * (t + end);
        const double p[3] = { o[0] + mid * d[0], o[1] + mid * d[1], o[2] + mid * d[2] };
        const std::optional<double> leave = emptyUntil(accessor, o, d, p);

        if (leave && *leave > end) {
            t = *leave;
            continue;
        }
        depth += scale * std::max(0.f, trilinear(accessor, p)) * (end - t);
        t = end;
    }

    return depth;
}

bool
utilityVolumeInvertAffine(const double m[3][4],
                          double out[3][4])
{
    return invertAffine(m, out);
}

bool
utilityVolumeMarch(const std::vector<UtilityVolumeSource>& sources,
                   const UtilityVolumeLights& lights,
                   const UtilityVolumeMarchParams& params,
                   const UtilityVolumeRays& rays,
                   const UtilityVolumeShadowTracer& traceShadows,
                   const std::atomic<bool>& stop,
                   float* color,
                   float* transmittance,
                   UtilityVolumeMarchStats* stats,
                   const UtilityVolumeCrossings* crossings,
                   const UtilityVolumeSegments* segments,
                   float* transmittanceRgb)
{
    const std::size_t n = rays.stride;
    const float inverseFourPi = 1.f / (4.f * kPi);
    ShadowQueue queue(traceShadows, color, stats);
    std::vector<Cursor> cursors;

    cursors.reserve(sources.size());

    // Per source, the domes' ambient radiance it scatters, and the shadow grid that dims it.
    std::vector<Vec3> ambient(sources.size());
    std::vector<const UtilityVolumeShadowGrid*> ambientShadow(sources.size(), nullptr);

    if (params.domeAmbient && lights.domeMeanRadiance) {
        for (std::size_t s = 0; s < sources.size(); ++s) {
            const UtilityVolumeSource& source = sources[s];

            for (std::size_t l = 0; l < lights.count; ++l) {
                if (lights.lights[l].kind[0] != kLightTypeDome || (!source.lit.empty() && (l >= source.lit.size() || !source.lit[l]))) {
                    continue;
                }
                ambient[s] = ambient[s] + Vec3(lights.domeMeanRadiance + 3 * l);
            }
            for (const std::shared_ptr<const UtilityVolumeShadowGrid>& shadow : source.shadows) {
                if (shadow) {
                    ambientShadow[s] = shadow.get();
                    break;
                }
            }
        }
    }
    for (std::size_t ray = rays.first; ray < rays.first + rays.count; ++ray) {
        float* out = color + 4 * ray;

        std::fill(out, out + 4, 0.f);
        transmittance[ray] = 1.f;
        if (transmittanceRgb) {
            std::fill(transmittanceRgb + 3 * ray, transmittanceRgb + 3 * ray + 3, 1.f);
        }
        if (crossings) {
            crossings->source[ray] = -1;
            crossings->t[ray] = 0.f;
        }
        if (segments) {
            segments->counts[ray] = 0;
        }
    }
    if (sources.empty() || !(params.stepRate > 0.f)) {
        return !stop.load(std::memory_order_relaxed);
    }
    for (std::size_t ray = rays.first; ray < rays.first + rays.count; ++ray) {
        if (stop.load(std::memory_order_relaxed)) {
            return false;
        }

        const double o[3] = { rays.arrays[ray], rays.arrays[n + ray], rays.arrays[2 * n + ray] };
        const double d[3] = { rays.arrays[3 * n + ray], rays.arrays[4 * n + ray], rays.arrays[5 * n + ray] };
        const double tMin = rays.arrays[6 * n + ray];
        const double tMax = std::min<double>(rays.arrays[7 * n + ray], rays.far ? rays.far[ray] : std::numeric_limits<double>::infinity());
        const double worldLength = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        const float time = rays.arrays[8 * n + ray];

        if (!(tMin < tMax) || !(worldLength > 0.)) {
            continue;
        }
        const Vec3 along(static_cast<float>(d[0] / worldLength), static_cast<float>(d[1] / worldLength), static_cast<float>(d[2] / worldLength));

        const std::uint32_t pixel = rays.pixelKeys ? rays.pixelKeys[ray] : static_cast<std::uint32_t>(ray);
        float random[2];

        lightRandom(pixel, kRandomVolumeJitter, params.seed, random);

        const double jitter = random[0];

        cursors.clear();
        for (std::size_t s = 0; s < sources.size(); ++s) {
            const UtilityVolumeSource& source = sources[s];
            Cursor cursor;

            for (int r = 0; r < 3; ++r) {
                cursor.origin[r] = source.worldToLocal[r][0] * o[0] + source.worldToLocal[r][1] * o[1] + source.worldToLocal[r][2] * o[2] + source.worldToLocal[r][3];
                cursor.direction[r] = source.worldToLocal[r][0] * d[0] + source.worldToLocal[r][1] * d[1] + source.worldToLocal[r][2] * d[2];
            }

            const double localLength = std::sqrt(cursor.direction[0] * cursor.direction[0] + cursor.direction[1] * cursor.direction[1] + cursor.direction[2] * cursor.direction[2]);

            if (!(localLength > 0.) || !clipToBox(cursor.origin, cursor.direction, source.boundsMin, source.boundsMax, tMin, tMax, &cursor.t0, &cursor.t1)) {
                continue;
            }
            cursor.source = &source;
            cursor.index = static_cast<std::uint32_t>(s);
            cursor.dt = static_cast<double>(params.stepRate) * source.stepUnit / (source.stepInWorld ? worldLength : localLength);
            cursor.noisy = utilityVolumeIsNoisyBox(source);
            cursor.anisotropic = source.shading.anisotropy != 0.f;
            cursor.absorbs = utilityVolumeAbsorbs(source.shading);
            for (int c = 0; cursor.absorbs && c < 3; ++c) {
                const float k = source.shading.extinction[c];

                cursor.scatterShare[c] = k > 0.f ? source.shading.albedo[c] / k : 0.f;
            }
            cursor.emissionRamp = source.shading.emissionRamp;
            cursor.glowsEverywhere = utilityVolumeRampGlowsAtZero(source.shading);
            if (source.grid) {
                cursor.grid = floatGridOf(*source.grid);
                if (!cursor.grid) {
                    continue;
                }
                cursor.accessor.emplace(cursor.grid->getAccessor());
            }
            cursor.emits = source.shading.emission[0] > 0.f || source.shading.emission[1] > 0.f || source.shading.emission[2] > 0.f;
            if (source.emissionGrid && cursor.emits) {
                cursor.emissionGrid = floatGridOf(*source.emissionGrid);
                if (cursor.emissionGrid) {
                    cursor.emissionAccessor.emplace(cursor.emissionGrid->getAccessor());
                    applyAffine(source.localToEmission, cursor.origin, 1., cursor.emissionOrigin);
                    applyAffine(source.localToEmission, cursor.direction, 0., cursor.emissionDirection);
                } else {
                    cursor.emits = false;
                }
            } else if (source.emissionGrid) {
                cursor.emits = false;
            }
            if (!cursor.grid && !(source.uniformDensity > 0.f) && !cursor.emits) {
                continue;
            }
            cursors.push_back(std::move(cursor));
        }

        float* out = color + 4 * ray;
        float T = 1.f;
        // Once a source with an absorption colour is reached, what all the sources let through per channel, seeded from T;
        // cap is its largest channel. Kept whole rather than as a ratio to T, which overflows where a channel's extinction
        // is 0. Until then it is not kept, so that grey volumes pay nothing for it.
        Vec3 tint(1.f, 1.f, 1.f);
        float cap = 1.f;
        bool tinted = false;
        const auto total = [&]() { return tinted ? (tint.x + tint.y + tint.z) * (1.f / 3.f) : T; };
        std::uint64_t steps = 0;
        UtilityVolumeSegment* records = segments ? segments->records + ray * segments->capacity : nullptr;
        // Until the march ends, a record's alpha holds the optical depth of its steps and its colour the light they
        // give as it reaches the camera.
        const auto segmentOf = [&](Cursor& cursor, double t, double from, double to) -> UtilityVolumeSegment* {
            if (!records) {
                return nullptr;
            }

            const double span = cursor.t1 - cursor.t0;
            const double scaled = span > 0. ? std::floor((t - cursor.t0) / span * segments->perSource) : 0.;
            const std::uint64_t stretch = static_cast<std::uint64_t>(std::clamp(scaled, 0., static_cast<double>(segments->perSource - 1)));
            std::uint32_t& used = segments->counts[ray];

            if (cursor.segment < 0 || stretch != cursor.stretch) {
                if (used < segments->capacity) {
                    UtilityVolumeSegment& opened = records[used];

                    opened = UtilityVolumeSegment();
                    opened.front = static_cast<float>(from);
                    opened.back = static_cast<float>(to);
                    opened.source = static_cast<std::int32_t>(cursor.index);
                    cursor.segment = used++;
                }
                cursor.stretch = stretch;
            }
            if (cursor.segment < 0) {
                return nullptr;
            }

            UtilityVolumeSegment& record = records[cursor.segment];

            record.front = std::min(record.front, static_cast<float>(from));
            record.back = std::max(record.back, static_cast<float>(to));

            return &record;
        };

        while (!cursors.empty() && !((tinted ? cap : T) < params.cutoff)) {
            std::size_t next = 0;

            for (std::size_t c = 1; c < cursors.size(); ++c) {
                if (cursors[c].sampleT(jitter) < cursors[next].sampleT(jitter)) {
                    next = c;
                }
            }

            Cursor& cursor = cursors[next];
            const double t = cursor.sampleT(jitter);

            if (!(t < cursor.t1)) {
                cursors.erase(cursors.begin() + static_cast<std::ptrdiff_t>(next));
                continue;
            }
            if ((++steps % kStepsPerPoll) == 0 && stop.load(std::memory_order_relaxed)) {
                return false;
            }
            if (stats) {
                ++stats->samples;
            }

            const double p[3] = { cursor.origin[0] + t * cursor.direction[0], cursor.origin[1] + t * cursor.direction[1], cursor.origin[2] + t * cursor.direction[2] };
            double pe[3] = { 0., 0., 0. };
            float density = cursor.source->uniformDensity;

            if (cursor.emissionGrid) {
                applyAffine(cursor.source->localToEmission, p, 1., pe);
            }
            if (cursor.grid || cursor.emissionGrid) {
                std::optional<double> leave;

                if (cursor.grid) {
                    leave = emptyUntil(*cursor.accessor, cursor.origin, cursor.direction, p);
                } else if (!(density > 0.f)) {
                    leave = std::numeric_limits<double>::infinity();
                }
                if (leave && cursor.emissionGrid) {
                    const std::optional<double> dark = cursor.glowsEverywhere ? std::nullopt : emptyUntil(*cursor.emissionAccessor, cursor.emissionOrigin, cursor.emissionDirection, pe);

                    leave = dark ? std::optional<double>(std::min(*leave, *dark)) : std::nullopt;
                } else if (leave && cursor.emits) {
                    leave.reset();
                }
                if (leave) {
                    const double skipTo = std::ceil((*leave - cursor.t0) / cursor.dt - jitter);

                    cursor.k = std::max(cursor.k + 1, skipTo > 0. ? static_cast<std::uint64_t>(skipTo) : 0u);
                    continue;
                }
                if (cursor.grid) {
                    density = trilinear(*cursor.accessor, p);
                }
            }
            if (cursor.noisy) {
                density = utilityVolumeBoxDensityAt(*cursor.source, p);
                if (stats) {
                    ++stats->noiseSamples;
                }
            }

            // Each sample stands for the stretch halfway to its neighbours, the first one from where the ray enters
            // and the last one up to where it leaves, so the stretches add up to exactly the clipped ray.
            const double from = cursor.k == 0 ? cursor.t0 : t - 0.5 * cursor.dt;
            const double to = (t + cursor.dt < cursor.t1) ? t + 0.5 * cursor.dt : cursor.t1;
            const std::uint64_t k = cursor.k;

            ++cursor.k;

            const UtilityVolumeShading& shading = cursor.source->shading;
            const float sigma = std::max(0.f, density) * std::max(0.f, shading.density);
            const float length = static_cast<float>((to - from) * worldLength);
            const float tau = sigma * length;
            UtilityVolumeSegment* record = (cursor.emits || tau > 0.f) ? segmentOf(cursor, t, from, to) : nullptr;
            const Vec3 extinction = cursor.absorbs ? Vec3(shading.extinction) : Vec3(1.f, 1.f, 1.f);
            if (cursor.emits || tau > 0.f) {
                cursor.refreshFades(tau, shading.extinction);
            }

            if (cursor.absorbs && !tinted) {
                tint = Vec3(T, T, T);
                cap = T;
                tinted = true;
            }

            if (cursor.emits) {
                const float field = cursor.emissionGrid     ? std::max(0.f, trilinear(*cursor.emissionAccessor, pe))
                    : cursor.source->emissionFollowsDensity ? std::max(0.f, density)
                                                            : 1.f;
                // The transmittance integrated over the stretch, as the emission is radiance per unit length.
                const float through = T * length * cursor.fadeThrough;
                const float tints[3] = { tint.x, tint.y, tint.z };
                float glow[3] = { field, field, field };

                if (cursor.emissionRamp) {
                    if (!(field == cursor.rampField)) {
                        utilityVolumeEmissionRamp(shading, field, cursor.rampGlow);
                        cursor.rampField = field;
                    }
                    glow[0] = cursor.rampGlow[0];
                    glow[1] = cursor.rampGlow[1];
                    glow[2] = cursor.rampGlow[2];
                }

                for (int c = 0; c < 3; ++c) {
                    float reach = through;

                    if (cursor.absorbs) {
                        reach = tints[c] * length * cursor.channelThrough[c];
                    }

                    const float lit = reach * glow[c] * shading.emission[c];

                    out[c] += lit;
                    if (record) {
                        record->color[c] += lit;
                    }
                }
            }
            if (!(tau > 0.f)) {
                continue;
            }

            const float segment = T * (1.f - cursor.fade);

            // Per channel, the share of the extinction that scatters, where the absorption colour makes it differ.
            Vec3 absorbedWeight;

            if (cursor.absorbs) {
                const float tints[3] = { tint.x, tint.y, tint.z };
                float w[3];

                for (int c = 0; c < 3; ++c) {
                    w[c] = cursor.scatterShare[c] * (tints[c] * (1.f - cursor.channelFade[c]));
                }
                absorbedWeight = Vec3(w[0], w[1], w[2]);
            }

            const Vec3 scatter = cursor.absorbs ? absorbedWeight * inverseFourPi : Vec3(shading.albedo) * (segment * inverseFourPi);
            const Vec3& domes = ambient[cursor.index];

            if (domes.x > 0.f || domes.y > 0.f || domes.z > 0.f) {
                // The isotropic phase function integrates to 1 over the sphere, so the mean radiance is what scatters.
                const UtilityVolumeShadowGrid* dim = ambientShadow[cursor.index];
                const float dimmed = dim ? utilityVolumeShadowAt(*dim, p) : 1.f;
                const Vec3 fromDomes = cursor.absorbs ? absorbedWeight * domes * tintedShadow(dimmed, extinction)
                                                      : Vec3(shading.albedo) * domes * (segment * dimmed);

                if (std::isfinite(fromDomes.x) && std::isfinite(fromDomes.y) && std::isfinite(fromDomes.z)) {
                    out[0] += fromDomes.x;
                    out[1] += fromDomes.y;
                    out[2] += fromDomes.z;
                    if (record) {
                        record->color[0] += fromDomes.x;
                        record->color[1] += fromDomes.y;
                        record->color[2] += fromDomes.z;
                    }
                }
            }
            if (scatter.x > 0.f || scatter.y > 0.f || scatter.z > 0.f) {
                const Vec3 position(static_cast<float>(o[0] + t * d[0]), static_cast<float>(o[1] + t * d[1]), static_cast<float>(o[2] + t * d[2]));
                const std::uint32_t seed = stepSeed(params.seed, k, cursor.index);
                const std::vector<std::uint8_t>& lit = cursor.source->lit;

                for (std::size_t l = 0; l < lights.count; ++l) {
                    const KernelLightRecord& light = lights.lights[l];

                    if (light.kind[0] == kLightTypeDome || (!lit.empty() && (l >= lit.size() || !lit[l]))) {
                        continue;
                    }

                    float u[2];

                    lightRandom(pixel, static_cast<std::uint32_t>(l), seed, u);

                    const LightSample s = sampleLight(light, lights, position, u);
                    const bool castsShadows = (light.kind[1] & kKernelLightCastsShadows) != 0;
                    const float phase = cursor.anisotropic ? utilityVolumeHenyeyGreenstein(dot(s.direction, along), shading.anisotropy) : 0.f;
                    const Vec3 lightScatter = !cursor.anisotropic ? scatter : cursor.absorbs ? absorbedWeight * phase
                                                                                             : Vec3(shading.albedo) * (segment * phase);
                    const Vec3 contribution = !cursor.absorbs ? s.weight * lightScatter * (castsShadows ? selfTransmittance(*cursor.source, l, p, s) : 1.f)
                        : castsShadows                        ? s.weight * lightScatter * tintedSelfTransmittance(*cursor.source, l, p, s, extinction)
                                                              : s.weight * lightScatter;

                    if (!(contribution.x > 0.f || contribution.y > 0.f || contribution.z > 0.f) || !std::isfinite(contribution.x) || !std::isfinite(contribution.y)
                        || !std::isfinite(contribution.z)) {
                        continue;
                    }
                    if (!castsShadows) {
                        out[0] += contribution.x;
                        out[1] += contribution.y;
                        out[2] += contribution.z;
                        if (record) {
                            record->color[0] += contribution.x;
                            record->color[1] += contribution.y;
                            record->color[2] += contribution.z;
                        }
                        continue;
                    }

                    PendingShadow shadow;

                    shadow.ray = ray;
                    shadow.light = static_cast<std::uint32_t>(l);
                    shadow.origin[0] = position.x;
                    shadow.origin[1] = position.y;
                    shadow.origin[2] = position.z;
                    shadow.direction[0] = s.direction.x;
                    shadow.direction[1] = s.direction.y;
                    shadow.direction[2] = s.direction.z;
                    shadow.tMax = s.distance >= kLightAtInfinity ? kLightAtInfinity : s.distance * (1.f - 1e-4f);
                    shadow.time = time;
                    shadow.contribution[0] = contribution.x;
                    shadow.contribution[1] = contribution.y;
                    shadow.contribution[2] = contribution.z;
                    shadow.segment = record ? record->color : nullptr;
                    if (!queue.add(shadow)) {
                        return false;
                    }
                }
            }
            const float before = total();

            const float fade = cursor.fade;

            T *= fade;
            if (cursor.absorbs) {
                tint = Vec3(tint.x * cursor.channelFade[0], tint.y * cursor.channelFade[1], tint.z * cursor.channelFade[2]);
                cap = std::max(tint.x, std::max(tint.y, tint.z));
            } else if (tinted) {
                tint = tint * fade;
                cap *= fade;
            }
            if (record) {
                record->alpha += cursor.absorbs ? tau * (extinction.x + extinction.y + extinction.z) * (1.f / 3.f) : tau;
            }
            if (crossings && !(before < 0.5f) && total() < 0.5f) {
                crossings->source[ray] = static_cast<std::int32_t>(cursor.index);
                crossings->t[ray] = static_cast<float>(t);
            }
        }
        const float mean = total();

        out[3] = 1.f - mean;
        transmittance[ray] = mean;
        if (transmittanceRgb) {
            transmittanceRgb[3 * ray] = tinted ? tint.x : T;
            transmittanceRgb[3 * ray + 1] = tinted ? tint.y : T;
            transmittanceRgb[3 * ray + 2] = tinted ? tint.z : T;
        }
    }

    if (!queue.flush()) {
        return false;
    }
    if (segments) {
        for (std::size_t ray = rays.first; ray < rays.first + rays.count; ++ray) {
            UtilityVolumeSegment* records = segments->records + ray * segments->capacity;
            UtilityVolumeSegment* end = records + segments->counts[ray];

            std::stable_sort(records, end, [](const UtilityVolumeSegment& a, const UtilityVolumeSegment& b) { return a.front < b.front; });

            // The deep bins show each sample through the samples in front of it, in this order, so each record's own
            // colour is what reached the camera over what those let through.
            float through = 1.f;

            for (UtilityVolumeSegment* record = records; record != end; ++record) {
                const float alpha = 1.f - std::exp(-record->alpha);

                for (int c = 0; c < 3; ++c) {
                    record->color[c] = through > 0.f ? record->color[c] / through : 0.f;
                }
                record->alpha = alpha;
                through *= 1.f - alpha;
            }
        }
    }

    return !stop.load(std::memory_order_relaxed);
}

NATRON_NAMESPACE_EXIT
