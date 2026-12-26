// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/ZemaxParser.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuLensTable.h"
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

// lenstable.slang against the build's own sampler: each Classic Designs table built from the GPU's
// rays has to draw the kernels the CPU's rays draw. The kernels repeat the sampler's arithmetic, so
// only the device's square roots and divisions round differently, and only a ray on the edge of the
// stop or a rim can land on the other side of it.

namespace {

const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const char* const kAnamorphic = NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx";

const double kMinIoU = 0.98;
const double kRingTolerance = 1e-3;
// Of the kernel's radius.
const double kShiftTolerance = 0.01;
// In front-element semi-diameters.
const double kFrontTolerance = 0.02;
// Of the larger mesh's extent: a ray on an edge moves the vertices around it by a fraction of a cell.
const double kLobeMeshTolerance = 0.02;
// Of a field map's scale, which divides an object height by its image height.
const double kMapTolerance = 1e-4;
const int kIoUGrid = 160;
// Rays a side of the bake's grid (LensTable.cpp kCoarseGrid).
const int kBakeGrid = 56;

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
    const double px = x - k.shift, py = y;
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
    const double x0 = std::min(a.shift - ra, b.shift - rb), x1 = std::max(a.shift + ra, b.shift + rb);
    const double y1 = std::max(ra, rb);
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

// A ray within float error of an annulus edge can legitimately land in the neighbouring annulus,
// so the ring profiles may differ by what one ray is worth there. The profile is the ray count per
// annulus area, smoothed over the neighbouring annuli 1-2-1 and normalised to mean 1, so one ray
// crossing between annuli changes annulus b by up to 1 / (passing rays) times the taps' weights over
// each annulus's area. The passing rays are estimated as the energy times the bake grid's rays
// inside a stop-sized disc, which is the most the grid can hold, so the allowance is a lower bound.
double
oneRayWeight(const TracedKernel& k, int ring, int rings, double* passing)
{
    const auto area = [rings](int b) { return ((b + 1.) * (b + 1.) - (double)b * b) / ((double)rings * rings); };
    const double n = std::max(1., k.energy * 0.25 * 3.14159265358979323846 * kBakeGrid * kBakeGrid);
    *passing = n;
    double w = 0.5 / area(ring);
    if (ring > 0) {
        w += 0.25 / area(ring - 1);
    }
    if (ring + 1 < rings) {
        w += 0.25 / area(ring + 1);
    }

    return w / n;
}

// The mesh vertices of two lookups, as a share of the larger mesh's extent. A vertex that is not
// a number in either lookup is the lookup's own gap and is left out.
double
meshDifference(const KernelLookup& a,
               const KernelLookup& b)
{
    double worst = 0., extent = 1e-12;
    const int n = 2 * a.meshSize * a.meshSize;
    for (int i = 0; i < n; ++i) {
        if (std::isnan(a.mesh[i]) || std::isnan(b.mesh[i])) {
            continue;
        }
        extent = std::max(extent, (double)std::fabs(a.mesh[i]));
        worst = std::max(worst, (double)std::fabs(a.mesh[i] - b.mesh[i]));
    }

    return worst / extent;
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
    if (!gpu::lensGridsSupported(vk)) {
        reportNoGpu("the device has no double-precision shaders");

        return;
    }
    const Natron::LensTrace::LensGridTracer tracer
        = [&vk](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
              std::string error;
              const bool traced = gpu::traceLensGrids(vk, job, points, &error, cancelled);
              EXPECT_TRUE(traced) << error;

              return traced;
          };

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

        double worstIoU = 1., worstRing = 0., worstShift = 0.;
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
                    for (int r = 0; r < TracedKernel::kRings; ++r) {
                        const double d = std::fabs(a.density[r] - b.density[r]);
                        double passing = 0.;
                        const double allowed = std::max(kRingTolerance, oneRayWeight(a, r, cpu->profileRings(), &passing));
                        worstRing = std::max(worstRing, d);
                        EXPECT_LE(d, allowed) << where << " ring " << r << " (about " << passing << " rays, one is worth " << allowed << ")";
                    }
                    const double radius = columnRadius(a);
                    const double shift = std::fabs(a.shift - b.shift) / std::max(radius, 1e-12);
                    worstShift = std::max(worstShift, shift);
                    EXPECT_LE(shift, kShiftTolerance) << where;
                    // Each mesh vertex's front-element footprint is aimed from the grids' rays, so the
                    // GPU's grids must give the same one wherever both have it.
                    ASSERT_EQ(a.footprint.size(), b.footprint.size()) << where;
                    for (size_t f = 0; f < a.footprint.size(); ++f) {
                        if (std::isfinite(a.footprint[f]) && std::isfinite(b.footprint[f])) {
                            EXPECT_NEAR(a.footprint[f], b.footprint[f], kFrontTolerance) << where << " footprint " << f;
                        }
                    }
                }
            }
        }
        std::cout << info.id << ": worst IoU " << worstIoU << ", ring " << worstRing << ", shift " << worstShift
                  << " of the radius" << std::endl;
    }
    EXPECT_EQ(9, classics);
#endif
}

// Only the object points at the edge of a lens's image circle are traced on the device, because a full
// 2D bake would take minutes, and the object height each gives is checked by finding its chief ray with
// the CPU's trace. For a round lens the kernel's own search has to walk the object point out to reach the
// ray at all; for an anamorphic lens the build gives the kernel the ray, found.
void
expectEdgeChiefRaysReached(const std::string& lensId,
                           bool anamorphic,
                           double fieldRadiusMm)
{
#ifndef NATRON_HAVE_GPU
    (void)lensId;
    (void)anamorphic;
    (void)fieldRadiusMm;
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    if (!gpu::lensGridsSupported(vk)) {
        reportNoGpu("the device has no double-precision shaders");

        return;
    }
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
              for (const LensGridJob::Task& t : whole.tasks) {
                  if (t.grid && t.sine == 0. && std::fabs(t.heightMm - p.fieldRadiusMm) < 1e-9) {
                      job.tasks.push_back(t);
                  }
              }
              std::string traceError;
              EXPECT_TRUE(gpu::traceLensGrids(vk, job, &points, &traceError, {})) << traceError;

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
        EXPECT_EQ(anamorphic, job.tasks[t].given) << where;
        EXPECT_EQ(anamorphic, job.tasks[t].chiefFound) << where;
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

TEST(LensTableGpu, TheChiefRaySearchReachesTheImageCirclesEdgeAlongX)
{
    expectEdgeChiefRaysReached("Classic Designs/fisheye10", false, 12.);
}

TEST(LensTableGpu, GivenChiefRaysReachTheAnamorphicImageCirclesEdgeAlongX)
{
    expectEdgeChiefRaysReached("Kowa/prominar-40mm-t2.3", true, 0.);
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
    if (!gpu::lensGridsSupported(vk)) {
        reportNoGpu("the device has no double-precision shaders");

        return;
    }
    const Natron::LensTrace::LensGridTracer tracer
        = [&vk](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
              std::string error;
              const bool traced = gpu::traceLensGrids(vk, job, points, &error, cancelled);
              EXPECT_TRUE(traced) << error;

              return traced;
          };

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
    double worstIoU = 1., worstRing = 0., worstShift = 0.;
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
                    for (int r = 0; r < TracedKernel::kRings; ++r) {
                        const double d = std::fabs(a.density[r] - b.density[r]);
                        double passing = 0.;
                        const double allowed = std::max(kRingTolerance, oneRayWeight(a, r, cpu->profileRings(), &passing));
                        worstRing = std::max(worstRing, d);
                        EXPECT_LE(d, allowed) << where << " ring " << r << " (about " << passing << " rays, one is worth " << allowed << ")";
                    }
                    const double shift = std::fabs(a.shift - b.shift) / std::max(columnRadius(a), 1e-12);
                    worstShift = std::max(worstShift, shift);
                    EXPECT_LE(shift, kShiftTolerance) << where;
                    // Each mesh vertex's front-element footprint is aimed from the grids' rays, so the
                    // GPU's grids must give the same one wherever both have it.
                    ASSERT_EQ(a.footprint.size(), b.footprint.size()) << where;
                    for (size_t f = 0; f < a.footprint.size(); ++f) {
                        if (std::isfinite(a.footprint[f]) && std::isfinite(b.footprint[f])) {
                            EXPECT_NEAR(a.footprint[f], b.footprint[f], kFrontTolerance) << where << " footprint " << f;
                        }
                    }
                }
            }
        }
    }
    std::cout << "anamorphic: worst IoU " << worstIoU << ", ring " << worstRing << ", shift " << worstShift
              << " of the radius" << std::endl;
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
    if (!gpu::lensGridsSupported(vk)) {
        reportNoGpu("the device has no double-precision shaders");

        return;
    }
    const Natron::LensTrace::LensGridTracer tracer
        = [&vk](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
              std::string error;
              const bool traced = gpu::traceLensGrids(vk, job, points, &error, cancelled);
              EXPECT_TRUE(traced) << error;

              return traced;
          };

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

        const double field[] = { 0., 0.5, 1. };
        double worstIoU = 1., worstRing = 0., worstShift = 0.;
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
                        for (int r = 0; r < cpu->profileRings(); ++r) {
                            const double d = std::fabs(a.density[r] - b.density[r]);
                            double passing = 0.;
                            const double allowed = std::max(kRingTolerance, oneRayWeight(a, r, cpu->profileRings(), &passing));
                            worstRing = std::max(worstRing, d);
                            EXPECT_LE(d, allowed) << where << " ring " << r << " (about " << passing << " rays, one is worth " << allowed << ")";
                        }
                        const double shift = std::fabs(a.shift - b.shift) / std::max(columnRadius(a), 1e-12);
                        worstShift = std::max(worstShift, shift);
                        EXPECT_LE(shift, kShiftTolerance) << where;
                    }
                }
            }
        }
        std::cout << c.name << ": worst IoU " << worstIoU << ", ring " << worstRing << ", shift " << worstShift << " of the radius" << std::endl;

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
            double worstMesh = 0., worstLobeShift = 0.;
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
                            const double mesh = meshDifference(*a, *b);
                            worstMesh = std::max(worstMesh, mesh);
                            EXPECT_LE(mesh, kLobeMeshTolerance) << where;
                            const double radius = std::max(std::hypot(a->a[0], a->a[2]), std::hypot(a->a[1], a->a[3]));
                            const double shift = std::fabs(a->shift - b->shift) / std::max(radius, 1e-12);
                            worstLobeShift = std::max(worstLobeShift, shift);
                            EXPECT_LE(shift, kShiftTolerance) << where;
                        }
                    }
                }
            }
            std::cout << c.name << ": lookupAtAngle worst mesh " << worstMesh << " of its extent, shift " << worstLobeShift << " of the radius" << std::endl;
        }
    }
#endif
}

// The pupil phase is applied to the meshes at lookup, over the slope meshes the bake traces on the
// CPU, so a table baked from the device's grids has to move its vertices as the CPU table does.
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
    if (!gpu::lensGridsSupported(vk)) {
        reportNoGpu("the device has no double-precision shaders");

        return;
    }
    const Natron::LensTrace::LensGridTracer tracer
        = [&vk](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
              std::string error;
              const bool traced = gpu::traceLensGrids(vk, job, points, &error, cancelled);
              EXPECT_TRUE(traced) << error;

              return traced;
          };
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
    double worst = 0.;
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
                const double mesh = meshDifference(*a, *b);
                worst = std::max(worst, mesh);
                EXPECT_LE(mesh, kLobeMeshTolerance) << "u " << u << " rho " << rho << " angle " << angle;
            }
        }
    }
    std::cout << "pupil phase: worst mesh " << worst << " of its extent" << std::endl;
#endif
}
