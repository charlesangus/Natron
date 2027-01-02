// The traced gather's weight rounding on the device, over the dense kernels zdefocus_traced_build
// leaves in its slots: BokehKernel::quantised() (zdefocus_round_fast) or tracedQuantised()
// (zdefocus_round_accurate) of Engine/Nodes/Filter/BokehKernel.cpp, then BokehKernel::runs() of the
// result and lensCellCentre() (LensAberration.cpp) of the runs. One 256-thread workgroup per slot;
// slots the cell mask leaves unmarked are not touched.
//
// A slot is TracedGpu's kSlotHeader floats, [haloX, haloY, ...], then the weights row by row. Its
// run slot, runStride words from RoundParams::runOffset per kernel, is the entry
// appendLensRunTable() writes, [first run's word, run count, centreX, centreY, loX, hiX, loY, hiY],
// then the runs as [dy, dx0, length, weight bits]. A count of kNone leaves the kernel to the host.
//
// With ZDEFOCUS_ROUND_FLOAT64 the arithmetic is the CPU's double, and the runs come out bit for bit
// as the CPU's. quantised()'s weights are floats of at most kTextureLevels multiples of one step,
// spanning six binades, so their double sum is exact in any order; tracedQuantised() sums its
// candidates exactly in integers, as the device does here. Its choice compares moments summed in
// another order than the CPU's, so it can differ only for a moment within a few ulps of its bound.
// Without ZDEFOCUS_ROUND_FLOAT64, for devices lacking shaderFloat64, everything is float and the
// steps can round the other way.

#if defined(ZDEFOCUS_ROUND_FLOAT64)
typedef double Real;
static const int kMantissaBits = 53;
#else
typedef float Real;
static const int kMantissaBits = 24;
#endif
typedef vector<Real, 4> Real4;

static const uint kNone = 0xFFFFFFFFu;
static const uint kRoundThreads = 256;
static const uint kSlotHeader = 8;
static const uint kRunHeader = 8;
static const uint kRoundSkipCells = 1;
static const uint kRoundExact = 2;
static const uint kRoundChoice = 4;
static const uint kTapsPerThread = 4;
static const uint kChunkTaps = kRoundThreads * kTapsPerThread;
// Above any kernel a slot can hold; the loops end on the kernel's own size.
static const uint kMaxChunks = 1u << 16;

static const uint kModePass = 0;
static const uint kModeLevels = 1;
static const uint kModeOctaves = 2;

// BokehKernel::kTextureLevels and BokehTracedRounding's candidates and bounds.
static const uint kTextureLevels = 32;
static const uint kStepCounts = 3;
static const uint kStepsPerOctave[3] = { 2, 3, 4 };
static const uint kLadders = 7;
static const uint kOctaves[7] = { 4, 6, 8, 10, 12, 16, 20 };
static const uint kCandidates = kStepCounts * kLadders;
static const Real kShiftKept = Real(0.02);
static const Real kShiftFloorPx = Real(0.02);
static const Real kSpreadKept = Real(0.015);
static const Real kShapeKept = Real(0.01);

struct RoundParams
{
    uint count;
    uint flags;
    // The cell mask, one float per kernel from maskOffset, marks wanted kernels with slice + 1.
    uint slice;
    uint maskOffset;
    uint slotOffset;
    uint slotStride;
    uint runOffset;
    uint runStride;
    int capX;
    int capY;
    uint levels;
    // With kRoundChoice, two words per kernel from here take the steps per octave and the octaves
    // zdefocus_round_accurate rounded by, 0 and 0 for unrounded weights.
    uint choiceOffset;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> words;
[[vk::push_constant]] ConstantBuffer<RoundParams> rp;

groupshared uint4 gsWord[kRoundThreads];
groupshared Real4 gsReal[kRoundThreads];
groupshared Real gsCandidateSum[kCandidates];
groupshared uint gsCandidateRuns[kCandidates];

struct Rounding
{
    uint mode;
    float peak;
    Real step;
    uint steps;
    uint octaves;
    Real sum;
};

Rounding passThrough()
{
    Rounding R;
    R.mode = kModePass;
    R.peak = 1.0;
    R.step = Real(1.0);
    R.steps = 0u;
    R.octaves = 0u;
    R.sum = Real(1.0);
    return R;
}

bool slotWanted(uint k)
{
    bool wanted = k < rp.count;
    if (wanted && ((rp.flags & kRoundSkipCells) != 0u))
    {
        wanted = asfloat(words[rp.maskOffset + k]) == float(rp.slice + 1u);
    }
    return wanted;
}

// std::round(): halves away from zero, which round() leaves to the implementation.
Real roundAway(Real x)
{
    Real t = trunc(x);
    precise Real rest = x - t;
    Real out = t;
    if (abs(rest) >= Real(0.5))
    {
        out = (x < Real(0.0)) ? t - Real(1.0) : t + Real(1.0);
    }
    return out;
}

#if defined(ZDEFOCUS_ROUND_FLOAT64)
// A double rounded to the nearest float, ties to even, in integer steps for normal floats: lavapipe
// folds float(q) followed by double() back into q, so the sum would add the unrounded double.
float narrowed(double q)
{
    uint lo;
    uint hi;
    asuint(q, lo, hi);
    int exponent = int((hi >> 20) & 0x7FFu) - 1023 + 127;
    float out = float(q);
    if ((exponent >= 1) && (exponent <= 254))
    {
        uint bits = (hi & 0x80000000u) | (uint(exponent) << 23) | ((hi & 0xFFFFFu) << 3) | (lo >> 29);
        uint rest = lo & 0x1FFFFFFFu;
        if ((rest > 0x10000000u) || ((rest == 0x10000000u) && ((bits & 1u) != 0u)))
        {
            bits += 1u;
        }
        out = asfloat(bits);
    }
    return out;
}

// std::ilogb() of a positive normal value.
int binadeOf(double q)
{
    uint lo;
    uint hi;
    asuint(q, lo, hi);
    return int((hi >> 20) & 0x7FFu) - 1023;
}

// 2^e, for e in the normal range.
double pow2(int e)
{
    return asdouble(0u, uint(e + 1023) << 20);
}
#else
float narrowed(float q)
{
    return q;
}

int binadeOf(float q)
{
    return int((asuint(q) >> 23) & 0xFFu) - 127;
}

float pow2(int e)
{
    return asfloat(uint(e + 127) << 23);
}
#endif

float roundedTap(float v, Rounding R)
{
    precise Real q = roundAway(Real(v) / R.step) * R.step;
    return narrowed(q);
}

// octaveRounded()'s weight w under peak, at steps per octave down to octaves octaves.
float octaveTap(float w, float peak, uint steps, uint octaves)
{
    float out = 0.0;
    if (w > 0.0)
    {
        precise Real ratio = Real(peak) / Real(w);
        int octave = clamp(binadeOf(ratio), 0, int(octaves));
        precise Real linear = Real(peak) / Real(kTextureLevels);
        precise Real ladder = (Real(peak) / Real(steps)) * pow2(-(octave + 1));
        Real step = min(linear, ladder);
        precise Real q = roundAway(Real(w) / step) * step;
        out = narrowed(q);
    }
    return out;
}

float tapValue(uint taps, uint i, Rounding R)
{
    float v = asfloat(words[taps + i]);
    float out = v;
    if (R.mode == kModeLevels)
    {
        precise Real normalised = Real(roundedTap(v, R)) / R.sum;
        out = narrowed(normalised);
    }
    else if (R.mode == kModeOctaves)
    {
        precise Real normalised = Real(octaveTap(v, R.peak, R.steps, R.octaves)) / R.sum;
        out = narrowed(normalised);
    }
    return out;
}

// 96-bit unsigned integers as uint3, lowest word first.
uint3 addWide(uint3 a, uint3 b)
{
    uint x = a.x + b.x;
    uint carry = (x < b.x) ? 1u : 0u;
    uint y0 = a.y + b.y;
    uint carry0 = (y0 < b.y) ? 1u : 0u;
    uint y = y0 + carry;
    uint carry1 = (y < carry) ? 1u : 0u;
    return uint3(x, y, a.z + b.z + carry0 + carry1);
}

uint3 shiftLeftWide(uint m, uint s)
{
    uint word = s >> 5;
    uint bit = s & 31u;
    uint lo = m << bit;
    uint hi = (bit == 0u) ? 0u : (m >> (32u - bit));
    uint3 out = uint3(lo, hi, 0u);
    if (word == 1u)
    {
        out = uint3(0u, lo, hi);
    }
    else if (word == 2u)
    {
        out = uint3(0u, 0u, lo);
    }
    else if (word > 2u)
    {
        out = uint3(0u, 0u, 0u);
    }
    return out;
}

uint3 shiftRightWide(uint3 a, uint s)
{
    uint word = s >> 5;
    uint bit = s & 31u;
    uint3 w = a;
    if (word == 1u)
    {
        w = uint3(a.y, a.z, 0u);
    }
    else if (word == 2u)
    {
        w = uint3(a.z, 0u, 0u);
    }
    else if (word > 2u)
    {
        w = uint3(0u, 0u, 0u);
    }
    if (bit != 0u)
    {
        w = uint3((w.x >> bit) | (w.y << (32u - bit)), (w.y >> bit) | (w.z << (32u - bit)), w.z >> bit);
    }
    return w;
}

// Whether any of a's bits below bit n is set.
bool anyBelow(uint3 a, uint n)
{
    uint3 kept = shiftRightWide(a, n);
    uint3 back = shiftLeftWide(kept.x, n);
    uint3 back1 = (n < 64u) ? shiftLeftWide(kept.y, n + 32u) : uint3(0u, 0u, 0u);
    uint3 back2 = (n < 32u) ? shiftLeftWide(kept.z, n + 64u) : uint3(0u, 0u, 0u);
    uint3 whole = uint3(back.x | back1.x | back2.x, back.y | back1.y | back2.y, back.z | back1.z | back2.z);
    return any(whole != a);
}

// a * 2^scale rounded to the nearest Real, ties to even.
Real wideToReal(uint3 a, int scale)
{
    int top = -1;
    if (a.z != 0u)
    {
        top = 64 + int(firstbithigh(a.z));
    }
    else if (a.y != 0u)
    {
        top = 32 + int(firstbithigh(a.y));
    }
    else if (a.x != 0u)
    {
        top = int(firstbithigh(a.x));
    }
    Real out = Real(0.0);
    if (top >= 0)
    {
        uint drop = uint(max(0, top + 1 - kMantissaBits));
        uint3 m = shiftRightWide(a, drop);
        if (drop > 0u)
        {
            bool half = (shiftRightWide(a, drop - 1u).x & 1u) != 0u;
            bool sticky = anyBelow(a, drop - 1u);
            if (half && (sticky || ((m.x & 1u) != 0u)))
            {
                m = addWide(m, uint3(1u, 0u, 0u));
            }
        }
        precise Real whole = Real(m.y) * Real(4294967296.0) + Real(m.x);
        out = whole * pow2(int(drop)) * pow2(scale);
    }
    return out;
}

// normaliseRounded()'s units of a rounded weight r under a peak of binade field peakBinade.
uint3 tapUnits(float r, int peakBinade)
{
    uint3 out = uint3(0u, 0u, 0u);
    if (r > 0.0)
    {
        uint bits = asuint(r);
        int binade = int((bits >> 23) & 0xFFu);
        uint mantissa = (bits & 0x7FFFFFu) | ((binade > 0) ? 0x800000u : 0u);
        int shift = min(71, max(1, binade) - peakBinade + 25);
        if (shift >= 0)
        {
            out = shiftLeftWide(mantissa, uint(shift));
        }
        else if (shift > -32)
        {
            out = uint3(mantissa >> uint(-shift), 0u, 0u);
        }
    }
    return out;
}

int peakBinadeOf(float peak)
{
    return max(1, int((asuint(peak) >> 23) & 0xFFu));
}

// The reductions stay rolled: each unrolled stage is another barrier, and lavapipe's compile time
// grows steeply with the barrier count.
float groupMax(uint tid, float v)
{
    gsWord[tid].x = asuint(v);
    GroupMemoryBarrierWithGroupSync();
    [loop]
    for (uint w = kRoundThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            gsWord[tid].x = asuint(max(asfloat(gsWord[tid].x), asfloat(gsWord[tid + w].x)));
        }
        GroupMemoryBarrierWithGroupSync();
    }
    float out = asfloat(gsWord[0].x);
    GroupMemoryBarrierWithGroupSync();
    return out;
}

// (min, max, min, max) over the workgroup.
int4 groupBounds(uint tid, int4 v)
{
    gsWord[tid] = asuint(v);
    GroupMemoryBarrierWithGroupSync();
    [loop]
    for (uint w = kRoundThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            int4 a = asint(gsWord[tid]);
            int4 b = asint(gsWord[tid + w]);
            gsWord[tid] = asuint(int4(min(a.x, b.x), max(a.y, b.y), min(a.z, b.z), max(a.w, b.w)));
        }
        GroupMemoryBarrierWithGroupSync();
    }
    int4 out = asint(gsWord[0]);
    GroupMemoryBarrierWithGroupSync();
    return out;
}

uint4 groupCount(uint tid, uint4 v)
{
    gsWord[tid] = v;
    GroupMemoryBarrierWithGroupSync();
    [loop]
    for (uint w = kRoundThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            gsWord[tid] = gsWord[tid] + gsWord[tid + w];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    uint4 out = gsWord[0];
    GroupMemoryBarrierWithGroupSync();
    return out;
}

uint3 groupWide(uint tid, uint3 v)
{
    gsWord[tid] = uint4(v, 0u);
    GroupMemoryBarrierWithGroupSync();
    [loop]
    for (uint w = kRoundThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            gsWord[tid] = uint4(addWide(gsWord[tid].xyz, gsWord[tid + w].xyz), 0u);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    uint3 out = gsWord[0].xyz;
    GroupMemoryBarrierWithGroupSync();
    return out;
}

Real4 groupSum(uint tid, Real4 v)
{
    gsReal[tid] = v;
    GroupMemoryBarrierWithGroupSync();
    [loop]
    for (uint w = kRoundThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            gsReal[tid] = gsReal[tid] + gsReal[tid + w];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    Real4 out = gsReal[0];
    GroupMemoryBarrierWithGroupSync();
    return out;
}

// An inclusive scan of (run starts, last start + 1) over the workgroup's threads: the count by
// sum, the start by max. gsWord keeps the scan until the next reduction.
uint2 groupScan(uint tid, uint2 v)
{
    gsWord[tid] = uint4(v, 0u, 0u);
    GroupMemoryBarrierWithGroupSync();
    [loop]
    for (uint off = 1; off < kRoundThreads; off <<= 1)
    {
        uint2 other = (tid >= off) ? gsWord[tid - off].xy : uint2(0u, 0u);
        GroupMemoryBarrierWithGroupSync();
        uint2 mine = gsWord[tid].xy;
        gsWord[tid] = uint4(mine.x + other.x, max(mine.y, other.y), 0u, 0u);
        GroupMemoryBarrierWithGroupSync();
    }
    return gsWord[tid].xy;
}

void writeEntry(uint runSlot, uint count, float cx, float cy, int4 lohi)
{
    words[runSlot] = runSlot + kRunHeader;
    words[runSlot + 1] = count;
    words[runSlot + 2] = asuint(cx);
    words[runSlot + 3] = asuint(cy);
    words[runSlot + 4] = asuint(lohi.x);
    words[runSlot + 5] = asuint(lohi.y);
    words[runSlot + 6] = asuint(lohi.z);
    words[runSlot + 7] = asuint(lohi.w);
}

// BokehKernel::runs() of the taps tapValue() gives, row by row from dy = -hy, each row left to
// right, and lensCellCentre() of them. Each run is written whole by the thread holding its last
// tap, which finds the run's first tap by the scan's max, so no thread reads another's writes to
// the buffer.
void emitRuns(uint tid, uint taps, uint runSlot, int hx, int hy, Rounding R)
{
    uint w = uint(2 * hx + 1);
    uint n = w * uint(2 * hy + 1);
    uint capacity = (rp.runStride - kRunHeader) / 4u;
    uint carried = 0u;
    uint carriedStart = 0u;
    Real4 sums = Real4(Real(0.0), Real(0.0), Real(0.0), Real(0.0));
    int4 bounds = int4(0x7FFFFFFF, -0x7FFFFFFF, 0x7FFFFFFF, -0x7FFFFFFF);
    for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
    {
        uint base = chunk * kChunkTaps;
        if (base >= n)
        {
            break;
        }
        uint first = base + tid * kTapsPerThread;
        float v[kTapsPerThread + 2];
        [unroll]
        for (uint j = 0; j < kTapsPerThread + 2; ++j)
        {
            uint at = first + j;
            bool inside = (at >= 1u) && (at - 1u < n);
            v[j] = inside ? tapValue(taps, at - 1u, R) : 0.0;
        }
        bool starts[kTapsPerThread];
        bool ends[kTapsPerThread];
        uint localCount = 0u;
        uint localStart = 0u;
        [unroll]
        for (uint j = 0; j < kTapsPerThread; ++j)
        {
            uint i = first + j;
            uint col = i % w;
            float here = v[j + 1];
            bool lit = (i < n) && (here != 0.0);
            starts[j] = lit && ((col == 0u) || (v[j] != here));
            ends[j] = lit && ((col == w - 1u) || (v[j + 2] != here));
            if (starts[j])
            {
                localCount += 1u;
                localStart = i + 1u;
            }
            if (lit)
            {
                int dx = int(col) - hx;
                int dy = int(i / w) - hy;
                Real r = Real(here);
                sums += Real4(r, r * Real(dx), r * Real(dy), Real(0.0));
                bounds = int4(min(bounds.x, dx), max(bounds.y, dx), min(bounds.z, dy), max(bounds.w, dy));
            }
        }
        groupScan(tid, uint2(localCount, localStart));
        uint2 before = (tid > 0u) ? gsWord[tid - 1u].xy : uint2(0u, 0u);
        uint2 total = gsWord[kRoundThreads - 1u].xy;
        uint runIndex = carried + before.x;
        uint runStart = max(carriedStart, before.y);
        [unroll]
        for (uint j = 0; j < kTapsPerThread; ++j)
        {
            uint i = first + j;
            if (starts[j])
            {
                runIndex += 1u;
                runStart = i + 1u;
            }
            if (ends[j] && (runIndex - 1u < capacity))
            {
                uint at = runSlot + kRunHeader + 4u * (runIndex - 1u);
                uint startTap = runStart - 1u;
                words[at] = asuint(int(i / w) - hy);
                words[at + 1] = asuint(int(startTap % w) - hx);
                words[at + 2] = i - startTap + 1u;
                words[at + 3] = asuint(v[j + 1]);
            }
        }
        carried += total.x;
        carriedStart = max(carriedStart, total.y);
        GroupMemoryBarrierWithGroupSync();
    }
    Real4 all = groupSum(tid, sums);
    int4 box = groupBounds(tid, bounds);
    if (tid == 0u)
    {
        float cx = 0.0;
        float cy = 0.0;
        int4 lohi = int4(0, 0, 0, 0);
        if ((carried > 0u) && (all.x > Real(0.0)) && isfinite(all.x))
        {
            precise Real x = all.y / all.x;
            precise Real y = all.z / all.x;
            cx = float(x);
            cy = float(y);
            lohi = int4(min(0, -rp.capX - box.x), max(0, rp.capX - box.y), min(0, -rp.capY - box.z), max(0, rp.capY - box.w));
        }
        writeEntry(runSlot, (carried <= capacity) ? carried : kNone, cx, cy, lohi);
    }
}

// The peak weight of the n taps from word taps.
float slotPeak(uint tid, uint taps, uint n)
{
    float peak = 0.0;
    for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
    {
        uint i = chunk * kRoundThreads + tid;
        if (chunk * kRoundThreads >= n)
        {
            break;
        }
        if (i < n)
        {
            peak = max(peak, asfloat(words[taps + i]));
        }
    }
    return groupMax(tid, peak);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void zdefocus_round_fast(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint k = group.y;
    uint tid = local.x;
    // Every thread reads the same mask entry and header, so each branch is the whole workgroup's.
    if (slotWanted(k))
    {
        uint slot = rp.slotOffset + k * rp.slotStride;
        uint runSlot = rp.runOffset + k * rp.runStride;
        int hx = int(asfloat(words[slot]));
        int hy = int(asfloat(words[slot + 1]));
        if (hx < 0)
        {
            if (tid == 0u)
            {
                writeEntry(runSlot, kNone, 0.0, 0.0, int4(0, 0, 0, 0));
            }
        }
        else
        {
            uint taps = slot + kSlotHeader;
            uint n = uint(2 * hx + 1) * uint(2 * hy + 1);
            float peak = slotPeak(tid, taps, n);
            Rounding R = passThrough();
            bool rounds = ((rp.flags & kRoundExact) == 0u) && (rp.levels >= 1u) && ((hx != 0) || (hy != 0)) && (peak > 0.0);
            if (rounds)
            {
                R.mode = kModeLevels;
                R.step = Real(peak) / Real(rp.levels);
                Real sum = Real(0.0);
                for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
                {
                    uint i = chunk * kRoundThreads + tid;
                    if (chunk * kRoundThreads >= n)
                    {
                        break;
                    }
                    if (i < n)
                    {
                        sum += Real(roundedTap(asfloat(words[taps + i]), R));
                    }
                }
                R.sum = groupSum(tid, Real4(sum, Real(0.0), Real(0.0), Real(0.0))).x;
                if (!(R.sum > Real(0.0)) || !isfinite(R.sum))
                {
                    R = passThrough();
                }
            }
            emitRuns(tid, taps, runSlot, hx, hy, R);
        }
    }
}

// The box of a kernel's nonzero weights, as tracedQuantised() rounds only inside it.
struct Box
{
    uint taps;
    uint width;
    int x0;
    int y0;
    uint columns;
    uint n;
    int ox;
    int oy;
};

// The weight at index i of the box, row by row, and the one left of it in its row, 0 at the row's
// start; col is i's column.
float boxTap(Box b, uint i, out float left, out uint col)
{
    uint row = i / b.columns;
    col = i - row * b.columns;
    uint at = b.taps + (uint(b.y0) + row) * b.width + uint(b.x0) + col;
    left = (col > 0u) ? asfloat(words[at - 1u]) : 0.0;
    return asfloat(words[at]);
}

// weightMoments()'s sums of v at (dx, dy): (sum, x, y, squared distance).
Real4 momentTerms(Real v, int dx, int dy)
{
    return Real4(v, v * Real(dx), v * Real(dy), v * (Real(dx) * Real(dx) + Real(dy) * Real(dy)));
}

struct Harmonics
{
    Real4 h23;
    Real4 h45;
    Real4 h6;
    Real4 reach;
};

// weightHarmonics()'s terms of v at (dx, dy) about (cx, cy): h[m] as (re, im) pairs, reach[2 .. 5]
// in reach and reach[6] in h6.z.
Harmonics harmonicTerms(Real v, int dx, int dy, Real cx, Real cy)
{
    Real zx = Real(dx) - cx;
    Real zy = Real(dy) - cy;
    Real r = sqrt(zx * zx + zy * zy);
    Real hre[5];
    Real him[5];
    Real reach[5];
    Real mre = zx;
    Real mim = zy;
    Real rm = r;
    [unroll]
    for (uint m = 0; m < 5; ++m)
    {
        Real re = mre * zx - mim * zy;
        Real im = mre * zy + mim * zx;
        mre = re;
        mim = im;
        rm = rm * r;
        hre[m] = v * re;
        him[m] = v * im;
        reach[m] = v * rm;
    }
    Harmonics out;
    out.h23 = Real4(hre[0], him[0], hre[1], him[1]);
    out.h45 = Real4(hre[2], him[2], hre[3], him[3]);
    out.h6 = Real4(hre[4], him[4], reach[4], Real(0.0));
    out.reach = Real4(reach[0], reach[1], reach[2], reach[3]);
    return out;
}

Harmonics zeroHarmonics()
{
    Harmonics out;
    out.h23 = Real4(Real(0.0), Real(0.0), Real(0.0), Real(0.0));
    out.h45 = out.h23;
    out.h6 = out.h23;
    out.reach = out.h23;
    return out;
}

void addHarmonics(inout Harmonics a, Harmonics b)
{
    a.h23 += b.h23;
    a.h45 += b.h45;
    a.h6 += b.h6;
    a.reach += b.reach;
}

Harmonics groupHarmonics(uint tid, Harmonics a)
{
    Harmonics out;
    out.h23 = groupSum(tid, a.h23);
    out.h45 = groupSum(tid, a.h45);
    out.h6 = groupSum(tid, a.h6);
    out.reach = groupSum(tid, a.reach);
    return out;
}

Real pairLength(Real re, Real im)
{
    return sqrt(re * re + im * im);
}

// The kernel's own moments and harmonics, the bounds a candidate is held to.
struct Exact
{
    Real x;
    Real y;
    Real spread;
    Harmonics shape;
    Real shiftTolerance;
    Real spreadTolerance;
};

// keeps() of tracedQuantised(): whether the normalised candidate keeps the kernel's centroid,
// spread and harmonics.
bool keeps(uint tid, Box b, Rounding R, Exact e)
{
    Real4 moments = Real4(Real(0.0), Real(0.0), Real(0.0), Real(0.0));
    Harmonics shape = zeroHarmonics();
    for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
    {
        uint i = chunk * kRoundThreads + tid;
        if (chunk * kRoundThreads >= b.n)
        {
            break;
        }
        if (i < b.n)
        {
            float left;
            uint col;
            float w = boxTap(b, i, left, col);
            precise Real normalised = Real(octaveTap(w, R.peak, R.steps, R.octaves)) / R.sum;
            Real v = Real(narrowed(normalised));
            int dx = b.ox + int(col);
            int dy = b.oy + int(i / b.columns);
            moments += momentTerms(v, dx, dy);
            if (v != Real(0.0))
            {
                Harmonics t = harmonicTerms(v, dx, dy, e.x, e.y);
                t.reach = Real4(Real(0.0), Real(0.0), Real(0.0), Real(0.0));
                t.h6.z = Real(0.0);
                addHarmonics(shape, t);
            }
        }
    }
    Real4 m = groupSum(tid, moments);
    Harmonics h = groupHarmonics(tid, shape);
    bool kept = false;
    if (m.x > Real(0.0))
    {
        Real x = m.y / m.x;
        Real y = m.z / m.x;
        Real spread = m.w / m.x - x * x - y * y;
        Real dxc = x - e.x;
        Real dyc = y - e.y;
        kept = (sqrt(dxc * dxc + dyc * dyc) <= e.shiftTolerance) && (abs(spread - e.spread) <= e.spreadTolerance);
        Real4 a23 = h.h23 / m.x;
        Real4 a45 = h.h45 / m.x;
        Real4 a6 = h.h6 / m.x;
        kept = kept && (pairLength(a23.x - e.shape.h23.x, a23.y - e.shape.h23.y) <= kShapeKept * e.shape.reach.x);
        kept = kept && (pairLength(a23.z - e.shape.h23.z, a23.w - e.shape.h23.w) <= kShapeKept * e.shape.reach.y);
        kept = kept && (pairLength(a45.x - e.shape.h45.x, a45.y - e.shape.h45.y) <= kShapeKept * e.shape.reach.z);
        kept = kept && (pairLength(a45.z - e.shape.h45.z, a45.w - e.shape.h45.w) <= kShapeKept * e.shape.reach.w);
        kept = kept && (pairLength(a6.x - e.shape.h6.x, a6.y - e.shape.h6.y) <= kShapeKept * e.shape.h6.z);
    }
    return kept;
}

// tracedQuantised()'s choice for a kernel of the given peak: the rounding of the candidate with the
// fewest runs that keeps the shape, or passThrough() when none does.
Rounding tracedChoice(uint tid, uint taps, int hx, int hy, float peak)
{
    Rounding best = passThrough();
    uint width = uint(2 * hx + 1);
    uint n = width * uint(2 * hy + 1);
    int4 lit = int4(0x7FFFFFFF, -0x7FFFFFFF, 0x7FFFFFFF, -0x7FFFFFFF);
    for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
    {
        uint i = chunk * kRoundThreads + tid;
        if (chunk * kRoundThreads >= n)
        {
            break;
        }
        if ((i < n) && (asfloat(words[taps + i]) != 0.0))
        {
            int x = int(i % width);
            int y = int(i / width);
            lit = int4(min(lit.x, x), max(lit.y, x), min(lit.z, y), max(lit.w, y));
        }
    }
    lit = groupBounds(tid, lit);
    Box b;
    b.taps = taps;
    b.width = width;
    b.x0 = lit.x;
    b.y0 = lit.z;
    b.columns = uint(lit.y - lit.x + 1);
    b.n = b.columns * uint(lit.w - lit.z + 1);
    b.ox = lit.x - hx;
    b.oy = lit.z - hy;

    Real4 moments = Real4(Real(0.0), Real(0.0), Real(0.0), Real(0.0));
    int deepest = 0;
    uint runs = 0u;
    for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
    {
        uint i = chunk * kRoundThreads + tid;
        if (chunk * kRoundThreads >= b.n)
        {
            break;
        }
        if (i < b.n)
        {
            float left;
            uint col;
            float w = boxTap(b, i, left, col);
            moments += momentTerms(Real(w), b.ox + int(col), b.oy + int(i / b.columns));
            if (w > 0.0)
            {
                precise Real ratio = Real(peak) / Real(w);
                deepest = max(deepest, clamp(binadeOf(ratio), 0, int(kOctaves[kLadders - 1u])));
            }
            if ((w != 0.0) && ((col == 0u) || (w != left)))
            {
                runs += 1u;
            }
        }
    }
    Real4 m = groupSum(tid, moments);
    uint4 counted = groupCount(tid, uint4(runs, 0u, 0u, 0u));
    int deepestAll = groupBounds(tid, int4(0, deepest, 0, 0)).y;
    uint bestRuns = counted.x;
    uint ladders = kLadders;
    [unroll]
    for (uint l = kLadders; l > 0u; --l)
    {
        if (int(kOctaves[l - 1u]) >= deepestAll)
        {
            ladders = l;
        }
    }

    Exact e;
    e.x = Real(0.0);
    e.y = Real(0.0);
    e.spread = Real(0.0);
    if (m.x > Real(0.0))
    {
        e.x = m.y / m.x;
        e.y = m.z / m.x;
        e.spread = m.w / m.x - e.x * e.x - e.y * e.y;
    }
    e.shiftTolerance = kShiftKept * sqrt(e.x * e.x + e.y * e.y) + kShiftFloorPx;
    e.spreadTolerance = kSpreadKept * e.spread;
    Harmonics shape = zeroHarmonics();
    Real lightSum = Real(0.0);
    for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
    {
        uint i = chunk * kRoundThreads + tid;
        if (chunk * kRoundThreads >= b.n)
        {
            break;
        }
        if (i < b.n)
        {
            float left;
            uint col;
            float w = boxTap(b, i, left, col);
            if (w != 0.0)
            {
                lightSum += Real(w);
                addHarmonics(shape, harmonicTerms(Real(w), b.ox + int(col), b.oy + int(i / b.columns), e.x, e.y));
            }
        }
    }
    e.shape = groupHarmonics(tid, shape);
    Real harmonicSum = groupSum(tid, Real4(lightSum, Real(0.0), Real(0.0), Real(0.0))).x;
    if (harmonicSum > Real(0.0))
    {
        e.shape.h23 /= harmonicSum;
        e.shape.h45 /= harmonicSum;
        e.shape.h6 /= harmonicSum;
        e.shape.reach /= harmonicSum;
    }

    int peakBinade = peakBinadeOf(peak);
    // One candidate per iteration, with a single copy of each tap loop: unrolling the ladders made
    // lavapipe's pipeline compile take minutes.
    [loop]
    for (uint c = 0; c < kCandidates; ++c)
    {
        uint steps = kStepsPerOctave[c / kLadders];
        uint octaves = kOctaves[c % kLadders];
        bool wanted = (c % kLadders) < ladders;
        uint3 units = uint3(0u, 0u, 0u);
        for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
        {
            uint i = chunk * kRoundThreads + tid;
            if (!wanted || (chunk * kRoundThreads >= b.n))
            {
                break;
            }
            if (i < b.n)
            {
                float left;
                uint col;
                float w = boxTap(b, i, left, col);
                units = addWide(units, tapUnits(octaveTap(w, peak, steps, octaves), peakBinade));
            }
        }
        uint3 total = groupWide(tid, units);
        Real sum = wideToReal(total, peakBinade - 127 - 48);
        bool normalised = wanted && any(total != uint3(0u, 0u, 0u)) && (sum > Real(0.0)) && isfinite(sum);
        uint counted = 0u;
        for (uint chunk = 0; chunk < kMaxChunks; ++chunk)
        {
            uint i = chunk * kRoundThreads + tid;
            if (!normalised || (chunk * kRoundThreads >= b.n))
            {
                break;
            }
            if (i < b.n)
            {
                float left;
                uint col;
                float w = boxTap(b, i, left, col);
                precise Real here = Real(octaveTap(w, peak, steps, octaves)) / sum;
                precise Real before = Real(octaveTap(left, peak, steps, octaves)) / sum;
                float v = narrowed(here);
                float u = narrowed(before);
                if ((v != 0.0) && ((col == 0u) || (v != u)))
                {
                    counted += 1u;
                }
            }
        }
        uint candidateRuns = groupCount(tid, uint4(counted, 0u, 0u, 0u)).x;
        if (tid == 0u)
        {
            gsCandidateSum[c] = sum;
            gsCandidateRuns[c] = normalised ? candidateRuns : kNone;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // The CPU's ladder walk. Every value it reads is the whole workgroup's, so each branch, and each
    // barrier keeps() reaches, is uniform.
    bool done = false;
    [loop]
    for (uint c = 0; c < kCandidates; ++c)
    {
        uint l = c % kLadders;
        if (l == 0u)
        {
            done = false;
        }
        uint runs = gsCandidateRuns[c];
        bool active = !done && (runs != kNone);
        if (active && (runs >= bestRuns))
        {
            bool later = false;
            for (uint j = l + 1u; j < kLadders; ++j)
            {
                uint next = gsCandidateRuns[c - l + j];
                later = later || ((next != kNone) && (next < bestRuns));
            }
            if (!later)
            {
                done = true;
                active = false;
            }
        }
        if (active)
        {
            Rounding r;
            r.mode = kModeOctaves;
            r.peak = peak;
            r.step = Real(1.0);
            r.steps = kStepsPerOctave[c / kLadders];
            r.octaves = kOctaves[l];
            r.sum = gsCandidateSum[c];
            if (keeps(tid, b, r, e))
            {
                if (runs < bestRuns)
                {
                    best = r;
                    bestRuns = runs;
                }
                done = true;
            }
        }
    }
    return best;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void zdefocus_round_accurate(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint k = group.y;
    uint tid = local.x;
    // Every thread reads the same mask entry and header, so each branch is the whole workgroup's.
    if (slotWanted(k))
    {
        uint slot = rp.slotOffset + k * rp.slotStride;
        uint runSlot = rp.runOffset + k * rp.runStride;
        int hx = int(asfloat(words[slot]));
        int hy = int(asfloat(words[slot + 1]));
        if (hx < 0)
        {
            if (tid == 0u)
            {
                writeEntry(runSlot, kNone, 0.0, 0.0, int4(0, 0, 0, 0));
            }
        }
        else
        {
            uint taps = slot + kSlotHeader;
            uint n = uint(2 * hx + 1) * uint(2 * hy + 1);
            float peak = slotPeak(tid, taps, n);
            Rounding R = passThrough();
            if (((rp.flags & kRoundExact) == 0u) && ((hx != 0) || (hy != 0)) && (peak > 0.0))
            {
                R = tracedChoice(tid, taps, hx, hy, peak);
            }
            if (((rp.flags & kRoundChoice) != 0u) && (tid == 0u))
            {
                words[rp.choiceOffset + 2u * k] = R.steps;
                words[rp.choiceOffset + 2u * k + 1u] = R.octaves;
            }
            emitRuns(tid, taps, runSlot, hx, hy, R);
        }
    }
}
