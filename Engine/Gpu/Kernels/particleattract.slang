// ParticleAttract (Engine/Nodes/Particles/ParticleAttract.cpp) on particles held in device word columns:
// column c of element e is data[c * stride + e], floats as their bits. The spring runs in
// softdouble.slang in the CPU's order, so the force matches the CPU's bit for bit.
// AttractGpuParams in ParticleAttract.cpp mirrors AttractParams.
//
// The nearest target is GeoPointTree::nearest()'s: the least distance squared as distance2()
// computes it in double, the lower point number on a tie, never a target with a NaN distance.
// Float bounds on that distance only prune: every target that could beat or tie the best so far
// is measured exactly.

import particleselect;
import softdouble;

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
// Word 0 is the live element count.
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
// The selection program, as particleselect.slang reads it.
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> program;
// A static scale per point of the uploaded detail, as particleScaleDouble() reads it.
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> staticDoubles;
// kTargetWords words a target: its point number, its position as doubles, then as floats.
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> targets;
// For Nearest, the first target slot of each grid cell and one past the last cell's.
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> cellStarts;
// For Nearest, per axis and grid slab k: the least float coordinate of the targets in slabs k and
// above (lowX, lowY, lowZ), then the greatest of those in slabs k and below (highX, highY,
// highZ), each nx, ny or nz long.
[[vk::binding(6, 0)]] RWStructuredBuffer<float> edges;
// For Id, (id, target slot) pairs sorted by id.
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> lookup;

struct AttractParams
{
    uint first;
    uint bound;
    uint stride;
    uint options;
    uint colP;
    uint colV;
    uint colForce;
    uint colMass;
    uint colScale;
    uint colOrigin;
    uint colId;
    uint tokens;
    uint mode;
    // Every target slot; for Nearest the binned ones come first.
    uint targetCount;
    uint binnedCount;
    uint lookupCount;
    uint nx;
    uint ny;
    uint nz;
    uint pad;
    float4 origin;
    // Cells per unit along each axis.
    float4 cellsPerUnit;
    // strength then damping, as doubles, low word first.
    uint4 spring;
};
[[vk::push_constant]] ConstantBuffer<AttractParams> params;

static const uint kMetaCount = 0;

static const uint kHasMass = 1u;

static const uint kModeGoal = 0u;
static const uint kModeId = 1u;
static const uint kModeNearest = 2u;

static const uint kTargetWords = 10u;

static const uint kNone = 0xFFFFFFFFu;

// Bounds a float sum of squares to the double distance below or above, over the rounding of
// three squares, two additions and the conversion of the target's coordinates to float.
static const float kBelow = 1.0 - 1.0 / 1048576.0;
static const float kAbove = 1.0 + 1.0 / 1048576.0;
// An absolute margin for flushed or underflowed float subnormals.
static const float kTiny = 1.0e-30;

uint element(uint3 tid)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound || e >= meta[kMetaCount])
        return kNone;
    return e;
}

float loadFloat(uint column, uint e)
{
    return asfloat(data[column * params.stride + e]);
}

void storeFloat(uint column, uint e, float value)
{
    data[column * params.stride + e] = asuint(value);
}

Dbl targetCoord(uint slot, uint c)
{
    const uint at = slot * kTargetWords + 1u + 2u * c;
    return dblMake(targets[at], targets[at + 1u]);
}

float targetFloat(uint slot, uint c)
{
    return asfloat(targets[slot * kTargetWords + 7u + c]);
}

uint targetIndex(uint slot)
{
    return targets[slot * kTargetWords];
}

// A lower bound on |fl(t - q)| along one axis, from the float coordinates: the target's float
// carries its rounding from the double, the subtraction its own, and e covers both with room.
float gapBelow(float tf, float qf)
{
    const float d = abs(tf - qf);
    const float e = (abs(tf) + abs(qf)) * (1.0 / 2097152.0) + kTiny;
    return d > e ? d - e : 0.0;
}

// The same for every target whose coordinate is at least edge (above) or at most edge, where
// the query is on the other side; 0 when it is not.
float slabGap(float edge, float qf, bool above)
{
    const float d = above ? edge - qf : qf - edge;
    if (!(d > 0.0))
        return 0.0;
    const float e = (abs(edge) + abs(qf)) * (1.0 / 2097152.0) + kTiny;
    return d > e ? d - e : 0.0;
}

// Above the double distance squared d: an upper bound in float, infinite past the float range.
float floatAbove(Dbl d)
{
    precise float f = dblToFloat(d) * kAbove + kTiny;
    return f;
}

Dbl distance2(uint slot, Dbl q[3])
{
    const Dbl dx = dblSub(targetCoord(slot, 0u), q[0]);
    const Dbl dy = dblSub(targetCoord(slot, 1u), q[1]);
    const Dbl dz = dblSub(targetCoord(slot, 2u), q[2]);
    return dblAdd(dblAdd(dblMul(dx, dx), dblMul(dy, dy)), dblMul(dz, dz));
}

struct Nearest
{
    uint slot;
    uint index;
    uint2 d2;
    float bound;
};

Nearest noNearest()
{
    Nearest n;
    n.slot = kNone;
    n.index = 0u;
    n.d2 = uint2(0u, 0u);
    n.bound = asfloat(0x7F800000u);
    return n;
}

// Measures the target exactly when its float bound does not rule it out.
void consider(inout Nearest best, uint slot, Dbl q[3], float qf[3], bool prune)
{
    if (prune)
    {
        precise float below = 0.0;
        for (uint c = 0u; c < 3u; ++c)
        {
            const float g = gapBelow(targetFloat(slot, c), qf[c]);
            below = below + g * g;
        }
        below = below * kBelow;
        if (below > best.bound)
            return;
    }
    const Dbl d = distance2(slot, q);
    if (dblIsNaN(d))
        return;
    // Distances are never negative, so their bits order as their values.
    const uint2 bits = dblBits(d);
    const uint index = targetIndex(slot);
    if (best.slot != kNone && !(u64Less(bits, best.d2) || (bits.x == best.d2.x && bits.y == best.d2.y && index < best.index)))
        return;
    best.slot = slot;
    best.index = index;
    best.d2 = bits;
    best.bound = floatAbove(d);
}

uint cellIndex(uint x, uint y, uint z)
{
    return (z * params.ny + y) * params.nx + x;
}

void considerCell(inout Nearest best, uint x, uint y, uint z, Dbl q[3], float qf[3])
{
    const uint cell = cellIndex(x, y, z);
    const uint end = cellStarts[cell + 1u];
    for (uint s = cellStarts[cell]; s < end; ++s)
        consider(best, s, q, qf, true);
}

// Any cell will do, for the bounds hold wherever the search starts; a near one is just faster.
uint queryCell(float qf, float origin, float cellsPerUnit, uint n)
{
    const float v = floor((qf - origin) * cellsPerUnit);
    if (n <= 1u || !(v > 0.0))
        return 0u;
    return v >= float(n - 1u) ? n - 1u : uint(v);
}

// The least of slabGap() over the targets at Chebyshev cell distance r or more from (cx, cy, cz).
float ringGap(uint3 c, uint r, float qf[3])
{
    const uint n[3] = { params.nx, params.ny, params.nz };
    const uint lowBase[3] = { 0u, params.nx, params.nx + params.ny };
    const uint highBase = params.nx + params.ny + params.nz;
    float least = asfloat(0x7F800000u);
    for (uint a = 0u; a < 3u; ++a)
    {
        if (c[a] + r < n[a])
        {
            const float edge = edges[lowBase[a] + c[a] + r];
            if (!isinf(edge))
                least = min(least, slabGap(edge, qf[a], true));
        }
        if (c[a] >= r)
        {
            const float edge = edges[highBase + lowBase[a] + c[a] - r];
            if (!isinf(edge))
                least = min(least, slabGap(edge, qf[a], false));
        }
    }
    return least;
}

uint nearestSlot(Dbl q[3], float qf[3])
{
    Nearest best = noNearest();
    if (!isfinite(qf[0]) || !isfinite(qf[1]) || !isfinite(qf[2]))
    {
        for (uint s = 0u; s < params.targetCount; ++s)
            consider(best, s, q, qf, false);
        return best.slot;
    }
    if (params.binnedCount > 0u)
    {
        const uint3 c = uint3(queryCell(qf[0], params.origin.x, params.cellsPerUnit.x, params.nx),
                              queryCell(qf[1], params.origin.y, params.cellsPerUnit.y, params.ny),
                              queryCell(qf[2], params.origin.z, params.cellsPerUnit.z, params.nz));
        const uint3 n = uint3(params.nx, params.ny, params.nz);
        const uint maxR = max(max(max(c.x, n.x - 1u - c.x), max(c.y, n.y - 1u - c.y)), max(c.z, n.z - 1u - c.z));
        for (uint r = 0u; r <= maxR; ++r)
        {
            if (r > 0u)
            {
                const float g = ringGap(c, r, qf);
                precise float below = g * g * kBelow;
                if (below > best.bound)
                    break;
            }
            const uint x0 = c.x >= r ? c.x - r : 0u;
            const uint x1 = min(c.x + r, n.x - 1u);
            const uint y0 = c.y >= r ? c.y - r : 0u;
            const uint y1 = min(c.y + r, n.y - 1u);
            for (uint y = y0; y <= y1; ++y)
            {
                for (uint x = x0; x <= x1; ++x)
                {
                    const bool rim = x + r == c.x || x == c.x + r || y + r == c.y || y == c.y + r;
                    if (rim)
                    {
                        const uint z0 = c.z >= r ? c.z - r : 0u;
                        const uint z1 = min(c.z + r, n.z - 1u);
                        for (uint z = z0; z <= z1; ++z)
                            considerCell(best, x, y, z, q, qf);
                    }
                    else
                    {
                        if (c.z >= r)
                            considerCell(best, x, y, c.z - r, q, qf);
                        if (r > 0u && c.z + r < n.z)
                            considerCell(best, x, y, c.z + r, q, qf);
                    }
                }
            }
        }
    }
    // Targets beyond the float range, which the grid leaves out.
    for (uint s = params.binnedCount; s < params.targetCount; ++s)
        consider(best, s, q, qf, false);
    return best.slot;
}

uint idSlot(uint idBits)
{
    // Flipping the sign bit orders int32 bits as unsigned integers.
    const uint key = idBits ^ 0x80000000u;
    uint lo = 0u;
    uint hi = params.lookupCount;
    while (lo < hi)
    {
        const uint mid = (lo + hi) >> 1u;
        if ((lookup[2u * mid] ^ 0x80000000u) < key)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo < params.lookupCount && lookup[2u * lo] == idBits ? lookup[2u * lo + 1u] : kNone;
}

// force += (float)(scale * (strength * (target - P) - damping * v)), unselected and massless
// particles left alone, as are those matched to no target.
[shader("compute")]
[numthreads(64, 1, 1)]
void particleattract_spring(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone || !particleSelected(data, program, params.stride, params.colOrigin, params.tokens, e))
        return;
    if ((params.options & kHasMass) != 0u && !(loadFloat(params.colMass, e) > 0.0))
        return;
    float qf[3];
    Dbl q[3];
    // Left as a loop, this fill makes lavapipe (Mesa 25.2 and later) segfault running the kernel
    // whenever a loop bounded by a push constant, as in the Id and Nearest searches, runs.
    [ForceUnroll]
    for (uint c = 0u; c < 3u; ++c)
    {
        qf[c] = loadFloat(params.colP + c, e);
        q[c] = dblFromFloat(qf[c]);
    }
    uint slot = 0u;
    if (params.mode == kModeId)
        slot = idSlot(data[params.colId * params.stride + e]);
    else if (params.mode == kModeNearest)
        slot = nearestSlot(q, qf);
    if (slot == kNone)
        return;
    const Dbl scale = particleScaleDouble(data, staticDoubles, params.stride, params.colOrigin, params.options, params.colScale, e);
    const Dbl strength = dblMake(params.spring.x, params.spring.y);
    const Dbl damping = dblMake(params.spring.z, params.spring.w);
    for (uint c = 0u; c < 3u; ++c)
    {
        const Dbl pull = dblMul(strength, dblSub(targetCoord(slot, c), q[c]));
        const Dbl drag = dblMul(damping, dblFromFloat(loadFloat(params.colV + c, e)));
        precise float f = loadFloat(params.colForce + c, e) + dblToFloat(dblMul(scale, dblSub(pull, drag)));
        storeFloat(params.colForce + c, e, f);
    }
}
