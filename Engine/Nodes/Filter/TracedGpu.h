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

#ifndef Engine_Nodes_Filter_TracedGpu_h
#define Engine_Nodes_Filter_TracedGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "Engine/Nodes/Filter/BokehKernel.h"

NATRON_NAMESPACE_ENTER

// The host's half of zdefocus_traced.slang's kernel build: its slice record, work buffer layout and
// push constants, mirrored word for word.
namespace TracedGpu {
const uint32_t kSlRadiusX = 0;
const uint32_t kSlRadiusY = 1;
const uint32_t kSlCharacter = 2;
const uint32_t kSlSoftness = 3;
const uint32_t kSlInfX = 4;
const uint32_t kSlInfY = 5;
const uint32_t kSlCapX = 6;
const uint32_t kSlCapY = 7;
const uint32_t kSlFlags = 8;
const uint32_t kSlBlades = 9;
const uint32_t kSlRoundness = 10;
const uint32_t kSlApothem = 11;
const uint32_t kSlInner = 12;
const uint32_t kSlDiscMix = 13;
const uint32_t kSlHoleRadius = 14;
const uint32_t kSlRingInner = 15;
const uint32_t kSlRingOuter = 16;
const uint32_t kSlRingBrightness = 17;
const uint32_t kSlSpherical = 18;
const uint32_t kSlGaussScale = 19;
const uint32_t kSlBlocked = 20;
const uint32_t kSlMapRead = 21;
const uint32_t kSlMapOffset = 22;
const uint32_t kSlFilterShape = 23;
const uint32_t kSlFilterSize = 24;
const uint32_t kSlFilterParallax = 25;
const uint32_t kSlFilterSoftness = 26;
const uint32_t kSlFilterImage = 27;
const uint32_t kSlFilterWidth = 28;
const uint32_t kSlFilterHeight = 29;
const uint32_t kSlMids = 32;
const uint32_t kMaxBlades = 16;
const uint32_t kSliceWords = kSlMids + 2 * kMaxBlades;

const uint32_t kSlBeyondFocus = 1;
const uint32_t kSlFlip = 2;
const uint32_t kSlPolygon = 4;
const uint32_t kSlHole = 8;
const uint32_t kSlRing = 16;
const uint32_t kSlTexture = 32;
const uint32_t kSlGaussian = 64;
const uint32_t kSlHost = 128;
const uint32_t kSlFilterAtStop = 256;

// A slot is this header, [haloX, haloY, centreX, centreY, loX, hiX, loY, hiY], then the weights
// row by row from the lowest offsets; haloX -1 leaves the kernel to the host.
const uint32_t kSlotHeader = 8;
// TracedParams::flags: build only the kernels the cell mask marks; the spot mesh sums and splat take
// their kernels from zdefocus_traced_list's list at listOffset, listStride workgroups along y.
const uint32_t kSkipCells = 1;
const uint32_t kListed = 2;
const uint32_t kBuildThreads = 256;
const uint32_t kMapFloats = BokehApertureMap::kSize * BokehApertureMap::kSize;

const uint32_t kMeshTile = 16;
const uint32_t kMeshMax = 41;
const uint32_t kMeshParts = ((kMeshMax - 1) * (kMeshMax - 1) + 15) / 16;
const uint32_t kMeshHeaderFloats = 8;
const uint32_t kMeshPartFloats = 8;

// What a slice's kernels share: the iris, the traced settings but each kernel's field and chief
// slope, and the radii.
struct Slice {
    BokehShapeParams iris;
    BokehTracedParams traced;
    double radiusX = 16.;
    double radiusY = 16.;
};

// Where a slice's data sits in the work buffer: the record at 0, then the iris map's four planes,
// the front filter's image, the cell mask, the slots, the spot mesh's scratch, and the list of the
// kernels drawn, its count then an index per kernel.
struct Layout {
    uint32_t mapOffset = 0;
    uint32_t imageOffset = 0;
    uint32_t maskOffset = 0;
    uint32_t slotOffset = 0;
    uint32_t slotStride = 0;
    uint32_t meshOffset = 0;
    uint32_t listOffset = 0;
    uint32_t words = 0;
};

Layout layout(const Slice& slice, size_t count, uint32_t slotStride);

// Writes the slice's record, iris map and filter image into work, which holds layout.words.
void packSlice(const Slice& slice, const Layout& layout, std::vector<uint32_t>* work);

// Whether the device leaves the kernels of iris to the host, as packSlice() marks with kSlHost.
bool hostBuilds(const BokehShapeParams& iris);

// The zdefocus_traced_mesh_splat workgroups a kernel of halo hx x hy needs; a dispatch with fewer
// leaves larger mesh kernels to the host.
uint32_t meshTiles(int hx, int hy);

// zdefocus_traced.slang's push constants.
struct TracedParams {
    uint32_t count = 0;
    uint32_t tableBase = 0;
    uint32_t slice = 0;
    uint32_t flags = 0;
    uint32_t sliceOffset = 0;
    uint32_t maskOffset = 0;
    uint32_t slotOffset = 0;
    uint32_t slotStride = 0;
    uint32_t cellColumns = 0;
    uint32_t cellRows = 0;
    uint32_t groups = 0;
    uint32_t groupMask = 0;
    uint32_t tileOffset = 0;
    uint32_t tileColumns = 0;
    uint32_t tileRows = 0;
    uint32_t tile = 0;
    uint32_t rangeOffset = 0;
    int32_t x1 = 0;
    int32_t x2 = 0;
    int32_t y1 = 0;
    int32_t y2 = 0;
    int32_t iBase = 0;
    int32_t jBase = 0;
    uint32_t meshOffset = 0;
    uint32_t meshTiles = 0;
    uint32_t listOffset = 0;
    uint32_t listStride = 0;
    uint32_t padding0 = 0;
};
static_assert(sizeof(TracedParams) == 112, "TracedParams mirrors the kernel's push constants");

// zdefocus_round.slang: a run slot is appendLensRunTable()'s entry, [first run's word, run count,
// centreX, centreY, loX, hiX, loY, hiY], then 4-word runs [dy, dx0, length, weight bits]. A count of
// kRunsLeftToHost marks a kernel the device did not round.
const uint32_t kRunHeader = 8;
const uint32_t kRunsLeftToHost = 0xFFFFFFFFu;
const uint32_t kRoundThreads = 256;
// RoundParams::flags: round only the kernels the cell mask marks; pass the weights unrounded, as
// ZDefocus::exactTracedRuns() asks; write each kernel's BokehTracedChoice, as two words at
// choiceOffset + 2 * k, where tests compare it with BokehKernel::tracedChoice().
const uint32_t kRoundSkipCells = 1;
const uint32_t kRoundExact = 2;
const uint32_t kRoundChoice = 4;

// The run slot that holds every run a kernel slot of slotStride floats can give.
uint32_t runStride(uint32_t slotStride);

// zdefocus_round.slang's push constants. The kernel's workgroups are (1, count).
struct RoundParams {
    uint32_t count = 0;
    uint32_t flags = 0;
    uint32_t slice = 0;
    uint32_t maskOffset = 0;
    uint32_t slotOffset = 0;
    uint32_t slotStride = 0;
    uint32_t runOffset = 0;
    uint32_t runStride = 0;
    int32_t capX = 0;
    int32_t capY = 0;
    uint32_t levels = BokehKernel::kTextureLevels;
    uint32_t choiceOffset = 0;
};
static_assert(sizeof(RoundParams) == 48, "RoundParams mirrors the kernel's push constants");

// A run slot read back: its runs, and the centre and bounds as appendLensRunTable() stores them.
struct SlotRuns {
    bool leftToHost = false;
    std::vector<BokehRun> runs;
    float centreX = 0.f;
    float centreY = 0.f;
    int loX = 0;
    int hiX = 0;
    int loY = 0;
    int hiY = 0;
};

// The run slot at word runSlot of words; false when it does not fit in wordCount words.
bool readSlotRuns(const uint32_t* words, size_t wordCount, uint32_t runSlot, SlotRuns* out);
} // namespace TracedGpu

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_TracedGpu_h
