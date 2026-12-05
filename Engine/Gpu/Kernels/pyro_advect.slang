import sparse_tiles;

// Field and velocity advection on a sparse tile field: the twin of Engine/Geo/Pyro/PyroAdvect.cpp,
// which records these passes, operation for operation in float where the CPU works in double.
//
// One thread per voxel of the advected lattice: the scalar lattice, or the face lattice of one
// velocity component. Positions are traced in scalar index space (scalar voxel centres on
// integers), which keeps float precision away from the origin. Every channel of a batch shares the
// voxel's traces.
//
// - pyro_advect_trace: the semi-Lagrangian value, into `advectDst` at the out layout when
//   writeFinal is set, else into the planar work layout (channel c at c * lattice voxels) with
//   the traced-back position in advectBack;
// - pyro_advect_maccormack: with the semi-Lagrangian values in advectAux0 and their positions in
//   advectBack, the corrected and limited result;
// - pyro_advect_bfecc_error: with the semi-Lagrangian values in advectAux0, the source corrected
//   by half the round-trip error, into the work layout;
// - pyro_advect_bfecc_final: the corrected source in advectAux0 advected along advectBack,
//   limited against the source and reverting to the semi-Lagrangian values in advectAux1.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kAdvectThreads = 64u;
static const uint kAdvectTileVoxels = 512u;
static const int kAdvectTileDim = 8;
// SparseTileField.cpp's stencil tile limit.
static const float kAdvectStencilTileLimit = 268435488.0;
static const float kAdvectUnlimitedSteps = 2147483520.0;
// Words per row of the channel table: source component, source stride, background bits, out
// component, out stride. A component is an offset into its buffer plus the channel's component.
static const uint kAdvectChannelWords = 5u;

static const uint kTraceForwardEuler = 0u;
static const uint kTraceAverageOfTwo = 1u;
static const uint kTraceExplicitMidpoint = 2u;
static const uint kTraceRungeKutta3 = 3u;
static const uint kTraceRungeKutta4 = 4u;

static const uint kClampNone = 0u;
static const uint kClampClamp = 1u;

// PyroAdvectParams in PyroAdvect.cpp; scalars only, so the C++ mirror needs no padding.
struct PyroAdvectParams {
    uint latticeTileCount;
    uint velocityTileCount;
    // Floats per component in advectVelocity, which holds x, then y, then z.
    uint velocityPlane;
    uint channelCount;
    uint groupsX;
    uint traceMethod;
    uint useCfl;
    // 0 for no limit.
    uint maxSteps;
    uint clampMode;
    uint writeFinal;
    // The axis of the velocity component advected, or -1 for cell-centred fields.
    int latticeAxis;
    float dt;
    float invVoxelSize;
    float velocityScale;
    // The advected lattice's voxel in scalar voxels.
    float latticeScale;
    float cfl;
    float blend;
    float velocityBackgroundX;
    float velocityBackgroundY;
    float velocityBackgroundZ;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> advectLatticeCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> advectLatticeNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<int> advectVelocityCoords;
[[vk::binding(3, 0)]] StructuredBuffer<int> advectVelocityNeighbours;
[[vk::binding(4, 0)]] StructuredBuffer<float> advectVelocity;
[[vk::binding(5, 0)]] StructuredBuffer<uint> advectChannels;
[[vk::binding(6, 0)]] StructuredBuffer<float> advectSource;
[[vk::binding(7, 0)]] StructuredBuffer<float> advectAux0;
[[vk::binding(8, 0)]] StructuredBuffer<float> advectAux1;
[[vk::binding(9, 0)]] RWStructuredBuffer<float> advectDst;
// Per voxel, the lattice position pyro_advect_trace traced back to, for the corrections to reuse.
[[vk::binding(10, 0)]] RWStructuredBuffer<float> advectBack;
[[vk::push_constant]] ConstantBuffer<PyroAdvectParams> advectParams;

uint advectVoxel(uint3 gid, uint3 lid)
{
    return (gid.y * advectParams.groupsX + gid.x) * kAdvectThreads + lid.x;
}

uint advectPlane()
{
    return advectParams.latticeTileCount * kAdvectTileVoxels;
}

SparseTileLattice advectLattice()
{
    SparseTileLattice l = { advectLatticeCoords, advectLatticeNeighbours, advectParams.latticeTileCount };
    return l;
}

float advectBackground(uint c)
{
    return asfloat(advectChannels[c * kAdvectChannelWords + 2u]);
}

SparseTileChannel advectSourceChannel(uint c)
{
    const uint row = c * kAdvectChannelWords;
    SparseTileChannel ch = { advectSource, advectChannels[row + 1u], advectChannels[row], asfloat(advectChannels[row + 2u]) };
    return ch;
}

uint advectSourceAt(uint c, uint at)
{
    const uint row = c * kAdvectChannelWords;
    return at * advectChannels[row + 1u] + advectChannels[row];
}

uint advectOutAt(uint c, uint at)
{
    const uint row = c * kAdvectChannelWords;
    return at * advectChannels[row + 4u] + advectChannels[row + 3u];
}

uint advectWorkAt(uint c, uint at)
{
    return c * advectPlane() + at;
}

// The scalar index position of the lattice voxel at slot `slot`, offset `off`.
float3 advectVoxelPosition(uint slot, uint off)
{
    const int3 tile = sparseTileCoordOf(advectLattice(), slot);
    const int3 local = int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    const int3 ijk = tile * kAdvectTileDim + local;
    const float s = advectParams.latticeScale;
    float3 p = (float3(ijk) + 0.5) * s - 0.5;
    if (advectParams.latticeAxis >= 0)
        p[advectParams.latticeAxis] -= 0.5 * s;
    return p;
}

float3 advectToLattice(float3 p)
{
    float3 q = (p + 0.5) / advectParams.latticeScale - 0.5;
    if (advectParams.latticeAxis >= 0)
        q[advectParams.latticeAxis] += 0.5;
    return q;
}

// The velocity at a scalar index position, in scalar voxels per unit time.
float3 advectRate(float3 p)
{
    SparseTileLattice vl = { advectVelocityCoords, advectVelocityNeighbours, advectParams.velocityTileCount };
    const float3 background = float3(advectParams.velocityBackgroundX, advectParams.velocityBackgroundY,
                                     advectParams.velocityBackgroundZ);
    const float3 q = (p + 0.5) / advectParams.velocityScale - 0.5;
    float3 r;
    for (int a = 0; a < 3; ++a) {
        SparseTileChannel ch = { advectVelocity, 1u, uint(a) * advectParams.velocityPlane, background[a] };
        float3 face = q;
        face[a] += 0.5;
        r[a] = sparseTileSample(vl, ch, face, false) * advectParams.invVoxelSize;
    }
    return r;
}

uint advectStepCount(float3 rate, float dt)
{
    if (advectParams.useCfl == 0u)
        return 1u;
    const float travel = length(rate) * abs(dt) / (advectParams.cfl * advectParams.latticeScale);
    if (!(travel > 1.0) || isinf(travel))
        return 1u;
    const float cap = advectParams.maxSteps > 0u ? float(advectParams.maxSteps) : kAdvectUnlimitedSteps;
    return uint(min(ceil(travel), cap));
}

// Integrates dp/dt = rate(p) from `start` over `dt`, which is negative for a back-trace. The
// trace stops at the start of a step that reads a non-finite velocity.
float3 advectTrace(float3 start, float dt)
{
    float3 k1 = advectRate(start);
    const uint steps = advectStepCount(k1, dt);
    const float tau = dt / float(steps);
    float3 p = start;
    for (uint n = 0u; n < steps; ++n) {
        if (n > 0u)
            k1 = advectRate(p);
        const uint method = advectParams.traceMethod;
        float3 next;
        if (method == kTraceForwardEuler) {
            next = p + tau * k1;
        } else if (method == kTraceAverageOfTwo) {
            const float3 k2 = advectRate(p + tau * k1);
            next = p + (0.5 * tau) * (k1 + k2);
        } else if (method == kTraceExplicitMidpoint) {
            const float3 k2 = advectRate(p + (0.5 * tau) * k1);
            next = p + tau * k2;
        } else if (method == kTraceRungeKutta3) {
            const float3 k2 = advectRate(p + (0.5 * tau) * k1);
            const float3 k3 = advectRate(p + (0.75 * tau) * k2);
            next = p + tau * (2.0 * k1 + 3.0 * k2 + 4.0 * k3) / 9.0;
        } else {
            const float3 k2 = advectRate(p + (0.5 * tau) * k1);
            const float3 k3 = advectRate(p + (0.5 * tau) * k2);
            const float3 k4 = advectRate(p + tau * k3);
            next = p + tau * (k1 + 2.0 * k2 + 2.0 * k3 + k4) / 6.0;
        }
        if (any(isnan(next)) || any(isinf(next)))
            break;
        p = next;
    }
    return p;
}

float3 advectBackAt(uint at)
{
    return float3(advectBack[3u * at], advectBack[3u * at + 1u], advectBack[3u * at + 2u]);
}

// The trilinear stencil at a lattice position, shared by every channel of the voxel.
struct AdvectTaps {
    bool valid;
    int3 local;
    SparseTileStencil stencil;
};

AdvectTaps advectTaps(float3 q)
{
    AdvectTaps t;
    t.valid = false;
    t.local = int3(0, 0, 0);
    if (advectParams.latticeTileCount == 0u)
        return t;
    const float3 fl = floor(q);
    const float3 tile = floor(fl / float(kAdvectTileDim));
    if (!(abs(tile.x) <= kAdvectStencilTileLimit) || !(abs(tile.y) <= kAdvectStencilTileLimit)
        || !(abs(tile.z) <= kAdvectStencilTileLimit))
        return t;
    t.local = int3(fl - tile * float(kAdvectTileDim));
    t.stencil = sparseTileStencil(advectLattice(), int3(int(tile.x), int(tile.y), int(tile.z)), t.local, 2);
    t.valid = true;
    return t;
}

// The extremes of the source values trilinear interpolation reads at the stencil: the range
// semi-Lagrangian advection can produce there.
float2 advectRange(AdvectTaps t, SparseTileChannel ch)
{
    if (!t.valid)
        return float2(ch.background, ch.background);
    float lo = sparseTileTap(t.stencil, ch, t.local);
    float hi = lo;
    for (int x = 0; x < 2; ++x) {
        for (int y = 0; y < 2; ++y) {
            for (int z = 0; z < 2; ++z) {
                const float v = sparseTileTap(t.stencil, ch, t.local + int3(x, y, z));
                lo = min(lo, v);
                hi = max(hi, v);
            }
        }
    }
    return float2(lo, hi);
}

float advectLimit(float c, float semiLagrangian, float2 range)
{
    const uint mode = advectParams.clampMode;
    if (mode == kClampNone)
        return c;
    const float lo = range.x;
    const float hi = range.y;
    const float w = min(advectParams.blend, 0.5) * (hi - lo);
    if (mode == kClampClamp) {
        if (!(w > 0.0))
            return min(max(c, lo), hi);
        const float upper = hi - w;
        if (c > upper)
            return upper + w * (1.0 - exp(-(c - upper) / w));
        const float lower = lo + w;
        if (c < lower)
            return lower - w * (1.0 - exp(-(lower - c) / w));
        return c;
    }
    const float d = min(c - lo, hi - c);
    if (!(d >= 0.0))
        return semiLagrangian;
    if (!(w > 0.0) || d >= w)
        return c;
    const float x = d / w;
    const float t = 1.0 - x * x * (3.0 - 2.0 * x);
    return c + (semiLagrangian - c) * t;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void pyro_advect_trace(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint at = advectVoxel(gid, lid);
    if (at >= advectPlane())
        return;
    const float3 q = advectToLattice(advectTrace(advectVoxelPosition(at >> 9u, at & 511u), -advectParams.dt));
    if (advectParams.writeFinal == 0u) {
        advectBack[3u * at] = q.x;
        advectBack[3u * at + 1u] = q.y;
        advectBack[3u * at + 2u] = q.z;
    }
    const SparseTileLattice lattice = advectLattice();
    for (uint c = 0u; c < advectParams.channelCount; ++c) {
        const float v = sparseTileSample(lattice, advectSourceChannel(c), q, false);
        advectDst[advectParams.writeFinal != 0u ? advectOutAt(c, at) : advectWorkAt(c, at)] = v;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void pyro_advect_maccormack(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint at = advectVoxel(gid, lid);
    if (at >= advectPlane())
        return;
    const float3 back = advectBackAt(at);
    const float3 forth = advectToLattice(advectTrace(advectVoxelPosition(at >> 9u, at & 511u), advectParams.dt));
    const AdvectTaps taps = advectTaps(back);
    const SparseTileLattice lattice = advectLattice();
    for (uint c = 0u; c < advectParams.channelCount; ++c) {
        const SparseTileChannel hatChannel = { advectAux0, 1u, c * advectPlane(), advectBackground(c) };
        const float hat = advectAux0[advectWorkAt(c, at)];
        const float returned = sparseTileSample(lattice, hatChannel, forth, false);
        const float corrected = hat + 0.5 * (advectSource[advectSourceAt(c, at)] - returned);
        advectDst[advectOutAt(c, at)] = advectLimit(corrected, hat, advectRange(taps, advectSourceChannel(c)));
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void pyro_advect_bfecc_error(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint at = advectVoxel(gid, lid);
    if (at >= advectPlane())
        return;
    const float3 forth = advectToLattice(advectTrace(advectVoxelPosition(at >> 9u, at & 511u), advectParams.dt));
    const SparseTileLattice lattice = advectLattice();
    for (uint c = 0u; c < advectParams.channelCount; ++c) {
        const SparseTileChannel hatChannel = { advectAux0, 1u, c * advectPlane(), advectBackground(c) };
        const float source = advectSource[advectSourceAt(c, at)];
        const float returned = sparseTileSample(lattice, hatChannel, forth, false);
        advectDst[advectWorkAt(c, at)] = source + 0.5 * (source - returned);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void pyro_advect_bfecc_final(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint at = advectVoxel(gid, lid);
    if (at >= advectPlane())
        return;
    const float3 back = advectBackAt(at);
    const AdvectTaps taps = advectTaps(back);
    const SparseTileLattice lattice = advectLattice();
    for (uint c = 0u; c < advectParams.channelCount; ++c) {
        const SparseTileChannel tildeChannel = { advectAux0, 1u, c * advectPlane(), advectBackground(c) };
        const float corrected = sparseTileSample(lattice, tildeChannel, back, false);
        const float hat = advectAux1[advectWorkAt(c, at)];
        advectDst[advectOutAt(c, at)] = advectLimit(corrected, hat, advectRange(taps, advectSourceChannel(c)));
    }
}
