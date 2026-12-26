import pyro_bound;
import pyro_ease;
import pyro_stencil;
import sparse_tiles;

// Must agree with pyroApplyWind() in Engine/Geo/Pyro/PyroForces.cpp; pyroApplyWindGpu() records one
// dispatch per axis. One thread per face of the axis's velocity lattice, writing
// only its own face; the other components are read from copies taken before the first dispatch, so
// every face sees the velocity as it was before the step.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kWindThreads = 256u;

// WindFlag in PyroForces.cpp.
static const uint kWindControl = 1u << 0;
static const uint kWindControlStep = 1u << 1;
static const uint kWindBound = 1u << 2;
static const uint kWindBoundStep = 1u << 3;
static const uint kWindSnapshot = 1u << 4;
static const uint kWindEqualRates = 1u << 5;
static const uint kWindStencil = 1u << 6;

// PyroWindParams in PyroForces.cpp; 4-byte members only, so the C++ mirror needs no padding. Each
// ramp is offset | (count << 16) into windRamp, count 0 meaning the linear remap.
struct PyroWindParams {
    uint scalarTiles;
    uint velocityTiles;
    uint groupsX;
    uint axis;
    uint flags;
    int boundAxis;
    uint controlRamp;
    uint boundRamp;
    float dt;
    // The velocity voxel in scalar voxels.
    float latticeScale;
    float turnSpeed;
    float joinSpeed;
    float windSpeed;
    // The unit Wind Direction.
    float directionX;
    float directionY;
    float directionZ;
    // The axis's component of the wind velocity.
    float windComponent;
    float controlLow;
    float controlInvRange;
    float controlBackground;
    float boundOrigin;
    float boundVoxelSize;
    float boundLow;
    float boundInvRange;
    // The velocity background, read past the active tiles of the copies.
    float backgroundX;
    float backgroundY;
    float backgroundZ;
    float stencilBackground;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> windCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> windNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<int> windVelocityCoords;
[[vk::binding(3, 0)]] StructuredBuffer<int> windVelocityNeighbours;
[[vk::binding(4, 0)]] StructuredBuffer<float> windControl;
[[vk::binding(5, 0)]] StructuredBuffer<float> windRamp;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> windVelocity;
[[vk::binding(7, 0)]] StructuredBuffer<float> windSnapshotX;
[[vk::binding(8, 0)]] StructuredBuffer<float> windSnapshotY;
[[vk::binding(9, 0)]] StructuredBuffer<float> windSnapshotZ;
[[vk::binding(10, 0)]] StructuredBuffer<float> windStencil;
[[vk::push_constant]] ConstantBuffer<PyroWindParams> windParams;

bool windHas(uint bit)
{
    return (windParams.flags & bit) != 0u;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pyro_wind_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = (gid.y * windParams.groupsX + gid.x) * kWindThreads + lid.x;
    if (voxel >= windParams.velocityTiles * kSparseTileVoxels)
        return;
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    const int3 tile = int3(windVelocityCoords[slot * 3u], windVelocityCoords[slot * 3u + 1u], windVelocityCoords[slot * 3u + 2u]);
    const int3 ijk = tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    const uint a = windParams.axis;
    const float3 e = float3((a == 0u) ? 1.0 : 0.0, (a == 1u) ? 1.0 : 0.0, (a == 2u) ? 1.0 : 0.0);
    const float s = windParams.latticeScale;
    // The face in scalar index space, where the control and the bound are read.
    const float3 p = ((float3(ijk) + 0.5) * s - 0.5) - e * (0.5 * s);

    float w = 1.0;
    // The control, snapshot and stencil bindings are stand-ins when unused, so they are read only behind their flags.
    if (windHas(kWindControl)) {
        const SparseTileLattice lattice = { windCoords, windNeighbours, windParams.scalarTiles };
        const SparseTileChannel control = { windControl, 1u, 0u, windParams.controlBackground };
        w = pyroBoundRemap(windRamp, windParams.controlRamp, windParams.controlLow, windParams.controlInvRange,
                           windHas(kWindControlStep), sparseTileSample(lattice, control, p, false));
    }
    if (windHas(kWindBound)) {
        const int b = windParams.boundAxis;
        const float index = (b == 0) ? p.x : ((b == 1) ? p.y : p.z);
        w *= pyroBoundWeightAtIndex(windRamp, windParams.boundRamp, windParams.boundOrigin, windParams.boundVoxelSize,
                                    windParams.boundLow, windParams.boundInvRange, windHas(kWindBoundStep), index);
    }

    bool open = true;
    if (windHas(kWindStencil)) {
        const SparseTileLattice lattice = { windCoords, windNeighbours, windParams.scalarTiles };
        const SparseTileChannel stencil = { windStencil, 1u, 0u, windParams.stencilBackground };
        open = pyroStencilOpenAt(lattice, stencil, p);
    }

    const float v = windVelocity[voxel];
    const float dt = windParams.dt;
    float result = v;
    if (open && windHas(kWindEqualRates)) {
        result = v + (windParams.windComponent - v) * pyroEase(w * windParams.turnSpeed * dt);
    } else if (open) {
        // The eases rather than e^(-x) themselves, as turn = 1 - easeTurn and join = 1 - easeJoin
        // would round away what pyroEase() keeps.
        const float easeTurn = pyroEase(w * windParams.turnSpeed * dt);
        const float easeJoin = pyroEase(w * windParams.joinSpeed * dt);
        const float along = (a == 0u) ? windParams.directionX : ((a == 1u) ? windParams.directionY : windParams.directionZ);
        float dot = v * along;
        if (windHas(kWindSnapshot)) {
            const SparseTileLattice velocity = { windVelocityCoords, windVelocityNeighbours, windParams.velocityTiles };
            const SparseTileChannel cx = { windSnapshotX, 1u, 0u, windParams.backgroundX };
            const SparseTileChannel cy = { windSnapshotY, 1u, 0u, windParams.backgroundY };
            const SparseTileChannel cz = { windSnapshotZ, 1u, 0u, windParams.backgroundZ };
            // The face in velocity index space; each component lies half a voxel up its own axis.
            const float3 q = float3(ijk) - 0.5 * e;
            const float ux = sparseTileSample(velocity, cx, float3(q.x + 0.5, q.y, q.z), false);
            const float uy = sparseTileSample(velocity, cy, float3(q.x, q.y + 0.5, q.z), false);
            const float uz = sparseTileSample(velocity, cz, float3(q.x, q.y, q.z + 0.5), false);
            dot = ux * windParams.directionX + uy * windParams.directionY + uz * windParams.directionZ;
        }
        result = (v - v * easeTurn) + along * (dot * (easeTurn - easeJoin) + windParams.windSpeed * easeJoin);
    }
    windVelocity[voxel] = result;
}
