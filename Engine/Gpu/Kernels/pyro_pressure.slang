// The pressure solve of PyroPressure.cpp on the GPU: the multigrid V-cycle's smoother, residual,
// restriction and prolongation, the CG vector updates and reductions, the mean removal of floating
// regions, and the right-hand side, velocity update and divergence measure of the projection.
// PyroPressureGpu.cpp records the passes.
//
// Every entry shares one binding list, as the reflection of the module's globals gives it. A level's
// tables live in one int buffer of T tiles: 27 T neighbour slots, 3 T tile coordinates, T parent
// slots, 8 T child slots, T has-fluid flags, then 128 T words of cell types, four bytes per word.
//
// The CG scalars live in `pyroControl`, so a run of iterations needs no host round trip: kernels
// recorded with guard set return at once after a scalar step cleared the active word, which is how
// a break of the CPU loop takes effect mid-command-buffer.

import sparse_tiles;

static const uint kPyroThreads = 256u;
static const uint kPyroVoxels = 512u;
static const uint kPyroVacuum = 0u;
static const uint kPyroFluid = 1u;

// pyroControl words; PyroPressureGpu.cpp mirrors them.
static const uint kControlActive = 0u;
static const uint kControlIterations = 1u;
static const uint kControlRz = 2u;
static const uint kControlAlpha = 3u;
static const uint kControlBeta = 4u;
static const uint kControlRemoved = 5u;

static const float kRestrictWeights[4] = { 1.0, 3.0, 3.0, 1.0 };

struct PyroPressureParams {
    // Tiles of the level in pyroLevelA and pyroLevelB.
    uint tiles;
    uint tilesB;
    uint groupsX;
    uint guard;
    uint mode;
    uint colour;
    uint axis;
    uint count;
    uint srcOffset;
    uint dstOffset;
    uint iterations;
    uint maxIterations;
    // pyroWork offset of the floating-region partials and means.
    uint regionBase;
    uint entries;
    uint regions;
    float coupling;
    float diagonalShift;
    float tolerance;
    float hv;
    float hv2;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> pyroLevelA;
[[vk::binding(1, 0)]] StructuredBuffer<float> pyroWeightsA;
[[vk::binding(2, 0)]] StructuredBuffer<int> pyroLevelB;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> pyroU;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> pyroV;
[[vk::binding(5, 0)]] StructuredBuffer<float> pyroA;
[[vk::binding(6, 0)]] StructuredBuffer<float> pyroB;
[[vk::binding(7, 0)]] RWStructuredBuffer<float> pyroWork;
[[vk::binding(8, 0)]] RWStructuredBuffer<uint> pyroControl;
// Per level-0 cell its floating region or -1; then the region count tables (see regionTable*).
[[vk::binding(9, 0)]] StructuredBuffer<int> pyroRegions;
[[vk::push_constant]] ConstantBuffer<PyroPressureParams> pyroParams;

groupshared float pyroShared[kPyroThreads];

uint pyroGroup(uint3 gid)
{
    return gid.y * pyroParams.groupsX + gid.x;
}

uint pyroThread(uint3 gid, uint3 lid)
{
    return pyroGroup(gid) * kPyroThreads + lid.x;
}

bool pyroSkipped()
{
    return pyroParams.guard != 0u && pyroControl[kControlActive] == 0u;
}

uint pyroCells()
{
    return pyroParams.tiles * kPyroVoxels;
}

int3 pyroLocal(uint cell)
{
    const uint v = cell & 511u;
    return int3(int(v >> 6), int((v >> 3) & 7u), int(v & 7u));
}

// ---- Level tables -------------------------------------------------------------------------------

int levelCell(StructuredBuffer<int> level, uint slot, int x, int y, int z)
{
    const int s = level[slot * 27u + uint(sparseTileNeighbourIndex(x >> 3, y >> 3, z >> 3))];
    if (s < 0)
        return -1;
    return s * int(kPyroVoxels) + sparseTileVoxelOffset(x & 7, y & 7, z & 7);
}

int3 levelCoord(StructuredBuffer<int> level, uint tiles, uint slot)
{
    const uint at = 27u * tiles + 3u * slot;
    return int3(level[at], level[at + 1u], level[at + 2u]);
}

int levelParent(StructuredBuffer<int> level, uint tiles, uint slot)
{
    return level[30u * tiles + slot];
}

int levelChild(StructuredBuffer<int> level, uint tiles, uint slot, uint child)
{
    return level[31u * tiles + 8u * slot + child];
}

bool levelTileHasFluid(StructuredBuffer<int> level, uint tiles, uint slot)
{
    return level[39u * tiles + slot] != 0;
}

uint levelType(StructuredBuffer<int> level, uint tiles, uint cell)
{
    const uint word = uint(level[40u * tiles + (cell >> 2)]);
    return (word >> (8u * (cell & 3u))) & 255u;
}

int cellA(uint slot, int3 q)
{
    return levelCell(pyroLevelA, slot, q.x, q.y, q.z);
}

uint typeA(uint cell)
{
    return levelType(pyroLevelA, pyroParams.tiles, cell);
}

bool tileFluidA(uint slot)
{
    return levelTileHasFluid(pyroLevelA, pyroParams.tiles, slot);
}

float weightA(uint axis, uint cell)
{
    return pyroWeightsA[axis * pyroCells() + cell];
}

// ---- Operator -----------------------------------------------------------------------------------

float operatorInput(bool fromU, uint i)
{
    return fromU ? pyroU[i] : pyroA[i];
}

// operatorRow() of PyroPressure.cpp, in the same order of float operations.
void operatorRow(uint slot, int3 q0, uint self, bool fromU, out float diag, out float off)
{
    const float beta = pyroParams.coupling;
    float d = pyroParams.diagonalShift;
    float o = 0.0;
    for (uint a = 0u; a < 3u; ++a) {
        const float lower = weightA(a, self);
        if (lower > 0.0) {
            d += beta * lower;
            int3 q = q0;
            q[a] -= 1;
            const int n = cellA(slot, q);
            if (n >= 0 && typeA(uint(n)) == kPyroFluid)
                o += beta * lower * operatorInput(fromU, uint(n));
        }
        int3 q = q0;
        q[a] += 1;
        const int u = cellA(slot, q);
        if (u >= 0) {
            const float upper = weightA(a, uint(u));
            if (upper > 0.0) {
                d += beta * upper;
                if (typeA(uint(u)) == kPyroFluid)
                    o += beta * upper * operatorInput(fromU, uint(u));
            }
        }
    }
    diag = d;
    off = o;
}

// One colour of a red-black Gauss-Seidel sweep on level A: x in pyroU, b in pyroA. A cell couples
// only to cells of the other colour, so the cells of one colour update independently, as the
// CPU's in-order sweep over them does.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_smooth(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint i = pyroThread(gid, lid);
    if (i >= pyroParams.tiles * 256u)
        return;
    const uint slot = i >> 8;
    if (!tileFluidA(slot))
        return;
    const uint j = i & 255u;
    const int ix = int(j >> 5);
    const int iy = int((j >> 2) & 7u);
    const int iz = int((j & 3u) << 1) + ((ix + iy + int(pyroParams.colour)) & 1);
    const uint self = slot * kPyroVoxels + uint(sparseTileVoxelOffset(ix, iy, iz));
    if (typeA(self) != kPyroFluid)
        return;
    float diag, off;
    operatorRow(slot, int3(ix, iy, iz), self, true, diag, off);
    if (diag > 0.0)
        pyroU[self] = (pyroA[self] + off) / diag;
}

// mode 0: pyroU = pyroB - A pyroA on fluid cells (the residual); mode 1: pyroU = A pyroA. Zero
// elsewhere.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_residual(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint self = pyroThread(gid, lid);
    if (self >= pyroCells())
        return;
    const uint slot = self >> 9;
    if (!tileFluidA(slot) || typeA(self) != kPyroFluid) {
        pyroU[self] = 0.0;
        return;
    }
    float diag, off;
    operatorRow(slot, pyroLocal(self), self, false, diag, off);
    const float ax = diag * pyroA[self] - off;
    pyroU[self] = pyroParams.mode == 1u ? ax : pyroB[self] - ax;
}

// Full weighting from the fine residual in pyroA (level B) to the coarse right-hand side in pyroU
// (level A).
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_restrict(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint self = pyroThread(gid, lid);
    if (self >= pyroCells())
        return;
    const uint slot = self >> 9;
    if (!tileFluidA(slot) || typeA(self) != kPyroFluid) {
        pyroU[self] = 0.0;
        return;
    }
    const int3 c = pyroLocal(self);
    const uint child = uint(((c.x >> 2) << 2) | ((c.y >> 2) << 1) | (c.z >> 2));
    const int fineSlot = levelChild(pyroLevelA, pyroParams.tiles, slot, child);
    if (fineSlot < 0) {
        pyroU[self] = 0.0;
        return;
    }
    const int fx = (2 * c.x) & 7;
    const int fy = (2 * c.y) & 7;
    const int fz = (2 * c.z) & 7;
    float sum = 0.0;
    for (int ox = 0; ox < 4; ++ox) {
        for (int oy = 0; oy < 4; ++oy) {
            const float wxy = kRestrictWeights[ox] * kRestrictWeights[oy];
            for (int oz = 0; oz < 4; ++oz) {
                const int f = levelCell(pyroLevelB, uint(fineSlot), fx - 1 + ox, fy - 1 + oy, fz - 1 + oz);
                if (f >= 0)
                    sum += wxy * kRestrictWeights[oz] * pyroA[uint(f)];
            }
        }
    }
    pyroU[self] = sum * (1.0 / 512.0);
}

// Trilinear interpolation of the coarse correction in pyroA (level B), added to the fine x in pyroU
// (level A).
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_prolong(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint self = pyroThread(gid, lid);
    if (self >= pyroCells())
        return;
    const uint slot = self >> 9;
    if (!tileFluidA(slot) || typeA(self) != kPyroFluid)
        return;
    const int parent = levelParent(pyroLevelA, pyroParams.tiles, slot);
    if (parent < 0)
        return;
    const int3 t = levelCoord(pyroLevelA, pyroParams.tiles, slot);
    const int3 local = pyroLocal(self);
    const int3 c = 4 * (t & 1) + (local >> 1);
    const int3 s = int3((local.x & 1) != 0 ? 1 : -1, (local.y & 1) != 0 ? 1 : -1, (local.z & 1) != 0 ? 1 : -1);
    float sum = 0.0;
    for (int corner = 0; corner < 8; ++corner) {
        const int bx = (corner >> 2) & 1;
        const int by = (corner >> 1) & 1;
        const int bz = corner & 1;
        const int n = levelCell(pyroLevelB, uint(parent), c.x + bx * s.x, c.y + by * s.y, c.z + bz * s.z);
        if (n < 0 || levelType(pyroLevelB, pyroParams.tilesB, uint(n)) != kPyroFluid)
            continue;
        const float w = (bx != 0 ? 0.25 : 0.75) * (by != 0 ? 0.25 : 0.75) * (bz != 0 ? 0.25 : 0.75);
        sum += w * pyroA[uint(n)];
    }
    pyroU[self] += sum;
}

// Element-wise passes over `count` entries. mode 0: x (pyroU) += alpha p (pyroA) and r (pyroV) -=
// alpha Ap (pyroB); mode 1: p (pyroU) = z (pyroA) + beta p; mode 2: pyroU += pyroA; mode 3: pyroU =
// 0 outside the fluid cells of level A; mode 4: pyroU = pyroA on the fluid cells of level A.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_axpy(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint i = pyroThread(gid, lid);
    if (i >= pyroParams.count)
        return;
    if (pyroParams.mode == 0u) {
        const float alpha = asfloat(pyroControl[kControlAlpha]);
        pyroU[i] += alpha * pyroA[i];
        pyroV[i] -= alpha * pyroB[i];
    } else if (pyroParams.mode == 1u) {
        const float beta = asfloat(pyroControl[kControlBeta]);
        pyroU[i] = pyroA[i] + beta * pyroU[i];
    } else if (pyroParams.mode == 2u) {
        pyroU[i] += pyroA[i];
    } else if (pyroParams.mode == 3u) {
        if (typeA(i) != kPyroFluid)
            pyroU[i] = 0.0;
    } else if (typeA(i) == kPyroFluid) {
        pyroU[i] = pyroA[i];
    }
}

// ---- Reductions ---------------------------------------------------------------------------------

float pyroCombine(bool sum, float a, float b)
{
    return sum ? a + b : max(a, b);
}

// Leaves the group's sum or maximum of `value` in pyroShared[0], for thread 0 to read.
void pyroGroupReduce(bool sum, uint t, float value)
{
    pyroShared[t] = value;
    for (uint s = kPyroThreads >> 1; s > 0u; s >>= 1) {
        GroupMemoryBarrierWithGroupSync();
        if (t < s)
            pyroShared[t] = pyroCombine(sum, pyroShared[t], pyroShared[t + s]);
    }
}

float divergenceAt(uint slot, uint self)
{
    const uint cells = pyroCells();
    const int3 q0 = pyroLocal(self);
    float div = 0.0;
    for (uint a = 0u; a < 3u; ++a) {
        int3 q = q0;
        q[a] += 1;
        const uint up = uint(cellA(slot, q));
        div += pyroA[a * cells + up] - pyroA[a * cells + self];
    }
    div /= pyroParams.hv;
    const float removed = (pyroU[self] - pyroV[self]) / pyroParams.hv2;
    return abs(div - pyroB[3u * cells + self] + removed);
}

// One group per tile of level A writes its partial to pyroWork[dstOffset + slot]. mode 0: the dot
// product of pyroA and pyroB; mode 1: max |pyroA| over fluid cells; mode 2: max |div u - goal +
// removed| over fluid cells, from the packed velocity in pyroA, the goals in plane 3 of pyroB and
// the right-hand side before (pyroU) and after (pyroV) the solve's masking and mean removal.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_tile_reduce(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint slot = pyroGroup(gid);
    if (slot >= pyroParams.tiles)
        return;
    const bool sum = pyroParams.mode == 0u;
    float v = 0.0;
    if (tileFluidA(slot)) {
        for (uint k = 0u; k < 2u; ++k) {
            const uint i = slot * kPyroVoxels + k * kPyroThreads + lid.x;
            if (sum) {
                v += pyroA[i] * pyroB[i];
            } else if (typeA(i) == kPyroFluid) {
                v = max(v, pyroParams.mode == 1u ? abs(pyroA[i]) : divergenceAt(slot, i));
            }
        }
    }
    pyroGroupReduce(sum, lid.x, v);
    if (lid.x == 0u)
        pyroWork[pyroParams.dstOffset + slot] = pyroShared[0];
}

// Each group reduces 512 of the `count` partials at srcOffset to one at dstOffset + group; mode 0
// sums, otherwise takes the maximum.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_reduce(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint block = pyroGroup(gid);
    if (block * kPyroVoxels >= pyroParams.count)
        return;
    const bool sum = pyroParams.mode == 0u;
    const uint a = block * kPyroVoxels + lid.x;
    const uint b = a + kPyroThreads;
    const float va = a < pyroParams.count ? pyroWork[pyroParams.srcOffset + a] : 0.0;
    const float vb = b < pyroParams.count ? pyroWork[pyroParams.srcOffset + b] : 0.0;
    pyroGroupReduce(sum, lid.x, pyroCombine(sum, va, vb));
    if (lid.x == 0u)
        pyroWork[pyroParams.dstOffset + block] = pyroShared[0];
}

// The scalar steps of the CG loop, on one thread. mode 0: start a pass with `iterations` done;
// 1: copy pyroWork[srcOffset] to control word dstOffset; 2: alpha from p.Ap, or end the pass;
// 3: end the pass when max |r| is within tolerance; 4: beta and the new r.z.
[shader("compute")]
[numthreads(1, 1, 1)]
void pyro_pressure_scalar(uint3 gid : SV_GroupID)
{
    const uint mode = pyroParams.mode;
    if (mode == 0u) {
        pyroControl[kControlActive] = 1u;
        pyroControl[kControlIterations] = pyroParams.iterations;
        return;
    }
    if (mode == 1u) {
        pyroControl[pyroParams.dstOffset] = asuint(pyroWork[pyroParams.srcOffset]);
        return;
    }
    if (pyroControl[kControlActive] == 0u)
        return;
    const float value = pyroWork[pyroParams.srcOffset];
    if (mode == 2u) {
        const float rz = asfloat(pyroControl[kControlRz]);
        if (pyroControl[kControlIterations] >= pyroParams.maxIterations || !(value > 0.0) || !(rz > 0.0)) {
            pyroControl[kControlActive] = 0u;
            return;
        }
        pyroControl[kControlAlpha] = asuint(rz / value);
        pyroControl[kControlIterations] = pyroControl[kControlIterations] + 1u;
    } else if (mode == 3u) {
        if (value <= pyroParams.tolerance)
            pyroControl[kControlActive] = 0u;
    } else {
        pyroControl[kControlBeta] = asuint(value / asfloat(pyroControl[kControlRz]));
        pyroControl[kControlRz] = asuint(value);
    }
}

// ---- Floating regions ---------------------------------------------------------------------------
//
// After the per-cell regions, pyroRegions holds `entries` (tile, region) pairs, the tiles first and
// then the regions, then regions + 1 offsets into a list of entry indices grouped by region.
// Rounding alone leaves a region sum near 1e-7 of its magnitude, and the net-source test compares
// against 1e-5 of it, so the sums are compensated to stay far below that in float.

uint regionTableBase()
{
    return pyroCells();
}

// Per entry, the compensated sum, magnitude and count of pyroA over the entry's region in its tile.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_region_partials(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint k = pyroThread(gid, lid);
    const uint entries = pyroParams.entries;
    if (k >= entries)
        return;
    const uint base = regionTableBase();
    const uint slot = uint(pyroRegions[base + k]);
    const int region = pyroRegions[base + entries + k];
    float sum = 0.0;
    float sumError = 0.0;
    float magnitude = 0.0;
    float magnitudeError = 0.0;
    float count = 0.0;
    for (uint v = 0u; v < kPyroVoxels; ++v) {
        const uint i = slot * kPyroVoxels + v;
        if (pyroRegions[i] != region)
            continue;
        const float x = pyroA[i];
        const float y = x - sumError;
        const float t = sum + y;
        sumError = (t - sum) - y;
        sum = t;
        const float ya = abs(x) - magnitudeError;
        const float ta = magnitude + ya;
        magnitudeError = (ta - magnitude) - ya;
        magnitude = ta;
        count += 1.0;
    }
    const uint out = pyroParams.regionBase;
    pyroWork[out + k] = sum;
    pyroWork[out + entries + k] = magnitude;
    pyroWork[out + 2u * entries + k] = count;
}

// Per region, its mean into pyroWork after the partials; mode 1 also raises the removed flag when
// the region had a net source.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_region_means(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint r = pyroThread(gid, lid);
    if (r >= pyroParams.regions)
        return;
    const uint entries = pyroParams.entries;
    const uint offsets = regionTableBase() + 2u * entries;
    const uint list = offsets + pyroParams.regions + 1u;
    const uint out = pyroParams.regionBase;
    float sum = 0.0;
    float sumError = 0.0;
    float magnitude = 0.0;
    float magnitudeError = 0.0;
    float count = 0.0;
    for (uint j = uint(pyroRegions[offsets + r]); j < uint(pyroRegions[offsets + r + 1u]); ++j) {
        const uint k = uint(pyroRegions[list + j]);
        const float y = pyroWork[out + k] - sumError;
        const float t = sum + y;
        sumError = (t - sum) - y;
        sum = t;
        const float ya = pyroWork[out + entries + k] - magnitudeError;
        const float ta = magnitude + ya;
        magnitudeError = (ta - magnitude) - ya;
        magnitude = ta;
        count += pyroWork[out + 2u * entries + k];
    }
    pyroWork[out + 3u * entries + r] = sum / count;
    if (pyroParams.mode != 0u && abs(sum) > 1e-5 * magnitude)
        pyroControl[kControlRemoved] = 1u;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_region_subtract(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    if (pyroSkipped())
        return;
    const uint i = pyroThread(gid, lid);
    if (i >= pyroCells())
        return;
    const int r = pyroRegions[i];
    if (r >= 0)
        pyroU[i] -= pyroWork[pyroParams.regionBase + 3u * pyroParams.entries + uint(r)];
}

// ---- Projection ---------------------------------------------------------------------------------

// The right-hand side of the projection on level 0, from the packed velocity in pyroA and the fixed
// fluxes and goals in pyroB: the value into pyroU, and again into pyroV for the solve to mask and
// shift.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_rhs(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint self = pyroThread(gid, lid);
    const uint cells = pyroCells();
    if (self >= cells)
        return;
    if (typeA(self) != kPyroFluid) {
        pyroU[self] = 0.0;
        pyroV[self] = 0.0;
        return;
    }
    const uint slot = self >> 9;
    const int3 q0 = pyroLocal(self);
    float flux = 0.0;
    for (uint a = 0u; a < 3u; ++a) {
        int3 q = q0;
        q[a] += 1;
        const uint up = uint(cellA(slot, q));
        const float fluxUp = weightA(a, up) * pyroA[a * cells + up] + pyroB[a * cells + up];
        const float fluxSelf = weightA(a, self) * pyroA[a * cells + self] + pyroB[a * cells + self];
        flux += fluxUp - fluxSelf;
    }
    const float rhs = pyroParams.hv2 * pyroB[3u * cells + self] - pyroParams.hv * flux;
    pyroU[self] = rhs;
    pyroV[self] = rhs;
}

// The velocity update of one axis in place in pyroU, from the potential in pyroA and that axis's
// fixed flux in pyroB.
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_velocity(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint self = pyroThread(gid, lid);
    const uint cells = pyroCells();
    if (self >= cells)
        return;
    const uint a = pyroParams.axis;
    int3 q = pyroLocal(self);
    q[a] -= 1;
    const int below = cellA(self >> 9, q);
    const uint tm = below >= 0 ? typeA(uint(below)) : kPyroVacuum;
    const uint tc = typeA(self);
    if (tc == kPyroVacuum && tm == kPyroVacuum) {
        // As on the CPU: a closed wall's face between vacuum cells takes the wall's velocity.
        if (weightA(a, self) == 0.0)
            pyroU[self] = pyroB[a * cells + self];
        return;
    }
    const float pc = tc == kPyroFluid ? pyroA[self] : 0.0;
    const float pm = tm == kPyroFluid ? pyroA[uint(below)] : 0.0;
    pyroU[self] = weightA(a, self) * (pyroU[self] - (pc - pm) / pyroParams.hv) + pyroB[a * cells + self];
}

// The reported pressure, phi (pyroA) times 1 / dt (tolerance).
[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_pressure_scale(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint i = pyroThread(gid, lid);
    if (i < pyroParams.count)
        pyroU[i] = pyroA[i] * pyroParams.tolerance;
}
