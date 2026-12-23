// ParticleInteract (Engine/Nodes/Particles/ParticleInteract.cpp) on particles held in device word columns:
// column c of element e is data[c * stride + e], floats as their bits. InteractGpuParams in
// ParticleInteract.cpp mirrors InteractParams.
//
// The particles that interact are numbered in point order across every chunk, as the CPU numbers
// them, and binned in a hash grid with cells as wide as the widest interaction. Each one sums its
// neighbours alone, cell by cell in the CPU's order of the 27 cells and by ascending number within
// a cell, so the result is the same on every run.
//
// Each per-particle and per-slot array has a buffer of its own, so that none is larger than one
// word per particle and a state split into chunks for the device's buffer range still fits.
// Every entry point binds all of them, so one binding list serves them all.

import particleselect;

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
// Word 0 is the live element count.
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> program;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> staticScales;
// The pscale per point of the uploaded detail, indexed by the origin column, when pscale is not resident.
[[vk::binding(4, 0)]] RWStructuredBuffer<float> staticSizes;
// Per participant.
[[vk::binding(5, 0)]] RWStructuredBuffer<float> partX;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> partY;
[[vk::binding(7, 0)]] RWStructuredBuffer<float> partZ;
[[vk::binding(8, 0)]] RWStructuredBuffer<float> partSize;
[[vk::binding(9, 0)]] RWStructuredBuffer<float> partWeight;
[[vk::binding(10, 0)]] RWStructuredBuffer<uint> keyLow;
[[vk::binding(11, 0)]] RWStructuredBuffer<uint> keyHigh;
// The participants by slot as binned, then by slot and ascending number.
[[vk::binding(12, 0)]] RWStructuredBuffer<uint> binned;
[[vk::binding(13, 0)]] RWStructuredBuffer<uint> sorted;
// Per slot, its participant count, which binning takes back to 0.
[[vk::binding(14, 0)]] RWStructuredBuffer<uint> slotCounts;
// Per element over every chunk, 1 for a participant.
[[vk::binding(15, 0)]] RWStructuredBuffer<uint> flags;
// Per slot, its start within its scan block.
[[vk::binding(16, 0)]] RWStructuredBuffer<uint> slotStarts;
// Per element over every chunk, its participant number within its scan block.
[[vk::binding(17, 0)]] RWStructuredBuffer<uint> ranks;
// kCtlWords control words, then the slot scan blocks' starts, then the element scan blocks' starts.
[[vk::binding(18, 0)]] RWStructuredBuffer<uint> control;

struct InteractParams
{
    uint first;
    uint bound;
    uint stride;
    // The number over every chunk of the chunk's element 0: the bounds of the chunks before it.
    uint base;
    uint options;
    uint colP;
    uint colForce;
    uint colMass;
    uint colScale;
    uint colOrigin;
    uint colPscale;
    uint tokens;
    // The sum of the chunks' bounds, which bounds the participants.
    uint total;
    // The slot count less one, a power of two less one.
    uint slotMask;
    // For the scans: the values scanned, where in control the block sums go, the blocks, and the
    // control word that takes the total.
    uint count;
    uint sumsOffset;
    uint blocks;
    uint ctlIndex;
    float radius;
    float separation;
    float attraction;
    // The outer reach of an interaction before pscale: attractionRadius with attraction, else radius.
    float reach;
};
[[vk::push_constant]] ConstantBuffer<InteractParams> params;

static const uint kMetaCount = 0;

static const uint kHasMass = 1u;
static const uint kPscaleColumn = 16u;
static const uint kPscaleInt = 32u;
static const uint kPscaleStatic = 64u;
static const uint kAttracts = 128u;

static const uint kCtlLargestSize = 0;
static const uint kCtlParticipants = 1;
static const uint kCtlBinned = 2;
static const uint kCtlWords = 4;

static const uint kScanBlock = 256;
static const uint kCoordinateMask = 0x1FFFFFu;
// Far inside the int range, so a cell coordinate plus or minus one stays an int.
static const float kCoordinateLimit = 1073741824.0;

groupshared uint scanShared[kScanBlock];

uint slotBlocksOffset()
{
    return kCtlWords;
}

uint elementBlocksOffset()
{
    return kCtlWords + (params.slotMask + 1u) / kScanBlock;
}

uint loadData(uint column, uint e)
{
    return data[column * params.stride + e];
}

float loadFloat(uint column, uint e)
{
    return asfloat(loadData(column, e));
}

// The cell width: the reach times the largest participant size; 0 when no grid is built.
float cellSize()
{
    const float size = params.reach * asfloat(control[kCtlLargestSize]);
    return size > 0.0 && !isinf(size) ? size : 0.0;
}

// The cell coordinate along one axis, as GeoHashGrid takes it before masking.
int cellCoordinate(float p, float inverse)
{
    return int(clamp(floor(p * inverse), -kCoordinateLimit, kCoordinateLimit));
}

// The 21 low bits of each coordinate, as GeoHashGrid's cell keys keep them, in two words.
uint2 packKey(uint x, uint y, uint z)
{
    x &= kCoordinateMask;
    y &= kCoordinateMask;
    z &= kCoordinateMask;
    return uint2(x | (y << 21), (y >> 11) | (z << 10));
}

uint3 unpackKey(uint2 key)
{
    return uint3(key.x & kCoordinateMask, (key.x >> 21) | ((key.y & 0x3FFu) << 11), key.y >> 10);
}

uint2 keyOf(uint i)
{
    return uint2(keyLow[i], keyHigh[i]);
}

uint slotOf(uint2 key)
{
    uint h = key.x ^ (key.y * 0x9E3779B1u);
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h & params.slotMask;
}

uint slotBegin(uint slot)
{
    if (slot > params.slotMask)
        return control[kCtlBinned];
    return slotStarts[slot] + control[slotBlocksOffset() + slot / kScanBlock];
}

uint participantOf(uint g)
{
    return ranks[g] + control[elementBlocksOffset() + g / kScanBlock];
}

// The pscale factor of element e, 1 without pscale.
float sizeOf(uint e)
{
    if ((params.options & kPscaleColumn) != 0u)
    {
        const uint word = loadData(params.colPscale, e);
        return (params.options & kPscaleInt) != 0u ? float(asint(word)) : asfloat(word);
    }
    if ((params.options & kPscaleStatic) != 0u)
        return staticSizes[loadData(params.colOrigin, e)];
    return 1.0;
}

// Whether element e interacts: selected, a mass above 0, a finite position and a finite pscale of
// 0 or more.
bool interacts(uint e, out float size)
{
    size = 0.0;
    if (e >= meta[kMetaCount])
        return false;
    if (!particleSelected(data, program, params.stride, params.colOrigin, params.tokens, e))
        return false;
    if ((params.options & kHasMass) != 0u && !(loadFloat(params.colMass, e) > 0.0))
        return false;
    const float3 p = float3(loadFloat(params.colP, e), loadFloat(params.colP + 1, e), loadFloat(params.colP + 2, e));
    if (any(isinf(p)) || any(isnan(p)))
        return false;
    const float s = sizeOf(e);
    if (!(s >= 0.0) || isinf(s))
        return false;
    // -0 would order above every positive size as bits.
    size = s > 0.0 ? s : 0.0;
    return true;
}

// The participant flag of every element of the chunk, and the largest participant size.
[shader("compute")]
[numthreads(64, 1, 1)]
void particleinteract_classify(uint3 tid : SV_DispatchThreadID)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound)
        return;
    float size;
    const bool takes = interacts(e, size);
    flags[params.base + e] = takes ? 1u : 0u;
    if (takes)
        InterlockedMax(control[kCtlLargestSize], asuint(size));
}

// Inclusive Hillis-Steele scan of scanShared over the group; every thread must call it.
void scanGroup(uint lane)
{
    GroupMemoryBarrierWithGroupSync();
    for (uint offset = 1; offset < kScanBlock; offset <<= 1)
    {
        const uint add = lane >= offset ? scanShared[lane - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        scanShared[lane] += add;
        GroupMemoryBarrierWithGroupSync();
    }
}

// Per block of kScanBlock values, each value's exclusive prefix within the block into results,
// and the block's total into control at sumsOffset. params.first is a multiple of kScanBlock.
void scanBlocks(RWStructuredBuffer<uint> values, RWStructuredBuffer<uint> results, uint i, uint lane)
{
    const uint value = i < params.count ? values[i] : 0u;
    scanShared[lane] = value;
    scanGroup(lane);
    if (i < params.count)
        results[i] = scanShared[lane] - value;
    const uint block = i / kScanBlock;
    if (lane == kScanBlock - 1 && block < params.blocks)
        control[params.sumsOffset + block] = scanShared[lane];
}

[shader("compute")]
[numthreads(256, 1, 1)]
void particleinteract_scan_flags(uint3 tid : SV_DispatchThreadID, uint3 lid : SV_GroupThreadID)
{
    scanBlocks(flags, ranks, params.first + tid.x, lid.x);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void particleinteract_scan_slots(uint3 tid : SV_DispatchThreadID, uint3 lid : SV_GroupThreadID)
{
    scanBlocks(slotCounts, slotStarts, params.first + tid.x, lid.x);
}

// One group: turns the block totals at sumsOffset into the values before each block, and writes
// the grand total into control word ctlIndex.
[shader("compute")]
[numthreads(256, 1, 1)]
void particleinteract_scan_sums(uint3 lid : SV_GroupThreadID)
{
    const uint lane = lid.x;
    const uint blocks = params.blocks;
    const uint per = (blocks + kScanBlock - 1) / kScanBlock;
    const uint begin = min(lane * per, blocks);
    const uint end = min(begin + per, blocks);

    uint total = 0;
    for (uint b = begin; b < end; ++b)
        total += control[params.sumsOffset + b];
    scanShared[lane] = total;
    scanGroup(lane);

    uint running = scanShared[lane] - total;
    for (uint b = begin; b < end; ++b)
    {
        const uint sum = control[params.sumsOffset + b];
        control[params.sumsOffset + b] = running;
        running += sum;
    }
    if (lane == kScanBlock - 1)
        control[params.ctlIndex] = scanShared[lane];
}

// Writes each participant of the chunk at its number, with its cell, and counts it in its slot.
[shader("compute")]
[numthreads(64, 1, 1)]
void particleinteract_place(uint3 tid : SV_DispatchThreadID)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound)
        return;
    const uint g = params.base + e;
    if (flags[g] == 0u)
        return;
    const float cell = cellSize();
    if (!(cell > 0.0))
        return;
    const float inverse = 1.0 / cell;
    const uint i = participantOf(g);
    float size;
    interacts(e, size);
    const float x = loadFloat(params.colP, e);
    const float y = loadFloat(params.colP + 1, e);
    const float z = loadFloat(params.colP + 2, e);
    const uint2 key = packKey(uint(cellCoordinate(x, inverse)), uint(cellCoordinate(y, inverse)), uint(cellCoordinate(z, inverse)));
    partX[i] = x;
    partY[i] = y;
    partZ[i] = z;
    partSize[i] = size;
    partWeight[i] = particleScale(data, staticScales, params.stride, params.colOrigin, params.options, params.colScale, e);
    keyLow[i] = key.x;
    keyHigh[i] = key.y;
    InterlockedAdd(slotCounts[slotOf(key)], 1u);
}

// Puts each participant in its slot's range of binned, in no particular order within the slot.
[shader("compute")]
[numthreads(64, 1, 1)]
void particleinteract_bin(uint3 tid : SV_DispatchThreadID)
{
    const uint i = params.first + tid.x;
    if (i >= params.count || i >= control[kCtlParticipants] || !(cellSize() > 0.0))
        return;
    const uint slot = slotOf(keyOf(i));
    uint left;
    InterlockedAdd(slotCounts[slot], 0xFFFFFFFFu, left);
    binned[slotBegin(slot) + left - 1u] = i;
}

// Sorts every slot's range of binned by participant number into sorted: each entry's place is
// the number of smaller ones in its slot.
[shader("compute")]
[numthreads(64, 1, 1)]
void particleinteract_sort(uint3 tid : SV_DispatchThreadID)
{
    const uint p = params.first + tid.x;
    if (p >= params.count || p >= control[kCtlParticipants] || !(cellSize() > 0.0))
        return;
    const uint i = binned[p];
    const uint slot = slotOf(keyOf(i));
    const uint begin = slotBegin(slot);
    const uint end = slotBegin(slot + 1u);
    uint rank = 0;
    for (uint q = begin; q < end; ++q)
        rank += binned[q] < i ? 1u : 0u;
    sorted[begin + rank] = i;
}

// 64-bit words as (low, high) pairs, for ParticleInteract.cpp's mix().
uint2 add64(uint2 a, uint2 b)
{
    const uint low = a.x + b.x;
    return uint2(low, a.y + b.y + (low < a.x ? 1u : 0u));
}

uint2 shiftRight64(uint2 a, uint n)
{
    return uint2((a.x >> n) | (a.y << (32u - n)), a.y >> n);
}

uint2 multiply32(uint a, uint b)
{
    const uint a0 = a & 0xFFFFu;
    const uint a1 = a >> 16;
    const uint b0 = b & 0xFFFFu;
    const uint b1 = b >> 16;
    const uint p00 = a0 * b0;
    const uint p01 = a0 * b1;
    const uint p10 = a1 * b0;
    const uint p11 = a1 * b1;
    const uint middle = (p00 >> 16) + (p01 & 0xFFFFu) + (p10 & 0xFFFFu);
    return uint2((p00 & 0xFFFFu) | (middle << 16), p11 + (p01 >> 16) + (p10 >> 16) + (middle >> 16));
}

uint2 multiply64(uint2 a, uint2 b)
{
    uint2 r = multiply32(a.x, b.x);
    r.y += a.x * b.y + a.y * b.x;
    return r;
}

uint2 mix(uint2 x)
{
    x = add64(x, uint2(0x7f4a7c15u, 0x9e3779b9u));
    x = multiply64(x ^ shiftRight64(x, 30u), uint2(0x1ce4e5b9u, 0xbf58476du));
    x = multiply64(x ^ shiftRight64(x, 27u), uint2(0x133111ebu, 0x94d049bbu));
    return x ^ shiftRight64(x, 31u);
}

// ParticleInteract.cpp's coincidentDirection(): the parting direction of two participants at the same place.
float3 coincidentDirection(uint self, uint other)
{
    const uint lo = min(self, other);
    const uint hi = max(self, other);
    uint2 state = mix(uint2(hi, lo));
    float u[3];
    for (uint c = 0; c < 3; ++c)
    {
        state = mix(state);
        // (state >> 11) / 2^53 from its top 24 bits and the 29 below them.
        const float top = float(state.y >> 8) * (1.0 / 16777216.0);
        const float rest = float(((state.y & 0xFFu) << 21) | (state.x >> 11)) * (1.0 / 16777216.0) * (1.0 / 536870912.0);
        u[c] = 2.0 * (top + rest) - 1.0;
    }
    float3 v = float3(u[0], u[1], u[2]);
    float len = sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!(len > 1e-6))
    {
        v = float3(1.0, 0.0, 0.0);
        len = 1.0;
    }
    const float sign = self == lo ? -1.0 : 1.0;
    return v * (sign / len);
}

// Adds the interaction force on each participant of the chunk to its force, from the neighbours
// in the 27 cells around its own.
[shader("compute")]
[numthreads(64, 1, 1)]
void particleinteract_gather(uint3 tid : SV_DispatchThreadID)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound)
        return;
    const uint g = params.base + e;
    if (flags[g] == 0u || !(cellSize() > 0.0))
        return;
    const uint i = participantOf(g);
    const float xi = partX[i];
    const float yi = partY[i];
    const float zi = partZ[i];
    const float si = partSize[i];
    const float wi = partWeight[i];
    const uint3 cell = unpackKey(keyOf(i));
    const bool attracts = (params.options & kAttracts) != 0u;
    float sum[3] = { 0.0, 0.0, 0.0 };
    for (int dx = -1; dx <= 1; ++dx)
    {
        for (int dy = -1; dy <= 1; ++dy)
        {
            for (int dz = -1; dz <= 1; ++dz)
            {
                const uint2 key = packKey(cell.x + uint(dx), cell.y + uint(dy), cell.z + uint(dz));
                const uint slot = slotOf(key);
                const uint end = slotBegin(slot + 1u);
                for (uint q = slotBegin(slot); q < end; ++q)
                {
                    const uint j = sorted[q];
                    if (j == i || keyLow[j] != key.x || keyHigh[j] != key.y)
                        continue;
                    const float dxv = xi - partX[j];
                    const float dyv = yi - partY[j];
                    const float dzv = zi - partZ[j];
                    const float s = 0.5 * (si + partSize[j]);
                    const float outer = params.reach * s;
                    const float squared = dxv * dxv + dyv * dyv + dzv * dzv;
                    if (!(squared < outer * outer))
                        continue;
                    const float radius = params.radius * s;
                    const float dist = sqrt(squared);
                    float magnitude;
                    if (dist < radius)
                    {
                        magnitude = params.separation * (1.0 - dist / radius);
                    }
                    else if (attracts && outer > radius)
                    {
                        const float t = (dist - radius) / (outer - radius);
                        magnitude = -params.attraction * (1.0 - abs(2.0 * t - 1.0));
                    }
                    else
                    {
                        continue;
                    }
                    magnitude *= 0.5 * (wi + partWeight[j]);
                    // Scaling d itself keeps the two forces of a pair exact negatives.
                    if (dist > 0.0)
                    {
                        const float along = magnitude / dist;
                        sum[0] += along * dxv;
                        sum[1] += along * dyv;
                        sum[2] += along * dzv;
                    }
                    else
                    {
                        const float3 n = coincidentDirection(i, j);
                        sum[0] += magnitude * n.x;
                        sum[1] += magnitude * n.y;
                        sum[2] += magnitude * n.z;
                    }
                }
            }
        }
    }
    for (uint c = 0; c < 3; ++c)
    {
        const uint at = (params.colForce + c) * params.stride + e;
        data[at] = asuint(asfloat(data[at]) + sum[c]);
    }
}
