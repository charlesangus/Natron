// The per-particle substep of GeoParticles::step (Engine/Geo/GeoParticles.cpp) on particles held in
// device word columns: column c of element e is data[c * stride + e], floats as their bits.
// ParticleGpuStepParams in Engine/Geo/ParticleGpuState.cpp mirrors ParticleParams and the meta words.
//
// Every entry point binds all five buffers, so one binding list serves them all.

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
// kMetaCount: the live elements; kMetaBefore: the live elements before the last compaction;
// kMetaFirstDead: the first element the last compaction removed.
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
// Per element: the exclusive prefix of the kept elements within its block, shifted left by one, and
// whether it is kept in bit 0.
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> flags;
// Per block of kScanBlock elements: its kept count, then the kept elements before it.
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> blockSums;
// The compacted tail, laid out as data, before it is copied back.
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> spare;

struct ParticleParams
{
    uint first;
    // The elements dispatched over, at least the live count.
    uint bound;
    uint stride;
    uint columns;
    uint integrator;
    uint options;
    uint colP;
    uint colV;
    uint colForce;
    uint colMass;
    uint colAge;
    uint colLife;
    uint colDead;
    uint blocks;
    float dt;
    // 0.5 * dt * dt rounded as the CPU rounds it.
    float halfDtSquared;
};
[[vk::push_constant]] ConstantBuffer<ParticleParams> params;

static const uint kMetaCount = 0;
static const uint kMetaBefore = 1;
static const uint kMetaFirstDead = 2;

static const uint kEuler = 0;
static const uint kSymplecticEuler = 1;
static const uint kConstantAcceleration = 2;

static const uint kPlanar = 1u;
static const uint kHasMass = 2u;
static const uint kHasLife = 4u;
static const uint kHasDead = 8u;

static const uint kScanBlock = 256;
static const uint kNone = 0xFFFFFFFFu;

groupshared uint scanShared[kScanBlock];
groupshared uint firstIncomplete;

float loadFloat(uint column, uint e)
{
    return asfloat(data[column * params.stride + e]);
}

void storeFloat(uint column, uint e, float value)
{
    data[column * params.stride + e] = asuint(value);
}

float3 loadFloat3(uint column, uint e)
{
    return float3(loadFloat(column, e), loadFloat(column + 1, e), loadFloat(column + 2, e));
}

void storeFloat3(uint column, uint e, float3 value)
{
    storeFloat(column, e, value.x);
    storeFloat(column + 1, e, value.y);
    storeFloat(column + 2, e, value.z);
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

// Integrate, flatten in the plane, age, mark dead and clear force, then flag whether the element is
// kept. Elements past the live count are flagged dropped, so the scan counts live elements only.
[shader("compute")]
[numthreads(64, 1, 1)]
void particles_step(uint3 tid : SV_DispatchThreadID)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound)
        return;
    if (e >= meta[kMetaCount])
    {
        flags[e] = 0u;
        return;
    }
    const bool planar = (params.options & kPlanar) != 0;
    float3 p = loadFloat3(params.colP, e);
    float3 v = loadFloat3(params.colV, e);
    float3 f = loadFloat3(params.colForce, e);
    if (planar)
        f.z = 0.0;
    const float mass = (params.options & kHasMass) != 0 ? loadFloat(params.colMass, e) : 1.0;
    // A massless point would accelerate without bound; it coasts instead.
    const float3 a = mass > 0.0 ? f / mass : float3(0.0, 0.0, 0.0);
    const float dt = params.dt;
    if (params.integrator == kEuler)
    {
        p += v * dt;
        v += a * dt;
    }
    else if (params.integrator == kConstantAcceleration)
    {
        p += v * dt + a * params.halfDtSquared;
        v += a * dt;
    }
    else
    {
        v += a * dt;
        p += v * dt;
    }
    if (planar)
    {
        p.z = 0.0;
        v.z = 0.0;
    }
    storeFloat3(params.colP, e, p);
    storeFloat3(params.colV, e, v);
    storeFloat3(params.colForce, e, float3(0.0, 0.0, 0.0));

    const float age = loadFloat(params.colAge, e) + dt;
    storeFloat(params.colAge, e, age);
    uint dead = (params.options & kHasDead) != 0 ? data[params.colDead * params.stride + e] : 0u;
    if ((params.options & kHasLife) != 0 && dead == 0u)
    {
        const float life = loadFloat(params.colLife, e);
        if (!(isinf(life) && life > 0.0) && age > life)
        {
            dead = 1u;
            data[params.colDead * params.stride + e] = dead;
        }
    }
    flags[e] = dead == 0u ? 1u : 0u;
}

// Per block of kScanBlock elements, each kept element's rank among the block's kept ones, and the
// block's kept count. params.first is a multiple of kScanBlock, so a group is exactly one block.
[shader("compute")]
[numthreads(256, 1, 1)]
void particles_scan_blocks(uint3 tid : SV_DispatchThreadID, uint3 lid : SV_GroupThreadID)
{
    const uint e = params.first + tid.x;
    const uint lane = lid.x;
    const uint keep = e < params.bound ? (flags[e] & 1u) : 0u;
    scanShared[lane] = keep;
    scanGroup(lane);
    if (e < params.bound)
        flags[e] = ((scanShared[lane] - keep) << 1) | keep;
    const uint block = e / kScanBlock;
    if (lane == kScanBlock - 1 && block < params.blocks)
        blockSums[block] = scanShared[lane];
}

// One group: turns the block counts into the kept elements before each block, finds the first
// element dropped, and moves the live count to the compacted one.
[shader("compute")]
[numthreads(256, 1, 1)]
void particles_scan_sums(uint3 lid : SV_GroupThreadID)
{
    const uint lane = lid.x;
    const uint blocks = params.blocks;
    const uint count = meta[kMetaCount];
    const uint per = (blocks + kScanBlock - 1) / kScanBlock;
    const uint begin = min(lane * per, blocks);
    const uint end = min(begin + per, blocks);
    if (lane == 0)
        firstIncomplete = kNone;

    uint total = 0;
    for (uint b = begin; b < end; ++b)
        total += blockSums[b];
    scanShared[lane] = total;
    scanGroup(lane);

    uint running = scanShared[lane] - total;
    uint incomplete = kNone;
    for (uint b = begin; b < end; ++b)
    {
        const uint sum = blockSums[b];
        const uint start = b * kScanBlock;
        if (incomplete == kNone && start < count && sum < min(kScanBlock, count - start))
            incomplete = b;
        blockSums[b] = running;
        running += sum;
    }
    if (incomplete != kNone)
        InterlockedMin(firstIncomplete, incomplete);
    GroupMemoryBarrierWithGroupSync();

    if (lane == 0)
    {
        uint firstDead = kNone;
        if (firstIncomplete != kNone)
        {
            const uint start = firstIncomplete * kScanBlock;
            const uint stop = min(start + kScanBlock, count);
            for (uint e = start; e < stop; ++e)
            {
                if ((flags[e] & 1u) == 0u)
                {
                    firstDead = e;
                    break;
                }
            }
        }
        meta[kMetaBefore] = count;
        meta[kMetaCount] = scanShared[kScanBlock - 1];
        meta[kMetaFirstDead] = firstDead;
    }
}

// Writes every kept element that moves into spare at its compacted place. Writing into data directly
// would overwrite elements other threads have yet to read.
[shader("compute")]
[numthreads(64, 1, 1)]
void particles_scatter(uint3 tid : SV_DispatchThreadID)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound || meta[kMetaCount] == meta[kMetaBefore])
        return;
    const uint flag = flags[e];
    if ((flag & 1u) == 0u)
        return;
    const uint dst = blockSums[e / kScanBlock] + (flag >> 1);
    if (dst == e)
        return;
    for (uint c = 0; c < params.columns; ++c)
        spare[c * params.stride + dst] = data[c * params.stride + e];
}

// Copies the moved elements, which fill the places from the first dead one to the new count, back.
[shader("compute")]
[numthreads(64, 1, 1)]
void particles_compact(uint3 tid : SV_DispatchThreadID)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound || meta[kMetaCount] == meta[kMetaBefore])
        return;
    if (e < meta[kMetaFirstDead] || e >= meta[kMetaCount])
        return;
    for (uint c = 0; c < params.columns; ++c)
        data[c * params.stride + e] = spare[c * params.stride + e];
}
