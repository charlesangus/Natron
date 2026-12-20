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
#include <memory>
#include <mutex>
#include <string>
#include <vector>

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
 * The diffusion pass: each listed field, a scalar or each component of a vector such as Cd, takes
 * one backward Euler step of dv/dt = k laplacian v over dt, solving (1 - dt k laplacian) v' = v by
 * multigrid-preconditioned CG on the voxels whose +x, +y and +z neighbours are active, with no flux
 * through the edge of that set; other voxels keep their values. Away from that edge one step adds
 * 2 k dt to the variance of each axis, whatever dt, so a blur of standard deviation s per second is
 * the diffusion k = s^2 / 2.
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
};

/** @brief The rate whose diffusion spreads a field by the standard deviation @p perSecond each second. */
double pyroDiffusionForBlur(double perSecond);

/**
 * @brief Throws std::invalid_argument for an empty or velocity name, a negative or non-finite rate,
 * a tolerance that is not finite and positive, or fewer than one iteration.
 **/
void pyroValidateDiffuse(const PyroDiffuseSettings& settings);

/** @brief Names the listed fields @p field lacks, empty when it has them all. */
std::string pyroDiffuseNote(const SparseTileField& field,
                            const PyroDiffuseSettings& settings);

/**
 * @brief The hierarchy the pass solves on, kept from one call to the next while the active tiles
 * stay the same. Calls sharing one are serialized by its mutex. Release the GPU copy before the
 * runtime it was prepared on goes.
 **/
struct PyroDiffuseCache {
    std::mutex mutex;
    PyroMultigrid multigrid;
#ifdef NATRON_HAVE_GPU
    PyroPressureSolverGpu solver;
    std::uint64_t preparedTopology = 0;
    bool prepared = false;

    void releaseGpu();
#endif
};

/**
 * @brief Runs the pass over @p dt and returns pyroDiffuseNote() of @p field. @p stats, when set,
 * receives the most iterations and the largest residual of the solves, converged only when each one is.
 **/
std::string pyroApplyDiffuse(SparseTileField& field,
                             double dt,
                             const PyroDiffuseSettings& settings,
                             PyroMultigrid& multigrid,
                             PyroSolveStats* stats = nullptr);

#ifdef NATRON_HAVE_GPU
/**
 * @brief pyroApplyDiffuse() on @p device, the upload of @p field. It flushes @p recorder before
 * the solves, which submit on their own, and leaves the last writes of a vector field recorded.
 **/
gpu::GpuStatus pyroApplyDiffuseGpu(PyroMicrosolverGpu& recorder,
                                   const SparseTileField& field,
                                   SparseTileFieldGpu& device,
                                   double dt,
                                   const PyroDiffuseSettings& settings,
                                   PyroDiffuseCache& cache,
                                   PyroSolveStats* stats = nullptr);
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

    /** @brief pyroDiffuseNote() of @p field. */
    std::string note(const SparseTileField& field) const;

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
