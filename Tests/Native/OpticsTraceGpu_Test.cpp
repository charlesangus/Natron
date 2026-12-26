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

#ifdef NATRON_HAVE_GPU
// The ray along the given direction that reaches (x, y, z) after `back`.
Ray
rayThrough(double x,
           double y,
           double z,
           const Vec3& along,
           double back)
{
    const double l = std::hypot(along.x, along.y, along.z);
    const Vec3 d { along.x / l, along.y / l, along.z / l };

    return Ray { Vec3 { x - back * d.x, y - back * d.y, z - back * d.z }, d };
}

// *hits is how many of the rays meet the surface.
void
expectSameHits(gpu::GpuRuntime& vk,
               const Prescription& lens,
               int index,
               const std::vector<Ray>& cpuRays,
               int* hits)
{
    *hits = 0;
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
    std::vector<gpu::GpuOpticsRay> gpuRays;
    for (const Ray& ray : cpuRays) {
        gpu::GpuOpticsRay g;
        g.position[0] = ray.position.x;
        g.position[1] = ray.position.y;
        g.position[2] = ray.position.z;
        g.direction[0] = ray.direction.x;
        g.direction[1] = ray.direction.y;
        g.direction[2] = ray.direction.z;
        gpuRays.push_back(g);
    }
    std::vector<gpu::GpuOpticsHit> gpuHits;
    std::string error;
    ASSERT_TRUE(gpu::intersectLensSurface(vk, job, index, gpuRays, &gpuHits, &error)) << error;
    ASSERT_EQ(gpuHits.size(), cpuRays.size());
    for (std::size_t i = 0; i < cpuRays.size(); ++i) {
        SurfaceHit cpu;
        const bool hit = system.intersect(index, cpuRays[i], &cpu);
        const std::string where = "surface " + std::to_string(index) + " ray " + std::to_string(i);
        ASSERT_EQ(gpuHits[i].valid, hit) << where;
        if (!hit) {
            continue;
        }
        ++*hits;
        const double cpuPosition[3] = { cpu.position.x, cpu.position.y, cpu.position.z };
        const double cpuNormal[3] = { cpu.normal.x, cpu.normal.y, cpu.normal.z };
        for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(gpuHits[i].position[k], cpuPosition[k], 1e-6) << where;
            EXPECT_NEAR(gpuHits[i].normal[k], cpuNormal[k], 1e-6) << where;
        }
    }
}
#endif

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
    const std::vector<SurfaceLayout> layout = lens.layout();
    for (int index : { 1, 2, 3, 4 }) {
        std::vector<Ray> rays;
        const Vec3 directions[] = { { 0., 0., 1. }, { 0.1, -0.05, 1. }, { -0.2, 0.15, 1. }, { 0.05, 0.1, -1. } };
        for (const Vec3& d : directions) {
            const double z = layout[index].vertexZ + (d.z > 0. ? -2. : 2.);
            for (double y = -18.; y <= 18.; y += 3.) {
                for (double x = -18.; x <= 18.; x += 3.) {
                    rays.push_back(rayThrough(x, y, z, d, 0.));
                }
            }
        }
        int hits = 0;
        expectSameHits(vk, lens, index, rays, &hits);
        EXPECT_GT(hits, 300) << index;
    }
#endif
}

// Tilted rays cross the vertex planes of these surfaces past the edge of their conics.
TEST(OpticsTraceGpu, DeepSurfaceHitsMatchTheCpu)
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
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 3., 20.));
    Surface asphere = surface(SurfaceType::EvenAsphere, 8.89, 9., 10.26, 1.5);
    asphere.conic = -0.47832;
    asphere.coefficients = { 0., 9.5239e-06, -6.2835e-08, 2.4304e-09, -4.1669e-11 };
    lens.surfaces.push_back(asphere);
    Surface biconic = surface(SurfaceType::Biconic, 8.9, 9., 10.);
    biconic.conic = -0.45;
    biconic.curvatureX = 1. / 9.5;
    biconic.conicX = -0.4;
    lens.surfaces.push_back(biconic);
    Surface toroid = surface(SurfaceType::Toroidal, 10., 9., 8., 1.5);
    toroid.rotationRadius = 12.;
    lens.surfaces.push_back(toroid);
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 0., 20.));
    const std::vector<SurfaceLayout> layout = lens.layout();
    for (int index : { 1, 2, 3 }) {
        std::vector<Ray> rays;
        const Vec3 directions[] = { { 0.9, 0.1, 1. }, { -0.6, 0.7, 1. }, { 0.3, -1., 1. }, { 0.8, 0.3, -1. } };
        for (const Vec3& d : directions) {
            for (double z : { -4., 0.5, 4. }) {
                for (double y = -7.; y <= 7.; y += 1.) {
                    for (double x = -7.; x <= 7.; x += 1.) {
                        rays.push_back(rayThrough(x, y, layout[index].vertexZ + z, d, 6.));
                    }
                }
            }
        }
        int hits = 0;
        expectSameHits(vk, lens, index, rays, &hits);
        EXPECT_GT(hits, 1000) << index;
    }
#endif
}
