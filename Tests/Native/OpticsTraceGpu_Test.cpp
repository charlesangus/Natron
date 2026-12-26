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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuLensTable.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING
using namespace Natron::Optics;
using Natron::LensTrace::LensGridJob;

namespace {

Surface
surface(SurfaceType type,
        double radius,
        double spacing,
        double semiDiameter,
        double nd = 1.)
{
    Surface s;
    s.type = type;
    s.curvature = radius == 0. ? 0. : 1. / radius;
    s.spacing = spacing;
    s.semiDiameter = semiDiameter;
    s.nd = nd;
    s.vd = nd == 1. ? 0. : 60.;

    return s;
}

// A plane, then a biconic and a toroid with conics and polynomial terms, so that both freeform
// surfaces sit away from z = 0, then a biconic cylinder curved in x and one curved in y.
Prescription
freeforms()
{
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 3., 20.));
    Surface biconic = surface(SurfaceType::Biconic, 30., 4., 20., 1.5);
    biconic.conic = -0.5;
    biconic.curvatureX = -1. / 60.;
    biconic.conicX = 1.2;
    lens.surfaces.push_back(biconic);
    Surface toroid = surface(SurfaceType::Toroidal, -30., 50., 20.);
    toroid.rotationRadius = 60.;
    toroid.coefficients = { 1e-4, -2e-7 };
    lens.surfaces.push_back(toroid);
    Surface cylinder = surface(SurfaceType::Biconic, 0., 10., 20., 1.5);
    cylinder.curvatureX = 1. / 40.;
    lens.surfaces.push_back(cylinder);
    lens.surfaces.push_back(surface(SurfaceType::Biconic, -60., 10., 20.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 0., 20.));

    return lens;
}

} // namespace

TEST(OpticsTraceGpu, BiconicAndToroidHitsMatchTheCpu)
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
    const Prescription lens = freeforms();
    const GlassCatalogue noCatalogue;
    const TraceSystem system(lens, noCatalogue, std::string(), 0., { kWavelengthDNm });
    const std::vector<SurfaceLayout> layout = lens.layout();
    LensGridJob job;
    for (std::size_t i = 0; i < lens.surfaces.size(); ++i) {
        job.surfaces.push_back(LensGridJob::fromOptics(lens.surfaces[i], layout[i]));
        job.ior.push_back(lens.surfaces[i].nd);
    }
    job.wavelengths = 1;
    job.imagePlaneZ = layout.back().vertexZ;

    for (int index : { 1, 2, 3, 4 }) {
        const double vertexZ = layout[index].vertexZ;
        std::vector<Ray> cpuRays;
        std::vector<gpu::GpuOpticsRay> gpuRays;
        const Vec3 directions[] = { { 0., 0., 1. }, { 0.1, -0.05, 1. }, { -0.2, 0.15, 1. }, { 0.05, 0.1, -1. } };
        for (const Vec3& d : directions) {
            const double l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            const Vec3 unit { d.x / l, d.y / l, d.z / l };
            const double z = vertexZ + (d.z > 0. ? -2. : 2.);
            for (double y = -18.; y <= 18.; y += 3.) {
                for (double x = -18.; x <= 18.; x += 3.) {
                    cpuRays.push_back(Ray { Vec3 { x, y, z }, unit });
                    gpu::GpuOpticsRay g;
                    g.position[0] = x;
                    g.position[1] = y;
                    g.position[2] = z;
                    g.direction[0] = unit.x;
                    g.direction[1] = unit.y;
                    g.direction[2] = unit.z;
                    gpuRays.push_back(g);
                }
            }
        }
        std::vector<gpu::GpuOpticsHit> gpuHits;
        std::string error;
        ASSERT_TRUE(gpu::intersectLensSurface(vk, job, index, gpuRays, &gpuHits, &error)) << error;
        ASSERT_EQ(gpuHits.size(), cpuRays.size());
        int hits = 0;
        for (std::size_t i = 0; i < cpuRays.size(); ++i) {
            SurfaceHit cpu;
            const bool hit = system.intersect(index, cpuRays[i], &cpu);
            const std::string where = "surface " + std::to_string(index) + " ray " + std::to_string(i);
            ASSERT_EQ(gpuHits[i].valid, hit) << where;
            if (!hit) {
                continue;
            }
            ++hits;
            const double cpuPosition[3] = { cpu.position.x, cpu.position.y, cpu.position.z };
            const double cpuNormal[3] = { cpu.normal.x, cpu.normal.y, cpu.normal.z };
            for (int k = 0; k < 3; ++k) {
                EXPECT_NEAR(gpuHits[i].position[k], cpuPosition[k], 1e-6) << where;
                EXPECT_NEAR(gpuHits[i].normal[k], cpuNormal[k], 1e-6) << where;
            }
        }
        EXPECT_GT(hits, 300) << index;
    }
#endif
}
