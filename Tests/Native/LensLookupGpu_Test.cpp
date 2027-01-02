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

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/TracedGpu.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Prescription.h"
#include "Tests/Native/NativeGpuParity.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

using Natron::LensTrace::KernelLookup;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableGpuLayout;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;
using Natron::LensTrace::LobeLookup;
namespace LensTableGpu = Natron::LensTrace::LensTableGpu;

// zdefocus_traced.slang's lookups of LensTable::gpuLayout() against LensTable::lookup() and
// lookupAtAngle(), field by field.
//
// The CPU blends in double, the device in float from the layout's float copy of the table's double
// values. Each field is held to kTolerance of its scale, the size of the terms its blend sums: for
// the map, the shift and the mesh, which the CPU blends as absolute kernels (relative times u),
// the absolute kernel of a unit map at the u rows blended, as an error relative to the value would
// grow without bound where the kernels of the two sides of focus cancel; for the rest, the largest
// magnitude in the lookup's field, or 1 for the values whose unit is the stop radius or the on-axis
// energy. A blend of up to eight terms, a lobe offset, a frame turn's bilinear resample and the pupil
// phase round about twenty times in float, each by at most 6e-8 of that scale, and rarely in the
// same direction.

namespace {

const double kTolerance = 1e-6;
const double kPi = 3.14159265358979323846;

// Mirror zdefocus_traced.slang's query and lookup layout.
const uint32_t kQueryFloats = 16;
const uint32_t kQueryFieldX = 10;
const uint32_t kQueryFieldY = 11;
const uint32_t kQuerySlopeX = 12;
const uint32_t kQuerySlopeY = 13;
const uint32_t kOutA = 0;
const uint32_t kOutShift = 4;
const uint32_t kOutCentroid = 5;
const uint32_t kOutEnergy = 6;
const uint32_t kOutRimCx = 7;
const uint32_t kOutRimCuts = 8;
const uint32_t kOutRings = 9;
const uint32_t kOutUseMesh = 10;
const uint32_t kOutMeshSize = 11;
const uint32_t kOutUseFootprint = 12;
const uint32_t kOutUseSlope = 13;
const uint32_t kOutShiftY = 14;
const uint32_t kOutCentroidY = 15;
const uint32_t kOutRimCy = 16;
const uint32_t kOutRingS = 17;
const uint32_t kOutRingW = kOutRingS + Natron::LensTrace::TracedKernel::kMaxRings;
const uint32_t kOutRimR = kOutRingW + Natron::LensTrace::TracedKernel::kMaxRings;
const uint32_t kOutRimRLow = kOutRimR + Natron::LensTrace::RimOutline::kSamples;
const uint32_t kMeshFloats = 2 * Natron::LensTrace::TracedKernel::kMeshMax * Natron::LensTrace::TracedKernel::kMeshMax;
const uint32_t kOutMesh = kOutRimRLow + Natron::LensTrace::RimOutline::kSamples;
const uint32_t kOutFootprint = kOutMesh + kMeshFloats;
const uint32_t kOutSlope = kOutFootprint + kMeshFloats;
const uint32_t kLookupFloats = kOutSlope + kMeshFloats;
const uint32_t kSlots = 1 + Natron::LensTrace::TracedKernel::kMeshMax * Natron::LensTrace::TracedKernel::kMeshMax;

// The layout's words start this far into the uploaded buffer, so that a lookup reading an offset
// without the table's base reads the filler instead.
const uint32_t kTableBase = 37;

const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";

const Optics::GlassCatalogue&
catalogue()
{
    static Optics::GlassCatalogue c;
    static const bool loaded = [] {
        std::string error;

        return c.load(kGlassJson, &error);
    }();
    EXPECT_TRUE(loaded);

    return c;
}

Optics::Prescription
databaseLens(const char* name)
{
    Optics::Prescription lens;
    std::string error;
    EXPECT_TRUE(Optics::LensDatabase::shared().prescription(name, &lens, &error)) << error;

    return lens;
}

std::shared_ptr<const LensTable>
build(const Optics::Prescription& lens,
      const LensTableParams& p)
{
    std::string error;
    std::shared_ptr<const LensTable> table = LensTable::build(lens, catalogue(), p, &error);
    EXPECT_TRUE(table != nullptr) << error;

    return table;
}

LensTableParams
doubleGaussParams(double lobes,
                  double angle)
{
    LensTableParams p;
    p.colour = false;
    p.quality = LensTableQuality::Draft;
    p.focalLengthMm = 50.;
    p.fNumber = 2.;
    p.focusDistanceMm = 5000.;
    p.fieldRadiusMm = 20.;
    p.terms.lobes = lobes;
    p.terms.lobeCount = 3;
    p.terms.lobePower = 3.;
    p.terms.lobeAngle = angle;

    return p;
}

std::shared_ptr<const std::vector<float>>
rampImage(int n)
{
    std::shared_ptr<std::vector<float>> v = std::make_shared<std::vector<float>>((size_t)n * n);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            (*v)[(size_t)y * n + x] = (float)x / (float)(n - 1);
        }
    }

    return v;
}

struct Query {
    float u = 0.f;
    float rho = 0.f;
    float angle = 0.f;
    float x = 0.f;
    float y = 0.f;
    int channel = 1;
    float stopScale = 1.f;
    float frameRadius = -1.f;
    bool halfTurn = false;
};

std::ostream&
operator<<(std::ostream& s,
           const Query& q)
{
    return s << "u " << q.u << " rho " << q.rho << " angle " << q.angle << " x " << q.x << " y " << q.y << " channel " << q.channel
             << " stop scale " << q.stopScale << " frame radius " << q.frameRadius << " half turn " << q.halfTurn;
}

// Points along an axis inside its cells, away from its values, where a float and a double
// comparison could pick different cells; and, with `past`, beyond both ends.
std::vector<float>
alongAxis(const std::vector<double>& axis,
          bool past)
{
    std::vector<float> v;
    const double fractions[] = { 0.37, 0.81 };
    for (size_t i = 0; i + 1 < axis.size(); i += 2) {
        v.push_back((float)(axis[i] + fractions[(i / 2) % 2] * (axis[i + 1] - axis[i])));
    }
    if (past) {
        v.push_back((float)(axis.front() - 0.6));
        v.push_back((float)(axis.back() + 0.4));
    }

    return v;
}

// u values through the table, past its ends, and at focus and within uq's clamp of it.
std::vector<float>
uValues(const LensTable& table)
{
    std::vector<float> u = alongAxis(table.uAxis(), true);
    u.push_back(0.f);
    u.push_back(4e-7f);
    u.push_back(-2.5e-7f);

    return u;
}

std::vector<Query>
radialQueries(const LensTable& table,
              int channels)
{
    const std::vector<float> us = uValues(table);
    std::vector<float> rhos = alongAxis(table.rhoAxis(), false);
    rhos.push_back(0.f);
    rhos.push_back((float)table.rhoAxis().back() + 0.3f);
    const double angles[] = { 0., 0.7, kPi / 2., 2.2, -1.9, kPi, -0.35 };
    std::vector<Query> queries;
    const size_t n = std::max<size_t>(72, us.size() * 3);
    for (size_t i = 0; i < n; ++i) {
        Query q;
        q.u = us[i % us.size()];
        q.rho = rhos[(i * 7 + i / us.size()) % rhos.size()];
        q.angle = (float)angles[(i * 5) % 7];
        q.channel = (int)(i % (size_t)channels) + (channels == 1 ? 1 : 0);
        q.stopScale = (i % 3 == 0) ? 0.8125f : 1.f;
        q.frameRadius = (i % 4 == 1) ? 0.4375f : -1.f;
        q.halfTurn = (i / 5) % 2 != 0;
        queries.push_back(q);
    }

    return queries;
}

std::vector<Query>
gridQueries(const LensTable& table)
{
    const std::vector<float> us = uValues(table);
    // Every quadrant, both axes, the diagonal, the centre, and past the grid's edge.
    const float points[][2] = { { 0.3125f, 0.1875f }, { -0.4375f, 0.625f }, { -0.71875f, -0.28125f }, { 0.15625f, -0.84375f }, { 0.6f, 0.f }, { 0.f, 0.55f }, { -0.5f, 0.f }, { 0.f, -0.35f }, { 0.4f, 0.4f }, { -0.65f, 0.65f }, { 0.f, 0.f }, { 1.15f, -0.2f }, { 0.05f, 0.93f } };
    const size_t nPoints = sizeof(points) / sizeof(points[0]);
    std::vector<Query> queries;
    const size_t n = std::max<size_t>(78, us.size() * 3);
    for (size_t i = 0; i < n; ++i) {
        Query q;
        q.u = us[i % us.size()];
        q.x = points[(i * 5 + i / us.size()) % nPoints][0];
        q.y = points[(i * 5 + i / us.size()) % nPoints][1];
        q.stopScale = (i % 3 == 0) ? 0.8125f : 1.f;
        q.frameRadius = (i % 4 == 1) ? 0.4375f : -1.f;
        q.halfTurn = (i / 5) % 2 != 0;
        queries.push_back(q);
    }

    return queries;
}

std::unique_ptr<KernelLookup>
cpuLookup(const LensTable& table,
          const Query& q)
{
    std::unique_ptr<KernelLookup> out(new KernelLookup());
    LobeLookup lobes;
    lobes.frameRadius = q.frameRadius;
    lobes.halfTurn = q.halfTurn;
    if (table.fieldGrid()) {
        table.lookup(q.u, q.x, q.y, q.channel, out.get(), lobes);
    } else {
        table.lookupAtAngle(q.u, q.rho, q.channel, q.angle, out.get(), lobes);
    }
    for (double& a : out->a) {
        a *= q.stopScale;
    }
    out->shiftX *= q.stopScale;
    out->shiftY *= q.stopScale;

    return out;
}

// The largest |u| of the u rows a lookup at u blends, or uq's beyond the table's ends.
double
uScale(const LensTable& table,
       double u)
{
    const std::vector<double>& axis = table.uAxis();
    const double uq = std::fabs(u) > 1e-6 ? std::fabs(u) : 1e-6;
    if (u < axis.front() || u > axis.back()) {
        return uq;
    }
    size_t iu = 0;
    while (iu + 2 < axis.size() && u > axis[iu + 1]) {
        ++iu;
    }

    return std::max(std::fabs(axis[iu]), std::fabs(axis[iu + 1]));
}

double
maxAbs(const float* v,
       int n)
{
    double m = 0.;
    for (int i = 0; i < n; ++i) {
        if (!std::isnan(v[i])) {
            m = std::max(m, (double)std::fabs(v[i]));
        }
    }

    return m;
}

// Counts the values of one field off by more than the tolerance of `scale`, or NaN on one side only,
// and reports the first few.
struct FieldCheck {
    std::string what;
    double scale = 1.;
    int bad = 0;
    double worst = 0.;

    void value(double cpu,
               double gpu,
               int index,
               const std::string& where)
    {
        const bool cpuNan = std::isnan(cpu), gpuNan = std::isnan(gpu);
        double error = 0.;
        if (cpuNan != gpuNan) {
            error = std::numeric_limits<double>::infinity();
        } else if (!cpuNan) {
            error = std::fabs(cpu - gpu) / scale;
        }
        worst = std::max(worst, error);
        if (error > kTolerance) {
            if (++bad <= 4) {
                ADD_FAILURE() << where << ": " << what << "[" << index << "] cpu " << cpu << " gpu " << gpu << " error " << error << " of scale "
                              << scale;
            }
        }
    }
};

// The GPU lookup `g` against the CPU's for query q; returns the failures.
int
compareLookup(const LensTable& table,
              const Query& q,
              const KernelLookup& c,
              const float* g,
              const std::string& where)
{
    int failures = 0;
    const auto flag = [&](const char* what, double cpu, double gpu) {
        if (cpu != gpu) {
            ADD_FAILURE() << where << ": " << what << " cpu " << cpu << " gpu " << gpu;
            ++failures;
        }
    };
    flag("useMesh", c.useMesh, g[kOutUseMesh]);
    flag("useFootprint", c.useFootprint, g[kOutUseFootprint]);
    flag("useSlope", c.useSlope, g[kOutUseSlope]);
    flag("nRings", c.nRings, g[kOutRings]);
    flag("rim cuts", c.rim.cuts, g[kOutRimCuts]);
    if (c.useMesh) {
        flag("meshSize", c.meshSize, g[kOutMeshSize]);
    }
    if (failures > 0) {
        return failures;
    }

    // The map and the shift as absolute kernels: relative times u.
    const double uq = std::fabs(q.u) > 1e-6 ? std::fabs(q.u) : 1e-6;
    const double ua = uScale(table, q.u) * std::max(1., (double)q.stopScale);
    FieldCheck map { "a", 1. };
    double aMax = std::hypot(c.shiftX, c.shiftY) * uq;
    for (int i = 0; i < 4; ++i) {
        aMax = std::max(aMax, std::fabs(c.a[i]) * uq);
    }
    map.scale = std::max(ua, aMax);
    for (int i = 0; i < 4; ++i) {
        map.value(c.a[i] * uq, g[kOutA + i] * uq, i, where);
    }
    map.what = "shift";
    map.value(c.shiftX * uq, g[kOutShift] * uq, 0, where);
    map.value(c.shiftY * uq, g[kOutShiftY] * uq, 1, where);
    FieldCheck centroid { "centroid", std::max(1., std::hypot(c.centroidX, c.centroidY)) };
    centroid.value(c.centroidX, g[kOutCentroid], 0, where);
    centroid.value(c.centroidY, g[kOutCentroidY], 1, where);
    FieldCheck energy { "energy", std::max(1., std::fabs(c.energy)) };
    energy.value(c.energy, g[kOutEnergy], 0, where);
    FieldCheck cx { "rim centre", std::max(1., std::hypot(c.rim.cx, c.rim.cy)) };
    cx.value(c.rim.cx, g[kOutRimCx], 0, where);
    cx.value(c.rim.cy, g[kOutRimCy], 1, where);

    double ringSum = 0.;
    for (int i = 0; i < c.nRings; ++i) {
        ringSum += std::fabs(c.ringW[i]);
    }
    FieldCheck ringS { "ringS", 1. };
    FieldCheck ringW { "ringW", std::max(ringSum, 1e-30) };
    for (int i = 0; i < c.nRings; ++i) {
        ringS.value(c.ringS[i], g[kOutRingS + i], i, where);
        ringW.value(c.ringW[i], g[kOutRingW + i], i, where);
    }
    const int rimN = Natron::LensTrace::RimOutline::kSamples;
    FieldCheck rim { "rim r", std::max({ 1., maxAbs(c.rim.r, rimN), maxAbs(c.rim.rLow, rimN) }) };
    for (int i = 0; i < rimN; ++i) {
        rim.value(c.rim.r[i], g[kOutRimR + i], i, where);
    }
    rim.what = "rim rLow";
    for (int i = 0; i < rimN; ++i) {
        rim.value(c.rim.rLow[i], g[kOutRimRLow + i], i, where);
    }
    failures += map.bad + centroid.bad + energy.bad + cx.bad + ringS.bad + ringW.bad + rim.bad;

    if (c.useMesh) {
        const int n = 2 * c.meshSize * c.meshSize;
        FieldCheck mesh { "mesh", std::max(uScale(table, q.u), maxAbs(c.mesh, n)) };
        for (int i = 0; i < n; ++i) {
            mesh.value(c.mesh[i], g[kOutMesh + i], i, where);
        }
        failures += mesh.bad;
        if (c.useFootprint) {
            FieldCheck footprint { "footprint", std::max(1e-30, maxAbs(c.footprint, n)) };
            for (int i = 0; i < n; ++i) {
                footprint.value(c.footprint[i], g[kOutFootprint + i], i, where);
            }
            failures += footprint.bad;
        }
        if (c.useSlope) {
            FieldCheck slope { "slope", std::max(1e-30, maxAbs(c.slope, n)) };
            for (int i = 0; i < n; ++i) {
                slope.value(c.slope[i], g[kOutSlope + i], i, where);
            }
            failures += slope.bad;
        }
    }

    return failures;
}

void
checkLayout(const LensTable& table)
{
    const LensTableGpuLayout& layout = table.gpuLayout();
    ASSERT_FALSE(layout.words.empty());
    EXPECT_EQ(layout.words[LensTableGpu::kHdrMagic], LensTableGpu::kMagic);
    EXPECT_EQ(layout.words[LensTableGpu::kHdrWords], layout.words.size());
    EXPECT_NE(layout.hash, 0u);
    EXPECT_EQ(&table.gpuLayout(), &layout);
}

using namespace Natron::TracedGpu;
using BuildSlice = Natron::TracedGpu::Slice;
using BuildLayout = Natron::TracedGpu::Layout;

const float kNaN = std::numeric_limits<float>::quiet_NaN();

// The device draws in float what fromTracedExact() draws in double, from the same lookup: the
// device's own, read back, so that the build is all that differs. A kernel is held to kBuildTolerance
// in L1 over the union of the two windows, relative to its total, which bounds the error of every
// pixel the kernel gathers. Per weight the float draw rounds the map, its inverse and each sample's
// position by a few float ulps, about 1e-7 of the radius. The Kahan sums leave the normalisation
// within a few ulps of the CPU's double one. Per weight, 1e-5 would fail at every flip below.
const double kBuildTolerance = 1e-5;
// Supersamples per side of an edge pixel, as BokehKernel.cpp's and zdefocus_traced.slang's
// kEdgeSamples. A supersample within those ulps of an edge or a ring falls on the other side, which
// moves 1 / kEdgeSamples^2 of its pixel's weight, and the normalisation moves the same again over
// the rest. That is a share of the kernel's total set by its heaviest weight, not by the slice's
// radius: a far kernel of a 15 pixel slice can draw only 6 x 5 pixels, where one flip is 8e-5.
const int kEdgeSamples = 16;

struct BuildCell {
    Query query;
    double fieldX = 0.;
    double fieldY = 0.;
    double slopeX = 0.;
    double slopeY = 0.;
};

// The lookup the device wrote, as the KernelLookup fromTracedExact() takes.
std::unique_ptr<KernelLookup>
deviceLookup(const float* g)
{
    std::unique_ptr<KernelLookup> out(new KernelLookup());
    for (int i = 0; i < 4; ++i) {
        out->a[i] = g[kOutA + i];
    }
    out->shiftX = g[kOutShift];
    out->shiftY = g[kOutShiftY];
    out->centroidX = g[kOutCentroid];
    out->centroidY = g[kOutCentroidY];
    out->energy = g[kOutEnergy];
    out->rim.cx = g[kOutRimCx];
    out->rim.cy = g[kOutRimCy];
    out->rim.cuts = g[kOutRimCuts] != 0.f;
    for (int i = 0; i < Natron::LensTrace::RimOutline::kSamples; ++i) {
        out->rim.r[i] = g[kOutRimR + i];
        out->rim.rLow[i] = g[kOutRimRLow + i];
    }
    out->nRings = std::clamp((int)g[kOutRings], 0, (int)Natron::LensTrace::TracedKernel::kMaxRings);
    for (int i = 0; i < out->nRings; ++i) {
        out->ringS[i] = g[kOutRingS + i];
        out->ringW[i] = g[kOutRingW + i];
    }
    out->ringScale = out->ringS;
    out->ringWeight = out->ringW;
    out->useMesh = g[kOutUseMesh] != 0.f;
    out->meshSize = (int)g[kOutMeshSize];
    out->useFootprint = g[kOutUseFootprint] != 0.f;
    out->useSlope = g[kOutUseSlope] != 0.f;
    std::memcpy(out->mesh, g + kOutMesh, kMeshFloats * sizeof(float));
    std::memcpy(out->footprint, g + kOutFootprint, kMeshFloats * sizeof(float));
    std::memcpy(out->slope, g + kOutSlope, kMeshFloats * sizeof(float));

    return out;
}

BokehKernel
cpuKernel(const BuildSlice& slice,
          const BuildCell& cell,
          int group,
          const KernelLookup& lookup)
{
    BokehShapeParams iris = slice.iris;
    iris.maskChannel = std::clamp(group, 0, 3);
    BokehTracedParams traced = slice.traced;
    traced.fieldX = cell.fieldX;
    traced.fieldY = cell.fieldY;
    traced.chiefSlopeX = cell.slopeX;
    traced.chiefSlopeY = cell.slopeY;

    return BokehKernel::fromTracedExact(lookup, slice.radiusX, slice.radiusY, iris, traced);
}

// Whether the device leaves the kernel to the host, as zdefocus_traced_build decides it.
bool
hostDraws(const BuildSlice& slice,
          int group)
{
    const BokehShapeParams& iris = slice.iris;
    const bool image = iris.shape == BokehShape::Image;
    if (iris.mask && !image && iris.mask->blocked[std::clamp(group, 0, 3)]) {
        return false;
    }
    const bool layers = bokehApertureHasLayers(iris.aperture) && !image;
    const bool manyBlades = (iris.shape == BokehShape::Blades) && (iris.blades > (int)kMaxBlades);

    return layers || manyBlades;
}

// Whether buildTraced() splats the kernel's spot mesh.
bool
meshDraws(const BuildSlice& slice,
          const KernelLookup& lookup)
{
    const BokehTracedParams& t = slice.traced;
    const double ch = std::isfinite(t.character) ? std::min(1., std::max(0., t.character)) : 1.;

    return (ch > 0.) && lookup.useMesh && (t.radiusAtInfinityX > 0.) && (t.radiusAtInfinityY > 0.) && std::isfinite(slice.radiusX)
        && std::isfinite(slice.radiusY);
}

// One device slot against the CPU's kernel and its lensCellCentre().
int
checkSlot(const BokehKernel& cpu,
          int capX,
          int capY,
          const float* slot,
          const std::string& where)
{
    if (!(slot[0] >= 0.f) || !(slot[1] >= 0.f)) {
        ADD_FAILURE() << where << ": not drawn, halo " << slot[0] << " x " << slot[1];

        return 1;
    }
    const int hx = (int)slot[0];
    const int hy = (int)slot[1];
    int bad = 0;
    if ((std::abs(hx - cpu.haloX()) > 1) || (std::abs(hy - cpu.haloY()) > 1)) {
        ADD_FAILURE() << where << ": halo " << hx << " x " << hy << ", the CPU's " << cpu.haloX() << " x " << cpu.haloY();

        return 1;
    }
    const int ux = std::max(hx, cpu.haloX());
    const int uy = std::max(hy, cpu.haloY());
    double diff = 0.;
    double total = 0.;
    double heaviest = 0.;
    for (int dy = -uy; dy <= uy; ++dy) {
        for (int dx = -ux; dx <= ux; ++dx) {
            const bool inside = (std::abs(dx) <= hx) && (std::abs(dy) <= hy);
            const double g = inside ? slot[kSlotHeader + (size_t)(dy + hy) * (2 * hx + 1) + (dx + hx)] : 0.;
            const double c = cpu.at(dx, dy);
            if (!std::isfinite(g)) {
                ++bad;
            }
            diff += std::abs(g - c);
            total += std::abs(c);
            heaviest = std::max(heaviest, std::abs(c));
        }
    }
    const double relative = total > 0. ? diff / total : diff;
    const double flip = total > 0. ? 2. * heaviest / total / (kEdgeSamples * kEdgeSamples) : 0.;
    if (bad || !(relative <= kBuildTolerance + flip)) {
        ADD_FAILURE() << where << ": L1 difference " << relative << " of the kernel's total, bound " << kBuildTolerance + flip << ", " << bad << " weights not finite, halo " << hx << " x " << hy;

        return 1;
    }
    const LensCellCentre centre = lensCellCentre(cpu.runs(), capX, capY);
    const double centreTolerance = (2. * kBuildTolerance + flip) * (1 + std::max(ux, uy));
    const int lohi[4] = { centre.loX, centre.hiX, centre.loY, centre.hiY };
    bool bounds = true;
    for (int i = 0; i < 4; ++i) {
        bounds = bounds && (std::abs((int)slot[4 + i] - lohi[i]) <= 1);
    }
    if (!(std::abs(slot[2] - centre.x) <= centreTolerance) || !(std::abs(slot[3] - centre.y) <= centreTolerance) || !bounds) {
        ADD_FAILURE() << where << ": centre " << slot[2] << ", " << slot[3] << " bounds " << slot[4] << " " << slot[5] << " " << slot[6] << " "
                      << slot[7] << ", the CPU's " << centre.x << ", " << centre.y << " bounds " << lohi[0] << " " << lohi[1] << " " << lohi[2] << " "
                      << lohi[3];

        return 1;
    }

    return 0;
} // checkSlot

#ifdef NATRON_HAVE_GPU

std::span<const std::byte>
bytesOf(const std::vector<uint32_t>& v)
{
    return std::as_bytes(std::span<const uint32_t>(v));
}

bool
download(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         std::vector<float>* out)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { out->data(), out->size() * sizeof(float) };
    gpu::GpuStatus s = runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

struct GpuStep {
    gpu::GpuKernelId kernel;
    TracedParams params;
    std::array<uint32_t, 3> threads;
};

// The table's layout, after kTableBase filler words, and the queries go up through the record
// context's staged uploads, as a render's would; the lookups and the work buffer, bound as both
// workBuf and workBits, go up and come back through harness buffers. The steps run in order.
bool
runSteps(GpuParityRuntime& runtime,
         const LensTable* table,
         const std::vector<float>& queries,
         std::vector<float>* lookups,
         std::vector<uint32_t>* work,
         const std::vector<GpuStep>& steps)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    std::vector<uint32_t> lens(kTableBase, 0x7FC00000u);
    if (table) {
        const std::vector<uint32_t>& words = table->gpuLayout().words;
        lens.insert(lens.end(), words.begin(), words.end());
    }
    std::vector<uint32_t> packed(std::max<size_t>(1, queries.size()), 0u);
    std::memcpy(packed.data(), queries.data(), queries.size() * sizeof(float));
    if (lookups->empty()) {
        lookups->assign(1, 0.f);
    }
    if (work->empty()) {
        work->assign(1, 0u);
    }
    gpu::GpuBuffer* out = runtime.buffer(0, lookups->size());
    gpu::GpuBuffer* workBuffer = runtime.buffer(1, work->size());
    if (!out || !workBuffer) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    gpu::GpuBuffer* lensBuffer = nullptr;
    gpu::GpuBuffer* queryBuffer = nullptr;
    gpu::GpuStatus s = context->scratch(lens.size() * sizeof(uint32_t), lensBuffer);
    if (s) {
        s = context->scratch(packed.size() * sizeof(uint32_t), queryBuffer);
    }
    if (s) {
        s = context->uploadBuffer(*lensBuffer, 0, bytesOf(lens));
    }
    if (s) {
        s = context->uploadBuffer(*queryBuffer, 0, bytesOf(packed));
    }
    if (s) {
        s = context->uploadBuffer(*out, 0, std::as_bytes(std::span<const float>(*lookups)));
    }
    if (s) {
        s = context->uploadBuffer(*workBuffer, 0, bytesOf(*work));
    }
    for (size_t i = 0; i < steps.size(); ++i) {
        const GpuStep& step = steps[i];
        if (s && (i > 0)) {
            context->computeBarrier();
            // A step per command buffer, so that submitAndWait()'s timeout bounds one step rather
            // than the whole build on a software device shared with other suites.
            s = context->chargeWork(context->batchWork());
        }
        if (s) {
            s = context->dispatch(step.kernel, { lensBuffer, queryBuffer, out, workBuffer, workBuffer }, step.params, step.threads);
        }
    }
    if (s) {
        s = context->submitAndWait();
    }
    EXPECT_TRUE(bool(s)) << s.message;
    context.reset();
    std::vector<float> back(work->size());
    if (!s || !download(vk, *out, lookups) || !download(vk, *workBuffer, &back)) {
        return false;
    }
    std::memcpy(work->data(), back.data(), back.size() * sizeof(float));

    return true;
}

void
packQuery(const Query& q,
          float* v)
{
    v[0] = q.u;
    v[1] = q.rho;
    v[2] = (float)std::cos((double)q.angle);
    v[3] = (float)std::sin((double)q.angle);
    v[4] = q.x;
    v[5] = q.y;
    v[6] = (float)q.channel;
    v[7] = q.stopScale;
    v[8] = q.frameRadius;
    v[9] = q.halfTurn ? 1.f : 0.f;
}

bool
runGpu(GpuParityRuntime& runtime,
       const LensTable& table,
       const std::vector<Query>& queries,
       std::vector<float>* lookups)
{
    std::vector<float> packed(queries.size() * kQueryFloats, 0.f);
    for (size_t i = 0; i < queries.size(); ++i) {
        packQuery(queries[i], packed.data() + i * kQueryFloats);
    }
    lookups->assign(queries.size() * kLookupFloats, 0.f);
    GpuStep step { gpu::GpuKernelId::zdefocus_traced_lookup_test, TracedParams(), { kSlots, (uint32_t)queries.size(), 1 } };
    step.params.count = (uint32_t)queries.size();
    step.params.tableBase = kTableBase;
    std::vector<uint32_t> work;

    return runSteps(runtime, &table, packed, lookups, &work, { step });
}

std::vector<float>
packCells(const std::vector<BuildCell>& cells)
{
    std::vector<float> v(cells.size() * kQueryFloats, 0.f);
    for (size_t i = 0; i < cells.size(); ++i) {
        float* q = v.data() + i * kQueryFloats;
        packQuery(cells[i].query, q);
        q[kQueryFieldX] = (float)cells[i].fieldX;
        q[kQueryFieldY] = (float)cells[i].fieldY;
        q[kQuerySlopeX] = (float)cells[i].slopeX;
        q[kQuerySlopeY] = (float)cells[i].slopeY;
    }

    return v;
}

// Runs the lookups and the build over a slice's cells, groups x (cells / groups) of them, kernel k
// of group k / (cells / groups). With marked, only the marked kernels are wanted: the mask holds
// the slice's mark for them and NaN for the rest, and every lookup and slot starts as NaN.
bool
runBuild(GpuParityRuntime& runtime,
         const LensTable& table,
         const BuildSlice& slice,
         const std::vector<BuildCell>& cells,
         int groups,
         const std::vector<bool>* marked,
         uint32_t slotStride,
         uint32_t tiles,
         bool build,
         std::vector<float>* lookups,
         std::vector<uint32_t>* work)
{
    const uint32_t count = (uint32_t)cells.size();
    const BuildLayout l = layout(slice, count, slotStride);
    const float fill = marked ? kNaN : 0.f;
    work->assign(l.words, std::bit_cast<uint32_t>(fill));
    std::fill(work->begin(), work->begin() + l.maskOffset, 0u);
    packSlice(slice, l, work);
    const uint32_t sliceIndex = 3;
    for (uint32_t k = 0; k < count; ++k) {
        const bool wanted = !marked || (*marked)[k];
        (*work)[l.maskOffset + k] = std::bit_cast<uint32_t>(wanted ? (float)(sliceIndex + 1) : kNaN);
    }
    lookups->assign((size_t)count * kLookupFloats, fill);

    TracedParams p;
    p.count = count;
    p.tableBase = kTableBase;
    p.slice = sliceIndex;
    p.flags = marked ? kSkipCells : 0;
    p.sliceOffset = 0;
    p.maskOffset = l.maskOffset;
    p.slotOffset = l.slotOffset;
    p.slotStride = l.slotStride;
    p.groups = (uint32_t)groups;
    p.cellColumns = count / (uint32_t)groups;
    p.cellRows = 1;
    p.groupMask = (1u << groups) - 1u;
    p.meshOffset = l.meshOffset;
    p.meshTiles = std::max(1u, tiles);
    std::vector<GpuStep> steps;
    steps.push_back({ gpu::GpuKernelId::zdefocus_traced_lookup, p, { kSlots, count, 1 } });
    if (build) {
        steps.push_back({ gpu::GpuKernelId::zdefocus_traced_build, p, { kBuildThreads, count, 1 } });
        steps.push_back({ gpu::GpuKernelId::zdefocus_traced_mesh_sums, p, { kMeshParts * kBuildThreads, count, 1 } });
        steps.push_back({ gpu::GpuKernelId::zdefocus_traced_mesh_pass, p, { kBuildThreads, count, 1 } });
        steps.push_back({ gpu::GpuKernelId::zdefocus_traced_mesh_splat, p, { p.meshTiles * kBuildThreads, count, 1 } });
        steps.push_back({ gpu::GpuKernelId::zdefocus_traced_mesh_finish, p, { kBuildThreads, count, 1 } });
    }

    return runSteps(runtime, &table, packCells(cells), lookups, work, steps);
}

bool
isNaN(uint32_t word)
{
    return std::isnan(std::bit_cast<float>(word));
}

#endif // NATRON_HAVE_GPU

void
checkAgainstCpu(const LensTable& table,
                const std::vector<Query>& queries,
                const char* name)
{
    checkLayout(table);
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::vector<float> lookups;
    ASSERT_TRUE(runGpu(*runtime, table, queries, &lookups)) << name;
    int failures = 0;
    for (size_t i = 0; i < queries.size() && failures < 40; ++i) {
        std::ostringstream where;
        where << name << " query " << i << " (" << queries[i] << ")";
        const std::unique_ptr<KernelLookup> c = cpuLookup(table, queries[i]);
        failures += compareLookup(table, queries[i], *c, lookups.data() + i * kLookupFloats, where.str());
    }
    EXPECT_EQ(failures, 0) << name;
#endif
}

// Draws the slice's kernels on the device and holds each to fromTracedExact() of the device's own
// lookup; with marked, also that the unmarked kernels' lookups and slots are left as NaN. With
// expectMesh, some of the kernels must be spot mesh splats.
void
checkBuild(const LensTable& table,
           const BuildSlice& given,
           const std::vector<BuildCell>& cells,
           int groups,
           const char* name,
           const std::vector<bool>* marked = nullptr,
           int expectHost = -1,
           bool expectMesh = false)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    // BokehTracedParams' INT_MAX caps are no render's: a render caps at tracedExtent(), at most
    // its lens-less one. At INT_MAX the slot header's float bounds cannot hold lensCellCentre()'s
    // -capX - minX, and capX - maxX overflows.
    BuildSlice slice = given;
    if (slice.traced.maxHaloX == std::numeric_limits<int>::max()) {
        slice.traced.maxHaloX = BokehKernel::tracedExtent(slice.radiusX, std::numeric_limits<double>::infinity(), 1.);
    }
    if (slice.traced.maxHaloY == std::numeric_limits<int>::max()) {
        slice.traced.maxHaloY = BokehKernel::tracedExtent(slice.radiusY, std::numeric_limits<double>::infinity(), 1.);
    }
    ASSERT_EQ(cells.size() % (size_t)groups, 0u);
    const size_t perGroup = cells.size() / (size_t)groups;
    std::vector<float> lookups;
    std::vector<uint32_t> work;
    ASSERT_TRUE(runBuild(*runtime, table, slice, cells, groups, marked, kSlotHeader, 0, false, &lookups, &work)) << name;

    std::vector<BokehKernel> kernels(cells.size());
    std::vector<int> hosts(cells.size(), 0);
    uint32_t stride = kSlotHeader + 9;
    uint32_t tiles = 0;
    int meshes = 0;
    for (size_t k = 0; k < cells.size(); ++k) {
        if (marked && !(*marked)[k]) {
            continue;
        }
        const std::unique_ptr<KernelLookup> lookup = deviceLookup(lookups.data() + k * kLookupFloats);
        const int group = (int)(k / perGroup);
        hosts[k] = hostDraws(slice, group) ? 1 : 0;
        meshes += (!hosts[k] && meshDraws(slice, *lookup)) ? 1 : 0;
        kernels[k] = cpuKernel(slice, cells[k], group, *lookup);
        if (!hosts[k]) {
            stride = std::max(stride, kSlotHeader + (uint32_t)((2 * kernels[k].haloX() + 3) * (2 * kernels[k].haloY() + 3)));
            tiles = std::max(tiles, meshTiles(kernels[k].haloX() + 1, kernels[k].haloY() + 1));
        }
    }
    if (expectMesh) {
        EXPECT_GT(meshes, 0) << name << ": no spot mesh kernels";
    }
    ASSERT_TRUE(runBuild(*runtime, table, slice, cells, groups, marked, stride, tiles, true, &lookups, &work)) << name;

    const BuildLayout l = layout(slice, cells.size(), stride);
    std::vector<float> slot(stride);
    int failures = 0;
    int drawn = 0;
    int hostCount = 0;
    for (size_t k = 0; k < cells.size() && failures < 20; ++k) {
        std::ostringstream where;
        where << name << " kernel " << k << " (" << cells[k].query << ", field " << cells[k].fieldX << ", " << cells[k].fieldY << ")";
        const uint32_t* words = work.data() + l.slotOffset + k * stride;
        if (marked && !(*marked)[k]) {
            int touched = 0;
            for (uint32_t i = 0; i < stride; ++i) {
                touched += isNaN(words[i]) ? 0 : 1;
            }
            for (uint32_t i = 0; i < kLookupFloats; ++i) {
                touched += std::isnan(lookups[k * kLookupFloats + i]) ? 0 : 1;
            }
            if (touched) {
                ADD_FAILURE() << where.str() << ": unmarked, but " << touched << " of its slot's and lookup's floats were written";
                ++failures;
            }
            continue;
        }
        std::memcpy(slot.data(), words, stride * sizeof(float));
        if (hosts[k]) {
            ++hostCount;
            if (slot[0] != -1.f) {
                ADD_FAILURE() << where.str() << ": left to the host, but drawn with halo " << slot[0];
                ++failures;
            }
            continue;
        }
        ++drawn;
        failures += checkSlot(kernels[k], slice.traced.maxHaloX, slice.traced.maxHaloY, slot.data(), where.str());
    }
    EXPECT_EQ(failures, 0) << name;
    if (expectHost >= 0) {
        EXPECT_EQ(hostCount > 0, expectHost > 0) << name << ": " << hostCount << " kernels left to the host";
    }
    EXPECT_GT(drawn + hostCount, 0) << name;
#endif // ifndef NATRON_HAVE_GPU
} // checkBuild

// count cells of one slice at u, their fields across the frame in several directions, the
// lookups' channel each group's; for a field grid table the query's position is the field.
std::vector<BuildCell>
sliceCells(const LensTable& table,
           float u,
           int perGroup,
           int groups,
           bool colour)
{
    const double angles[] = { 0., 0.7, kPi / 2., 2.2, -1.9, kPi, -0.35, 1.3 };
    std::vector<BuildCell> cells;
    for (int g = 0; g < groups; ++g) {
        for (int i = 0; i < perGroup; ++i) {
            BuildCell c;
            const double angle = angles[(i * 3 + g) % 8];
            const double field = 0.05 + 0.9 * (double)((i * 5 + g) % perGroup) / std::max(1, perGroup - 1);
            c.fieldX = field * std::cos(angle);
            c.fieldY = field * std::sin(angle);
            c.slopeX = 0.4 * c.fieldX;
            c.slopeY = 0.4 * c.fieldY;
            c.query.u = u;
            c.query.angle = (float)std::atan2(c.fieldY, c.fieldX);
            c.query.rho = (float)(field * table.rhoAxis().back());
            c.query.x = (float)c.fieldX;
            c.query.y = (float)c.fieldY;
            c.query.channel = colour ? std::min(g, 2) : 1;
            c.query.stopScale = (i % 3 == 0) ? 0.8125f : 1.f;
            c.query.frameRadius = (i % 4 == 1) ? (float)field : -1.f;
            c.query.halfTurn = false;
            cells.push_back(c);
        }
    }

    return cells;
}

// A u on each side of focus, inside the table's rows.
float
nearU(const LensTable& table)
{
    const std::vector<double>& axis = table.uAxis();
    double u = axis.front();
    for (double v : axis) {
        u = (v < 0.) ? v : u;
    }

    return (float)(0.6 * u);
}

float
farU(const LensTable& table)
{
    const std::vector<double>& axis = table.uAxis();
    double u = axis.back();
    for (double v : axis) {
        u = ((v > 0.) && (v < u)) ? v : u;
    }

    return (float)(0.6 * u + 0.4 * axis.back());
}

} // namespace

// The layout holds the lookup terms, so withLookupTerms()' views hash apart from their bake and
// alike between themselves, and each builds its layout once.
TEST(LensLookupGpu, LayoutHashFollowsTheLookupTerms)
{
    const std::shared_ptr<const LensTable> base = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.));
    ASSERT_TRUE(base != nullptr);
    LensTableParams turned = doubleGaussParams(0.05, 0.3);
    const std::shared_ptr<const LensTable> a = LensTable::withLookupTerms(base, turned.terms);
    const std::shared_ptr<const LensTable> b = LensTable::withLookupTerms(base, turned.terms);
    ASSERT_TRUE(a != nullptr && b != nullptr);
    ASSERT_TRUE(a != base);
    checkLayout(*base);
    checkLayout(*a);
    EXPECT_NE(base->gpuLayout().hash, a->gpuLayout().hash);
    EXPECT_EQ(a->gpuLayout().hash, b->gpuLayout().hash);
    EXPECT_TRUE(a->gpuLayout().words == b->gpuLayout().words);
}

// A radial table with lobes, with Lobes Face Center and without; the queries take half turns and
// frame radii both ways.
TEST(LensLookupGpu, DoubleGaussLobesMatchTheCpu)
{
    const std::shared_ptr<const LensTable> base = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.));
    ASSERT_TRUE(base != nullptr);
    LensTableParams facing = doubleGaussParams(0.05, 0.3);
    facing.terms.lobesFaceCenter = true;
    const std::shared_ptr<const LensTable> view = LensTable::withLookupTerms(base, facing.terms);
    ASSERT_TRUE(view != nullptr);
    checkAgainstCpu(*base, radialQueries(*base, 1), "dgauss50 lobes");
    checkAgainstCpu(*view, radialQueries(*view, 1), "dgauss50 facing lobes");
}

// Lens Colour's three channels, a field past the frame corner held within the image circle, and
// front footprints.
TEST(LensLookupGpu, PetzvalColourMatchesTheCpu)
{
    LensTableParams p;
    p.colour = true;
    p.quality = LensTableQuality::Draft;
    p.focalLengthMm = 100.;
    p.fNumber = 2.8;
    p.focusDistanceMm = 5000.;
    p.fieldCoverage = 1.25;
    p.frontFootprint = true;
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/petzval100"), p);
    ASSERT_TRUE(table != nullptr);
    checkAgainstCpu(*table, radialQueries(*table, 3), "petzval100 colour");
}

// The pupil phase moves the meshes by the slopes, over lobes.
TEST(LensLookupGpu, PupilPhaseMatchesTheCpu)
{
    LensTableParams p = doubleGaussParams(0.05, 0.2);
    p.terms.phase.strength = 0.2;
    p.terms.phase.setImage(rampImage(256), 256, 256, 9);
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), p);
    ASSERT_TRUE(table != nullptr);
    ASSERT_TRUE(table->params().terms.phase.active());
    checkAgainstCpu(*table, radialQueries(*table, 1), "dgauss50 pupil phase");
}

// A 2D field grid with lobes: entries turned into the lookup's frame, mirrored quadrants, and
// lookups on the axes and the diagonal, where the CPU does not turn.
TEST(LensLookupGpu, FieldGridLobesMatchTheCpu)
{
    LensTableParams p = doubleGaussParams(0.05, 0.3);
    p.fieldGrid = true;
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), p);
    ASSERT_TRUE(table != nullptr);
    ASSERT_TRUE(table->fieldGrid());
    checkAgainstCpu(*table, gridQueries(*table), "dgauss50 field grid lobes");
}

// A slice's traced kernels on both sides of focus, at full and part character, hard and soft rims,
// round and elliptical radii: the analytic kernel, its rims and rings, and the normalisation.
TEST(LensLookupGpu, TracedKernelsMatchTheCpu)
{
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.3));
    ASSERT_TRUE(table != nullptr);
    BuildSlice slice;
    slice.radiusX = 14.5;
    slice.radiusY = 14.5;
    const float near = nearU(*table);
    slice.traced.beyondFocus = near > 0.f;
    checkBuild(*table, slice, sliceCells(*table, near, 24, 1, false), 1, "dgauss50 near");

    const float far = farU(*table);
    slice.traced.beyondFocus = far > 0.f;
    slice.traced.character = 0.65;
    slice.traced.clipSoftness = 0.2;
    slice.radiusX = 19.25;
    slice.radiusY = 16.75;
    checkBuild(*table, slice, sliceCells(*table, far, 24, 1, false), 1, "dgauss50 far, part character, soft rims");
}

// Lens Colour's three groups, cut to caps inside the halo and turned half around.
TEST(LensLookupGpu, PetzvalColourTracedKernelsMatchTheCpu)
{
    LensTableParams p;
    p.colour = true;
    p.quality = LensTableQuality::Draft;
    p.focalLengthMm = 100.;
    p.fNumber = 2.8;
    p.focusDistanceMm = 5000.;
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/petzval100"), p);
    ASSERT_TRUE(table != nullptr);
    BuildSlice slice;
    slice.radiusX = 17.;
    slice.radiusY = 17.;
    const float u = farU(*table);
    slice.traced.beyondFocus = u > 0.f;
    checkBuild(*table, slice, sliceCells(*table, u, 12, 3, true), 3, "petzval100 colour");
    slice.traced.maxHaloX = 9;
    slice.traced.maxHaloY = 12;
    slice.traced.flipInternals = true;
    checkBuild(*table, slice, sliceCells(*table, u, 12, 3, true), 3, "petzval100 colour, capped and flipped");
}

// A field grid table's kernels, turned by each cell's field direction.
TEST(LensLookupGpu, FieldGridTracedKernelsMatchTheCpu)
{
    LensTableParams p = doubleGaussParams(0.05, 0.3);
    p.fieldGrid = true;
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), p);
    ASSERT_TRUE(table != nullptr);
    ASSERT_TRUE(table->fieldGrid());
    BuildSlice slice;
    slice.radiusX = 15.5;
    slice.radiusY = 15.5;
    const float u = nearU(*table);
    slice.traced.beyondFocus = u > 0.f;
    checkBuild(*table, slice, sliceCells(*table, u, 20, 1, false), 1, "dgauss50 field grid");
}

// Blades, rotated and rounded, with a bright ring, a catadioptric hole and a Gaussian mix; and a
// sharp pentagon mixed further towards the Gaussian.
TEST(LensLookupGpu, ShapedTracedKernelsMatchTheCpu)
{
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.));
    ASSERT_TRUE(table != nullptr);
    BuildSlice slice;
    slice.radiusX = 18.;
    slice.radiusY = 18.;
    slice.iris.shape = BokehShape::Blades;
    slice.iris.blades = 7;
    slice.iris.rotation = 20.;
    slice.iris.roundness = 0.3;
    slice.iris.innerBrightness = 0.4;
    slice.iris.innerSize = 0.6;
    slice.iris.innerFeather = 0.7;
    slice.iris.catadioptric = true;
    slice.iris.catadioptricSize = 0.25;
    slice.iris.filterShape = 0.75;
    const float u = farU(*table);
    slice.traced.beyondFocus = u > 0.f;
    slice.traced.clipSoftness = 0.1;
    checkBuild(*table, slice, sliceCells(*table, u, 16, 1, false), 1, "dgauss50 textured heptagon");

    slice.iris.blades = 5;
    slice.iris.rotation = -12.;
    slice.iris.roundness = 0.;
    slice.iris.innerBrightness = 1.;
    slice.iris.catadioptric = false;
    slice.iris.filterShape = 0.4;
    const float v = nearU(*table);
    slice.traced.beyondFocus = v > 0.f;
    checkBuild(*table, slice, sliceCells(*table, v, 16, 1, false), 1, "dgauss50 pentagon, Gaussian mix");
}

// The front filter: a soft disc with parallax, a square at the stop, and an image wider than tall.
TEST(LensLookupGpu, FrontFilterTracedKernelsMatchTheCpu)
{
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.3));
    ASSERT_TRUE(table != nullptr);
    BuildSlice slice;
    slice.radiusX = 16.5;
    slice.radiusY = 16.5;
    const float u = farU(*table);
    slice.traced.beyondFocus = u > 0.f;
    slice.traced.frontFilter.shape = BokehFrontFilter::Shape::Round;
    slice.traced.frontFilter.size = 0.8;
    slice.traced.frontFilter.softness = 0.2;
    slice.traced.frontFilter.parallax = 0.35;
    checkBuild(*table, slice, sliceCells(*table, u, 16, 1, false), 1, "dgauss50 round front filter");

    slice.traced.frontFilter.shape = BokehFrontFilter::Shape::Square;
    slice.traced.frontFilter.atStop = true;
    slice.traced.frontFilter.size = 0.7;
    slice.traced.frontFilter.softness = 0.1;
    checkBuild(*table, slice, sliceCells(*table, u, 16, 1, false), 1, "dgauss50 square front filter at the stop");

    const int w = 40;
    const int h = 24;
    std::shared_ptr<std::vector<float>> image = std::make_shared<std::vector<float>>((size_t)w * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            (*image)[(size_t)y * w + x] = 0.15f + 0.85f * (float)((x * 7 + y * 3) % 11) / 10.f;
        }
    }
    slice.traced.frontFilter.shape = BokehFrontFilter::Shape::Image;
    slice.traced.frontFilter.atStop = false;
    slice.traced.frontFilter.size = 0.9;
    slice.traced.frontFilter.parallax = 0.2;
    slice.traced.frontFilter.image = image;
    slice.traced.frontFilter.imageWidth = w;
    slice.traced.frontFilter.imageHeight = h;
    ASSERT_TRUE(slice.traced.frontFilter.active());
    checkBuild(*table, slice, sliceCells(*table, u, 16, 1, false), 1, "dgauss50 image front filter");
}

// An aperture texture over Lens Colour's groups: red and green read their planes, blue passes no
// light, so its kernels are lightless.
TEST(LensLookupGpu, ApertureTextureTracedKernelsMatchTheCpu)
{
    LensTableParams p;
    p.colour = true;
    p.quality = LensTableQuality::Draft;
    p.focalLengthMm = 100.;
    p.fNumber = 2.8;
    p.focusDistanceMm = 5000.;
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/petzval100"), p);
    ASSERT_TRUE(table != nullptr);
    const int n = 8;
    std::vector<float> pixels((size_t)n * n * 3);
    for (int i = 0; i < n * n; ++i) {
        pixels[(size_t)i * 3] = 0.2f + 0.8f * (float)(i % 5) / 4.f;
        pixels[(size_t)i * 3 + 1] = 0.1f + 0.9f * (float)((i * 3) % 7) / 6.f;
        pixels[(size_t)i * 3 + 2] = 0.f;
    }
    const std::shared_ptr<const BokehApertureMap> mask = BokehApertureMap::make(Optics::ApertureParams(), pixels.data(), n, n, 3);
    ASSERT_TRUE(bool(mask));
    ASSERT_TRUE(mask->blocked[2]);
    ASSERT_FALSE(mask->blocked[0] || mask->open[0] || mask->blocked[1] || mask->open[1]);
    BuildSlice slice;
    slice.radiusX = 16.;
    slice.radiusY = 16.;
    slice.iris.mask = mask;
    const float u = farU(*table);
    slice.traced.beyondFocus = u > 0.f;
    checkBuild(*table, slice, sliceCells(*table, u, 10, 3, true), 3, "petzval100 aperture texture");
}

// Spot meshes: dgauss50's, near and far of focus, at part character with soft rims, and Lens
// Colour's three groups capped and flipped.
TEST(LensLookupGpu, SpotMeshTracedKernelsMatchTheCpu)
{
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.3));
    ASSERT_TRUE(table != nullptr);
    BuildSlice slice;
    slice.radiusX = 15.;
    slice.radiusY = 15.;
    slice.traced.radiusAtInfinityX = 15.;
    slice.traced.radiusAtInfinityY = 15.;
    const float near = nearU(*table);
    slice.traced.beyondFocus = near > 0.f;
    checkBuild(*table, slice, sliceCells(*table, near, 16, 1, false), 1, "dgauss50 spot mesh near", nullptr, 0, true);

    const float far = farU(*table);
    slice.traced.beyondFocus = far > 0.f;
    slice.traced.character = 0.65;
    slice.traced.clipSoftness = 0.2;
    slice.radiusX = 17.5;
    slice.radiusY = 14.;
    slice.traced.radiusAtInfinityX = 17.5;
    slice.traced.radiusAtInfinityY = 14.;
    checkBuild(*table, slice, sliceCells(*table, far, 16, 1, false), 1, "dgauss50 spot mesh far, part character, soft rims", nullptr, 0, true);

    LensTableParams p;
    p.colour = true;
    p.quality = LensTableQuality::Draft;
    p.focalLengthMm = 100.;
    p.fNumber = 2.8;
    p.focusDistanceMm = 5000.;
    const std::shared_ptr<const LensTable> petzval = build(databaseLens("Classic Designs/petzval100"), p);
    ASSERT_TRUE(petzval != nullptr);
    BuildSlice colour;
    colour.radiusX = 16.;
    colour.radiusY = 16.;
    colour.traced.radiusAtInfinityX = 16.;
    colour.traced.radiusAtInfinityY = 16.;
    const float u = farU(*petzval);
    colour.traced.beyondFocus = u > 0.f;
    checkBuild(*petzval, colour, sliceCells(*petzval, u, 10, 3, true), 3, "petzval100 colour spot mesh", nullptr, 0, true);
    colour.traced.maxHaloX = 9;
    colour.traced.maxHaloY = 12;
    colour.traced.flipInternals = true;
    checkBuild(*petzval, colour, sliceCells(*petzval, u, 10, 3, true), 3, "petzval100 colour spot mesh, capped and flipped", nullptr, 0, true);
}

// A spot mesh through the front filter: a soft disc with parallax read at each sample's footprint
// on the front element, a square at the stop, and blades with a ring and a Gaussian mix.
TEST(LensLookupGpu, SpotMeshFootprintTracedKernelsMatchTheCpu)
{
    LensTableParams p;
    p.colour = true;
    p.quality = LensTableQuality::Draft;
    p.focalLengthMm = 100.;
    p.fNumber = 2.8;
    p.focusDistanceMm = 5000.;
    p.frontFootprint = true;
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/petzval100"), p);
    ASSERT_TRUE(table != nullptr);
    BuildSlice slice;
    slice.radiusX = 16.5;
    slice.radiusY = 16.5;
    slice.traced.radiusAtInfinityX = 16.5;
    slice.traced.radiusAtInfinityY = 16.5;
    const float u = farU(*table);
    slice.traced.beyondFocus = u > 0.f;
    slice.traced.frontFilter.shape = BokehFrontFilter::Shape::Round;
    slice.traced.frontFilter.size = 0.8;
    slice.traced.frontFilter.softness = 0.2;
    slice.traced.frontFilter.parallax = 0.35;
    checkBuild(*table, slice, sliceCells(*table, u, 10, 3, true), 3, "petzval100 spot mesh, round front filter at the footprints", nullptr, 0, true);

    slice.traced.frontFilter.shape = BokehFrontFilter::Shape::Square;
    slice.traced.frontFilter.atStop = true;
    slice.traced.frontFilter.size = 0.7;
    slice.traced.frontFilter.softness = 0.1;
    checkBuild(*table, slice, sliceCells(*table, u, 10, 3, true), 3, "petzval100 spot mesh, square front filter at the stop", nullptr, 0, true);

    slice.traced.frontFilter = BokehFrontFilter();
    slice.iris.shape = BokehShape::Blades;
    slice.iris.blades = 6;
    slice.iris.rotation = 15.;
    slice.iris.roundness = 0.2;
    slice.iris.innerBrightness = 0.5;
    slice.iris.innerSize = 0.6;
    slice.iris.innerFeather = 0.7;
    slice.iris.filterShape = 0.6;
    checkBuild(*table, slice, sliceCells(*table, u, 10, 3, true), 3, "petzval100 spot mesh, textured hexagon, Gaussian mix", nullptr, 0, true);
}

// The ideal lens at character 0: a plain disc, wider than tall; textured blades with a Gaussian
// mix; and a front filter with parallax.
TEST(LensLookupGpu, CharacterZeroTracedKernelsMatchTheCpu)
{
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.3));
    ASSERT_TRUE(table != nullptr);
    const float u = farU(*table);
    const std::vector<BuildCell> cells = sliceCells(*table, u, 8, 1, false);
    BuildSlice slice;
    slice.traced.beyondFocus = u > 0.f;
    slice.traced.character = 0.;
    slice.radiusX = 17.25;
    slice.radiusY = 12.5;
    checkBuild(*table, slice, cells, 1, "dgauss50 character 0 disc", nullptr, 0);

    slice.iris.shape = BokehShape::Blades;
    slice.iris.blades = 7;
    slice.iris.rotation = 20.;
    slice.iris.roundness = 0.3;
    slice.iris.innerBrightness = 0.4;
    slice.iris.innerSize = 0.6;
    slice.iris.innerFeather = 0.7;
    slice.iris.catadioptric = true;
    slice.iris.catadioptricSize = 0.25;
    slice.iris.filterShape = 0.75;
    checkBuild(*table, slice, cells, 1, "dgauss50 character 0 textured heptagon", nullptr, 0);

    slice.iris = BokehShapeParams();
    slice.traced.frontFilter.shape = BokehFrontFilter::Shape::Round;
    slice.traced.frontFilter.size = 0.8;
    slice.traced.frontFilter.softness = 0.2;
    slice.traced.frontFilter.parallax = 0.35;
    checkBuild(*table, slice, cells, 1, "dgauss50 character 0 round front filter", nullptr, 0);
}

// What the device does not draw: aperture layers and more blades than the slice record holds, on
// the lens's own kernels and on spot meshes.
TEST(LensLookupGpu, HostTracedKernelsAreLeftToTheHost)
{
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.3));
    ASSERT_TRUE(table != nullptr);
    const float u = farU(*table);
    const std::vector<BuildCell> cells = sliceCells(*table, u, 12, 1, false);
    BuildSlice slice;
    slice.traced.beyondFocus = u > 0.f;
    slice.iris.aperture.gratingStrength = 0.5;
    checkBuild(*table, slice, cells, 1, "dgauss50 aperture layers", nullptr, 1);

    slice.traced.radiusAtInfinityX = 15.;
    slice.traced.radiusAtInfinityY = 15.;
    checkBuild(*table, slice, cells, 1, "dgauss50 spot mesh, aperture layers", nullptr, 1);

    slice.iris.aperture = Optics::ApertureParams();
    slice.iris.shape = BokehShape::Blades;
    slice.iris.blades = (int)kMaxBlades + 2;
    checkBuild(*table, slice, cells, 1, "dgauss50 spot mesh, many blades", nullptr, 1);
}

// With the cell mask on, only the kernels holding the slice's mark get a lookup and a slot; the
// others' stay NaN.
TEST(LensLookupGpu, UnmarkedTracedKernelsAreLeftAlone)
{
    const std::shared_ptr<const LensTable> table = build(databaseLens("Classic Designs/dgauss50"), doubleGaussParams(0.05, 0.3));
    ASSERT_TRUE(table != nullptr);
    BuildSlice slice;
    slice.radiusX = 15.;
    slice.radiusY = 15.;
    const float u = farU(*table);
    slice.traced.beyondFocus = u > 0.f;
    const std::vector<BuildCell> cells = sliceCells(*table, u, 8, 3, false);
    std::vector<bool> marked(cells.size());
    for (size_t k = 0; k < marked.size(); ++k) {
        marked[k] = (k * 5) % 3 == 1;
    }
    checkBuild(*table, slice, cells, 3, "dgauss50 masked cells", &marked);
}

// zdefocus_traced_cells against findNeededCells()' loops over one band: needed tiles of the slice's
// mark, tiles marked by another slice, a sharp group, and cell ranges clamped to the held cells.
TEST(LensLookupGpu, NeededCellsMatchTheHost)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const int tile = 32;
    const int x1 = 5;
    const int x2 = 203;
    const int y1 = 37;
    const int y2 = 150;
    const int tileColumns = (x2 + tile - 1) / tile;
    const int tileRows = (y2 + tile - 1) / tile;
    const int groups = 3;
    const uint32_t groupMask = 0x5;
    const int iBase = -1;
    const int jBase = 2;
    const int cellColumns = 16;
    const int cellRows = 9;
    const uint32_t slice = 6;
    const float mark = (float)(slice + 1);
    const int nx = x2 - x1;
    const int ny = y2 - y1;
    std::vector<int> columnLo(nx), columnHi(nx), rowLo(ny), rowHi(ny);
    for (int x = x1; x < x2; ++x) {
        columnLo[x - x1] = std::clamp((int)std::floor(x / 13.7) - 1, iBase - 1, iBase + cellColumns);
        columnHi[x - x1] = columnLo[x - x1] + 1;
    }
    for (int y = y1; y < y2; ++y) {
        rowLo[y - y1] = (int)std::floor(y / 11.3) - 2;
        rowHi[y - y1] = rowLo[y - y1] + 1;
    }

    const uint32_t tileOffset = 0;
    const uint32_t rangeOffset = tileOffset + (uint32_t)(groups * tileRows * tileColumns);
    const uint32_t maskOffset = rangeOffset + (uint32_t)(2 * nx + 2 * ny);
    const uint32_t cells = (uint32_t)(groups * cellRows * cellColumns);
    std::vector<uint32_t> work(maskOffset + cells, std::bit_cast<uint32_t>(kNaN));
    std::vector<char> needed((size_t)groups * tileRows * tileColumns, 0);
    for (int g = 0; g < groups; ++g) {
        for (int ty = 0; ty < tileRows; ++ty) {
            for (int tx = 0; tx < tileColumns; ++tx) {
                const size_t at = ((size_t)g * tileRows + ty) * tileColumns + tx;
                const int pick = (tx * 3 + ty * 5 + g) % 7;
                needed[at] = (pick < 3) ? 1 : 0;
                work[tileOffset + at] = std::bit_cast<uint32_t>((pick < 3) ? mark : ((pick == 3) ? mark - 1.f : 0.f));
            }
        }
    }
    for (int i = 0; i < nx; ++i) {
        work[rangeOffset + i] = (uint32_t)columnLo[i];
        work[rangeOffset + nx + i] = (uint32_t)columnHi[i];
    }
    for (int i = 0; i < ny; ++i) {
        work[rangeOffset + 2 * nx + i] = (uint32_t)rowLo[i];
        work[rangeOffset + 2 * nx + ny + i] = (uint32_t)rowHi[i];
    }

    std::vector<char> expected(cells, 0);
    for (int g = 0; g < groups; ++g) {
        if (!((groupMask >> g) & 1u)) {
            continue;
        }
        for (int ty = y1 / tile; ty * tile < y2; ++ty) {
            int jMin = INT_MAX;
            int jMax = INT_MIN;
            for (int y = std::max(y1, ty * tile); y < std::min(y2, (ty + 1) * tile); ++y) {
                jMin = std::min(jMin, rowLo[y - y1]);
                jMax = std::max(jMax, rowHi[y - y1]);
            }
            for (int tx = x1 / tile; tx * tile < x2; ++tx) {
                if (!needed[((size_t)g * tileRows + ty) * tileColumns + tx]) {
                    continue;
                }
                int iMin = INT_MAX;
                int iMax = INT_MIN;
                for (int x = std::max(x1, tx * tile); x < std::min(x2, (tx + 1) * tile); ++x) {
                    iMin = std::min(iMin, columnLo[x - x1]);
                    iMax = std::max(iMax, columnHi[x - x1]);
                }
                for (int j = std::max(jMin, jBase); j <= std::min(jMax, jBase + cellRows - 1); ++j) {
                    for (int i = std::max(iMin, iBase); i <= std::min(iMax, iBase + cellColumns - 1); ++i) {
                        expected[((size_t)g * cellRows + (j - jBase)) * cellColumns + (i - iBase)] = 1;
                    }
                }
            }
        }
    }

    TracedParams p;
    p.slice = slice;
    p.maskOffset = maskOffset;
    p.cellColumns = (uint32_t)cellColumns;
    p.cellRows = (uint32_t)cellRows;
    p.groups = (uint32_t)groups;
    p.groupMask = groupMask;
    p.tileOffset = tileOffset;
    p.tileColumns = (uint32_t)tileColumns;
    p.tileRows = (uint32_t)tileRows;
    p.tile = (uint32_t)tile;
    p.rangeOffset = rangeOffset;
    p.x1 = x1;
    p.x2 = x2;
    p.y1 = y1;
    p.y2 = y2;
    p.iBase = iBase;
    p.jBase = jBase;
    const uint32_t tilesX = (uint32_t)((x2 - 1) / tile - x1 / tile + 1);
    const uint32_t tilesY = (uint32_t)((y2 - 1) / tile - y1 / tile + 1);
    std::vector<float> lookups;
    ASSERT_TRUE(runSteps(*runtime, nullptr, std::vector<float>(), &lookups, &work, { { gpu::GpuKernelId::zdefocus_traced_cells, p, { tilesX, tilesY, (uint32_t)groups } } }));
    int wrong = 0;
    int marks = 0;
    for (uint32_t c = 0; c < cells; ++c) {
        const float v = std::bit_cast<float>(work[maskOffset + c]);
        const bool got = v == mark;
        marks += expected[c] ? 1 : 0;
        if ((got != (expected[c] != 0)) || (!got && !std::isnan(v))) {
            if (++wrong <= 20) {
                ADD_FAILURE() << "cell " << c << " (group " << c / (cellRows * cellColumns) << ") holds " << v << ", needed " << (int)expected[c];
            }
        }
    }
    EXPECT_EQ(wrong, 0);
    EXPECT_GT(marks, 0);
    EXPECT_LT(marks, (int)cells);
#endif // ifndef NATRON_HAVE_GPU
}
