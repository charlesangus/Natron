// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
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
#include "Engine/Optics/ZemaxParser.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuLensTable.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING
using namespace Natron::Optics;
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

        const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
        ASSERT_TRUE(cpu != nullptr) << info.id << ": " << error;
        const std::shared_ptr<const LensTable> gpu = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
        ASSERT_TRUE(gpu != nullptr) << info.id << ": " << error;
        EXPECT_FALSE(cpu->gridsFromTracer()) << info.id;
        ASSERT_TRUE(gpu->gridsFromTracer()) << info.id;
        EXPECT_EQ(cpu->failedChief(), gpu->failedChief()) << info.id;
        EXPECT_EQ(cpu->failedSample(), gpu->failedSample()) << info.id;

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
                        worstRing = std::max(worstRing, d);
                        EXPECT_LE(d, kRingTolerance) << where << " ring " << r;
                    }
                    const double radius = columnRadius(a);
                    const double shift = std::fabs(a.shift - b.shift) / std::max(radius, 1e-12);
                    worstShift = std::max(worstShift, shift);
                    EXPECT_LE(shift, kShiftTolerance) << where;
                }
            }
        }
        std::cout << info.id << ": worst IoU " << worstIoU << ", ring " << worstRing << ", shift " << worstShift
                  << " of the radius" << std::endl;
    }
    EXPECT_EQ(9, classics);
#endif
}

// The 2D table of an anamorphic lens: cylinders on the device, field directions off the x axis,
// whole grids for the bundles that are not mirror symmetric and the chief rays the build solves.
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
    std::string error;
    const std::shared_ptr<const LensTable> cpu = LensTable::build(lens, catalogue(), p, &error);
    ASSERT_TRUE(cpu != nullptr) << error;
    const std::shared_ptr<const LensTable> gpu = LensTable::build(lens, catalogue(), p, &error, {}, tracer);
    ASSERT_TRUE(gpu != nullptr) << error;
    ASSERT_TRUE(cpu->fieldGrid());
    ASSERT_TRUE(gpu->gridsFromTracer());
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
                        worstRing = std::max(worstRing, d);
                        EXPECT_LE(d, kRingTolerance) << where << " ring " << r;
                    }
                    const double shift = std::fabs(a.shift - b.shift) / std::max(columnRadius(a), 1e-12);
                    worstShift = std::max(worstShift, shift);
                    EXPECT_LE(shift, kShiftTolerance) << where;
                }
            }
        }
    }
    std::cout << "anamorphic: worst IoU " << worstIoU << ", ring " << worstRing << ", shift " << worstShift
              << " of the radius" << std::endl;
#endif
}
