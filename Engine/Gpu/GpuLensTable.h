#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Filter/LensStageLog.h"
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
    uint32_t places = 0;
    uint32_t rowPlaces = 0;
    uint32_t fieldSide = 0;
    uint32_t firstItem = 0;
    uint32_t items = 0;
    uint32_t firstEntry = 0;
    uint32_t outVertices = 0;
    uint32_t finish = 0;
    float tail = 0.f;
};
static_assert(sizeof(GpuLensEntriesPush) == 80);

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

// What makeLensEntries() asked of the device, added to what it holds.
struct GpuLensEntriesUse : Natron::LensTrace::LensDeviceUse {
    uint64_t bytesRead = 0;
};

// A Natron::LensTrace::LensGridTracer on the device, in single precision: traces both grids of every task
// that has a base ray as differences from it, measures what the entry's kernel is fitted from, and searches
// out its rim outline and spot mesh. Wherever all the light around an entry is then at hand, it also extends
// the entry's mesh and finds its reach. The rays stay on the device, and the meshes come back packed. A task
// whose chief ray the build found but could not record is left to the build. A call before the
// kernels are built waits for them, so a caller that must not wait asks lensEntriesReady(). False with *error set when no task
// has a base ray, when the pupil terms carry a phase image, when the meshes have no middle row or more
// vertices than a high-quality table's, when the device cannot (a failed allocation or submission), or with
// cancelled() true.
bool makeLensEntries(GpuRuntime& runtime,
                     const Natron::LensTrace::LensGridJob& job,
                     std::vector<Natron::LensTrace::LensGridPoint>* points,
                     std::string* error,
                     const std::function<bool()>& cancelled = {},
                     GpuLensEntriesUse* use = nullptr);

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

// Whether intersectLensSurface() can run on the runtime's device, which takes double precision.
bool lensGridsSupported(const GpuRuntime& runtime);

// The query pools makeLensEntries() has made and not yet let go of, over every device.
int lensQueryPoolsForTests();

// opticsTrace.slang's opticsIntersect() of surface of job's lens for each ray, the device twin of
// Optics::TraceSystem::intersect; only the lens and its indices of job are read. False
// with *error set when the device cannot.
bool intersectLensSurface(GpuRuntime& runtime,
                          const Natron::LensTrace::LensGridJob& job,
                          int surface,
                          const std::vector<GpuOpticsRay>& rays,
                          std::vector<GpuOpticsHit>* hits,
                          std::string* error);

} // namespace gpu
