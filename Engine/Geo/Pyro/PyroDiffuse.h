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

#ifndef Engine_Geo_Pyro_PyroDiffuse_h
#define Engine_Geo_Pyro_PyroDiffuse_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Pyro/PyroPressureGpu.h"
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * One backward Euler step of dv/dt = k laplacian v per listed component. Only voxels whose +x, +y
 * and +z neighbours are active are solved, as PyroMultigrid::build() needs those neighbours; the
 * others keep their values, and no flux crosses the edge of the solved set. A stencil leaves its
 * closed voxels out of the solved set too, read once before the first field diffuses.
 */

struct PyroDiffuseField {
    // A scalar field, or a vector field diffused per component; a missing one is left alone.
    std::string name;
    // k, in world units squared per second.
    double rate = 0.;
};

struct PyroDiffuseSettings {
    std::vector<PyroDiffuseField> fields;
    // Per solve, relative to the largest magnitude of the values solved for.
    double tolerance = 1e-5;
    int maxIterations = 50;
    PyroStencilSettings stencil;
};

/**
 * @brief The rate whose diffusion spreads a field by the standard deviation @p perSecond over a
 * second. Diffusion at rate k adds 2 k dt to the variance of each axis, hence half the square.
 **/
double pyroDiffusionForBlur(double perSecond);

/**
 * @brief Throws std::invalid_argument for an empty or velocity name, a negative or non-finite rate,
 * a tolerance that is not finite and positive, or fewer than one iteration.
 **/
void pyroValidateDiffuse(const PyroDiffuseSettings& settings);

/** @brief Names the listed fields @p field lacks and a stencil it cannot use, empty when there are none. */
std::string pyroDiffuseNote(const SparseTileField& field,
                            const PyroDiffuseSettings& settings);

/**
 * @brief The hierarchy the pass solves on, kept from one call to the next while the active tiles,
 * the stencil's open voxels and the GPU device stay the same. Its GPU buffers go back to the pool they came from, so call
 * releaseGpu() before the runtime it was last used on is recreated or destroyed. mutex guards the
 * rest: pyroApplyDiffuseGpu(), releaseGpu() and PyroDiffuseStep take it, and a caller passing
 * multigrid to pyroApplyDiffuse() must hold it.
 **/
struct PyroDiffuseCache {
    std::mutex mutex;
    PyroMultigrid multigrid;
#ifdef NATRON_HAVE_GPU
    PyroPressureSolverGpu solver;
    std::uint64_t preparedTopology = 0;
    const gpu::GpuRuntime* preparedRuntime = nullptr;
    std::uint64_t preparedGeneration = 0;
    // Per voxel, 1 where the stencil was open; empty without a stencil.
    std::vector<std::uint8_t> preparedOpen;
    bool prepared = false;

    void releaseGpu();

    /** @brief releaseGpu() unless another thread holds mutex; returns whether it released. */
    bool releaseGpuIfIdle();

private:
    void releaseGpuLocked();
#endif
};

/**
 * @brief Runs the pass over @p dt and returns pyroDiffuseNote() of @p field. @p stats, when set,
 * receives the most iterations and the largest residual of the solves, converged only when each one is.
 * Polls @p aborted on the calling thread between and inside the solves, and once it returns true
 * stops with the field part diffused.
 **/
std::string pyroApplyDiffuse(SparseTileField& field,
                             double dt,
                             const PyroDiffuseSettings& settings,
                             PyroMultigrid& multigrid,
                             PyroSolveStats* stats = nullptr,
                             const std::function<bool()>& aborted = std::function<bool()>());

#ifdef NATRON_HAVE_GPU
/**
 * @brief pyroApplyDiffuse() on @p device, the upload of @p field. It flushes @p recorder before
 * the solves, which submit on their own, and leaves the last writes of a vector field recorded.
 * Once @p aborted returns true it stops, failing with GpuStatus::aborted set.
 **/
gpu::GpuStatus pyroApplyDiffuseGpu(PyroMicrosolverGpu& recorder,
                                   const SparseTileField& field,
                                   SparseTileFieldGpu& device,
                                   double dt,
                                   const PyroDiffuseSettings& settings,
                                   PyroDiffuseCache& cache,
                                   PyroSolveStats* stats = nullptr,
                                   const std::function<bool()>& aborted = std::function<bool()>());
#endif

class PyroDiffuseStep : public PyroMicrosolverStep {
public:
    /**
     * @brief Throws std::invalid_argument as pyroValidateDiffuse(). Without @p cache the step keeps
     * its own, so a hierarchy lasts only as long as the step.
     **/
    explicit PyroDiffuseStep(PyroDiffuseSettings settings,
                             std::shared_ptr<PyroDiffuseCache> cache = std::shared_ptr<PyroDiffuseCache>());

    const PyroDiffuseSettings& settings() const { return _settings; }

    std::string note(const SparseTileField& field) const override;

    bool gpuRuns(std::string* why) const override;

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& sub) const override;

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const override;
#endif

private:
    PyroDiffuseSettings _settings;
    std::shared_ptr<PyroDiffuseCache> _cache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroDiffuse_h
