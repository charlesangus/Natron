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

} // namespace gpu
