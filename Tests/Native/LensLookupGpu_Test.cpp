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

#include "Engine/Nodes/Filter/LensTable.h"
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
const uint32_t kQueryFloats = 12;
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
const uint32_t kOutRingS = 16;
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
    out->shift *= q.stopScale;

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
    double aMax = std::fabs(c.shift) * uq;
    for (int i = 0; i < 4; ++i) {
        aMax = std::max(aMax, std::fabs(c.a[i]) * uq);
    }
    map.scale = std::max(ua, aMax);
    for (int i = 0; i < 4; ++i) {
        map.value(c.a[i] * uq, g[kOutA + i] * uq, i, where);
    }
    map.what = "shift";
    map.value(c.shift * uq, g[kOutShift] * uq, 0, where);
    FieldCheck centroid { "centroid", std::max(1., std::fabs(c.centroid)) };
    centroid.value(c.centroid, g[kOutCentroid], 0, where);
    FieldCheck energy { "energy", std::max(1., std::fabs(c.energy)) };
    energy.value(c.energy, g[kOutEnergy], 0, where);
    FieldCheck cx { "rim cx", std::max(1., std::fabs(c.rim.cx)) };
    cx.value(c.rim.cx, g[kOutRimCx], 0, where);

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

struct TracedTestParams {
    uint32_t count = 0;
    uint32_t tableBase = 0;
    uint32_t padding0 = 0;
    uint32_t padding1 = 0;
};

// The table's layout and the queries go up through the record context's staged uploads, as a
// render's would; the lookups come back from a harness buffer.
bool
runGpu(GpuParityRuntime& runtime,
       const LensTable& table,
       const std::vector<Query>& queries,
       std::vector<float>* lookups)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    std::vector<uint32_t> lens(kTableBase, 0x7FC00000u);
    const std::vector<uint32_t>& words = table.gpuLayout().words;
    lens.insert(lens.end(), words.begin(), words.end());
    std::vector<uint32_t> packed(queries.size() * kQueryFloats, 0u);
    for (size_t i = 0; i < queries.size(); ++i) {
        const Query& q = queries[i];
        const float v[kQueryFloats] = { q.u,
                                        q.rho,
                                        (float)std::cos((double)q.angle),
                                        (float)std::sin((double)q.angle),
                                        q.x,
                                        q.y,
                                        (float)q.channel,
                                        q.stopScale,
                                        q.frameRadius,
                                        q.halfTurn ? 1.f : 0.f,
                                        0.f,
                                        0.f };
        std::memcpy(packed.data() + i * kQueryFloats, v, sizeof(v));
    }
    lookups->assign(queries.size() * kLookupFloats, 0.f);
    gpu::GpuBuffer* out = runtime.buffer(0, lookups->size());
    if (!out) {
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
    TracedTestParams p;
    p.count = (uint32_t)queries.size();
    p.tableBase = kTableBase;
    if (s) {
        s = context->dispatch(gpu::GpuKernelId::zdefocus_traced_lookup_test, { lensBuffer, queryBuffer, out }, p, { kSlots, (uint32_t)queries.size(), 1 });
    }
    if (s) {
        s = context->submitAndWait();
    }
    EXPECT_TRUE(bool(s)) << s.message;
    context.reset();

    return s && download(vk, *out, lookups);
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
