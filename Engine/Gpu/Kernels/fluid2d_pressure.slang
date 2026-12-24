// The 2D fluid solver's pressure solve and projection: fluid2DSolvePressure() and
// fluid2DProjectWithHierarchy() of Fluid2DPressure.cpp, conjugate gradients preconditioned by one
// symmetric multigrid V-cycle, on the hierarchy fluid2DBuildPressureHierarchy() builds on the host
// and Fluid2DGpu.cpp packs. Fluid2DGpu.cpp records the kernels and mirrors PressurePush.
//
// Every float expression keeps the CPU's operation order; only the sums run in another order, a tree
// per group rather than rows in turn, and in float rather than double. The solve's scalars live in
// the state buffer, and every kernel of an iteration returns at its entry once the state's stop flag
// is set, so the host records maxVCycles iterations without reading anything back.
//
// lavapipe compiles inside the first submit's wait, miscompiles loops bounded by push constants that
// write local arrays and early returns inside inlined helpers, so no kernel has a local array, the
// restriction's taps and the coarsest level's cells run in loops of fixed length, and every helper
// has a single exit.

// Per level, at the offsets in PressurePush: the couplings faceX ((width + 1) x height) and faceY
// (width x (height + 1)), the inverse diagonal and the prolongation norm (width x height each).
[[vk::binding(0, 0)]] RWStructuredBuffer<float> coefficients;
// Each finest cell's region, or kNoRegion; then from pushed.members the regions' cells, from
// pushed.chunks the chunks of at most kGroup cells they split into (first cell, cells), and from
// pushed.regions the regions (first chunk, chunks, cells).
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> labels;
// Per level, from its cell offset: the V-cycle's unknown, its right-hand side and its residual. On
// the finest level the right-hand side is the conjugate-gradient residual r and the unknown is z.
[[vk::binding(2, 0)]] RWStructuredBuffer<float> correction;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> levelRhs;
[[vk::binding(4, 0)]] RWStructuredBuffer<float> levelResidual;
// The finest level's solution, right-hand side, search direction and operator times direction.
[[vk::binding(5, 0)]] RWStructuredBuffer<float> pressure;
[[vk::binding(6, 0)]] RWStructuredBuffer<float> rhs;
[[vk::binding(7, 0)]] RWStructuredBuffer<float> direction;
[[vk::binding(8, 0)]] RWStructuredBuffer<float> product;
// Each group's sum or max; from pushed.chunkCount on, the regions' means.
[[vk::binding(9, 0)]] RWStructuredBuffer<float> partials;
// The solve's scalars: see the kState constants.
[[vk::binding(10, 0)]] RWStructuredBuffer<float> state;
// The right-hand side a solve starts from, and the face velocities a projection reads and writes,
// laid out as Fluid2DGrid's u and v.
[[vk::binding(11, 0)]] RWStructuredBuffer<float> source;
[[vk::binding(12, 0)]] RWStructuredBuffer<float> u;
[[vk::binding(13, 0)]] RWStructuredBuffer<float> v;

struct PressurePush
{
    // The level a kernel runs over, in cells; the offset of its cells in correction, levelRhs and
    // levelResidual; and the offsets of its arrays in coefficients.
    int width;
    int height;
    uint cells;
    uint faceX;
    uint faceY;
    uint invDiagonal;
    uint prolongNorm;
    // The next coarser level, which restriction writes and prolongation reads.
    int coarseWidth;
    int coarseHeight;
    uint coarseCells;
    uint coarseInvDiagonal;
    uint halved;
    float edgeX0;
    float edgeX1;
    float edgeY0;
    float edgeY1;
    uint mode;
    uint colour;
    // The groups along x of a finest-level reduction, and the partials fluid2d_pressure_scalars
    // reduces.
    uint groupsX;
    uint groups;
    uint members;
    uint chunks;
    uint regions;
    uint chunkCount;
    uint regionCount;
    int maxCycles;
    float tolerance;
    // The kOption bits.
    uint options;
};
[[vk::push_constant]] ConstantBuffer<PressurePush> pushed;

static const uint kGroup = 256;
// A list dispatch covers kRow items along x and rows of them along y.
static const uint kRow = 65536;
static const uint kNoRegion = 0xffffffffu;
static const uint kHalvedX = 1u;
static const uint kHalvedY = 2u;
static const int kCoarsestSize = 4;
static const int kCoarsestSweeps = 32;

static const uint kStateRz = 0;
static const uint kStateAlpha = 1;
static const uint kStateBeta = 2;
static const uint kStateResidual = 3;
static const uint kStateStop = 4;
static const uint kStateCycles = 5;
static const uint kStateRestart = 6;
static const uint kStateExact = 7;
static const uint kStateRecompute = 8;
// Zero until a solve ends unconverged, so an all-zero state reads as an empty, converged solve.
static const uint kStateNotConverged = 9;

static const uint kPrepareRhs = 0;
static const uint kPrepareDivergence = 1;

// Divergence mode adds source to the right-hand side, so the projection leaves that divergence.
static const uint kOptionAddSource = 1u;
// Faces with no coupling keep their velocity, a moving collider's, instead of ending at zero, and
// count in the divergence.
static const uint kOptionKeepWalls = 2u;

static const uint kSmoothZero = 0;
static const uint kSmoothFromZero = 1;
static const uint kSmoothColour = 2;

static const uint kTargetRhs = 0;
static const uint kTargetCorrection = 1;

static const uint kResidualInitial = 0;
static const uint kResidualRecompute = 1;
static const uint kResidualFinal = 2;

static const uint kScalarsInit = 0;
static const uint kScalarsRz = 1;
static const uint kScalarsAlpha = 2;
static const uint kScalarsCheck = 3;
static const uint kScalarsRecompute = 4;
static const uint kScalarsFinal = 5;

groupshared float sums[kGroup];

uint at(int i, int j, int stride)
{
    return uint(j) * uint(stride) + uint(i);
}

bool isNaNBits(float x)
{
    return (asuint(x) & 0x7fffffffu) > 0x7f800000u;
}

// The larger of m and |x|, a NaN winning so that it never reads as converged.
float maxAbs(float m, float x)
{
    const float a = abs(x);
    return (a > m || isNaNBits(a)) ? a : m;
}

bool stopped()
{
    return state[kStateStop] != 0.0f;
}

float flagValue(bool b)
{
    return b ? 1.0f : 0.0f;
}

// Reduces sums[] into sums[0], adding or taking maxAbs; every thread of the group must call it.
void reduceGroup(uint index, bool add)
{
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = kGroup / 2; stride > 0; stride >>= 1)
    {
        if (index < stride)
        {
            const float a = sums[index];
            const float b = sums[index + stride];
            sums[index] = add ? a + b : maxAbs(a, b);
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

void writePartial(uint index, uint group, uint groups, float x, bool add)
{
    sums[index] = x;
    reduceGroup(index, add);
    if (index == 0 && group < groups)
        partials[group] = sums[0];
}

uint listItem(uint3 tid)
{
    return tid.y * kRow + tid.x;
}

uint listGroup(uint3 gid)
{
    return gid.y * (kRow / kGroup) + gid.x;
}

uint fineGroup(uint3 gid)
{
    return gid.y * pushed.groupsX + gid.x;
}

// sum over the faces of cell (i, j) of the level of w * (p(i, j) - p(n)), p beyond the level being 0.
float applyOperator(RWStructuredBuffer<float> p, uint base, int i, int j)
{
    const int w = pushed.width;
    const int h = pushed.height;
    const uint fx = pushed.faceX + at(i, j, w + 1);
    const uint fyB = pushed.faceY + at(i, j, w);
    const uint fyT = pushed.faceY + at(i, j + 1, w);
    const float pc = p[base + at(i, j, w)];
    const float left = p[base + at(max(i - 1, 0), j, w)];
    const float right = p[base + at(min(i + 1, w - 1), j, w)];
    const float below = p[base + at(i, max(j - 1, 0), w)];
    const float above = p[base + at(i, min(j + 1, h - 1), w)];
    const float pl = (i > 0) ? left : 0.0f;
    const float pr = (i + 1 < w) ? right : 0.0f;
    const float pb = (j > 0) ? below : 0.0f;
    const float pt = (j + 1 < h) ? above : 0.0f;
    return coefficients[fx] * (pc - pl) + coefficients[fx + 1] * (pc - pr) + coefficients[fyB] * (pc - pb) + coefficients[fyT] * (pc - pt);
}

// One Gauss-Seidel update of cell (i, j) of the level, reading the other colour's cells.
float relaxed(int i, int j, float invDiagonal)
{
    const int w = pushed.width;
    const int h = pushed.height;
    const uint g = pushed.cells + at(i, j, w);
    const uint fx = pushed.faceX + at(i, j, w + 1);
    const uint fyB = pushed.faceY + at(i, j, w);
    const uint fyT = pushed.faceY + at(i, j + 1, w);
    const float left = correction[pushed.cells + at(max(i - 1, 0), j, w)];
    const float right = correction[pushed.cells + at(min(i + 1, w - 1), j, w)];
    const float below = correction[pushed.cells + at(i, max(j - 1, 0), w)];
    const float above = correction[pushed.cells + at(i, min(j + 1, h - 1), w)];
    float s = levelRhs[g];
    if (i > 0)
        s = s + coefficients[fx] * left;
    if (i + 1 < w)
        s = s + coefficients[fx + 1] * right;
    if (j > 0)
        s = s + coefficients[fyB] * below;
    if (j + 1 < h)
        s = s + coefficients[fyT] * above;
    return s * invDiagonal;
}

// The coarse cells a fine cell interpolates from along one axis, with their bilinear weights; a tap
// beyond the near or far end reads the edge cell scaled by edge0 or edge1.
struct Taps
{
    int c0;
    int c1;
    float w0;
    float w1;
};

void clampTap(inout int c, inout float w, int count, float edge0, float edge1)
{
    const bool before = c < 0;
    const bool after = !before && c >= count;
    w = before ? w * edge0 : (after ? w * edge1 : w);
    c = before ? 0 : (after ? count - 1 : c);
}

Taps taps1D(int f, bool halved, int count, float edge0, float edge1)
{
    const int h = f >> 1;
    const bool odd = (f & 1) != 0;
    Taps t;
    t.c0 = halved ? (odd ? h : h - 1) : f;
    t.c1 = halved ? (odd ? h + 1 : h) : f;
    t.w0 = halved ? (odd ? 0.75f : 0.25f) : 1.0f;
    t.w1 = halved ? (odd ? 0.25f : 0.75f) : 0.0f;
    if (halved)
    {
        clampTap(t.c0, t.w0, count, edge0, edge1);
        clampTap(t.c1, t.w1, count, edge0, edge1);
    }
    return t;
}

float tapWeight(Taps t, int c)
{
    return ((t.c0 == c) ? t.w0 : 0.0f) + ((t.c1 == c) ? t.w1 : 0.0f);
}

bool halvedX()
{
    return (pushed.halved & kHalvedX) != 0u;
}

bool halvedY()
{
    return (pushed.halved & kHalvedY) != 0u;
}

// The finest level's right-hand side, from the given one or as minus the velocity's divergence plus
// any source, and the starting guess, both 0 outside the solve.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_prepare(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    const int w = pushed.width;
    if (i < w && j < pushed.height)
    {
        const uint k = at(i, j, w);
        const bool inside = coefficients[pushed.invDiagonal + k] != 0.0f;
        float b = 0.0f;
        if (pushed.mode == kPrepareDivergence)
        {
            const uint fx = pushed.faceX + at(i, j, w + 1);
            const uint fyB = pushed.faceY + at(i, j, w);
            const uint fyT = pushed.faceY + at(i, j + 1, w);
            const uint ku = at(i, j, w + 1);
            const bool keep = (pushed.options & kOptionKeepWalls) != 0u;
            const float uL = (keep || coefficients[fx] > 0.0f) ? u[ku] : 0.0f;
            const float uR = (keep || coefficients[fx + 1] > 0.0f) ? u[ku + 1] : 0.0f;
            const float vb = (keep || coefficients[fyB] > 0.0f) ? v[at(i, j, w)] : 0.0f;
            const float vt = (keep || coefficients[fyT] > 0.0f) ? v[at(i, j + 1, w)] : 0.0f;
            const float divergence = (uL - uR) + (vb - vt);
            b = ((pushed.options & kOptionAddSource) != 0u) ? divergence + source[k] : divergence;
        }
        else
        {
            b = source[k];
        }
        rhs[k] = inside ? b : 0.0f;
        pressure[k] = inside ? pressure[k] : 0.0f;
    }
}

// Stage one of a region's sum of rhs or z: each group sums one chunk.
[shader("compute")]
[numthreads(256, 1, 1)]
void fluid2d_pressure_region_sum(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint index : SV_GroupIndex)
{
    if (stopped())
        return;
    const uint chunk = listGroup(gid);
    float x = 0.0f;
    if (chunk < pushed.chunkCount)
    {
        const uint first = labels[pushed.chunks + 2 * chunk];
        const uint count = labels[pushed.chunks + 2 * chunk + 1];
        if (index < count)
        {
            const uint k = labels[pushed.members + first + index];
            x = (pushed.mode == kTargetRhs) ? rhs[k] : correction[k];
        }
    }
    writePartial(index, chunk, pushed.chunkCount, x, true);
}

// Stage two: each group sums one region's chunks into the region's mean.
[shader("compute")]
[numthreads(256, 1, 1)]
void fluid2d_pressure_region_mean(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint index : SV_GroupIndex)
{
    if (stopped())
        return;
    const uint region = listGroup(gid);
    const bool valid = region < pushed.regionCount;
    const uint at0 = pushed.regions + 3 * (valid ? region : 0u);
    const uint first = labels[at0];
    const uint count = valid ? labels[at0 + 1] : 0u;
    float a = 0.0f;
    for (uint c = index; c < count; c += kGroup)
        a = a + partials[first + c];
    sums[index] = a;
    reduceGroup(index, true);
    if (index == 0 && valid)
        partials[pushed.chunkCount + region] = sums[0] / float(labels[at0 + 2]);
}

// Subtracts each region's mean from rhs or z.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_region_subtract(uint3 tid : SV_DispatchThreadID)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const uint region = labels[k];
        if (region != kNoRegion)
        {
            const float mean = partials[pushed.chunkCount + region];
            if (pushed.mode == kTargetRhs)
                rhs[k] = rhs[k] - mean;
            else
                correction[k] = correction[k] - mean;
        }
    }
}

// r = b - A x on the finest level, 0 outside the solve, with each group's max |r|. The initial
// residual always runs, the recomputation only once the recursive residual reached the tolerance,
// and the final one only when the residual last reduced was the recursive one.
[shader("compute")]
[numthreads(16, 16, 1)]
void fluid2d_pressure_residual(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint index : SV_GroupIndex)
{
    const bool runs = (pushed.mode == kResidualInitial) ||
                      (pushed.mode == kResidualRecompute && !stopped() && state[kStateRecompute] != 0.0f) ||
                      (pushed.mode == kResidualFinal && state[kStateExact] == 0.0f);
    if (!runs)
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    float m = 0.0f;
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        float r = 0.0f;
        if (coefficients[pushed.invDiagonal + k] != 0.0f)
        {
            r = rhs[k] - applyOperator(pressure, 0u, i, j);
            m = maxAbs(0.0f, r);
        }
        levelRhs[k] = r;
    }
    writePartial(index, fineGroup(gid), pushed.groups, m, false);
}

// Partials of r . z.
[shader("compute")]
[numthreads(16, 16, 1)]
void fluid2d_pressure_dot(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint index : SV_GroupIndex)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    float x = 0.0f;
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        x = levelRhs[k] * correction[k];
    }
    writePartial(index, fineGroup(gid), pushed.groups, x, true);
}

// d = z + beta * d.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_direction(uint3 tid : SV_DispatchThreadID)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const float beta = state[kStateBeta];
        direction[k] = correction[k] + beta * direction[k];
    }
}

// q = A d, 0 outside the solve, with partials of d . q.
[shader("compute")]
[numthreads(16, 16, 1)]
void fluid2d_pressure_apply(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint index : SV_GroupIndex)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    float x = 0.0f;
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const bool inside = coefficients[pushed.invDiagonal + k] != 0.0f;
        const float q = inside ? applyOperator(direction, 0u, i, j) : 0.0f;
        product[k] = q;
        x = direction[k] * q;
    }
    writePartial(index, fineGroup(gid), pushed.groups, x, true);
}

// x += alpha * d and r -= alpha * q, with each group's max |r|.
[shader("compute")]
[numthreads(16, 16, 1)]
void fluid2d_pressure_step(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint index : SV_GroupIndex)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    float m = 0.0f;
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const float alpha = state[kStateAlpha];
        pressure[k] = pressure[k] + alpha * direction[k];
        const float r = levelRhs[k] - alpha * product[k];
        levelRhs[k] = r;
        m = maxAbs(0.0f, r);
    }
    writePartial(index, fineGroup(gid), pushed.groups, m, false);
}

// Reduces the partials in one group and advances the solve's scalars as fluid2DSolvePressure()'s
// loop does: kScalarsInit after the initial residual, kScalarsRz after r . z, kScalarsAlpha after
// d . q, kScalarsCheck after the step, kScalarsRecompute after the recomputed residual, which also
// decides whether to stop, and kScalarsFinal once every iteration is recorded.
[shader("compute")]
[numthreads(256, 1, 1)]
void fluid2d_pressure_scalars(uint3 tid : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    const uint mode = pushed.mode;
    if (mode != kScalarsInit && mode != kScalarsFinal && stopped())
        return;
    const bool add = (mode == kScalarsRz || mode == kScalarsAlpha);
    float a = 0.0f;
    for (uint g = index; g < pushed.groups; g += kGroup)
    {
        const float p = partials[g];
        a = add ? a + p : maxAbs(a, p);
    }
    sums[index] = a;
    reduceGroup(index, add);
    if (index != 0)
        return;
    const float total = sums[0];
    const float tolerance = pushed.tolerance;
    if (mode == kScalarsInit)
    {
        state[kStateRz] = 0.0f;
        state[kStateAlpha] = 0.0f;
        state[kStateBeta] = 0.0f;
        state[kStateResidual] = total;
        state[kStateCycles] = 0.0f;
        state[kStateRestart] = 1.0f;
        state[kStateExact] = 1.0f;
        state[kStateRecompute] = 0.0f;
        state[kStateNotConverged] = 0.0f;
        state[kStateStop] = flagValue(total <= tolerance || pushed.maxCycles <= 0);
    }
    else if (mode == kScalarsRz)
    {
        const float rz = state[kStateRz];
        const bool restart = state[kStateRestart] != 0.0f;
        state[kStateBeta] = restart ? 0.0f : total / rz;
        state[kStateRz] = total;
        state[kStateRestart] = 0.0f;
        state[kStateCycles] = state[kStateCycles] + 1.0f;
    }
    else if (mode == kScalarsAlpha)
    {
        const float rz = state[kStateRz];
        const bool usable = (total > 0.0f) && (rz > 0.0f);
        state[kStateAlpha] = usable ? rz / total : 0.0f;
        state[kStateStop] = flagValue(!usable);
    }
    else if (mode == kScalarsCheck)
    {
        state[kStateResidual] = total;
        state[kStateExact] = 0.0f;
        state[kStateRecompute] = flagValue(total <= tolerance);
    }
    else if (mode == kScalarsRecompute)
    {
        const bool recomputed = state[kStateRecompute] != 0.0f;
        const float residual = recomputed ? total : state[kStateResidual];
        state[kStateResidual] = residual;
        if (recomputed)
        {
            state[kStateExact] = 1.0f;
            state[kStateRestart] = 1.0f;
            state[kStateRecompute] = 0.0f;
        }
        state[kStateStop] = flagValue(residual <= tolerance || state[kStateCycles] >= float(pushed.maxCycles));
    }
    else
    {
        const bool exact = state[kStateExact] != 0.0f;
        const float residual = exact ? state[kStateResidual] : total;
        state[kStateResidual] = residual;
        state[kStateExact] = 1.0f;
        state[kStateStop] = 1.0f;
        state[kStateNotConverged] = flagValue(!(residual <= tolerance));
    }
}

// The V-cycle's red/black Gauss-Seidel half-sweep of one colour on a level; from zero, the zeroed
// unknown and, when sweeping, the colour-0 half-sweep that follows, in which a cell has no
// neighbour terms.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_smooth(uint3 tid : SV_DispatchThreadID)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const uint g = pushed.cells + k;
        const float invDiagonal = coefficients[pushed.invDiagonal + k];
        const bool mine = (uint((i + j) & 1) == pushed.colour) && invDiagonal != 0.0f;
        if (pushed.mode == kSmoothColour)
        {
            if (mine)
                correction[g] = relaxed(i, j, invDiagonal);
        }
        else
        {
            const bool sweep = (pushed.mode == kSmoothFromZero) && mine;
            correction[g] = sweep ? levelRhs[g] * invDiagonal : 0.0f;
        }
    }
}

void sweepCoarsest(uint colour)
{
    for (int j = 0; j < kCoarsestSize; ++j)
    {
        for (int i = 0; i < kCoarsestSize; ++i)
        {
            if (i < pushed.width && j < pushed.height && uint((i + j) & 1) == colour)
            {
                const float invDiagonal = coefficients[pushed.invDiagonal + at(i, j, pushed.width)];
                if (invDiagonal != 0.0f)
                    correction[pushed.cells + at(i, j, pushed.width)] = relaxed(i, j, invDiagonal);
            }
        }
    }
}

// The coarsest level's solve in one invocation, as the CPU's: from zero, an odd palindrome of
// half-sweeps, so that it stays symmetric. The level is at most kCoarsestSize cells a side.
[shader("compute")]
[numthreads(1, 1, 1)]
void fluid2d_pressure_coarsest(uint3 tid : SV_DispatchThreadID)
{
    if (stopped())
        return;
    for (int j = 0; j < kCoarsestSize; ++j)
    {
        for (int i = 0; i < kCoarsestSize; ++i)
        {
            if (i < pushed.width && j < pushed.height)
                correction[pushed.cells + at(i, j, pushed.width)] = 0.0f;
        }
    }
    for (int n = 0; n < kCoarsestSweeps; ++n)
    {
        sweepCoarsest(0u);
        sweepCoarsest(1u);
    }
    sweepCoarsest(0u);
}

// The level's residual of its V-cycle unknown, 0 outside the solve.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_level_residual(uint3 tid : SV_DispatchThreadID)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const uint g = pushed.cells + k;
        const bool inside = coefficients[pushed.invDiagonal + k] != 0.0f;
        levelResidual[g] = inside ? levelRhs[g] - applyOperator(correction, pushed.cells, i, j) : 0.0f;
    }
}

// Full weighting of the level's residual into the coarser level's right-hand side, the transpose of
// fluid2d_pressure_prolong. A coarse cell gathers from at most four fine cells along each axis.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_restrict(uint3 tid : SV_DispatchThreadID)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    const int cw = pushed.coarseWidth;
    const int ch = pushed.coarseHeight;
    if (i < cw && j < ch)
    {
        const uint kc = at(i, j, cw);
        const int fw = pushed.width;
        const int fh = pushed.height;
        const bool hx = halvedX();
        const bool hy = halvedY();
        const float scale = (hx ? 0.5f : 1.0f) * (hy ? 0.5f : 1.0f);
        const int fx0 = hx ? max(2 * i - 1, 0) : i;
        const int fx1 = hx ? min(2 * i + 2, fw - 1) : i;
        const int fy0 = hy ? max(2 * j - 1, 0) : j;
        const int fy1 = hy ? min(2 * j + 2, fh - 1) : j;
        float sum = 0.0f;
        for (int b = 0; b < 4; ++b)
        {
            const int fy = fy0 + b;
            const float wy = (fy <= fy1) ? tapWeight(taps1D(fy, hy, ch, pushed.edgeY0, pushed.edgeY1), j) : 0.0f;
            if (wy != 0.0f)
            {
                for (int a = 0; a < 4; ++a)
                {
                    const int fx = fx0 + a;
                    if (fx <= fx1)
                    {
                        const uint fk = at(fx, fy, fw);
                        const float wx = tapWeight(taps1D(fx, hx, cw, pushed.edgeX0, pushed.edgeX1), i);
                        sum = sum + wx * wy * coefficients[pushed.prolongNorm + fk] * levelResidual[pushed.cells + fk];
                    }
                }
            }
        }
        const bool inside = coefficients[pushed.coarseInvDiagonal + kc] != 0.0f;
        levelRhs[pushed.coarseCells + kc] = inside ? scale * sum : 0.0f;
    }
}

// x += the bilinear prolongation of the coarser level's correction, skipping its inactive cells.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_prolong(uint3 tid : SV_DispatchThreadID)
{
    if (stopped())
        return;
    const int i = int(tid.x);
    const int j = int(tid.y);
    if (i < pushed.width && j < pushed.height)
    {
        const uint k = at(i, j, pushed.width);
        const float norm = coefficients[pushed.prolongNorm + k];
        if (norm != 0.0f)
        {
            const int cw = pushed.coarseWidth;
            const Taps ty = taps1D(j, halvedY(), pushed.coarseHeight, pushed.edgeY0, pushed.edgeY1);
            const Taps tx = taps1D(i, halvedX(), cw, pushed.edgeX0, pushed.edgeX1);
            const uint row0 = pushed.coarseCells + uint(ty.c0) * uint(cw);
            const uint row1 = pushed.coarseCells + uint(ty.c1) * uint(cw);
            float sum = 0.0f;
            sum = sum + ty.w0 * (tx.w0 * correction[row0 + uint(tx.c0)] + tx.w1 * correction[row0 + uint(tx.c1)]);
            sum = sum + ty.w1 * (tx.w0 * correction[row1 + uint(tx.c0)] + tx.w1 * correction[row1 + uint(tx.c1)]);
            const uint g = pushed.cells + k;
            correction[g] = correction[g] + norm * sum;
        }
    }
}

// Subtracts the pressure gradient from the face velocities; a face with no coupling ends at zero
// unless kOptionKeepWalls keeps it.
[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2d_pressure_project(uint3 tid : SV_DispatchThreadID)
{
    const int i = int(tid.x);
    const int j = int(tid.y);
    const int w = pushed.width;
    const int h = pushed.height;
    const bool keep = (pushed.options & kOptionKeepWalls) != 0u;
    if (i <= w && j < h)
    {
        const uint k = at(i, j, w + 1);
        const float c = coefficients[pushed.faceX + k];
        const float left = pressure[at(max(i - 1, 0), j, w)];
        const float right = pressure[at(min(i, w - 1), j, w)];
        const float behind = (i > 0) ? left : 0.0f;
        const float ahead = (i < w) ? right : 0.0f;
        const float kept = keep ? u[k] : 0.0f;
        u[k] = (c == 0.0f) ? kept : u[k] - c * (ahead - behind);
    }
    if (i < w && j <= h)
    {
        const uint k = at(i, j, w);
        const float c = coefficients[pushed.faceY + k];
        const float below = pressure[at(i, max(j - 1, 0), w)];
        const float above = pressure[at(i, min(j, h - 1), w)];
        const float behind = (j > 0) ? below : 0.0f;
        const float ahead = (j < h) ? above : 0.0f;
        const float kept = keep ? v[k] : 0.0f;
        v[k] = (c == 0.0f) ? kept : v[k] - c * (ahead - behind);
    }
}
