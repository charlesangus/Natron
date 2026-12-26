#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Filter/LensTable.h"

namespace gpu {

class GpuRuntime;

// lenstable.slang's push constants.
struct GpuLensTablePush {
    uint32_t surfaces = 0;
    uint32_t wavelengths = 0;
    uint32_t iorOffset = 0;
    uint32_t taskCount = 0;
    uint32_t grid = 0;
    // Whether every row of the grids is traced, for tasks that are not mirror symmetric.
    uint32_t fullRows = 0;
};
static_assert(sizeof(GpuLensTablePush) == 24);

// opticsIntersect.slang's push constants.
struct GpuOpticsIntersectPush {
    uint32_t surfaces = 0;
    uint32_t wavelengths = 0;
    uint32_t iorOffset = 0;
    uint32_t rayCount = 0;
    uint32_t surface = 0;
    uint32_t pad = 0;
};
static_assert(sizeof(GpuOpticsIntersectPush) == 24);

struct GpuOpticsRay {
    double position[3] = { 0., 0., 0. };
    double direction[3] = { 0., 0., 1. };
};

struct GpuOpticsHit {
    bool valid = false;
    double position[3] = { 0., 0., 0. };
    // Unit length, facing the ray.
    double normal[3] = { 0., 0., 1. };
};

// Whether traceLensGrids() can run on the runtime's device: the kernels trace in double precision.
bool lensGridsSupported(const GpuRuntime& runtime);

// A Natron::LensTrace::LensGridTracer on the device, in batches of tasks: the chief-ray solves, both
// grids and the fine window are traced there; the build mirrors, sums and fits the rays it reads back.
// False with *error set when the device cannot (no double precision, a failed allocation or
// submission), or with cancelled() true.
bool traceLensGrids(GpuRuntime& runtime,
                    const Natron::LensTrace::LensGridJob& job,
                    std::vector<Natron::LensTrace::LensGridPoint>* points,
                    std::string* error,
                    const std::function<bool()>& cancelled = {});

// opticsTrace.slang's opticsIntersect() of surface of job's lens for each ray, the device twin of
// Optics::TraceSystem::intersect; only the lens, its indices and imagePlaneZ of job are read. False
// with *error set when the device cannot.
bool intersectLensSurface(GpuRuntime& runtime,
                          const Natron::LensTrace::LensGridJob& job,
                          int surface,
                          const std::vector<GpuOpticsRay>& rays,
                          std::vector<GpuOpticsHit>* hits,
                          std::string* error);

} // namespace gpu
