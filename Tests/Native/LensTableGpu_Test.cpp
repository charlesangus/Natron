// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/TraceDelta.h"
#include "Engine/Optics/ZemaxParser.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuLensTable.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING
using namespace Natron::Optics;
using Natron::LensTrace::KernelLookup;
using Natron::LensTrace::LensGridJob;
using Natron::LensTrace::LensGridPoint;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;
using Natron::LensTrace::TracedKernel;

// lensdelta.slang against the build's own sampler: each Classic Designs table built from the GPU's
// entries has to draw the kernels the CPU's rays draw. The kernels repeat the sampler's arithmetic, so
// only the device's rounding differs, and only a ray on the edge of the stop or a rim can land on the
// other side of it.

namespace {

const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const char* const kAnamorphic = NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx";

const double kMinIoU = 0.98;
// Of the light: about 25 of the bake grid's rays, as mirrored ones cross an edge up to eight at a time.
const double kRingEnergyTolerance = 0.01;
// Of the kernel's radius.
const double kShiftTolerance = 0.01;
// In front-element semi-diameters.
const double kFrontTolerance = 0.02;
// Of the footprints' vertices outside the outline, the share that may differ by more.
const double kExtrapolatedFeet = 1e-3;
// Of the larger mesh's extent, inside both outlines and beyond them.
const double kLobeMeshTolerance = 0.01;
const double kExtrapolatedMeshTolerance = 0.05;
// Of a field map's scale, which divides an object height by its image height.
const double kMapTolerance = 1e-4;
// Of a landing, at the edge of the stop: whichever is larger, in mm and of the kernel's extent.
const double kLandingToleranceMm = 5e-4;
const double kLandingShare = 0.01;
// In stop radii: two brackets of the outlines' search.
const double kOutlineTolerance = 0.005;
const double kAgreementTolerance = 0.03;
// Of the slopes: a ray that lands within the tolerance leaves the lens within this of the CPU's.
const double kSlopeTolerance = 1e-4;
// Of the radius holding all but the tail of an entry's light.
const double kReachTolerance = 0.01;
// Of a table's entries, the share whose own reach may differ by more; the table's reach never may.
const double kReachesApart = 0.005;
// Of the reach in one and the same mesh.
const double kReachRounding = 1e-5;
const int kIoUGrid = 160;

LensDatabase&
database()
{
    static LensDatabase db(kArchive);

    return db;
}

const GlassCatalogue&
catalogue()
{
    static GlassCatalogue c;
    static const bool loaded = [] {
        std::string error;

        return c.load(kGlassJson, &error);
    }();
    EXPECT_TRUE(loaded);

    return c;
}

double
columnRadius(const TracedKernel& k)
{
    return std::max(std::hypot(k.a[0], k.a[2]), std::hypot(k.a[1], k.a[3]));
}

// Whether output point (x, y) is in k's outline: the stop disc less the rims, through a and shift.
bool
insideOutline(const TracedKernel& k,
              double x,
              double y)
{
    const double det = k.a[0] * k.a[3] - k.a[1] * k.a[2];
    if (std::fabs(det) < 1e-300) {
        return false;
    }
    const double px = x - k.shiftX, py = y - k.shiftY;
    const double sx = (k.a[3] * px - k.a[1] * py) / det;
    const double sy = (-k.a[2] * px + k.a[0] * py) / det;

    return sx * sx + sy * sy <= 1. && k.rim.edge(sx, sy) >= 0.;
}

// Area IoU of the two outlines, sampled over a box holding both.
double
outlineIoU(const TracedKernel& a,
           const TracedKernel& b)
{
    const double ra = columnRadius(a), rb = columnRadius(b);
    const double x0 = std::min(a.shiftX - ra, b.shiftX - rb), x1 = std::max(a.shiftX + ra, b.shiftX + rb);
    const double y1 = std::max(std::fabs(a.shiftY) + ra, std::fabs(b.shiftY) + rb);
    int both = 0, either = 0;
    for (int j = 0; j < kIoUGrid; ++j) {
        const double y = -y1 + 2. * y1 * (j + 0.5) / kIoUGrid;
        for (int i = 0; i < kIoUGrid; ++i) {
            const double x = x0 + (x1 - x0) * (i + 0.5) / kIoUGrid;
            const bool inA = insideOutline(a, x, y), inB = insideOutline(b, x, y);
            both += inA && inB;
            either += inA || inB;
        }
    }

    return either ? (double)both / either : 1.;
}

// How far apart two kernels' light within the outer edge of any annulus is, as a share of the whole. A ray
// that rounds across an annulus edge moves its own share of the light, wherever the edge is, where a single
// annulus's density would move by as much more as the annulus is smaller than the outline.
double
ringEnergyDifference(const TracedKernel& a,
                     const TracedKernel& b,
                     int rings)
{
    double within = 0., worst = 0.;
    for (int r = 0; r < rings; ++r) {
        within += (a.density[r] - b.density[r]) * (2. * r + 1.) / ((double)rings * rings);
        worst = std::max(worst, std::fabs(within));
    }

    return worst;
}

// How many values of two bakes were compared, and how many differ by more than their limit.
struct Compared {
    long all = 0, over = 0;

    void add(double difference,
             double limit)
    {
        ++all;
        over += difference > limit;
    }
};

// Whether mesh vertex v is a stop point the kernel's outline lets light through.
bool
insideStopOf(const TracedKernel& k,
             int v)
{
    const int n = (int)std::lround(std::sqrt(k.mesh.size() / 2.));
    const double x = -1. + 2. * (v % n) / (n - 1), y = -1. + 2. * (v / n) / (n - 1);

    return std::hypot(x, y) <= 1. && k.rim.edge(x, y) >= 0.;
}

// The front-element footprints of two bakes' kernels, aimed from the grids' rays; *inside gains the values
// compared at vertices inside both outlines. A vertex outside the outline is extrapolated from its
// neighbours inside by up to ten times and more, so a step of the outline's own search moves it visibly:
// those are counted in outside.
void
compareFootprints(const TracedKernel& a,
                  const TracedKernel& b,
                  const std::string& where,
                  long* inside,
                  Compared* outside)
{
    ASSERT_EQ(a.footprint.size(), b.footprint.size()) << where;
    for (int v = 0; v < (int)(a.footprint.size() / 2); ++v) {
        const bool bothLit = insideStopOf(a, v) && insideStopOf(b, v);
        for (int f = 2 * v; f < 2 * v + 2; ++f) {
            const bool numbers = std::isfinite(a.footprint[f]) && std::isfinite(b.footprint[f]);
            if (bothLit) {
                ++*inside;
                EXPECT_TRUE(numbers) << where << " footprint " << f;
            }
            if (!numbers) {
                continue;
            }
            if (bothLit) {
                EXPECT_NEAR(a.footprint[f], b.footprint[f], kFrontTolerance) << where << " footprint " << f;
            } else {
                outside->add(std::fabs((double)a.footprint[f] - b.footprint[f]), kFrontTolerance);
            }
        }
    }
}

// The largest difference of two lookups' mesh vertices inside both outlines, as a share of the larger mesh's
// extent, and in *outside that of the others: those are extrapolated from the ones inside, across an edge
// that may lie a bracket of its search further out. A vertex that is not a number in either lookup is the
// lookup's own gap and is left out.
double
meshDifference(const KernelLookup& a,
               const KernelLookup& b,
               double* outside)
{
    double lit = 0., other = 0., extent = 1e-12;
    const int n = a.meshSize;
    for (int i = 0; i < 2 * n * n; ++i) {
        if (std::isnan(a.mesh[i]) || std::isnan(b.mesh[i])) {
            continue;
        }
        const double x = -1. + 2. * (i / 2 % n) / (n - 1), y = -1. + 2. * (i / 2 / n) / (n - 1);
        const bool inside = std::hypot(x, y) <= 1. && a.rim.edge(x, y) >= 0. && b.rim.edge(x, y) >= 0.;
        extent = std::max(extent, (double)std::fabs(a.mesh[i]));
        double& worst = inside ? lit : other;
        worst = std::max(worst, (double)std::fabs(a.mesh[i] - b.mesh[i]));
    }
    *outside = std::max(*outside, other / extent);

    return lit / extent;
}

void
expectSameMap(const std::vector<double>& cpu,
              const std::vector<double>& gpu,
              const std::string& where)
{
    ASSERT_EQ(cpu.size(), gpu.size()) << where;
    for (size_t i = 0; i < cpu.size(); ++i) {
        EXPECT_NEAR(cpu[i], gpu[i], kMapTolerance * std::max(1., std::fabs(cpu[i]))) << where << " at sample " << i;
    }
}

// Lands on the sensor the ray from (objectX, 0) in job's object plane at objectZ through frontX on the
// front vertex plane, in the lens's x-z meridian; false when it does not get through the lens.
bool
traceMeridian(const TraceSystem& system,
              const LensGridJob& job,
              double objectX,
              double objectZ,
              double frontX,
              double* stopX,
              double* sensorX)
{
    const double dx = frontX - objectX, dz = -objectZ, length = std::hypot(dx, dz);
    const TraceResult r = system.traceSequential(Ray { Vec3 { objectX, 0., objectZ }, Vec3 { dx / length, 0., dz / length } }, 0);
    if (!r.valid || r.ray.direction.z <= 1e-12) {
        return false;
    }
    *stopX = r.stopX;
    *sensorX = r.ray.position.x + (job.sensorZ - r.ray.position.z) / r.ray.direction.z * r.ray.direction.x;

    return true;
}

// A build solves for itself whatever the tracer fails, so a kernel that solves nothing still gives the
// CPU's table: only the counts tell the two apart.
void
expectSolvedByTracer(const LensTable& table,
                     const std::string& where)
{
    EXPECT_GT(table.pointsFromTracer(), 0) << where;
    EXPECT_EQ(0, table.pointsMissed()) << where << ": of " << table.pointsRetried() << " points the tracer failed";
    for (int i = 0; i < 2; ++i) {
        if (const LensTable* lobes = table.lobePattern(i)) {
            expectSolvedByTracer(*lobes, where + " lobe pattern " + std::to_string(i));
        }
    }
}

#ifdef NATRON_HAVE_GPU
// The table-wide bound over every u, at a thin-lens radius of 1 and a radius at infinity of 0.5.
double
tableReach(const LensTable& table)
{
    return std::max(table.absMax() * 0.5, table.relEnd());
}

// makeLensEntries() with the meshes unpacked, as the build does on its pool.
bool
makeUnpacked(gpu::GpuRuntime& vk,
             const LensGridJob& job,
             std::vector<LensGridPoint>* points,
             std::string* error,
             gpu::GpuLensEntriesUse* use = nullptr)
{
    const bool made = gpu::makeLensEntries(vk, job, points, error, {}, use);
    for (LensGridPoint& pt : *points) {
        pt.unpack();
    }

    return made;
}

Natron::LensTrace::LensGridTracer
entriesTracer(gpu::GpuRuntime& vk)
{
    return [&vk](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
        std::string error;
        const bool traced = gpu::makeLensEntries(vk, job, points, &error, cancelled);
        EXPECT_TRUE(traced) << error;

        return traced;
    };
}

// What a device made of a whole table.
struct WholeTable {
    LensGridJob job;
    std::vector<LensGridPoint> points;
};

// entriesTracer(), keeping what it gives the build.
Natron::LensTrace::LensGridTracer
keepingTracer(gpu::GpuRuntime& vk,
              WholeTable* whole)
{
    return [&vk, whole](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
        const bool traced = entriesTracer(vk)(job, points, cancelled);
        whole->job = job;
        whole->points = *points;
        for (LensGridPoint& pt : whole->points) {
            pt.unpack();
        }

        return traced;
    };
}

double
nearestOf(const std::vector<double>& axis,
          double x)
{
    return *std::min_element(axis.begin(), axis.end(), [x](double a, double b) { return std::fabs(a - x) < std::fabs(b - x); });
}

// Task t's own kernel in a table built from job.
void
kernelOf(const LensTable& table,
         const LensGridJob& job,
         size_t t,
         TracedKernel* k)
{
    const LensGridJob::Task& task = job.tasks[t];
    const double u = nearestOf(table.uAxis(), task.u), h = task.heightMm / job.fieldRadiusMm;
    if (table.fieldGrid()) {
        table.kernel(u, nearestOf(table.fieldAxis(), h * task.cosine), nearestOf(table.fieldAxis(), h * task.sine), task.channel, k);
    } else {
        table.kernel(u, nearestOf(table.rhoAxis(), h), task.channel, k);
    }
}

// The extended meshes and the reach of every entry, those that hold a neighbour's light among them, which
// the device has to have finished itself.
void
expectFinishedAlike(const LensTable& cpu,
                    const LensTable& gpu,
                    const WholeTable& whole,
                    const std::string& name)
{
    int held = 0, moved = 0;
    double worstReach = 0.;
    Compared beyond, reaches;
    ASSERT_EQ(whole.job.tasks.size(), whole.points.size()) << name;
    for (size_t t = 0; t < whole.points.size(); ++t) {
        const LensGridPoint& pt = whole.points[t];
        const std::string where = name + " task " + std::to_string(t);
        EXPECT_TRUE(pt.finished) << where;
        TracedKernel a, b;
        kernelOf(cpu, whole.job, t, &a);
        kernelOf(gpu, whole.job, t, &b);
        ASSERT_EQ(a.mesh.size(), b.mesh.size()) << where;
        if (a.mesh.empty()) {
            continue;
        }
        held += pt.status == 1;
        double extent = 1e-12;
        for (size_t f = 0; f < a.mesh.size(); ++f) {
            extent = insideStopOf(a, (int)(f / 2)) && std::isfinite(a.mesh[f]) ? std::max(extent, (double)std::fabs(a.mesh[f])) : extent;
        }
        for (size_t f = 0; f < a.mesh.size(); ++f) {
            if (std::isfinite(a.mesh[f]) != std::isfinite(b.mesh[f])) {
                ++moved;
            } else if (std::isfinite(a.mesh[f])) {
                beyond.add(std::fabs((double)a.mesh[f] - b.mesh[f]) / extent, kExtrapolatedMeshTolerance);
            }
        }
        if (whole.job.tasks[t].u != 0.) {
            const double own = Natron::LensTrace::meshEnergyReach(b, whole.job.meshN, whole.job.reachTail);
            EXPECT_NEAR(own, pt.reachMm, kReachRounding * own) << where;
            // The few landings farthest out lie in cells the outline crosses, whose outer corners are extrapolated.
            const double reach = Natron::LensTrace::meshEnergyReach(a, whole.job.meshN, whole.job.reachTail);
            worstReach = std::max(worstReach, std::fabs(pt.reachMm - reach) / std::max(reach, 1e-12));
            reaches.add(std::fabs(pt.reachMm - reach), kReachTolerance * reach);
        }
    }
    EXPECT_GT(reaches.all, 0) << name;
    EXPECT_LE(reaches.over, kReachesApart * reaches.all) << name;
    EXPECT_LE(beyond.over + moved, kExtrapolatedFeet * beyond.all) << name;
    EXPECT_NEAR(tableReach(cpu), tableReach(gpu), kReachTolerance * tableReach(cpu)) << name;
    std::cout << name << ": " << whole.points.size() << " entries finished on the device, " << held << " held, worst reach off by " << worstReach << " of it; " << beyond.over
              << " of " << beyond.all << " mesh values apart, " << moved << " on one side alone" << std::endl;
}

// Whether two runs made the same of a task, to the bit: the meshes have vertices that are not numbers.
bool
samePoint(const LensGridPoint& a,
          const LensGridPoint& b)
{
    const auto same = [](const std::vector<float>& x, const std::vector<float>& y) {
        return x.size() == y.size() && (x.empty() || std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0);
    };

    return a.status == b.status && a.finished == b.finished && a.reachMm == b.reachMm && a.agreement == b.agreement && a.fit.lit == b.fit.lit && a.fit.inside == b.fit.inside
        && std::equal(std::begin(a.fit.map), std::end(a.fit.map), std::begin(b.fit.map)) && std::equal(std::begin(a.rim.r), std::end(a.rim.r), std::begin(b.rim.r))
        && std::equal(std::begin(a.rim.rLow), std::end(a.rim.rLow), std::begin(b.rim.rLow)) && same(a.mesh, b.mesh) && same(a.slope, b.slope) && same(a.footprint, b.footprint);
}

// Whether two tables hold the same kernel, to the bit.
bool
sameKernel(const TracedKernel& a,
           const TracedKernel& b)
{
    const auto same = [](const std::vector<float>& x, const std::vector<float>& y) {
        return x.size() == y.size() && (x.empty() || std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0);
    };

    return a.valid == b.valid && a.dark == b.dark && a.energy == b.energy && a.shiftX == b.shiftX && a.shiftY == b.shiftY && a.agreement == b.agreement
        && std::equal(std::begin(a.density), std::end(a.density), std::begin(b.density)) && std::equal(std::begin(a.rim.r), std::end(a.rim.r), std::begin(b.rim.r))
        && std::equal(std::begin(a.rim.rLow), std::end(a.rim.rLow), std::begin(b.rim.rLow)) && same(a.mesh, b.mesh) && same(a.slope, b.slope) && same(a.footprint, b.footprint);
}

// Whether two places of job's table blend in a lookup: at most one step apart in defocus and in field.
bool
areNear(const LensGridJob& job,
        size_t a,
        size_t b)
{
    const auto apart = [](size_t x, size_t y) { return x > y ? x - y : y - x; };
    const size_t positions = (size_t)job.fieldPositions, side = job.fieldSide > 0 ? (size_t)job.fieldSide : positions;
    const size_t x = a % positions, y = b % positions;

    return job.tasks[a].channel == job.tasks[b].channel && apart(a / positions, b / positions) <= 1 && apart(x % side, y % side) <= 1 && apart(x / side, y / side) <= 1;
}

// A few entries of a lens's table, made on the device and made by the build in single precision, each in a
// table whose other entries are dark.
struct SomeEntries {
    LensGridJob job;
    std::vector<LensGridPoint> points;
    std::shared_ptr<const LensTable> cpu, gpu;
};

// At most count of the entries, evenly spread.
void
makeSomeEntries(gpu::GpuRuntime& vk,
                const Prescription& lens,
                const LensTableParams& p,
                size_t count,
                SomeEntries* made)
{
    std::vector<size_t> chosen;
    std::string error;
    const auto others = [](const LensGridJob& whole) {
        std::vector<LensGridPoint> points(whole.tasks.size());
        for (LensGridPoint& pt : points) {
            pt.status = 0;
            pt.fitted = true;
        }

        return points;
    };
    made->gpu = LensTable::build(lens, catalogue(), p, &error, {}, [&](const LensGridJob& whole, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
        *points = others(whole);
        made->job = whole;
        made->job.tasks.clear();
        // These entries are nobody's neighbours.
        made->job.fieldPositions = 0;
        chosen.clear();
        const size_t n = std::min(count, whole.tasks.size());
        for (size_t i = 0; i < n; ++i) {
            chosen.push_back((2 * i + 1) * whole.tasks.size() / (2 * n));
            made->job.tasks.push_back(whole.tasks[chosen.back()]);
        }
        const bool traced = gpu::makeLensEntries(vk, made->job, &made->points, &error, cancelled);
        EXPECT_TRUE(traced) << error;
        for (size_t i = 0; i < n && traced; ++i) {
            (*points)[chosen[i]] = made->points[i];
            made->points[i].unpack();
        }

        return traced;
    });
    ASSERT_TRUE(made->gpu != nullptr) << error;
    made->cpu = LensTable::build(lens, catalogue(), p, &error, {}, [&](const LensGridJob& whole, std::vector<LensGridPoint>* points, const std::function<bool()>&) {
        *points = others(whole);
        for (const size_t t : chosen) {
            (*points)[t].fitted = false;
            (*points)[t].status = 4;
        }

        return true;
    });
    ASSERT_TRUE(made->cpu != nullptr) << error;
}

// The largest difference of two meshes' values at the vertices whose light both kernels pass.
double
meshApart(const TracedKernel& a,
          const TracedKernel& b,
          const std::vector<float>& x,
          const std::vector<float>& y)
{
    double worst = x.size() == y.size() ? 0. : 1e30;
    for (size_t f = 0; f < x.size() && worst < 1e30; ++f) {
        const int v = (int)(f / 2);
        if (insideStopOf(a, v) && insideStopOf(b, v)) {
            const double off = std::fabs((double)x[f] - y[f]);
            worst = std::isfinite(x[f]) == std::isfinite(y[f]) ? std::max(worst, std::isfinite(off) ? off : 0.) : 1e30;
        }
    }

    return worst;
}

// The outlines, meshes and agreement of the device's entries against the build's, whose searches start from
// rays that differ by rounding alone.
void
expectSameKernels(const SomeEntries& made,
                  const std::string& lensId,
                  double* deepestCut = nullptr)
{
    const LensTable& cpu = *made.cpu;
    int valid = 0, cut = 0;
    long aimed = 0;
    double outline = 0., agreement = 0., landing = 0., share = 0., slope = 0., foot = 0., ring = 0., energy = 0., deepest = 2.;
    for (size_t t = 0; t < made.points.size(); ++t) {
        const LensGridJob::Task& task = made.job.tasks[t];
        const std::string where = lensId + " u " + std::to_string(task.u) + " height " + std::to_string(task.heightMm) + " turned " + std::to_string(task.sine) + " channel " + std::to_string(task.channel);
        aimed += made.points[t].aimedRays;
        TracedKernel a, b;
        kernelOf(*made.cpu, made.job, t, &a);
        kernelOf(*made.gpu, made.job, t, &b);
        EXPECT_EQ(a.valid, b.valid) << where;
        EXPECT_EQ(a.dark, b.dark) << where;
        EXPECT_EQ(a.mesh.size(), b.mesh.size()) << where;
        if (!a.valid || !b.valid) {
            continue;
        }
        ++valid;
        EXPECT_EQ(a.rim.cuts, b.rim.cuts) << where;
        cut += a.rim.cuts;
        double apart = 0.;
        for (int k = 0; k < Natron::LensTrace::RimOutline::kSamples; ++k) {
            apart = std::max({ apart, std::fabs((double)a.rim.r[k] - b.rim.r[k]), std::fabs((double)a.rim.rLow[k] - b.rim.rLow[k]) });
            deepest = std::min({ deepest, (double)a.rim.r[k], (double)a.rim.rLow[k] });
        }
        outline = std::max(outline, apart);
        EXPECT_LE(apart, kOutlineTolerance) << where;
        agreement = std::max(agreement, std::fabs(a.agreement - b.agreement));
        EXPECT_NEAR(a.agreement, b.agreement, kAgreementTolerance) << where;
        energy = std::max(energy, std::fabs(a.energy - b.energy));
        const double rings = ringEnergyDifference(a, b, cpu.profileRings());
        ring = std::max(ring, rings);
        EXPECT_LE(rings, kRingEnergyTolerance) << where;
        double extent = 0.;
        for (int v = 0; v < (int)(a.mesh.size() / 2); ++v) {
            if (insideStopOf(a, v) && std::isfinite(a.mesh[2 * v])) {
                extent = std::max(extent, (double)std::hypot(a.mesh[2 * v], a.mesh[2 * v + 1]));
            }
        }
        const double off = meshApart(a, b, a.mesh, b.mesh);
        landing = std::max(landing, off);
        share = std::max(share, off / std::max(extent, 1e-12));
        EXPECT_LE(off, std::max(kLandingToleranceMm, kLandingShare * extent)) << where;
        slope = std::max(slope, meshApart(a, b, a.slope, b.slope));
        foot = std::max(foot, meshApart(a, b, a.footprint, b.footprint));
    }
    EXPECT_LE(slope, kSlopeTolerance) << lensId;
    EXPECT_LE(foot, kFrontTolerance) << lensId;
    EXPECT_GT(valid, 0) << lensId;
    if (deepestCut) {
        *deepestCut = deepest;
    }
    std::cout << lensId << ": " << valid << " kernels, " << cut << " cut, to " << deepest << "; worst outline " << outline << ", agreement " << agreement << ", lit landing "
              << landing << " mm (" << share << " of the extent), slope " << slope << ", footprint " << foot << ", ring energy " << ring << ", energy " << energy << "; "
              << aimed / (double)made.points.size() << " rays aimed an entry" << std::endl;
}

// Traces each entry's fine grid again with the CPU's single-precision tracer and fits it in double
// precision: the device has to have measured the same.
void
expectEntriesMatchTheCpu(const SomeEntries& made,
                         const std::string& lensId)
{
    const LensGridJob& job = made.job;
    const std::vector<LensGridPoint>& points = made.points;
    ASSERT_EQ(job.tasks.size(), points.size()) << lensId;
    int entries = 0;
    double worstLanding = 0.;
    for (size_t t = 0; t < points.size(); ++t) {
        const LensGridJob::Task& task = job.tasks[t];
        const LensGridPoint& pt = points[t];
        const std::string where = lensId + " u " + std::to_string(task.u) + " height " + std::to_string(task.heightMm) + " channel " + std::to_string(task.channel);
        EXPECT_EQ(task.base ? 0 : (task.chiefFound ? 4 : 1), pt.status) << where;
        if (pt.status != 0) {
            continue;
        }
        ASSERT_TRUE(pt.fitted) << where;
        ++entries;
        const DeltaChief& base = *task.base;
        const double h = task.heightMm / job.fieldRadiusMm;
        const int firstRow = task.symmetric ? job.grid / 2 : 0;
        int inside = 0, lit = 0;
        // The least squares' sums: crossing by (1, x, y), landing by the same.
        double n[3][3] = {}, m[2][3] = {};
        double extent = 0.;
        for (int row = firstRow; row < job.grid; ++row) {
            for (int first = 0; first < job.grid; first += kDeltaLanes) {
                float x[kDeltaLanes], y[kDeltaLanes];
                for (int l = 0; l < kDeltaLanes; ++l) {
                    const double fx = pt.centreX - task.frontX + pt.halfX * (2. * (first + l + 0.5) / job.grid - 1.);
                    const double fy = pt.centreY - task.frontY + pt.halfY * (2. * (row + 0.5) / job.grid - 1.);
                    x[l] = (float)(task.cosine * fx - task.sine * fy);
                    y[l] = (float)(task.sine * fx + task.cosine * fy);
                }
                DeltaHits hits;
                traceDeltas(base, x, y, &hits);
                for (int l = 0; l < kDeltaLanes; ++l) {
                    if (!hits.valid[l]) {
                        continue;
                    }
                    const double lensX = base.stop[0] + hits.stopX[l], lensY = base.stop[1] + hits.stopY[l];
                    const double sx = task.cosine * lensX + task.sine * lensY, sy = -task.sine * lensX + task.cosine * lensY;
                    if (sx * sx + sy * sy > 1.) {
                        continue;
                    }
                    ++inside;
                    if (hits.blocked[l]) {
                        continue;
                    }
                    ++lit;
                    const double dz = task.pupil ? job.terms.deltaZ(std::hypot(sx, sy), std::atan2(sy, sx), h, 0., task.channel) : 0.;
                    const double landX = base.landing[0] + hits.landingX[l] + dz * (base.slope[0] + hits.slopeX[l]);
                    const double landY = base.landing[1] + hits.landingY[l] + dz * (base.slope[1] + hits.slopeY[l]);
                    const double land[2] = { task.cosine * landX + task.sine * landY - task.chiefX, -task.sine * landX + task.cosine * landY - task.chiefY };
                    extent = std::max(extent, std::hypot(land[0], land[1]));
                    // A mirrored ray cancels the sums that are odd in y.
                    for (const double side : { 1., -1. }) {
                        if (side < 0. && !task.symmetric) {
                            continue;
                        }
                        const double by[3] = { 1., sx, side * sy };
                        for (int i = 0; i < 3; ++i) {
                            for (int j = 0; j < 3; ++j) {
                                n[i][j] += by[i] * by[j];
                            }
                            m[0][i] += land[0] * by[i];
                            m[1][i] += side * land[1] * by[i];
                        }
                    }
                }
            }
        }
        const int copies = task.symmetric ? 2 : 1;
        const int slack = job.grid * job.grid / 1000;
        EXPECT_NEAR(inside * copies, pt.fit.inside, copies * slack) << where;
        EXPECT_NEAR(lit * copies, pt.fit.lit, copies * slack) << where;
        if (lit < 12) {
            continue;
        }
        const auto det = [](const double a[3][3]) {
            return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        };
        const double whole = det(n);
        const double allowed = std::max(kLandingToleranceMm, kLandingShare * extent);
        for (int axis = 0; axis < 2; ++axis) {
            const double got[3] = { pt.fit.offset[axis], pt.fit.map[2 * axis], pt.fit.map[2 * axis + 1] };
            for (int i = 0; i < 3; ++i) {
                double swapped[3][3];
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        swapped[r][c] = c == i ? m[axis][r] : n[r][c];
                    }
                }
                const double off = std::fabs(det(swapped) / whole - got[i]);
                worstLanding = std::max(worstLanding, off);
                EXPECT_LT(off, allowed) << where << " axis " << axis << " term " << i;
            }
        }
    }
    EXPECT_GT(entries, 0) << lensId;
    std::cout << lensId << ": " << entries << " entries, worst map term " << worstLanding << " mm"
              << std::endl;
}
#endif

} // namespace

TEST(LensTableGpu, EveryClassicDesignMatchesTheCpuBake)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    const Natron::LensTrace::LensGridTracer tracer = entriesTracer(vk);

    const double rhos[] = { 0., 0.5, 0.9 };
    int classics = 0;
    for (const LensInfo& info : database().lenses()) {
        if (info.vendor != kClassicDesignsVendor) {
            continue;
        }
        ++classics;
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database().prescription(info.id, &lens, &error)) << error;
        LensTableParams p;
        p.focalLengthMm = info.focalLength;
        p.quality = LensTableQuality::Draft;
        p.frontFootprint = true;

        const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
        ASSERT_TRUE(cpu != nullptr) << info.id << ": " << error;
        const std::shared_ptr<const LensTable> gpu = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
        ASSERT_TRUE(gpu != nullptr) << info.id << ": " << error;
        EXPECT_FALSE(cpu->gridsFromTracer()) << info.id;
        ASSERT_TRUE(gpu->gridsFromTracer()) << info.id;
        expectSolvedByTracer(*gpu, info.id);
        EXPECT_EQ(cpu->failedChief(), gpu->failedChief()) << info.id;
        EXPECT_EQ(cpu->failedSample(), gpu->failedSample()) << info.id;
        for (int c = 0; c < 3; ++c) {
            expectSameMap(cpu->mapScale(c), gpu->mapScale(c), info.id + " scale of channel " + std::to_string(c));
        }
        expectSameMap(cpu->mapIllum(), gpu->mapIllum(), info.id + " illumination");

        double worstIoU = 1., worstShift = 0., worstRing = 0.;
        Compared feet;
        long feetInside = 0;
        for (double u : cpu->uAxis()) {
            for (double rho : rhos) {
                for (int c = 0; c < 3; ++c) {
                    TracedKernel a, b;
                    cpu->kernel(u, rho, c, &a);
                    gpu->kernel(u, rho, c, &b);
                    const std::string where = info.id + " u " + std::to_string(u) + " rho " + std::to_string(rho) + " channel " + std::to_string(c);
                    EXPECT_EQ(a.valid, b.valid) << where;
                    if (!a.valid || !b.valid) {
                        continue;
                    }
                    const double iou = outlineIoU(a, b);
                    worstIoU = std::min(worstIoU, iou);
                    EXPECT_GT(iou, kMinIoU) << where;
                    const double ring = ringEnergyDifference(a, b, cpu->profileRings());
                    worstRing = std::max(worstRing, ring);
                    EXPECT_LE(ring, kRingEnergyTolerance) << where;
                    const double radius = columnRadius(a);
                    const double shift = std::hypot(a.shiftX - b.shiftX, a.shiftY - b.shiftY) / std::max(radius, 1e-12);
                    worstShift = std::max(worstShift, shift);
                    EXPECT_LE(shift, kShiftTolerance) << where;
                    compareFootprints(a, b, where, &feetInside, &feet);
                }
            }
        }
        std::cout << info.id << ": worst IoU " << worstIoU << ", shift " << worstShift << " of the radius, ring energy " << worstRing << std::endl;
        EXPECT_GT(feetInside, 0) << info.id;
        EXPECT_LE(feet.over, kExtrapolatedFeet * feet.all) << info.id;
    }
    EXPECT_EQ(9, classics);
#endif
}

// Only the entries at the edge of a lens's image circle are traced on the device, because a full 2D bake
// would take minutes. The window each gives has to hold the ray through the stop's centre, and the CPU's
// double-precision trace of that ray to land at the entry's image height.
void
expectEdgeChiefRaysReached(const std::string& lensId,
                           double fieldRadiusMm)
{
#ifndef NATRON_HAVE_GPU
    (void)lensId;
    (void)fieldRadiusMm;
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    const LensInfo* info = database().find(lensId);
    ASSERT_TRUE(info != nullptr);
    Prescription lens;
    std::string error;
    ASSERT_TRUE(database().prescription(info->id, &lens, &error)) << error;
    LensTableParams p;
    p.colour = false;
    p.quality = LensTableQuality::Draft;
    p.spotMeshes = false;
    // A Classic Designs file states no focal length or f-number and no image circle, so those lenses
    // take the paraxial values and the caller's field radius.
    p.focalLengthMm = info->statedFocalLength > 0. ? info->statedFocalLength : info->focalLength;
    p.fNumber = info->statedFNumber > 0. ? info->statedFNumber : info->fNumber;
    p.fieldRadiusMm = fieldRadiusMm > 0. ? fieldRadiusMm : 0.5 * info->imageCircle;

    LensGridJob job;
    std::vector<LensGridPoint> points;
    const Natron::LensTrace::LensGridTracer edgeOnly
        = [&](const LensGridJob& whole, std::vector<LensGridPoint>*, const std::function<bool()>&) {
              job = whole;
              job.tasks.clear();
              job.fieldPositions = 0;
              for (const LensGridJob::Task& t : whole.tasks) {
                  if (t.grid && t.sine == 0. && std::fabs(t.heightMm - p.fieldRadiusMm) < 1e-9) {
                      job.tasks.push_back(t);
                  }
              }
              std::string traceError;
              EXPECT_TRUE(makeUnpacked(vk, job, &points, &traceError)) << traceError;

              return false;
          };
    // The build solves the given chief rays before the tracer runs, and its pools after it have
    // nothing to do here.
    std::atomic<bool> traced(false);
    const Natron::LensTrace::LensGridTracer edgeOnlyOnce
        = [&](const LensGridJob& whole, std::vector<LensGridPoint>* out, const std::function<bool()>& cancelled) {
              const bool result = edgeOnly(whole, out, cancelled);
              traced = true;

              return result;
          };
    const auto afterTracer = [&traced]() { return traced.load(); };
    EXPECT_TRUE(LensTable::build(lens, catalogue(), p, &error, afterTracer, edgeOnlyOnce) == nullptr);
    ASSERT_TRUE(traced.load()) << "the build never reached the tracer: " << error;

    LensTable::LensFocus focus;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), p, &focus, &error)) << error;
    ASSERT_NEAR(focus.sensorZ, job.sensorZ, 1e-9);
    TraceSystem system(focus.lens, catalogue(), p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
    system.setImagePlaneZ(job.imagePlaneZ);
    ASSERT_NEAR(system.ior(0, 0), job.ior[0], 1e-12);

    ASSERT_GE(job.tasks.size(), 10u);
    ASSERT_EQ(job.tasks.size(), points.size());
    double worst = 0.;
    for (size_t t = 0; t < points.size(); ++t) {
        const LensGridPoint& pt = points[t];
        const std::string where = info->id + " u " + std::to_string(job.tasks[t].u);
        EXPECT_TRUE(job.tasks[t].chiefFound) << where;
        EXPECT_EQ(0, pt.status) << where;
        if (pt.status != 0) {
            continue;
        }
        const double objectZ = job.entrancePupilZ - job.focusDistanceMm / (1. - job.tasks[t].u);
        const int steps = 400;
        double below = 0., above = 0., before = 0., sensorX = 0.;
        bool hadRay = false, bracketed = false;
        for (int i = 0; i <= steps && !bracketed; ++i) {
            const double frontX = pt.centreX + pt.halfX * (2. * i / steps - 1.);
            double stopX = 0.;
            const bool through = traceMeridian(system, job, pt.objectX, objectZ, frontX, &stopX, &sensorX);
            bracketed = through && hadRay && (stopX > 0.) != (before > 0.);
            (bracketed ? above : below) = frontX;
            if (!bracketed) {
                before = stopX;
            }
            hadRay = through;
        }
        EXPECT_TRUE(bracketed) << where;
        for (int i = 0; i < 60 && bracketed; ++i) {
            const double middle = 0.5 * (below + above);
            double stopX = 0.;
            ASSERT_TRUE(traceMeridian(system, job, pt.objectX, objectZ, middle, &stopX, &sensorX)) << where;
            ((stopX > 0.) == (before > 0.) ? below : above) = middle;
        }
        if (bracketed) {
            worst = std::max(worst, std::fabs(sensorX - job.tasks[t].heightMm));
            EXPECT_NEAR(job.tasks[t].heightMm, sensorX, 1e-5) << where;
        }
    }
    std::cout << info->id << " edge of the image circle: " << points.size() << " object points, worst image height off by " << worst
              << " mm" << std::endl;
#endif
}

TEST(LensTableGpu, ChiefRaysReachTheImageCirclesEdgeAlongX)
{
    expectEdgeChiefRaysReached("Classic Designs/fisheye10", 12.);
    expectEdgeChiefRaysReached("Kowa/prominar-40mm-t2.3", 0.);
}

// The 2D table of an anamorphic lens: cylinders on the device, field directions off the x axis,
// whole grids for the bundles that are not mirror symmetric and the chief rays the build solves. A
// red-blue colour offset rides on the per-channel tables this colour bake has anyway, so the offset
// on the 2D table costs no extra bake; green has none and stays the plain grid.
TEST(LensTableGpu, AnamorphicFieldGridMatchesTheCpuBake)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    WholeTable whole;
    const Natron::LensTrace::LensGridTracer tracer = keepingTracer(vk, &whole);

    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(kAnamorphic, &lens, &fileError)) << fileError.text();
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.fNumber = 8.;
    p.fieldRadiusMm = 4.;
    p.frontFootprint = true;
    p.terms.caRedBlue = 0.02;
    std::string error;
    const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
    ASSERT_TRUE(cpu != nullptr) << error;
    const std::shared_ptr<const LensTable> gpu = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
    ASSERT_TRUE(gpu != nullptr) << error;
    ASSERT_TRUE(cpu->fieldGrid());
    ASSERT_TRUE(gpu->gridsFromTracer());
    expectSolvedByTracer(*gpu, "anamorphic grid");
    EXPECT_EQ(0, gpu->pointsRetried());
    EXPECT_EQ(cpu->failedChief(), gpu->failedChief());
    EXPECT_EQ(cpu->failedSample(), gpu->failedSample());

    const double field[] = { 0., 0.3, 0.5, 0.75, 1. };
    double worstIoU = 1., worstShift = 0., worstRing = 0.;
    Compared feet;
    long feetInside = 0;
    for (double u : cpu->uAxis()) {
        for (double x : field) {
            for (double y : field) {
                for (int c = 0; c < 3; ++c) {
                    TracedKernel a, b;
                    cpu->kernel(u, x, y, c, &a);
                    gpu->kernel(u, x, y, c, &b);
                    const std::string where = "u " + std::to_string(u) + " at (" + std::to_string(x) + ", " + std::to_string(y) + ") channel " + std::to_string(c);
                    EXPECT_EQ(a.valid, b.valid) << where;
                    if (!a.valid || !b.valid) {
                        continue;
                    }
                    const double iou = outlineIoU(a, b);
                    worstIoU = std::min(worstIoU, iou);
                    EXPECT_GT(iou, kMinIoU) << where;
                    const double ring = ringEnergyDifference(a, b, cpu->profileRings());
                    worstRing = std::max(worstRing, ring);
                    EXPECT_LE(ring, kRingEnergyTolerance) << where;
                    const double shift = std::hypot(a.shiftX - b.shiftX, a.shiftY - b.shiftY) / std::max(columnRadius(a), 1e-12);
                    worstShift = std::max(worstShift, shift);
                    EXPECT_LE(shift, kShiftTolerance) << where;
                    compareFootprints(a, b, where, &feetInside, &feet);
                }
            }
        }
    }
    std::cout << "anamorphic: worst IoU " << worstIoU << ", shift " << worstShift << " of the radius, ring energy " << worstRing << std::endl;
    EXPECT_GT(feetInside, 0) << "anamorphic";
    EXPECT_GT(feet.all, 0) << "anamorphic";
    EXPECT_LE(feet.over, kExtrapolatedFeet * feet.all) << "anamorphic";
    expectFinishedAlike(*cpu, *gpu, whole, "anamorphic");
#endif
}

// Each pupil term on its own, non-zero, on a radial lens, then several together on the anamorphic
// lens's 2D table: the device's rays must draw the kernels the CPU's rays draw. The 2D case leaves
// the colour offset to AnamorphicFieldGridMatchesTheCpuBake: with the lobes it would need nine 2D
// bakes a side instead of three.
TEST(LensTableGpu, PupilTermsMatchTheCpuBake)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    WholeTable whole;
    const Natron::LensTrace::LensGridTracer tracer = keepingTracer(vk, &whole);

    struct Case {
        const char* name;
        const char* path;
        PupilTerms terms;
    };
    std::vector<Case> cases;
    const char* const triplet = NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx";
    const auto add = [&](const char* name, const char* path, auto&& set) {
        Case c { name, path, PupilTerms() };
        set(c.terms);
        cases.push_back(c);
    };
    add("impression", triplet, [](PupilTerms& t) { t.impression = 0.03; t.impressionPower = 2.; });
    add("coma", triplet, [](PupilTerms& t) { t.coma = 0.05; });
    add("astigmatism", triplet, [](PupilTerms& t) { t.astigmatism = 0.05; });
    add("fieldCurvature", triplet, [](PupilTerms& t) { t.fieldCurvature = 0.05; });
    add("zonalRipple", triplet, [](PupilTerms& t) { t.zonalRipple = 0.03; t.rippleRings = 3.; });
    add("lobes", triplet, [](PupilTerms& t) { t.lobes = 0.04; t.lobeCount = 3.; t.lobePower = 3.; t.lobeAngle = 0.4; });
    add("axialColour", triplet, [](PupilTerms& t) { t.caGreenMagenta = 0.05; t.caRedBlue = 0.03; });
    add("anamorphic", kAnamorphic, [](PupilTerms& t) { t.coma = 0.03; t.astigmatism = 0.03; t.lobes = 0.02; });

    for (const Case& c : cases) {
        Prescription lens;
        LensFileError fileError;
        ASSERT_TRUE(loadLensFile(c.path, &lens, &fileError)) << fileError.text();
        const bool anamorphic = std::string(c.name) == "anamorphic";
        LensTableParams p;
        p.quality = LensTableQuality::Draft;
        p.fNumber = anamorphic ? 8. : 4.;
        p.fieldRadiusMm = anamorphic ? 4. : 12.;
        p.colour = false;
        p.terms = c.terms;
        std::string error;
        const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
        ASSERT_TRUE(cpu != nullptr) << c.name << ": " << error;
        const std::shared_ptr<const LensTable> gpu = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
        ASSERT_TRUE(gpu != nullptr) << c.name << ": " << error;
        ASSERT_TRUE(gpu->gridsFromTracer()) << c.name;
        expectSolvedByTracer(*gpu, c.name);
        EXPECT_EQ(cpu->failedChief(), gpu->failedChief()) << c.name;
        EXPECT_EQ(cpu->failedSample(), gpu->failedSample()) << c.name;
        ASSERT_EQ(cpu->profileRings(), gpu->profileRings()) << c.name;
        // With lobes the last table traced is a lobe pattern's.
        if (c.terms.lobes == 0.) {
            expectFinishedAlike(*cpu, *gpu, whole, c.name);
        }

        const double field[] = { 0., 0.5, 1. };
        double worstIoU = 1., worstShift = 0., worstRing = 0.;
        for (double u : cpu->uAxis()) {
            for (double x : field) {
                for (double y : field) {
                    if (!anamorphic && y != 0.) {
                        continue;
                    }
                    for (int ch = 0; ch < 3; ++ch) {
                        TracedKernel a, b;
                        if (anamorphic) {
                            cpu->kernel(u, x, y, ch, &a);
                            gpu->kernel(u, x, y, ch, &b);
                        } else {
                            cpu->kernel(u, x, ch, &a);
                            gpu->kernel(u, x, ch, &b);
                        }
                        const std::string where = std::string(c.name) + " u " + std::to_string(u) + " at (" + std::to_string(x) + ", " + std::to_string(y) + ") channel " + std::to_string(ch);
                        EXPECT_EQ(a.valid, b.valid) << where;
                        if (!a.valid || !b.valid) {
                            continue;
                        }
                        const double iou = outlineIoU(a, b);
                        worstIoU = std::min(worstIoU, iou);
                        EXPECT_GT(iou, kMinIoU) << where;
                        const double ring = ringEnergyDifference(a, b, cpu->profileRings());
                        worstRing = std::max(worstRing, ring);
                        EXPECT_LE(ring, kRingEnergyTolerance) << where;
                        const double shift = std::hypot(a.shiftX - b.shiftX, a.shiftY - b.shiftY) / std::max(columnRadius(a), 1e-12);
                        worstShift = std::max(worstShift, shift);
                        EXPECT_LE(shift, kShiftTolerance) << where;
                    }
                }
            }
        }
        std::cout << c.name << ": worst IoU " << worstIoU << ", shift " << worstShift << " of the radius, ring energy " << worstRing << std::endl;

        if (c.terms.lobes != 0.) {
            // Each lobe table alone: its offset from the plain table is the lobes, a few percent of the
            // mesh, so the mixed lookups' tolerance below would pass whatever lobes the device baked.
            double worstOffset = 0.;
            for (int pattern = 0; pattern < 2; ++pattern) {
                const LensTable* cpuLobes = cpu->lobePattern(pattern);
                const LensTable* gpuLobes = gpu->lobePattern(pattern);
                ASSERT_TRUE(cpuLobes != nullptr && gpuLobes != nullptr) << c.name;
                for (double u : cpu->uAxis()) {
                    for (double x : field) {
                        TracedKernel plainCpu, plainGpu, lobedCpu, lobedGpu;
                        if (anamorphic) {
                            cpu->kernel(u, x, 0., 1, &plainCpu);
                            gpu->kernel(u, x, 0., 1, &plainGpu);
                            cpuLobes->kernel(u, x, 0., 1, &lobedCpu);
                            gpuLobes->kernel(u, x, 0., 1, &lobedGpu);
                        } else {
                            cpu->kernel(u, x, 1, &plainCpu);
                            gpu->kernel(u, x, 1, &plainGpu);
                            cpuLobes->kernel(u, x, 1, &lobedCpu);
                            gpuLobes->kernel(u, x, 1, &lobedGpu);
                        }
                        if (!plainCpu.valid || !plainGpu.valid || !lobedCpu.valid || !lobedGpu.valid) {
                            continue;
                        }
                        const size_t n = lobedCpu.mesh.size();
                        ASSERT_TRUE(plainCpu.mesh.size() == n && plainGpu.mesh.size() == n && lobedGpu.mesh.size() == n) << c.name;
                        double apart = 0., offset = 0.;
                        for (size_t i = 0; i < n; ++i) {
                            const int v = (int)(i / 2);
                            if (!insideStopOf(plainCpu, v) || !insideStopOf(plainGpu, v) || !insideStopOf(lobedCpu, v) || !insideStopOf(lobedGpu, v)) {
                                continue;
                            }
                            if (std::isnan(plainCpu.mesh[i]) || std::isnan(plainGpu.mesh[i]) || std::isnan(lobedCpu.mesh[i]) || std::isnan(lobedGpu.mesh[i])) {
                                continue;
                            }
                            const double cpuOffset = (double)lobedCpu.mesh[i] - plainCpu.mesh[i];
                            const double gpuOffset = (double)lobedGpu.mesh[i] - plainGpu.mesh[i];
                            apart += (cpuOffset - gpuOffset) * (cpuOffset - gpuOffset);
                            offset += cpuOffset * cpuOffset;
                        }
                        if (offset <= 0.) {
                            continue;
                        }
                        const double relative = std::sqrt(apart / offset);
                        worstOffset = std::max(worstOffset, relative);
                        EXPECT_LE(relative, 0.1) << c.name << " lobe table " << pattern << " u " << u << " at " << x;
                    }
                }
            }
            std::cout << c.name << ": lobe tables' worst offset difference " << worstOffset << " of the offset" << std::endl;

            // The lobes' tables are baked from the device's rays too, and a lookup mixes them by the
            // cell's field angle, so the mixed lookups have to agree at several angles.
            const double angles[] = { 0., 0.7, 2.1 };
            const double rhos[] = { 0.5, 1. };
            double worstMesh = 0., worstOutside = 0., worstLobeShift = 0.;
            for (double u : cpu->uAxis()) {
                for (double rho : rhos) {
                    for (double angle : angles) {
                        for (int ch = 0; ch < 3; ++ch) {
                            std::unique_ptr<KernelLookup> a(new KernelLookup()), b(new KernelLookup());
                            cpu->lookupAtAngle(u, rho, ch, angle, a.get());
                            gpu->lookupAtAngle(u, rho, ch, angle, b.get());
                            const std::string where = std::string(c.name) + " lookupAtAngle u " + std::to_string(u) + " rho " + std::to_string(rho) + " angle " + std::to_string(angle) + " channel " + std::to_string(ch);
                            ASSERT_EQ(a->useMesh, b->useMesh) << where;
                            if (!a->useMesh) {
                                continue;
                            }
                            ASSERT_EQ(a->meshSize, b->meshSize) << where;
                            const double mesh = meshDifference(*a, *b, &worstOutside);
                            worstMesh = std::max(worstMesh, mesh);
                            EXPECT_LE(mesh, kLobeMeshTolerance) << where;
                            const double radius = std::max(std::hypot(a->a[0], a->a[2]), std::hypot(a->a[1], a->a[3]));
                            const double shift = std::hypot(a->shiftX - b->shiftX, a->shiftY - b->shiftY) / std::max(radius, 1e-12);
                            worstLobeShift = std::max(worstLobeShift, shift);
                            EXPECT_LE(shift, kShiftTolerance) << where;
                        }
                    }
                }
            }
            std::cout << c.name << ": lookupAtAngle worst mesh " << worstMesh << " of its extent, " << worstOutside << " outside, shift " << worstLobeShift << " of the radius" << std::endl;
            EXPECT_LE(worstOutside, kExtrapolatedMeshTolerance) << c.name;
        }
    }
#endif
}

// The pupil phase is applied to the meshes at lookup, over the slope meshes the bake traces
// without it, so a table baked from the device's grids has to move its vertices as the CPU table does.
TEST(LensTableGpu, PupilPhaseMatchesTheCpuBake)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    const Natron::LensTrace::LensGridTracer tracer = entriesTracer(vk);
    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", &lens, &fileError)) << fileError.text();
    const int size = 256;
    std::shared_ptr<std::vector<float>> ramp = std::make_shared<std::vector<float>>((size_t)size * size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            (*ramp)[(size_t)y * size + x] = (float)x / (float)(size - 1);
        }
    }
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    p.colour = false;
    p.terms.phase.strength = 0.3;
    p.terms.phase.setImage(ramp, size, size, 5);
    std::string error;
    const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
    ASSERT_TRUE(cpu != nullptr) << error;
    const std::shared_ptr<const LensTable> gpu = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
    ASSERT_TRUE(gpu != nullptr) << error;
    ASSERT_TRUE(gpu->gridsFromTracer());
    expectSolvedByTracer(*gpu, "pupil phase");
    double worst = 0., worstOutside = 0.;
    for (double u : cpu->uAxis()) {
        for (double rho : { 0.5, 1. }) {
            for (double angle : { 0., 0.7, 2.1 }) {
                std::unique_ptr<KernelLookup> a(new KernelLookup()), b(new KernelLookup());
                cpu->lookupAtAngle(u, rho, 1, angle, a.get());
                gpu->lookupAtAngle(u, rho, 1, angle, b.get());
                ASSERT_EQ(a->useMesh, b->useMesh);
                if (!a->useMesh) {
                    continue;
                }
                ASSERT_EQ(a->meshSize, b->meshSize);
                const double mesh = meshDifference(*a, *b, &worstOutside);
                worst = std::max(worst, mesh);
                EXPECT_LE(mesh, kLobeMeshTolerance) << "u " << u << " rho " << rho << " angle " << angle;
            }
        }
    }
    std::cout << "pupil phase: worst mesh " << worst << " of its extent, " << worstOutside << " outside" << std::endl;
    EXPECT_LE(worstOutside, kExtrapolatedMeshTolerance);
#endif
}

// Entry by entry, for a few of each: a small anamorphic lens, a round one in colour with every term of
// the pupil, and a full-size anamorphic one.
TEST(LensTableGpu, EntriesMatchTheCpusSinglePrecisionRays)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.frontFootprint = true;
    p.phaseSlopes = true;

    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(kAnamorphic, &lens, &fileError)) << fileError.text();
    p.fNumber = 8.;
    p.fieldRadiusMm = 4.;
    p.colour = false;
    SomeEntries anamorphic;
    makeSomeEntries(vk, lens, p, 12, &anamorphic);
    ASSERT_FALSE(HasFatalFailure());
    expectEntriesMatchTheCpu(anamorphic, "anamorphic");
    expectSameKernels(anamorphic, "anamorphic");

    ASSERT_TRUE(loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", &lens, &fileError)) << fileError.text();
    LensTableParams round = p;
    round.fNumber = 4.;
    round.fieldRadiusMm = 12.;
    round.colour = true;
    round.terms.coma = 0.05;
    round.terms.astigmatism = 0.05;
    round.terms.fieldCurvature = 0.05;
    round.terms.impression = 0.03;
    round.terms.zonalRipple = 0.03;
    round.terms.lobes = 0.04;
    round.terms.caRedBlue = 0.03;
    round.terms.caGreenMagenta = 0.05;
    SomeEntries some;
    makeSomeEntries(vk, lens, round, 12, &some);
    ASSERT_FALSE(HasFatalFailure());
    expectEntriesMatchTheCpu(some, "round");
    expectSameKernels(some, "round");

    std::string error;
    double deepest = 2.;
    for (const char* const id : { "Atlas/orion-50mm-t2", "Zeiss/master-anamorphic-50mm-t1.9" }) {
        const LensInfo* info = database().find(id);
        ASSERT_TRUE(info != nullptr);
        ASSERT_TRUE(database().prescription(info->id, &lens, &error)) << error;
        LensTableParams full;
        full.quality = LensTableQuality::Draft;
        full.colour = false;
        full.focalLengthMm = info->statedFocalLength;
        full.fNumber = info->statedFNumber;
        full.fieldRadiusMm = 0.5 * info->imageCircle;
        makeSomeEntries(vk, lens, full, 12, &some);
        ASSERT_FALSE(HasFatalFailure());
        expectEntriesMatchTheCpu(some, info->id);
        double cut = 2.;
        expectSameKernels(some, info->id, &cut);
        deepest = std::min(deepest, cut);
    }
    // At least one rim cuts deep into the stop.
    EXPECT_LT(deepest, 0.6);

    // Entries without a base ray are the build's, and a table of nothing else is all the build's.
    LensGridJob refused = anamorphic.job;
    refused.tasks[0].base.reset();
    std::vector<LensGridPoint> points;
    ASSERT_TRUE(gpu::makeLensEntries(vk, refused, &points, &error)) << error;
    EXPECT_EQ(4, points[0].status);
    EXPECT_FALSE(points[0].fitted);
    for (LensGridJob::Task& t : refused.tasks) {
        t.base.reset();
    }
    EXPECT_FALSE(gpu::makeLensEntries(vk, refused, &points, &error));
    EXPECT_FALSE(gpu::makeLensEntries(vk, anamorphic.job, &points, &error, []() { return true; }));
    EXPECT_EQ("cancelled", error);
#endif
}

// One round lens's table, cut into pieces in every way a device's limits and a cancel can.
TEST(LensTableGpu, PiecesMakeTheSameTable)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", &lens, &fileError)) << fileError.text();
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    p.colour = false;
    p.defocusStride = 4;
    std::string error;
    const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
    ASSERT_TRUE(cpu != nullptr) << error;

    LensGridJob job;
    std::vector<LensGridPoint> whole;
    gpu::GpuLensEntriesUse use;
    size_t left = 0;
    // The build makes one entry itself, so it has to finish those around it.
    const std::shared_ptr<const LensTable> mixed = LensTable::build(
        lens, catalogue(), p, &error, {}, [&](const LensGridJob& given, std::vector<LensGridPoint>* points, const std::function<bool()>&) {
            job = given;
            std::string traceError;
            EXPECT_TRUE(makeUnpacked(vk, job, &whole, &traceError, &use)) << traceError;
            LensGridJob less = job;
            left = less.tasks.size() / 2;
            less.tasks[left].base.reset();
            const bool traced = gpu::makeLensEntries(vk, less, points, &traceError);
            EXPECT_TRUE(traced) << traceError;
            for (size_t t = 0; t < points->size(); ++t) {
                EXPECT_EQ(!areNear(job, t, left), (*points)[t].finished) << "task " << t;
            }

            return traced;
        });
    ASSERT_TRUE(mixed != nullptr) << error;
    ASSERT_EQ(job.tasks.size(), whole.size());
    EXPECT_EQ((int)job.tasks.size() - 1, mixed->pointsFromTracer());
    for (size_t t = 0; t < job.tasks.size(); ++t) {
        TracedKernel a, b;
        kernelOf(*cpu, job, t, &a);
        kernelOf(*mixed, job, t, &b);
        double extent = 0.;
        for (size_t f = 0; f < a.mesh.size(); ++f) {
            extent = std::isfinite(a.mesh[f]) ? std::max(extent, (double)std::fabs(a.mesh[f])) : extent;
        }
        EXPECT_LE(meshApart(a, b, a.mesh, b.mesh), std::max(kLandingToleranceMm, kLandingShare * extent)) << "task " << t << ", the build's is " << left;
    }
    EXPECT_NEAR(tableReach(*cpu), tableReach(*mixed), kReachTolerance * tableReach(*cpu));

    // Only the finished table comes back: each entry's words and outline, every item's reach and its mesh's
    // upper half.
    const size_t n = (size_t)job.meshN;
    const uint64_t perEntry = use.bytesRead / job.tasks.size();
    EXPECT_GT(perEntry, 2 * sizeof(float) * n * n / 4);
    EXPECT_LT(perEntry, 2 * sizeof(float) * n * n / 2 + 1500);
    std::cout << job.tasks.size() << " entries in " << use.submits << " submits, " << perEntry << " bytes read back for each" << std::endl;

    const auto expectSame = [&](const char* how, const gpu::GpuLensEntriesUse& pieces, const std::vector<LensGridPoint>& points) {
        ASSERT_EQ(whole.size(), points.size()) << how;
        for (size_t t = 0; t < points.size(); ++t) {
            EXPECT_TRUE(samePoint(whole[t], points[t])) << how << ", task " << t;
        }
        EXPECT_EQ(use.bytesRead, pieces.bytesRead) << how;
    };
    std::vector<LensGridPoint> points;
    // Buffers that hold about one defocus's entries.
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(700'000);
    gpu::GpuLensEntriesUse small;
    const bool smallMade = makeUnpacked(vk, job, &points, &error, &small);
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(0);
    ASSERT_TRUE(smallMade) << error;
    expectSame("in small buffers", small, points);
    EXPECT_GT(small.submits, 1u);

    gpu::GpuRecordContext::setBatchWorkForTests(1);
    gpu::GpuLensEntriesUse split;
    int finished = 0;
    gpu::GpuRecordContext::setBatchFinishedHookForTests([&]() { ++finished; });
    std::vector<LensGridPoint> apart;
    const bool splitMade = makeUnpacked(vk, job, &apart, &error, &split);
    // A cancel after the third submit is the last that runs.
    std::atomic<bool> cancel(false);
    int ran = 0;
    gpu::GpuRecordContext::setBatchFinishedHookForTests([&]() { cancel = ++ran == 3 || cancel; });
    gpu::GpuLensEntriesUse stopped;
    const bool stoppedMade = gpu::makeLensEntries(vk, job, &points, &error, [&]() { return cancel.load(); }, &stopped);
    gpu::GpuRecordContext::setBatchFinishedHookForTests({});
    gpu::GpuRecordContext::setBatchWorkForTests(0);
    ASSERT_TRUE(splitMade);
    expectSame("split at every charge", split, apart);
    EXPECT_GT(split.submits, 40u);
    EXPECT_GT(small.batchWork, 0u);
    EXPECT_GT(small.packMs, 0.);
    EXPECT_GT(small.uploadMs, 0.);
    EXPECT_GT(small.recordMs, 0.);
    EXPECT_GT(small.waitMs, 0.);
    EXPECT_GT(small.downloadMs, 0.);
    EXPECT_GT(small.newAllocs, 0u);
    if (vk.transfer().timestampsSupported()) {
        for (const double ms : small.gpuMs) {
            EXPECT_GT(ms, 0.);
        }
        EXPECT_LE(std::accumulate(std::begin(small.gpuMs), std::end(small.gpuMs), 0.), small.waitMs * 1.05);
    }
    EXPECT_EQ(split.submits, (uint64_t)finished + 1);
    EXPECT_FALSE(stoppedMade);
    EXPECT_EQ("cancelled", error);
    EXPECT_EQ(0u, stopped.bytesRead);
    EXPECT_LT((uint64_t)ran, split.submits / 2);
    std::cout << small.submits << " submits in small buffers, " << split.submits << " split at every charge, " << ran << " run before the cancel" << std::endl;
#endif
}

// Entries the device is not given, in the middle of a table and at its edge: it finishes every other but those
// around them, which the build extends exactly as when it extends the whole table.
TEST(LensTableGpu, TheBuildFinishesOnlyWhatIsAroundItsOwnEntries)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    const struct {
        const char* file;
        double fNumber, fieldRadiusMm;
    } cases[] = {
        { NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", 4., 12. },
        // Past the image circle, where places hold light from further in.
        { kAnamorphic, 8., 9. },
    };
    for (const auto& one : cases) {
        Prescription lens;
        LensFileError fileError;
        ASSERT_TRUE(loadLensFile(one.file, &lens, &fileError)) << fileError.text();
        LensTableParams p;
        p.quality = LensTableQuality::Draft;
        p.fNumber = one.fNumber;
        p.fieldRadiusMm = one.fieldRadiusMm;
        p.colour = false;
        p.defocusStride = 4;
        LensGridJob job;
        std::vector<LensGridPoint> whole, parts;
        std::vector<size_t> own;
        const auto build = [&](bool finishes) {
            std::string error;
            const std::shared_ptr<const LensTable> table = LensTable::build(
                lens, catalogue(), p, &error, {}, [&](const LensGridJob& given, std::vector<LensGridPoint>* points, const std::function<bool()>&) {
                    std::string traceError;
                    LensGridJob less = given;
                    if (finishes) {
                        job = given;
                        EXPECT_TRUE(makeUnpacked(vk, job, &whole, &traceError)) << traceError;
                        own = { (size_t)job.fieldPositions * (job.tasks.size() / job.fieldPositions / 2) + job.fieldPositions / 2, job.tasks.size() - 1 };
                        for (size_t& t : own) {
                            for (; t > 0 && !job.tasks[t].base; --t) { }
                        }
                    } else {
                        // Without the places' order the device leaves every mesh to the build.
                        less.fieldPositions = 0;
                    }
                    for (const size_t t : own) {
                        EXPECT_TRUE(less.tasks[t].base != nullptr);
                        less.tasks[t].base.reset();
                    }
                    const bool traced = gpu::makeLensEntries(vk, less, points, &traceError);
                    EXPECT_TRUE(traced) << traceError;
                    if (finishes) {
                        parts = *points;
                        for (LensGridPoint& pt : parts) {
                            pt.unpack();
                        }
                    }

                    return traced;
                });
            EXPECT_TRUE(table != nullptr) << error;

            return table;
        };
        const std::shared_ptr<const LensTable> mixed = build(true), plain = build(false);
        ASSERT_TRUE(mixed != nullptr && plain != nullptr);
        ASSERT_EQ(job.tasks.size(), parts.size());
        size_t finished = 0, held = 0;
        for (size_t t = 0; t < parts.size(); ++t) {
            const std::string where = std::string(one.file) + " task " + std::to_string(t);
            TracedKernel a, b;
            kernelOf(*plain, job, t, &a);
            kernelOf(*mixed, job, t, &b);
            held += !job.tasks[t].chiefFound && !a.mesh.empty() ? 1 : 0;
            if (parts[t].finished) {
                ++finished;
                EXPECT_FALSE(areNear(job, t, own[0]) || areNear(job, t, own[1])) << where;
                EXPECT_TRUE(samePoint(whole[t], parts[t])) << where;
                EXPECT_EQ(a.mesh.empty(), b.mesh.empty()) << where;
            } else {
                EXPECT_TRUE(sameKernel(a, b)) << where;
            }
        }
        EXPECT_GT(finished, parts.size() / 2) << one.file;
        EXPECT_LT(finished, parts.size()) << one.file;
        EXPECT_EQ(job.fieldSide > 0, held > 0) << one.file;
        EXPECT_NEAR(tableReach(*plain), tableReach(*mixed), kReachTolerance * tableReach(*plain)) << one.file;
        std::cout << one.file << ": " << finished << " of " << parts.size() << " entries finished on the device, " << held << " held" << std::endl;
    }
#endif
}

// The device writes a timed bake's times into a query pool, which has to last as long as the work a cancel leaves
// running, and no longer.
TEST(LensTableGpu, ACancelledTimedBakeKeepsItsQueriesUntilTheDeviceIsDone)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    if (!vk.transfer().timestampsSupported()) {
        reportNoGpu("the device has no timestamps");

        return;
    }
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    p.colour = false;
    p.defocusStride = 4;
    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", &lens, &fileError)) << fileError.text();
    LensGridJob job;
    std::vector<LensGridPoint> points;
    std::string error;
    const std::shared_ptr<const LensTable> table = LensTable::build(lens, catalogue(), p, &error, {}, [&](const LensGridJob& given, std::vector<LensGridPoint>* made, const std::function<bool()>&) {
        job = given;

        return gpu::makeLensEntries(vk, given, made, &error);
    });
    ASSERT_TRUE(table != nullptr) << error;

    // Asked for once the first submit is recorded, so it comes while that one runs.
    gpu::GpuRecordContext::setBatchWorkForTests(UINT64_MAX);
    gpu::GpuLensEntriesUse running;
    const bool runningMade = gpu::makeLensEntries(vk, job, &points, &error, [&]() { return running.recordMs > 0.; }, &running);
    gpu::GpuRecordContext::setBatchWorkForTests(0);
    const bool leftRunning = vk.device().hasRetiringWork();
    EXPECT_FALSE(runningMade);
    EXPECT_EQ("cancelled", error);
    EXPECT_EQ(leftRunning ? 1 : 0, gpu::lensQueryPoolsForTests());
    vk.device().finishRetiring();
    EXPECT_EQ(0, gpu::lensQueryPoolsForTests());

    std::atomic<bool> cancel(false);
    int ran = 0;
    gpu::GpuRecordContext::setBatchWorkForTests(1);
    gpu::GpuRecordContext::setBatchFinishedHookForTests([&]() { cancel = ++ran == 3 || cancel; });
    gpu::GpuLensEntriesUse between;
    const bool betweenMade = gpu::makeLensEntries(vk, job, &points, &error, [&]() { return cancel.load(); }, &between);
    gpu::GpuRecordContext::setBatchFinishedHookForTests({});
    gpu::GpuRecordContext::setBatchWorkForTests(0);
    EXPECT_FALSE(betweenMade);
    EXPECT_EQ("cancelled", error);
    EXPECT_EQ(3, ran);
    EXPECT_GT(between.batchWork, 1u);
    vk.device().finishRetiring();
    EXPECT_EQ(0, gpu::lensQueryPoolsForTests());

    gpu::GpuLensEntriesUse after;
    ASSERT_TRUE(gpu::makeLensEntries(vk, job, &points, &error, {}, &after)) << error;
    EXPECT_GT(std::accumulate(std::begin(after.gpuMs), std::end(after.gpuMs), 0.), 0.);
    EXPECT_EQ(0, gpu::lensQueryPoolsForTests());
    std::cout << "the first cancel left " << (leftRunning ? "work running" : "nothing running") << std::endl;
#endif
}

// A device that fails between two batches of a channel gives nothing, and the build makes the whole table.
TEST(LensTableGpu, AFailurePartWayLeavesTheTableToTheBuild)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", &lens, &fileError)) << fileError.text();
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    p.colour = false;
    p.defocusStride = 4;
    std::string error;
    const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
    ASSERT_TRUE(cpu != nullptr) << error;

    LensGridJob job;
    int ran = 0;
    std::string traceError;
    gpu::GpuLensEntriesUse use;
    const std::shared_ptr<const LensTable> table = LensTable::build(
        lens, catalogue(), p, &error, {}, [&](const LensGridJob& given, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
            job = given;
            // Buffers that hold about one defocus's entries. Once the first batch's work runs, every later
            // dispatch finds its buffers over the limit.
            gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(700'000);
            gpu::GpuRecordContext::setBatchWorkForTests(1);
            gpu::GpuRecordContext::setBatchFinishedHookForTests([&]() {
                ++ran;
                gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(1);
            });
            const bool traced = gpu::makeLensEntries(vk, job, points, &traceError, cancelled, &use);
            gpu::GpuRecordContext::setBatchFinishedHookForTests({});
            gpu::GpuRecordContext::setBatchWorkForTests(0);
            gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(0);
            EXPECT_FALSE(traced);
            EXPECT_TRUE(points->empty());

            return traced;
        });
    ASSERT_TRUE(table != nullptr) << error;
    EXPECT_GT(ran, 0);
    EXPECT_EQ(0u, use.bytesRead);
    EXPECT_EQ(0u, traceError.find("cannot trace the lens table")) << traceError;
    EXPECT_FALSE(table->gridsFromTracer());
    ASSERT_FALSE(job.tasks.empty());
    for (size_t t = 0; t < job.tasks.size(); ++t) {
        TracedKernel a, b;
        kernelOf(*cpu, job, t, &a);
        kernelOf(*table, job, t, &b);
        EXPECT_TRUE(sameKernel(a, b)) << "task " << t;
    }
#endif
}

// A front element stopped down to a pinhole passes too few of some entries' rays to fit a kernel: the device
// says so, and the build makes those entries and finishes the ones around them.
TEST(LensTableGpu, EntriesWithTooLittleLightToFitAreTheBuilds)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", &lens, &fileError)) << fileError.text();
    lens.surfaces[0].semiDiameter = 1.5;
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.fNumber = 4.;
    p.fieldRadiusMm = 20.;
    p.colour = false;
    p.defocusStride = 4;
    std::string error;
    const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
    ASSERT_TRUE(cpu != nullptr) << error;
    WholeTable whole;
    const std::shared_ptr<const LensTable> gpu = LensTable::build(lens, catalogue(), p, &error, {}, keepingTracer(runtime->runtime(), &whole));
    ASSERT_TRUE(gpu != nullptr) << error;
    ASSERT_EQ(whole.job.tasks.size(), whole.points.size());
    int slivers = 0, dark = 0, fitted = 0;
    for (size_t t = 0; t < whole.points.size(); ++t) {
        const LensGridPoint& pt = whole.points[t];
        const std::string where = "task " + std::to_string(t);
        ASSERT_EQ(0, pt.status) << where;
        bool near = false;
        for (size_t other = 0; other < whole.points.size() && !near; ++other) {
            const int lit = whole.points[other].fit.lit;
            near = lit > 0 && lit < 12 && areNear(whole.job, t, other);
        }
        EXPECT_EQ(!near, pt.finished) << where;
        TracedKernel a, b;
        kernelOf(*cpu, whole.job, t, &a);
        kernelOf(*gpu, whole.job, t, &b);
        EXPECT_EQ(a.valid, b.valid) << where;
        EXPECT_EQ(a.dark, b.dark) << where;
        // LensTable.cpp's kLeastFitRays.
        if (pt.fit.lit > 0 && pt.fit.lit < 12) {
            ++slivers;
            EXPECT_TRUE(pt.mesh.empty()) << where;
            EXPECT_TRUE(b.valid) << where;
            EXPECT_TRUE(sameKernel(a, b)) << where;
        } else {
            dark += pt.fit.lit == 0;
            fitted += !pt.mesh.empty();
        }
    }
    EXPECT_GT(slivers, 0);
    EXPECT_GT(dark, 0);
    EXPECT_GT(fitted, 0);
    EXPECT_EQ(cpu->failedEntries(), gpu->failedEntries());
    std::cout << slivers << " entries with too little light to fit, " << dark << " dark, " << fitted << " fitted" << std::endl;
#endif
}

// What destroys a device waits for the kernels' build it told to stop: the build ends early, and has let go
// of the device by then.
TEST(LensTableGpu, AStoppedKernelBuildLetsGoOfTheDevice)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    EXPECT_TRUE(gpu::stopLensEntriesBuild(vk, std::chrono::seconds(0)));
    const std::shared_ptr<int> hold = std::make_shared<int>(0);
    EXPECT_FALSE(gpu::lensEntriesReady(vk, hold));
    ASSERT_TRUE(gpu::stopLensEntriesBuild(vk, std::chrono::seconds(120)));
    EXPECT_EQ(1, hold.use_count());
    const size_t built = vk.pipelines().stats().kernelBuilds;
    // The build has a kernel for each entry point of lensdelta.slang.
    EXPECT_LT(built, 16u);
    EXPECT_FALSE(gpu::lensEntriesReady(vk, hold));
    EXPECT_EQ(1, hold.use_count());
    EXPECT_EQ(built, vk.pipelines().stats().kernelBuilds);
    std::cout << built << " kernels built before the stop" << std::endl;
#endif
}

// The build falls back to its own rays while the device's kernels are being built, takes the device once
// they are, and keeps to its own for a lens the device's precision cannot follow.
TEST(LensTableGpu, BuildsRunOnTheCpuUntilTheKernelsAreReady)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    const std::shared_ptr<int> hold = std::make_shared<int>(0);
    const Natron::LensTrace::LensGridTracer tracer = [&](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
        std::string error;

        return gpu::lensEntriesReady(vk, hold) && gpu::makeLensEntries(vk, job, points, &error, cancelled);
    };
    Prescription lens;
    LensFileError fileError;
    ASSERT_TRUE(loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx", &lens, &fileError)) << fileError.text();
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    p.colour = false;
    p.spotMeshes = false;
    std::string error;
    const std::shared_ptr<const LensTable> first = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
    ASSERT_TRUE(first != nullptr) << error;
    EXPECT_FALSE(first->gridsFromTracer());
    ASSERT_TRUE(gpu::waitForLensEntries(vk, std::chrono::seconds(120)));
    EXPECT_EQ(1, hold.use_count());
    ASSERT_TRUE(gpu::lensEntriesReady(vk, hold));
    const std::shared_ptr<const LensTable> second = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
    ASSERT_TRUE(second != nullptr) << error;
    EXPECT_TRUE(second->gridsFromTracer());
    p.doubleGrids = true;
    const std::shared_ptr<const LensTable> doubles = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
    ASSERT_TRUE(doubles != nullptr) << error;
    EXPECT_FALSE(doubles->gridsFromTracer());
#endif
}

// A device without 64-bit shader floats rejects a module that declares them.
TEST(LensTableGpu, EntriesNeedNo64BitShaderNumbers)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    using gpu::GpuKernelId;
    for (const GpuKernelId id : { GpuKernelId::lensdelta_coarse, GpuKernelId::lensdelta_bounds, GpuKernelId::lensdelta_fine, GpuKernelId::lensdelta_mean,
                                  GpuKernelId::lensdelta_map, GpuKernelId::lensdelta_tail, GpuKernelId::lensdelta_rings,
                                  GpuKernelId::lensdelta_cut, GpuKernelId::lensdelta_march, GpuKernelId::lensdelta_outline, GpuKernelId::lensdelta_pick,
                                  GpuKernelId::lensdelta_aim, GpuKernelId::lensdelta_agreement, GpuKernelId::lensdelta_pack,
                                  GpuKernelId::lensdelta_extend, GpuKernelId::lensdelta_reach }) {
        const gpu::GpuKernelDesc* desc = runtime->runtime().registry().desc(id);
        ASSERT_TRUE(desc != nullptr && desc->spirv != nullptr);
        // Past the 5-word header, an instruction is its length and opcode, then its operands.
        for (size_t at = 5; at < desc->spirvWords && (desc->spirv[at] >> 16) != 0; at += desc->spirv[at] >> 16) {
            const uint32_t kCapability = 17, kFloat64 = 10, kInt64 = 11;
            if ((desc->spirv[at] & 0xffffu) == kCapability) {
                EXPECT_NE(kFloat64, desc->spirv[at + 1]) << desc->entry;
                EXPECT_NE(kInt64, desc->spirv[at + 1]) << desc->entry;
            }
        }
    }
#endif
}
