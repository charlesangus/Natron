import sparse_tiles;

// The force passes of Engine/Geo/Pyro/PyroForces.cpp, one dispatch per velocity axis:
// - pyro_forces_apply: buoyancy, density-weighted gravity and wind in one pass (pyroApplyForces);
// - pyro_buoyancy_apply: buoyancy and density-weighted gravity (pyroApplyBuoyancy);
// - pyro_wind_apply: the pull toward the wind (pyroApplyWind);
// - pyro_field_force_apply: one force volume of a side input (pyroApplyFieldForce), dispatched
//   once per volume.
// One thread per face of the axis's velocity lattice; each reads and writes only its own face, so
// the component is updated in place. Positions are taken in scalar index space (scalar voxel
// centres on integers), where the temperature and density are sampled trilinearly.
//
// Groups beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.
// The entries share one layout, as every kernel of a module reflects the module's whole layout.

static const uint kForcesThreads = 256u;

// PyroForcesParams in PyroForces.cpp; scalars only, so the C++ mirror needs no padding.
struct PyroForcesParams {
    uint scalarTiles;
    uint velocityTiles;
    uint groupsX;
    uint axis;
    uint useTemperature;
    // In pyro_field_force_apply: the force acts in proportion to the density.
    uint useDensity;
    // With an empty Density Range: the remapped density is 1 at or above densityLow, else 0.
    uint densityStep;
    uint rampCount;
    uint useWind;
    float dt;
    // The velocity voxel in scalar voxels.
    float latticeScale;
    // buoyancyScale * g * (reference - ambient) / ambient.
    float buoyancy;
    // The axis's component of the unit gravity direction.
    float gravityComponent;
    // gravityScale * g.
    float gravity;
    float densityLow;
    float densityInvRange;
    float terminalVelocity;
    float windComponent;
    float windWeight;
    float temperatureBackground;
    float densityBackground;
    uint volumeTiles;
    uint volumeStride;
    uint volumeComponent;
    float volumeBackground;
    float volumeScale;
    // The volume's index position of scalar index position p: p * volumeIndexScale + volumeOffset.
    float volumeIndexScale;
    float volumeOffsetX;
    float volumeOffsetY;
    float volumeOffsetZ;
};

[[vk::binding(0, 0)]] StructuredBuffer<int> forcesCoords;
[[vk::binding(1, 0)]] StructuredBuffer<int> forcesNeighbours;
[[vk::binding(2, 0)]] StructuredBuffer<int> forcesVelocityCoords;
[[vk::binding(3, 0)]] StructuredBuffer<float> forcesTemperature;
[[vk::binding(4, 0)]] StructuredBuffer<float> forcesDensity;
[[vk::binding(5, 0)]] StructuredBuffer<float> forcesRamp;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> forcesVelocity;
[[vk::binding(7, 0)]] StructuredBuffer<int> forcesVolumeCoords;
[[vk::binding(8, 0)]] StructuredBuffer<int> forcesVolumeNeighbours;
[[vk::binding(9, 0)]] StructuredBuffer<float> forcesVolume;
[[vk::push_constant]] ConstantBuffer<PyroForcesParams> forcesParams;

// The helpers keep to one return each: lavapipe miscompiles early returns in inlined functions.

float forcesRampAt(float t)
{
    const uint n = forcesParams.rampCount;
    float r = 1.0;
    if (n == 1u) {
        r = forcesRamp[0];
    } else if (n > 1u) {
        const float x = clamp(t, 0.0, 1.0) * float(n - 1u);
        const uint i0 = min(uint(floor(x)), n - 2u);
        const float f = x - float(i0);
        r = forcesRamp[i0] * (1.0 - f) + forcesRamp[i0 + 1u] * f;
    }
    return r;
}

float forcesRemapDensity(float d)
{
    float r = clamp((d - forcesParams.densityLow) * forcesParams.densityInvRange, 0.0, 1.0);
    if (forcesParams.densityStep != 0u)
        r = d >= forcesParams.densityLow ? 1.0 : 0.0;
    return r;
}

// The scalar index position of the face stored at velocity voxel `voxel` of the dispatched axis.
float3 forcesFacePosition(uint voxel)
{
    const uint slot = voxel / kSparseTileVoxels;
    const uint off = voxel % kSparseTileVoxels;
    const int3 tile = int3(forcesVelocityCoords[slot * 3u], forcesVelocityCoords[slot * 3u + 1u],
                           forcesVelocityCoords[slot * 3u + 2u]);
    const int3 ijk = tile * kSparseTileDim + int3(int(off >> 6u), int((off >> 3u) & 7u), int(off & 7u));
    const float s = forcesParams.latticeScale;
    float3 p = (float3(ijk) + 0.5) * s - 0.5;
    p[forcesParams.axis] -= 0.5 * s;
    return p;
}

// The buoyancy and gravity increment of a face at p whose velocity is v.
float forcesBuoyancyDelta(float3 p, float v)
{
    const SparseTileLattice lattice = { forcesCoords, forcesNeighbours, forcesParams.scalarTiles };
    const float dt = forcesParams.dt;
    const float g = forcesParams.gravityComponent;
    float delta = 0.0;
    if (forcesParams.useTemperature != 0u) {
        const SparseTileChannel temperature = { forcesTemperature, 1u, 0u, forcesParams.temperatureBackground };
        const float t = sparseTileSample(lattice, temperature, p, false);
        delta -= forcesParams.buoyancy * t * g * dt;
    }
    if (forcesParams.useDensity != 0u) {
        const SparseTileChannel density = { forcesDensity, 1u, 0u, forcesParams.densityBackground };
        const float d = sparseTileSample(lattice, density, p, false);
        float inc = forcesParams.gravity * forcesRampAt(forcesRemapDensity(d)) * g * dt;
        const float terminal = forcesParams.terminalVelocity;
        if ((terminal > 0.0) && (g != 0.0)) {
            const float limit = terminal * g;
            if ((g > 0.0) && (inc > 0.0))
                inc = (v >= limit) ? 0.0 : min(inc, limit - v);
            else if ((g < 0.0) && (inc < 0.0))
                inc = (v <= limit) ? 0.0 : max(inc, limit - v);
        }
        delta += inc;
    }
    return delta;
}

uint forcesVoxel(uint3 gid, uint3 lid)
{
    return (gid.y * forcesParams.groupsX + gid.x) * kForcesThreads + lid.x;
}

[numthreads(256, 1, 1)]
void pyro_forces_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = forcesVoxel(gid, lid);
    if (voxel >= forcesParams.velocityTiles * kSparseTileVoxels)
        return;
    const float3 p = forcesFacePosition(voxel);
    float v = forcesVelocity[voxel];
    v += forcesBuoyancyDelta(p, v);
    if (forcesParams.useWind != 0u)
        v += (forcesParams.windComponent - v) * forcesParams.windWeight;
    forcesVelocity[voxel] = v;
}

[numthreads(256, 1, 1)]
void pyro_buoyancy_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = forcesVoxel(gid, lid);
    if (voxel >= forcesParams.velocityTiles * kSparseTileVoxels)
        return;
    const float3 p = forcesFacePosition(voxel);
    const float v = forcesVelocity[voxel];
    forcesVelocity[voxel] = v + forcesBuoyancyDelta(p, v);
}

[numthreads(256, 1, 1)]
void pyro_wind_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = forcesVoxel(gid, lid);
    if (voxel >= forcesParams.velocityTiles * kSparseTileVoxels)
        return;
    const float v = forcesVelocity[voxel];
    forcesVelocity[voxel] = v + (forcesParams.windComponent - v) * forcesParams.windWeight;
}

[numthreads(256, 1, 1)]
void pyro_field_force_apply(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID)
{
    const uint voxel = forcesVoxel(gid, lid);
    if (voxel >= forcesParams.velocityTiles * kSparseTileVoxels)
        return;
    const float3 p = forcesFacePosition(voxel);
    const SparseTileLattice volumeLattice = { forcesVolumeCoords, forcesVolumeNeighbours, forcesParams.volumeTiles };
    const SparseTileChannel force = { forcesVolume, forcesParams.volumeStride, forcesParams.volumeComponent,
                                      forcesParams.volumeBackground };
    const float3 q = p * forcesParams.volumeIndexScale
                     + float3(forcesParams.volumeOffsetX, forcesParams.volumeOffsetY, forcesParams.volumeOffsetZ);
    float a = forcesParams.volumeScale * sparseTileSample(volumeLattice, force, q, false);
    if (forcesParams.useDensity != 0u) {
        const SparseTileLattice lattice = { forcesCoords, forcesNeighbours, forcesParams.scalarTiles };
        const SparseTileChannel density = { forcesDensity, 1u, 0u, forcesParams.densityBackground };
        a *= sparseTileSample(lattice, density, p, false);
    }
    forcesVelocity[voxel] = forcesVelocity[voxel] + a * forcesParams.dt;
}
