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

#ifndef Engine_Geo_ParticleGpuProfile_h
#define Engine_Geo_ParticleGpuProfile_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <chrono>
#include <cstdint>

NATRON_NAMESPACE_ENTER

/**
 * @brief The host-device traffic of a ParticleGpuState. Upload covers the initial upload and the
 * births appended, readback the final readback. readbackMs is the sum of its three parts: the count
 * sync each readback starts with (which syncCountsCalls and syncCountsMs also count), the download
 * of the live columns, and building the output detail on the host. birthUploads counts the
 * transfers of born particles: one per append, or one for every append of a staged batch.
 **/
struct ParticleGpuTransferProfile {
    std::uint64_t uploadBytes = 0;
    double uploadMs = 0.;
    std::uint64_t birthUploads = 0;
    std::uint64_t readbackBytes = 0;
    double readbackMs = 0.;
    double readbackSyncMs = 0.;
    double readbackDmaMs = 0.;
    double readbackBuildMs = 0.;
    std::uint64_t syncCountsCalls = 0;
    double syncCountsMs = 0.;

    void add(const ParticleGpuTransferProfile& other)
    {
        uploadBytes += other.uploadBytes;
        uploadMs += other.uploadMs;
        birthUploads += other.birthUploads;
        readbackBytes += other.readbackBytes;
        readbackMs += other.readbackMs;
        readbackSyncMs += other.readbackSyncMs;
        readbackDmaMs += other.readbackDmaMs;
        readbackBuildMs += other.readbackBuildMs;
        syncCountsCalls += other.syncCountsCalls;
        syncCountsMs += other.syncCountsMs;
    }
};

/**
 * @brief Where the time of one solved particle frame went. A frame solved on the CPU fills only
 * its identity, live, births and totalMs.
 **/
struct ParticleSolveProfile {
    int frame = 0;
    int view = 0;
    bool gpu = false;
    std::uint64_t live = 0;
    std::uint64_t births = 0;
    int substeps = 0;
    ParticleGpuTransferProfile transfers;
    std::uint64_t submits = 0;
    // The times the host blocked on the device's submitted work, and how long it did.
    std::uint64_t waits = 0;
    double waitMs = 0.;
    // The rebases that let the next frame go on from the particles on the device, which wait on
    // the device on their own, apart from waits, and how long they took.
    std::uint64_t rebases = 0;
    double rebaseMs = 0.;
    // Time the emitters took to give birth on the host.
    double birthCpuMs = 0.;
    // The batches the frame's births were given in, all of its substeps' together: 1 or 0.
    std::uint64_t birthBatches = 0;
    // The births the device placed and wrote itself, out of births.
    std::uint64_t gpuBirths = 0;
    // The birth tables uploaded for them, which the emitters keep while their sources stay.
    std::uint64_t birthTableUploads = 0;
    double recordMs = 0.;
    double totalMs = 0.;
    bool residentHit = false;
};

inline double
particleProfileMsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_ParticleGpuProfile_h
