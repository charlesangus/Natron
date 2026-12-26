#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Filter/LensTable.h"

namespace gpu {

class GpuRuntime;

// lensdelta.slang's push constants.
struct GpuLensEntriesPush {
    uint32_t entries = 0;
    uint32_t raysPerEntry = 0;
    float narrowed = 1.f;
    uint32_t phase = 0;
    uint32_t pass = 0;
    uint32_t meshN = 0;
    uint32_t vertices = 0;
    uint32_t upperVertices = 0;
    uint32_t chunk = 1;
    uint32_t wanted = 0;
    uint32_t packedVertices = 0;
};
static_assert(sizeof(GpuLensEntriesPush) == 44);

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

// A Natron::LensTrace::LensGridTracer on the device, in single precision: traces both grids of every task
// that has a base ray as differences from it, measures what the entry's kernel is fitted from, and searches
// out its rim outline and spot mesh. The rays stay on the device. A task whose chief ray the build found
// but could not record is left to the build. Builds the kernels it needs first, which takes long enough
// that a caller with something better to do asks lensEntriesReady(). False with *error set when no task
// has a base ray, when the pupil terms carry a phase image, when the meshes have no middle row, when the
// device cannot (a failed allocation or submission), or with cancelled() true.
bool makeLensEntries(GpuRuntime& runtime,
                     const Natron::LensTrace::LensGridJob& job,
                     std::vector<Natron::LensTrace::LensGridPoint>* points,
                     std::string* error,
                     const std::function<bool()>& cancelled = {});

// Whether makeLensEntries()'s kernels are built on the runtime's device. The first call for a device
// starts building them on a thread of its own, which keeps hold until it is done with the runtime; a
// device that cannot build them is not asked again.
bool lensEntriesReady(GpuRuntime& runtime,
                      std::shared_ptr<void> hold);

// Waits for the build lensEntriesReady() started on the runtime's device, if it still runs. False when it
// outlasts the timeout.
bool waitForLensEntries(const GpuRuntime& runtime,
                        std::chrono::milliseconds timeout);

// As waitForLensEntries(), after telling the build to end with the kernel it is on.
bool stopLensEntriesBuild(const GpuRuntime& runtime,
                          std::chrono::milliseconds timeout);

// Whether traceLensGrids() can run on the runtime's device: the kernels trace in double precision.
bool lensGridsSupported(const GpuRuntime& runtime);

// A LensGridTracer in double precision, in batches of tasks, which the build uses only when a test makes
// it: the chief-ray solves, both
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
