// The rays of a lens table's entries, each traced as its exact difference from the entry's chief ray,
// which the CPU recorded in double precision: Optics::traceDeltas() equation by equation. Then the
// measurements LensTableBuilder fits a kernel from, and the kernel's rim outline and spot mesh by the
// rules of its traceOutline(), traceMesh() and meshAgreement(). No helper returns early and no loop is
// bounded by a push constant: some releases of the CI's software driver crash compiling either.

// Optics::DeltaSurface.
struct Surface
{
    int kind;
    int flags;
    int firstTerm;
    int termCount;
    // xyz with travel, cosine and gradientLength.
    float4 point;
    float4 direction;
    float4 normal;
    // eta, refractedCosine, bend, rimExcess.
    float4 refraction;
    // perSemi, then the curvatures.
    float4 curvature;
    // flatX, flatY, conicX, conicY.
    float4 conic;
    // root, numerator, slopeX, slopeY.
    float4 sag;
    // radius, termScale, termOrigin.
    float4 series;
};

// GpuLensTable.cpp's EntryHead.
struct Entry
{
    uint firstSurface;
    uint surfaceCount;
    // Rays kept: every row's, or rows grid / 2 on of a bundle mirror symmetric in y.
    uint rayCount;
    uint firstRow;
    uint grid;
    uint flags;
    uint rings;
    // Where the entry's vertices start in meshes.
    uint firstPacked;
    // xyz with perDistance and exitTravel.
    float4 direction;
    float4 exitDirection;
    // exitSlope, and the task frame's cosine and sine.
    float4 exitSlopeFrame;
    // In the task frame: the chief ray's stop crossing, its landing from the task's chief landing, its
    // slope, and the coarse grid's half extent with the squared reach.
    float4 stopLanding;
    float4 slopeWindow;
    // The defocus that is the same for every ray, then the factors of r cos, r^power and cos^2.
    float4 terms0;
    // The impression's exponent, the ripple's size and phase per squared radius, the lobes' size.
    float4 terms1;
    // The lobes' count, power and phase.
    float4 terms2;
    // In the task frame: where the chief ray crosses the first surface, in its semi-diameters.
    float4 firstCrossing;
};

struct Push
{
    uint entries;
    // Rays between one entry's first and the next's.
    uint raysPerEntry;
    // The coarse grid's extent in this pass, of the first's.
    float narrowed;
    // The phase of the kernels with several, and this pass's pair of counts.
    uint phase;
    uint pass;
    // Vertices a side of the spot meshes.
    uint meshN;
    // Vertices the meshes use, and how many of those a symmetric entry's upper half has.
    uint vertices;
    uint upperVertices;
    // Items a thread takes from a queue at a time.
    uint chunk;
    // Bit 0: the meshes come with slopes; bit 1: with footprints.
    uint wanted;
    // Vertices of all the entries in meshes.
    uint packedVertices;
    // The rest is for the kernels that finish a channel, in which places are an entry's position in the
    // channel: the defocuses in rows, rowPlaces apart.
    uint places;
    uint rowPlaces;
    // Field positions a side of a square of them, or 0 for a row's along the radius.
    uint fieldSide;
    // The first of this batch's items and entries in the channel's, and how many items it has.
    uint firstItem;
    uint items;
    uint firstEntry;
    // Vertices an item's finished mesh comes with.
    uint outVertices;
    // Whether every entry of the channel that has light is at hand.
    uint finish;
    // The share of a mesh's light its reach leaves out.
    float tail;
};

StructuredBuffer<Entry> entries;
StructuredBuffer<Surface> surfaces;
StructuredBuffer<float> termValues;
// kResultWords an entry; see the kWord constants.
RWStructuredBuffer<uint> results;
// Stop crossing in stop radii, and landing from the chief ray's in mm.
RWStructuredBuffer<float4> rays;
// A coarse ray's hit, then a fine ray's state: kInvalidRay, or whether a rim blocks it in bit 0 and above it
// one more than the next ray of its bucket.
RWStructuredBuffer<uint> packed;
// The outlines' directions as cosine and sine, then the meshes' vertices, the upper half's first, then for
// every vertex of a square mesh its place among those, or kNoPlace, and kInStop.
StructuredBuffer<uint> tables;
// kBuckets x kBuckets an entry over the stop: one more than a fine ray that crosses it there, or 0.
RWStructuredBuffer<uint> heads;
// Two a pass: how many items it has, and how many its threads have taken.
RWStructuredBuffer<uint> counts;
// kDirections an entry: the distance that the outline's reach allows, and where to start from.
RWStructuredBuffer<float2> directions;
// kDirections an entry: RimOutline's r, then its rLow.
RWStructuredBuffer<float> outlines;
// meshN x meshN an entry, as the four after it: kUntried, kSolved or kFailed.
RWStructuredBuffer<uint> states;
// The front-plane point that was aimed at the vertex, and its landing.
RWStructuredBuffer<float4> vertices;
// d(stop)/d(front) there.
RWStructuredBuffer<float4> jacobians;
// The slope and the footprint.
RWStructuredBuffer<float4> extras;
// The vertices a pass aims: four times the vertex, plus the neighbour it starts from.
RWStructuredBuffer<uint> work;
// The landings of every entry's vertices, then their slopes, then their footprints.
RWStructuredBuffer<uint> meshes;
// The reach of every item in mm, or kUnfinished.
RWStructuredBuffer<uint> finished;
// Every place's entry whose light it holds, kWaits or kNone; then every item's place.
StructuredBuffer<uint> sources;
// As meshes, for the batch's items.
RWStructuredBuffer<uint> extended;
[[vk::push_constant]] ConstantBuffer<Push> params;

static const uint kSymmetric = 1;
static const uint kPupil = 2;
static const uint kRadial = 4;

static const int kPlane = 0;
static const int kQuadric = 1;
static const int kAsphere = 2;

static const int kStop = 1;
static const int kRefracts = 2;
static const int kVirtual = 4;
static const int kRim = 8;
static const int kOddTerms = 16;

static const float kConverged = 1e-4;
static const int kChiefEvaluations = 6;
static const int kBaseEvaluations = 20;
static const float kLeastRate = 1e-6;
static const float kLargestStep = 10.0;
static const float kBehindTolerance = 1e-5;

// Must match GpuLensTable.cpp.
static const uint kResultWords = 128;
static const uint kWordFound = 0;
static const uint kWordInside = 1;
static const uint kWordLit = 2;
static const uint kWordTail = 3;
static const uint kWordMap = 4;
static const uint kWordOffset = 8;
static const uint kWordBox = 10;
static const uint kWordCentre = 14;
static const uint kWordOther = 15;
static const uint kWordRings = 16;
static const uint kWordMeanStop = 112;
static const uint kWordMeanLanding = 114;
static const uint kWordBracket = 116;
static const uint kWordMade = 118;
static const uint kWordCuts = 119;
static const uint kWordGrown = 120;
static const uint kWordAgreement = 121;
static const uint kWordDraws = 122;
static const uint kWordAimed = 123;
static const uint kMaxRings = 32;

static const uint kGroup = 64;
static const uint kInvalidRay = 0x80000000u;

// RimOutline's kSamples and kReach.
static const uint kSamples = 65;
static const uint kDirections = 2 * kSamples;
static const float kReach = 1.5;
static const float kPi = 3.14159265358979;

static const uint kBuckets = 40;
static const float kBucketReach = kReach + 0.25;

static const uint kUntried = 0;
static const uint kSolved = 1;
static const uint kFailed = 2;

struct SagChange
{
    float sag;
    float2 gradient;
    bool inside;
};

struct Hit
{
    float2 stop;
    float2 landing;
    float2 slope;
    float2 foot;
    bool valid;
    bool blocked;
};

SagChange asphereChange(Surface f, float2 o)
{
    const float c = f.curvature.z, conic = f.conic.w, root0 = f.sag.x, numerator = f.sag.y;
    const float2 at = f.point.xy + o;
    const float squared = o.x * (2.0 * f.point.x + o.x) + o.y * (2.0 * f.point.y + o.y);
    const float radicand = 1.0 - conic * (numerator + squared);
    SagChange change;
    change.inside = radicand > 0.0;
    const float root = sqrt(change.inside ? radicand : 1.0);
    const float rootFell = conic * squared / (root + root0);
    float half = 0.5 * c * rootFell / (root * root0);
    float w = squared * f.series.y;
    if ((f.flags & kOddTerms) != 0) {
        w = w / (sqrt(dot(at, at)) + f.series.x + 1e-20);
    }
    const float u = f.series.z + w;
    float sagTerms = 0.0, slopeTerms = 0.0;
    for (int k = f.termCount - 1; k >= 0; --k) {
        sagTerms = sagTerms * u + termValues[f.firstTerm + k];
        slopeTerms = slopeTerms * u + termValues[f.firstTerm + f.termCount + k];
    }
    half += slopeTerms * w;
    change.sag = c * (squared * (1.0 + root0) + numerator * rootFell) / ((1.0 + root) * (1.0 + root0)) + sagTerms * w;
    change.gradient = 2.0 * half * at + f.sag.zw * o;
    return change;
}

SagChange biconicChange(Surface f, float2 o)
{
    const float root0 = f.sag.x, numerator0 = f.sag.y;
    const float2 squared = o * (2.0 * f.point.xy + o);
    const float numerator = dot(f.curvature.yz, squared), fall = dot(f.conic.zw, squared);
    const float radicand = root0 * root0 - fall;
    SagChange change;
    change.inside = radicand > 0.0;
    const float root = sqrt(change.inside ? radicand : 1.0);
    const float rootRise = -fall / (root + root0);
    const float perDepths = 1.0 / ((1.0 + root) * (1.0 + root0));
    change.sag = (numerator * (1.0 + root0) - numerator0 * rootRise) * perDepths;
    // The gradient is x (2 curvatureX / (1 + root) + conicX numerator / q), q = root (1 + root)^2.
    const float q0 = root0 * (1.0 + root0) * (1.0 + root0), q = root * (1.0 + root) * (1.0 + root);
    const float qRise = rootRise * (1.0 + 2.0 * (root + root0) + root * root + root * root0 + root0 * root0);
    const float spread = (numerator - numerator0 * qRise / q0) / q;
    const float2 slope = f.conic.zw * spread - 2.0 * f.curvature.yz * rootRise * perDepths;
    change.gradient = slope * (f.point.xy + o) + f.sag.zw * o;
    return change;
}

SagChange sagChange(Surface f, float2 o)
{
    SagChange change;
    if (f.kind == kAsphere) {
        change = asphereChange(f, o);
    } else {
        change = biconicChange(f, o);
    }
    return change;
}

// Along d from o: how far the surface's base conic is, or the closest approach to it.
float distanceToBase(Surface f, float3 o, float3 d)
{
    const float toPlane = -(f.point.z + o.z) / d.z;
    const float2 at = f.point.xy + o.xy + toPlane * d.xy;
    const float a = dot(f.curvature.yzw, d * d);
    const float b = dot(f.curvature.yz, at * d.xy) - d.z;
    const float g = dot(f.curvature.yz, at * at);
    const float discriminant = b * b - a * g;
    const float root = sqrt(max(discriminant, 0.0));
    const float q = b > 0.0 ? -b - root : root - b;
    const float hit = q != 0.0 ? g / q : 0.0;
    return toPlane + (discriminant >= 0.0 ? hit : -b / a);
}

// The distance along d to a surface with no closed form: Newton's method from the chief ray's own path
// length, then from the base conic, halving a step that leaves the conic.
float solveDistance(Surface f, float3 o, float3 d, inout bool valid)
{
    const float2 gradient0 = f.normal.xy * f.normal.w;
    float s = 0.0, step = 0.0;
    bool live = valid, found = false;
    for (int i = 0; i < kChiefEvaluations && live; ++i) {
        const SagChange change = sagChange(f, o.xy + s * d.xy);
        const float residual = o.z + s * d.z - change.sag;
        const float rate = d.z - dot(gradient0 + change.gradient, d.xy);
        live = change.inside && rate > kLeastRate;
        if (live) {
            s += clamp(-residual / rate, -kLargestStep, kLargestStep);
            found = abs(residual) < kConverged;
            live = !found;
        }
    }
    live = valid && !found;
    if (live) {
        s = distanceToBase(f, o, d);
    }
    for (int j = 0; j < kBaseEvaluations && live; ++j) {
        const float t = s + step;
        const SagChange change = sagChange(f, o.xy + t * d.xy);
        if (change.inside) {
            const float residual = o.z + t * d.z - change.sag;
            const float rate = d.z - dot(gradient0 + change.gradient, d.xy);
            s = t;
            live = abs(rate) > kLeastRate;
            if (live) {
                const float next = -residual / rate;
                if (abs(residual) < kConverged) {
                    s += next;
                    found = rate > 0.0;
                    live = false;
                }
                step = clamp(next, -kLargestStep, kLargestStep);
            }
        } else {
            live = step != 0.0;
            step *= 0.5;
        }
    }
    valid = valid && found;
    return s;
}

float2 toLens(Entry e, float2 v)
{
    const float2 frame = e.exitSlopeFrame.zw;
    return float2(frame.x * v.x - frame.y * v.y, frame.y * v.x + frame.x * v.y);
}

float2 fromLens(Entry e, float2 v)
{
    const float2 frame = e.exitSlopeFrame.zw;
    return float2(frame.x * v.x + frame.y * v.y, frame.x * v.y - frame.y * v.x);
}

// Optics::PupilTerms::deltaZAt() with the task's field position folded in.
float pupilDefocus(Entry e, float2 stop)
{
    const float r = length(stop);
    const float phi = r > 1e-6 ? atan2(stop.y, stop.x) : 0.0;
    const float cosine = r > 1e-6 ? stop.x / r : 1.0;
    float z = e.terms0.x + e.terms0.y * r * cosine + e.terms0.w * cosine * cosine;
    if (r > 0.0) {
        z += e.terms0.z * pow(r, e.terms1.x);
        z += e.terms1.w * pow(r, e.terms2.y) * cos(e.terms2.x * phi - e.terms2.z);
    }
    z += e.terms1.y * sin(e.terms1.z * r * r);
    return z;
}

// The ray through the front vertex plane at offset, in the task frame, from the chief ray's crossing.
Hit traceOffset(Entry e, float2 offset)
{
    const float2 start = toLens(e, offset);
    float3 o = float3(start, 0.0);
    float3 change = 0.0;
    {
        const float per = e.direction.w;
        // How much longer the ray's way from the object point is, relative to the chief ray's.
        const float q = (2.0 * dot(e.direction.xy, start) + dot(start, start) * per) * per;
        const float longer = q / (1.0 + sqrt(1.0 + q)), scale = 1.0 / (1.0 + longer);
        change = (float3(start * per, 0.0) - e.direction.xyz * longer) * scale;
    }
    float2 stop = 0.0, first = 0.0;
    bool valid = true, blocked = false;
    for (uint i = 0; i < e.surfaceCount && valid; ++i) {
        const Surface f = surfaces[e.firstSurface + i];
        const float3 d = f.direction.xyz + change;
        o += f.point.w * change;
        valid = d.z > 0.0;
        float s = 0.0;
        float3 normal = 0.0;
        if (f.kind == kPlane) {
            s = -o.z / d.z;
            o = float3(o.xy + s * d.xy, 0.0);
        } else if (f.kind == kQuadric) {
            const float3 curvature = f.curvature.yzw;
            const float g = 2.0 * dot(f.normal.xyz, o) + dot(curvature, o * o);
            const float b = dot(f.normal.xyz + curvature * o, d);
            const float a = curvature.z * (1.0 - dot(f.conic.xy, d.xy * d.xy));
            const float discriminant = b * b - a * g;
            s = -g / (b - sqrt(max(discriminant, 0.0)));
            o += s * d;
            normal = curvature * o;
            valid = valid && discriminant >= 0.0 && f.normal.z + normal.z <= 0.0;
        } else {
            s = solveDistance(f, o, d, valid);
            o += s * d;
            const SagChange at = sagChange(f, o.xy);
            valid = valid && at.inside;
            const float2 u = at.gradient;
            const float length0 = f.normal.w;
            const float q = 2.0 * length0 * dot(f.normal.xy, u) + dot(u, u);
            const float length1 = sqrt(max(length0 * length0 + q, 0.0));
            normal = (float3(u, 0.0) - f.normal.xyz * (q / (length1 + length0))) / length1;
        }
        if (i > 0 && (f.flags & kVirtual) == 0) {
            valid = valid && f.point.w + s > -kBehindTolerance;
        }
        if (i == 0) {
            first = o.xy * f.curvature.x;
        }
        if ((f.flags & kStop) != 0) {
            stop = o.xy * f.curvature.x;
        }
        if ((f.flags & kRim) != 0) {
            blocked = blocked || f.refraction.w + dot(o.xy, 2.0 * f.point.xy + o.xy) > 0.0;
        }
        if ((f.flags & kRefracts) != 0) {
            // The refracted direction is eta d - bend n with bend = eta cosine + refracted.
            const float eta = f.refraction.x, refracted0 = f.refraction.y;
            const float cosine = dot(f.normal.xyz, change) + dot(normal, d);
            const float squared = eta * eta * cosine * (2.0 * f.direction.w + cosine);
            const float refractedSquared = refracted0 * refracted0 + squared;
            const float refracted = sqrt(max(refractedSquared, 0.0));
            const float bendMore = eta * cosine + squared / (refracted + refracted0);
            valid = valid && refractedSquared >= 0.0 && f.direction.w + cosine <= 0.0;
            change = eta * change - normal * (f.refraction.z + bendMore) - f.normal.xyz * bendMore;
        }
    }
    const float3 leaving = e.exitDirection.xyz + change;
    valid = valid && leaving.z > kLeastRate;
    o += e.exitDirection.w * change;
    o.xy += -o.z / leaving.z * leaving.xy;
    const float2 slope = (change.xy - e.exitSlopeFrame.xy * change.z) / leaving.z;

    Hit hit;
    hit.stop = e.stopLanding.xy + fromLens(e, stop);
    hit.landing = e.stopLanding.zw + fromLens(e, o.xy);
    hit.slope = e.slopeWindow.xy + fromLens(e, slope);
    hit.foot = e.firstCrossing.xy + fromLens(e, first);
    if ((e.flags & kPupil) != 0) {
        hit.landing += pupilDefocus(e, hit.stop) * hit.slope;
    }
    hit.valid = valid;
    hit.blocked = blocked;
    return hit;
}

// Ray k's place in the grid, from -1 to 1.
float2 gridPlace(Entry e, uint k)
{
    const float2 cell = float2(k % e.grid, e.firstRow + k / e.grid);
    return 2.0 * (cell + 0.5) / float(e.grid) - 1.0;
}

uint2 bucketOf(float2 stop)
{
    return uint2(clamp(int2((stop + kBucketReach) / (2.0 * kBucketReach) * float(kBuckets)), 0, int(kBuckets) - 1));
}

float loadFloat(uint at)
{
    return asfloat(results[at]);
}

float2 loadFloat2(uint at)
{
    return float2(loadFloat(at), loadFloat(at + 1));
}

void storeFloat2(uint at, float2 v)
{
    results[at] = asuint(v.x);
    results[at + 1] = asuint(v.y);
}

[numthreads(64, 1, 1)]
void lensdelta_coarse(uint3 id: SV_DispatchThreadID)
{
    if (id.x < params.raysPerEntry && id.y < params.entries && results[id.y * kResultWords + kWordFound] == 0) {
        const Entry e = entries[id.y];
        if (id.x < e.rayCount) {
            const Hit hit = traceOffset(e, gridPlace(e, id.x) * (e.slopeWindow.z * params.narrowed));
            packed[id.y * params.raysPerEntry + id.x] = hit.valid && dot(hit.stop, hit.stop) <= e.slopeWindow.w ? 1 : 0;
        }
    }
}

groupshared int gLeft;
groupshared int gRight;
groupshared int gBottom;
groupshared int gTop;

// One group an entry, as every kernel below but the fine rays'.
[numthreads(64, 1, 1)]
void lensdelta_bounds(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords, first = group.x * params.raysPerEntry;
    const bool search = results[base + kWordFound] == 0;
    if (local == 0) {
        gLeft = 0x7fffffff;
        gRight = -1;
        gBottom = 0x7fffffff;
        gTop = -1;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = local; k < e.rayCount && search; k += kGroup) {
        if (packed[first + k] != 0) {
            const int x = int(k % e.grid), y = int(e.firstRow + k / e.grid);
            InterlockedMin(gLeft, x);
            InterlockedMax(gRight, x);
            InterlockedMin(gBottom, y);
            InterlockedMax(gTop, y);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (local == 0 && search && gRight >= 0) {
        const float extent = e.slopeWindow.z * params.narrowed, n = float(e.grid);
        const float2 low = extent * (2.0 * (float2(gLeft, gBottom) + 0.5) / n - 1.0);
        const float2 high = extent * (2.0 * (float2(gRight, gTop) + 0.5) / n - 1.0);
        float2 centre = 0.5 * (low + high), half = 0.5 * (high - low) + 2.0 * extent / n;
        if ((e.flags & kSymmetric) != 0) {
            centre.y = 0.0;
            half.y = high.y + 2.0 * extent / n;
        }
        storeFloat2(base + kWordBox, centre);
        storeFloat2(base + kWordBox + 2, half);
        results[base + kWordFound] = 1;
    }
}

[numthreads(64, 1, 1)]
void lensdelta_fine(uint3 id: SV_DispatchThreadID)
{
    if (id.x < params.raysPerEntry && id.y < params.entries) {
        const Entry e = entries[id.y];
        const uint base = id.y * kResultWords, at = id.y * params.raysPerEntry + id.x;
        if (id.x < e.rayCount) {
            uint ray = kInvalidRay;
            if (results[base + kWordFound] != 0) {
                const float2 centre = loadFloat2(base + kWordBox), half = loadFloat2(base + kWordBox + 2);
                const Hit hit = traceOffset(e, centre + gridPlace(e, id.x) * half);
                rays[at] = float4(hit.stop, hit.landing);
                if (hit.valid) {
                    uint next = 0;
                    if (all(abs(hit.stop) < kBucketReach)) {
                        const uint2 bucket = bucketOf(hit.stop);
                        InterlockedExchange(heads[(id.y * kBuckets + bucket.y) * kBuckets + bucket.x], id.x + 1, next);
                    }
                    ray = (next << 1) | (hit.blocked ? 1u : 0u);
                }
            }
            packed[at] = ray;
        }
    }
}

bool insideStop(uint ray, float4 r)
{
    return ray != kInvalidRay && dot(r.xy, r.xy) <= 1.0;
}

groupshared uint gInside;
groupshared uint gLit;
groupshared float4 gSum[64];
groupshared float4 gSum2[64];

// How many rays cross the stop, how many of those pass every rim, and their mean crossing and landing.
[numthreads(64, 1, 1)]
void lensdelta_mean(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords, first = group.x * params.raysPerEntry;
    if (local == 0) {
        gInside = 0;
        gLit = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    float4 sum = 0.0;
    uint inside = 0, lit = 0;
    for (uint k = local; k < e.rayCount; k += kGroup) {
        const uint ray = packed[first + k];
        const float4 r = rays[first + k];
        if (insideStop(ray, r)) {
            ++inside;
            if ((ray & 1) == 0) {
                ++lit;
                sum += r;
            }
        }
    }
    gSum[local] = sum;
    InterlockedAdd(gInside, inside);
    InterlockedAdd(gLit, lit);
    GroupMemoryBarrierWithGroupSync();
    if (local == 0) {
        float4 total = 0.0;
        for (uint i = 0; i < kGroup; ++i) {
            total += gSum[i];
        }
        total /= max(float(gLit), 1.0);
        const bool symmetric = (e.flags & kSymmetric) != 0;
        if (symmetric) {
            total.yw = 0.0;
        }
        results[base + kWordInside] = symmetric ? 2 * gInside : gInside;
        results[base + kWordLit] = symmetric ? 2 * gLit : gLit;
        storeFloat2(base + kWordMeanStop, total.xy);
        storeFloat2(base + kWordMeanLanding, total.zw);
        storeFloat2(base + kWordBracket, float2(1.0, 0.6));
    }
}

// The least-squares affine map from stop to sensor, from moments about the means: about the origin a
// bundle cut to a corner of the stop would lose its digits.
[numthreads(64, 1, 1)]
void lensdelta_map(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords, first = group.x * params.raysPerEntry;
    const float4 mean = float4(loadFloat2(base + kWordMeanStop), loadFloat2(base + kWordMeanLanding));
    float4 stops = 0.0, landings = 0.0;
    for (uint k = local; k < e.rayCount; k += kGroup) {
        const uint ray = packed[first + k];
        const float4 r = rays[first + k];
        if (insideStop(ray, r) && (ray & 1) == 0) {
            const float4 c = r - mean;
            stops.xyz += float3(c.x * c.x, c.x * c.y, c.y * c.y);
            landings += float4(c.x * c.z, c.y * c.z, c.x * c.w, c.y * c.w);
        }
    }
    gSum[local] = stops;
    gSum2[local] = landings;
    GroupMemoryBarrierWithGroupSync();
    if (local == 0) {
        float4 s = 0.0, h = 0.0;
        for (uint i = 0; i < kGroup; ++i) {
            s += gSum[i];
            h += gSum2[i];
        }
        if ((e.flags & kSymmetric) != 0) {
            s.y = 0.0;
            h.yz = 0.0;
        }
        const float determinant = s.x * s.z - s.y * s.y;
        float4 map = 0.0;
        if (determinant > 1e-10 * s.x * s.z) {
            map = float4(h.x * s.z - h.y * s.y, h.y * s.x - h.x * s.y, h.z * s.z - h.w * s.y, h.w * s.x - h.z * s.y) / determinant;
        }
        storeFloat2(base + kWordMap, map.xy);
        storeFloat2(base + kWordMap + 2, map.zw);
        storeFloat2(base + kWordOffset, mean.zw - float2(dot(map.xy, mean.xy), dot(map.zw, mean.xy)));
    }
}

// Where a landing lies in the map's frame, whose unit circle is the stop's rim under a perfect lens.
float mappedRadius(float4 map, float2 offset, float2 landing)
{
    const float determinant = map.x * map.w - map.y * map.z;
    const float2 at = landing - offset;
    const float2 back = float2(map.w * at.x - map.y * at.y, map.x * at.y - map.z * at.x);
    return determinant != 0.0 ? length(back / determinant) : 0.0;
}

static const uint kBins = 512;
groupshared uint gHistogram[kBins];
groupshared uint gBelow;

// The mapped radius 98% of the passing rays land inside, from 1 to 1.6: each run narrows the bracket to
// one of its bins.
[numthreads(64, 1, 1)]
void lensdelta_tail(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords, first = group.x * params.raysPerEntry;
    const float4 map = float4(loadFloat2(base + kWordMap), loadFloat2(base + kWordMap + 2));
    const float2 offset = loadFloat2(base + kWordOffset), bracket = loadFloat2(base + kWordBracket);
    const uint lit = results[base + kWordLit];
    [unroll]
    for (uint z = 0; z < kBins / kGroup; ++z) {
        gHistogram[local * (kBins / kGroup) + z] = 0;
    }
    if (local == 0) {
        gBelow = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = local; k < e.rayCount && bracket.y > 0.0; k += kGroup) {
        const uint ray = packed[first + k];
        const float4 r = rays[first + k];
        if (insideStop(ray, r) && (ray & 1) == 0) {
            const float bin = (mappedRadius(map, offset, r.zw) - bracket.x) / bracket.y * float(kBins);
            if (bin < 0.0) {
                InterlockedAdd(gBelow, 1);
            } else if (bin < float(kBins)) {
                InterlockedAdd(gHistogram[uint(bin)], 1);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (local == 0 && bracket.y > 0.0 && lit > 0) {
        // Each kept ray of a symmetric bundle stands for two of the sorted radii.
        const uint sorted = 98 * (lit - 1) / 100, wanted = (e.flags & kSymmetric) != 0 ? sorted / 2 : sorted;
        const float width = bracket.y / float(kBins);
        uint count = gBelow, bin = 0;
        const bool under = count > wanted;
        while (bin < kBins && count <= wanted) {
            count += gHistogram[bin];
            ++bin;
        }
        const bool over = count <= wanted;
        float2 next = float2(bracket.x + float(bin - 1) * width, width);
        if (under) {
            next = float2(bracket.x, 0.0);
        }
        if (over) {
            next = float2(bracket.x + bracket.y, 0.0);
        }
        storeFloat2(base + kWordBracket, next);
        results[base + kWordTail] = asuint(next.x + 0.5 * next.y);
    }
}

groupshared uint gRings[3 * kMaxRings];

// Rays by annulus: those crossing the stop there, those of them that pass, and those landing there.
[numthreads(64, 1, 1)]
void lensdelta_rings(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords, first = group.x * params.raysPerEntry;
    const float4 map = float4(loadFloat2(base + kWordMap), loadFloat2(base + kWordMap + 2));
    const float2 offset = loadFloat2(base + kWordOffset);
    const float perTail = float(e.rings) / max(loadFloat(base + kWordTail), 1.0);
    const uint last = e.rings - 1;
    gRings[local] = 0;
    if (local < kMaxRings) {
        gRings[kGroup + local] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = local; k < e.rayCount; k += kGroup) {
        const uint ray = packed[first + k];
        const float4 r = rays[first + k];
        if (insideStop(ray, r)) {
            const uint ring = min(last, uint(length(r.xy) * perTail));
            InterlockedAdd(gRings[ring], 1);
            if ((ray & 1) == 0) {
                InterlockedAdd(gRings[kMaxRings + ring], 1);
                const float landed = min(mappedRadius(map, offset, r.zw) * perTail, float(last));
                InterlockedAdd(gRings[2 * kMaxRings + uint(landed)], 1);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const uint weight = (e.flags & kSymmetric) != 0 ? 2 : 1;
    results[base + kWordRings + local] = weight * gRings[local];
    if (local < kMaxRings) {
        results[base + kWordRings + kGroup + local] = weight * gRings[kGroup + local];
    }
}

// LensTable.cpp's kLeastFitRays.
static const uint kLeastFitRays = 12;

// Whether the entry's kernel can be fitted, whether a rim cuts within the outline's reach, and the outline's
// centre: the passing rays' mean, or if a rim blocks that one, the passing ray nearest the axis.
[numthreads(64, 1, 1)]
void lensdelta_cut(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords, first = group.x * params.raysPerEntry;
    const float4 map = float4(loadFloat2(base + kWordMap), loadFloat2(base + kWordMap + 2));
    const bool made = results[base + kWordFound] != 0 && results[base + kWordLit] >= kLeastFitRays && abs(map.x * map.w - map.y * map.z) > 1e-18;
    const uint last = e.rayCount / e.grid - 1;
    bool cut = false;
    // The height, the ray and its crossing's x.
    float3 nearest = float3(2.0, 0.0, 0.0);
    for (uint k = local; k < e.rayCount && made; k += kGroup) {
        const uint ray = packed[first + k];
        const float2 stop = rays[first + k].xy;
        const uint column = k % e.grid, row = k / e.grid;
        const bool reached = ray != kInvalidRay && dot(stop, stop) <= kReach * kReach;
        if (reached) {
            bool lost = (ray & 1) != 0;
            lost = lost || (column > 0 && packed[first + k - 1] == kInvalidRay);
            lost = lost || (column + 1 < e.grid && packed[first + k + 1] == kInvalidRay);
            lost = lost || (row > 0 && packed[first + k - e.grid] == kInvalidRay);
            lost = lost || (row < last && packed[first + k + e.grid] == kInvalidRay);
            cut = cut || lost;
        }
        if (insideStop(ray, float4(stop, 0.0, 0.0)) && (ray & 1) == 0 && abs(stop.y) < nearest.x) {
            nearest = float3(abs(stop.y), float(k), stop.x);
        }
    }
    gSum[local] = float4(nearest, cut ? 1.0 : 0.0);
    GroupMemoryBarrierWithGroupSync();
    if (local == 0) {
        float4 best = gSum[0];
        for (uint i = 1; i < kGroup; ++i) {
            const float4 other = gSum[i];
            const bool closer = other.x < best.x || (other.x == best.x && other.y < best.y);
            best = float4(closer ? other.xyz : best.xyz, max(best.w, other.w));
        }
        results[base + kWordMade] = made ? 1 : 0;
        results[base + kWordCuts] = best.w != 0.0 ? 1 : 0;
        results[base + kWordCentre] = best.w != 0.0 ? results[base + kWordMeanStop] : 0;
        results[base + kWordOther] = asuint(best.z);
    }
}

struct Near
{
    // -1 without a ray near.
    int ray;
    float distance;
};

// The entry's fine ray that crosses the stop nearest a point.
Near nearestRay(Entry e, uint entry, float2 at)
{
    const uint first = entry * params.raysPerEntry;
    const int2 middle = int2(bucketOf(at));
    Near near;
    near.ray = -1;
    float squared = 1e30;
    for (int ring = 1; ring <= 3 && near.ray < 0; ++ring) {
        const int2 low = max(middle - ring, 0), high = min(middle + ring, int(kBuckets) - 1);
        for (int y = low.y; y <= high.y; ++y) {
            for (int x = low.x; x <= high.x; ++x) {
                uint link = heads[(entry * kBuckets + uint(y)) * kBuckets + uint(x)];
                while (link != 0) {
                    const int k = int(link) - 1;
                    const float2 off = rays[first + uint(k)].xy - at;
                    const float d = dot(off, off);
                    if (d < squared || (d == squared && k < near.ray)) {
                        squared = d;
                        near.ray = k;
                    }
                    link = packed[first + uint(k)] >> 1;
                }
            }
        }
    }
    near.distance = sqrt(squared);
    return near;
}

static const int kStageCap = 0;
static const int kStageOutward = 1;
static const int kStageInward = 2;
static const int kStageBisect = 3;

// How far each direction of an outline reaches, and where the grid's rays say that a rim first cuts.
[numthreads(64, 1, 1)]
void lensdelta_march(uint3 id: SV_DispatchThreadID)
{
    if (id.x < kDirections && id.y < params.entries) {
        const uint base = id.y * kResultWords, at = id.y * kDirections + id.x;
        const uint cuts = results[base + kWordCuts];
        outlines[at] = cuts == 2 ? 0.0 : kReach;
        if (cuts == 1) {
            const Entry e = entries[id.y];
            const uint k = id.x % kSamples;
            const float2 towards = float2(asfloat(tables[2 * k]), (id.x < kSamples ? 1.0 : -1.0) * asfloat(tables[2 * k + 1]));
            const float centre = loadFloat(base + kWordCentre), b = centre * towards.x;
            const float cap = -b + sqrt(max(0.0, b * b - (centre * centre - kReach * kReach)));
            const bool wanted = id.x < kSamples || (e.flags & kSymmetric) == 0;
            float start = cap;
            bool live = wanted;
            for (uint i = 1; i < 256 && live; ++i) {
                const float l = 0.02 * float(i);
                live = l < cap;
                if (live) {
                    const Near near = nearestRay(e, id.y, float2(centre, 0.0) + l * towards);
                    bool stops = near.ray < 0 || near.distance > 0.16;
                    if (!stops) {
                        stops = (packed[id.y * params.raysPerEntry + uint(near.ray)] & 1) != 0;
                    }
                    if (stops) {
                        start = l;
                        live = false;
                    }
                }
            }
            directions[at] = float2(cap, start);
        }
    }
}

static const float kAimTolerance = 1e-6;
static const float kAimRounding = 2e-5;
static const float kAimNear = 1e-3;
static const int kAimSteps = 12;
static const int kAimHalvings = 8;

static const int kAimFirst = 0;
static const int kAimDifference = 1;
static const int kAimStep = 2;

// LensTable.cpp's Aim: the search for the front-plane point whose ray crosses the stop at target.
struct Aim
{
    float2 target;
    float2 cell;
    float4 jacobian;
    float2 next;
    float2 front;
    float2 stop;
    float2 step;
    float bestResidual;
    float lastResidual;
    float taken;
    float offset;
    int axis;
    int halvings;
    int steps;
    int stage;
    bool estimated;
    bool differenced;
    bool done;
    bool found;
    float2 bestFront;
    Hit best;
};

// A jacobian of zeros is none.
Aim startAim(float2 target, float2 cell, float4 jacobian, float2 front)
{
    Aim a;
    a.target = target;
    a.cell = cell;
    a.jacobian = jacobian;
    a.next = front;
    a.front = front;
    a.stop = 0.0;
    a.step = 0.0;
    a.bestResidual = 1e30;
    a.lastResidual = 1e30;
    a.taken = 1.0;
    a.offset = 0.0;
    a.axis = 0;
    a.halvings = 0;
    a.steps = 0;
    a.stage = kAimFirst;
    a.estimated = any(jacobian != 0.0);
    a.differenced = false;
    a.done = false;
    a.found = false;
    a.bestFront = front;
    a.best.stop = 0.0;
    a.best.landing = 0.0;
    a.best.slope = 0.0;
    a.best.foot = 0.0;
    a.best.valid = false;
    a.best.blocked = true;
    return a;
}

// Takes next's ray, and sets the next one or done.
void takeRay(inout Aim a, Hit hit)
{
    bool arrived = false, solve = false, end = false;
    if (a.stage == kAimFirst) {
        arrived = hit.valid;
        end = !hit.valid;
    } else if (a.stage == kAimDifference) {
        if (hit.valid) {
            const float2 change = (hit.stop - a.stop) / a.offset;
            if (a.axis == 0) {
                a.jacobian.xz = change;
                a.axis = 1;
                a.offset = 0.25 * a.cell.y;
            } else {
                a.jacobian.yw = change;
                a.estimated = true;
                a.differenced = true;
                solve = true;
            }
        } else {
            end = a.offset < 0.0;
            a.offset = -a.offset;
        }
    } else if (hit.valid) {
        arrived = true;
        const float squared = dot(a.step, a.step);
        if (squared > 0.0) {
            const float2 expected = float2(dot(a.jacobian.xy, a.step), dot(a.jacobian.zw, a.step));
            const float2 error = (hit.stop - a.stop - expected) / squared;
            a.jacobian += float4(error.x * a.step, error.y * a.step);
        }
    } else {
        ++a.halvings;
        end = a.halvings == kAimHalvings;
        a.step *= 0.5;
        a.taken *= 0.5;
    }
    if (arrived) {
        a.front = a.next;
        a.stop = hit.stop;
        const float residual = abs(a.target.x - a.stop.x) + abs(a.target.y - a.stop.y);
        if (residual < a.bestResidual) {
            a.bestResidual = residual;
            a.bestFront = a.front;
            a.best = hit;
        }
        const bool stalled = residual > (1.0 - 0.5 * a.taken) * a.lastResidual;
        end = residual < kAimTolerance || a.steps == kAimSteps || (stalled && (a.differenced || residual < kAimRounding));
        a.lastResidual = residual;
        solve = !end && !stalled && a.estimated;
        if (!end && !solve) {
            a.stage = kAimDifference;
            a.axis = 0;
            a.offset = 0.25 * a.cell.x;
        }
    }
    if (solve) {
        const float4 j = a.jacobian;
        const float determinant = j.x * j.w - j.y * j.z;
        if (abs(determinant) > 1e-20) {
            const float2 off = a.target - a.stop;
            a.step = float2(j.w * off.x - j.y * off.y, j.x * off.y - j.z * off.x) / determinant;
            a.stage = kAimStep;
            a.taken = 1.0;
            a.halvings = 0;
            ++a.steps;
        } else {
            end = true;
        }
    }
    if (a.stage == kAimStep) {
        a.next = a.front + a.step;
    } else {
        a.next = a.front + (a.axis == 0 ? float2(a.offset, 0.0) : float2(0.0, a.offset));
    }
    a.done = end;
    a.found = a.bestResidual < kAimNear;
}

float2 cellOf(Entry e, uint entry)
{
    return 2.0 * loadFloat2(entry * kResultWords + kWordBox + 2) / float(e.grid);
}

// An aim at a stop point from the fine rays: their jacobian there and, unless given, the front-plane point it
// implies. False without a ray near.
bool aimFromRays(Entry e, uint entry, float2 target, bool given, float2 front, inout Aim a)
{
    const Near near = nearestRay(e, entry, target);
    const bool found = near.ray >= 0;
    float4 jacobian = 0.0;
    float2 from = front;
    const float2 cell = cellOf(e, entry);
    if (found) {
        const uint first = entry * params.raysPerEntry, k = uint(near.ray);
        const uint column = k % e.grid, row = k / e.grid;
        const float2 stop = rays[first + k].xy;
        int alongX = 0, alongY = 0;
        if (column > 0 && packed[first + k - 1] != kInvalidRay) {
            alongX = -1;
        }
        if (column + 1 < e.grid && packed[first + k + 1] != kInvalidRay) {
            alongX = 1;
        }
        if (row > 0 && packed[first + k - e.grid] != kInvalidRay) {
            alongY = -1;
        }
        if (k + e.grid < e.rayCount && packed[first + k + e.grid] != kInvalidRay) {
            alongY = 1;
        }
        if (alongX != 0 && alongY != 0) {
            const float2 dx = (rays[first + uint(int(k) + alongX)].xy - stop) / (float(alongX) * cell.x);
            const float2 dy = (rays[first + uint(int(k) + alongY * int(e.grid))].xy - stop) / (float(alongY) * cell.y);
            jacobian = float4(dx.x, dy.x, dx.y, dy.y);
        }
        const float determinant = jacobian.x * jacobian.w - jacobian.y * jacobian.z;
        if (abs(determinant) <= 1e-20) {
            jacobian = 0.0;
        }
        if (!given) {
            const uint base = entry * kResultWords;
            from = loadFloat2(base + kWordBox) + gridPlace(e, k) * loadFloat2(base + kWordBox + 2);
            if (abs(determinant) > 1e-20) {
                const float2 off = target - stop;
                from += float2(jacobian.w * off.x - jacobian.y * off.y, jacobian.x * off.y - jacobian.z * off.x) / determinant;
            }
        }
    }
    a = startAim(target, cell, jacobian, from);
    return found || given;
}

// The search along one direction for where the first rim cuts: the ray through lo passes and the one through
// hi does not, once each has been aimed.
struct Direction
{
    float2 towards;
    float cap;
    float lo;
    float hi;
    float2 loFront;
    float2 hiFront;
    bool loAimed;
    bool hiAimed;
    int stage;
    int bisections;
    float radius;
    bool done;
};

float triedDistance(Direction d)
{
    return d.stage == kStageInward ? d.lo : (d.stage == kStageBisect ? 0.5 * (d.lo + d.hi) : d.hi);
}

void takeDirection(inout Direction d, bool passes, bool aimed, float2 front)
{
    const float at = triedDistance(d), width = 0.08;
    if (passes) {
        d.lo = at;
        d.loFront = front;
        d.loAimed = aimed;
    } else {
        d.hi = at;
        d.hiFront = front;
        d.hiAimed = aimed;
    }
    if (d.stage == kStageBisect) {
        d.radius = d.lo;
        ++d.bisections;
        d.done = d.bisections >= 5;
    } else if (d.stage == kStageInward) {
        if (passes) {
            d.stage = kStageBisect;
        } else {
            d.radius = 0.0;
            d.done = at <= 0.0;
            d.lo = max(0.0, at - width);
        }
    } else if (passes) {
        d.radius = d.cap;
        d.done = at >= d.cap;
        d.hi = min(d.cap, at + width);
    } else if (d.stage == kStageOutward && d.lo >= 0.0) {
        d.stage = kStageBisect;
    } else {
        d.stage = kStageInward;
        d.lo = max(0.0, at - width);
    }
}

static const int kIdle = 0;
static const int kPlacing = 1;
static const int kTracing = 2;

// Phase 0 finds each outline's centre, phase 1 its radii. A thread traces one ray a turn and takes a new item
// as soon as it is done with one, as an aim takes from 1 to dozens of rays.
[numthreads(64, 1, 1)]
void lensdelta_outline(uint3 id: SV_DispatchThreadID)
{
    const bool centres = params.phase == 0;
    const uint items = params.entries * (centres ? 1 : kDirections), taking = 2 * params.pass + 1;
    uint next = 0, end = 0, item = 0, entry = 0, aimed = 0;
    int activity = kIdle;
    bool live = true;
    Entry e = entries[0];
    float centre = 0.0;
    Direction d;
    d.towards = 0.0;
    d.cap = 0.0;
    d.lo = 0.0;
    d.hi = 0.0;
    d.loFront = 0.0;
    d.hiFront = 0.0;
    d.loAimed = false;
    d.hiAimed = false;
    d.stage = kStageCap;
    d.bisections = 0;
    d.radius = 0.0;
    d.done = false;
    Aim aim = startAim(0.0, 1.0, 0.0, 0.0);
    while (live) {
        if (activity == kIdle) {
            if (next == end) {
                InterlockedAdd(counts[taking], params.chunk, next);
                next = min(next, items);
                end = min(next + params.chunk, items);
            }
            live = next < end;
            if (live) {
                item = next;
                ++next;
                entry = centres ? item : item / kDirections;
                const uint base = entry * kResultWords, k = item % kDirections;
                if (results[base + kWordCuts] == 1) {
                    e = entries[entry];
                    centre = loadFloat(base + kWordCentre);
                    d.lo = -1.0;
                    d.loAimed = false;
                    d.hiAimed = false;
                    d.bisections = 0;
                    d.radius = 0.0;
                    d.done = false;
                    d.towards = 0.0;
                    d.hi = 0.0;
                    if (!centres) {
                        d.towards = float2(asfloat(tables[2 * (k % kSamples)]), (k < kSamples ? 1.0 : -1.0) * asfloat(tables[2 * (k % kSamples) + 1]));
                        const float2 marched = directions[item];
                        d.cap = marched.x;
                        d.hi = marched.y;
                        d.stage = d.hi < d.cap ? kStageOutward : kStageCap;
                    }
                    const bool mirrored = (e.flags & kSymmetric) != 0 && k >= kSamples && !centres;
                    activity = mirrored ? kIdle : kPlacing;
                }
            }
        }
        if (activity == kPlacing) {
            const float l = centres ? 0.0 : triedDistance(d);
            bool given = false;
            float2 front = 0.0;
            if (!centres && d.stage == kStageOutward) {
                given = d.loAimed;
                front = d.loFront;
            }
            if (!centres && d.stage == kStageBisect) {
                given = d.loAimed && d.hiAimed;
                front = 0.5 * (d.loFront + d.hiFront);
            }
            const bool started = aimFromRays(e, entry, float2(centre, 0.0) + l * d.towards, given, front, aim);
            aim.done = !started;
            activity = kTracing;
        }
        if (activity == kTracing) {
            if (!aim.done) {
                takeRay(aim, traceOffset(e, aim.next));
                ++aimed;
            }
            if (aim.done) {
                const bool passes = aim.found && !aim.best.blocked;
                const uint base = entry * kResultWords;
                activity = kPlacing;
                if (centres) {
                    if (passes) {
                        results[base + kWordCentre] = asuint(centre);
                        activity = kIdle;
                    } else if (d.bisections == 0) {
                        d.bisections = 1;
                        centre = loadFloat(base + kWordOther);
                    } else {
                        results[base + kWordCentre] = asuint(centre);
                        results[base + kWordCuts] = 2;
                        activity = kIdle;
                    }
                } else {
                    takeDirection(d, passes, aim.found, aim.bestFront);
                    if (d.done) {
                        outlines[item] = d.radius;
                        if ((e.flags & kSymmetric) != 0) {
                            outlines[item + kSamples] = d.radius;
                        }
                        activity = kIdle;
                    }
                }
                if (activity == kIdle) {
                    InterlockedAdd(results[base + kWordAimed], aimed);
                    aimed = 0;
                }
            }
        }
    }
}

// RimOutline::edge().
float rimEdge(uint entry, float2 stop)
{
    const float2 from = float2(stop.x - loadFloat(entry * kResultWords + kWordCentre), abs(stop.y));
    const float turned = any(from != 0.0) ? atan2(from.y, from.x) : 0.0;
    const float f = clamp(turned, 0.0, kPi) * (float(kSamples - 1) / kPi);
    const uint i = min(kSamples - 2, uint(f)), at = entry * kDirections + (stop.y < 0.0 ? kSamples : 0) + i;
    return outlines[at] + (f - float(i)) * (outlines[at + 1] - outlines[at]) - length(from);
}

bool insideRims(uint entry, float2 stop)
{
    bool inside = dot(stop, stop) <= 1.0;
    if (inside && results[entry * kResultWords + kWordCuts] != 0) {
        inside = rimEdge(entry, stop) >= 0.0;
    }
    return inside;
}

float2 vertexPlace(uint v)
{
    return -1.0 + 2.0 * float2(v % params.meshN, v / params.meshN) / float(params.meshN - 1);
}

// Vertex v's neighbour below or above in x, then in y; meshN squared where the mesh ends, and below the
// rows of a symmetric entry.
uint neighbourOf(Entry e, uint v, uint side)
{
    const uint n = params.meshN, i = v % n, j = v / n;
    const uint lowest = (e.flags & kSymmetric) != 0 ? (n - 1) / 2 : 0;
    uint to = n * n;
    if (side == 0 && i > 0) {
        to = v - 1;
    }
    if (side == 1 && i + 1 < n) {
        to = v + 1;
    }
    if (side == 2 && j > lowest) {
        to = v - n;
    }
    if (side == 3 && j + 1 < n) {
        to = v + n;
    }
    return to;
}

static const uint kPhaseFirst = 0;
static const uint kPhaseSweep = 1;
static const uint kPhaseRim = 2;

// The vertices a pass aims: in a sweep, those not yet tried next to one that is solved; at the rim, those
// outside next to a solved one inside.
[numthreads(64, 1, 1)]
void lensdelta_pick(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords, first = group.x * params.meshN * params.meshN;
    const uint kept = (e.flags & kSymmetric) != 0 ? params.upperVertices : params.vertices;
    const bool rim = params.phase == kPhaseRim;
    const bool wanted = results[base + kWordMade] != 0 && (rim || results[base + kWordGrown] + 1 == params.pass);
    for (uint k = local; k < kept && wanted; k += kGroup) {
        const uint v = tables[kDirections + k];
        if (rim ? !insideRims(group.x, vertexPlace(v)) : states[first + v] == kUntried) {
            uint start = 4;
            for (uint side = 0; side < 4 && start == 4; ++side) {
                const uint n = neighbourOf(e, v, side);
                if (n < params.meshN * params.meshN) {
                    if (states[first + n] == kSolved) {
                        start = !rim || insideRims(group.x, vertexPlace(n)) ? side : 4;
                    }
                }
            }
            if (start < 4) {
                uint at = 0;
                InterlockedAdd(counts[2 * params.pass], 1, at);
                work[at] = 4 * (first + v) + start;
                if (!rim) {
                    states[first + v] = kFailed;
                }
            }
        }
    }
}

// One of a rim vertex's edges, from a solved vertex inside: the share of it up to where the stop's edge or the
// rims cross it, or 0 for an edge that does not count.
float edgeCrossing(uint entry, uint first, uint v, uint inside)
{
    float t = 0.0;
    if (inside < params.meshN * params.meshN) {
        const float2 from = vertexPlace(inside), to = vertexPlace(v), along = to - from;
        if (states[first + inside] == kSolved && insideRims(entry, from)) {
            t = 1.0;
            if (dot(to, to) > 1.0) {
                const float a = dot(along, along), b = 2.0 * dot(from, along), c = dot(from, from) - 1.0;
                t = (sqrt(max(0.0, b * b - 4.0 * a * c)) - b) / (2.0 * a);
            }
            if (results[entry * kResultWords + kWordCuts] != 0) {
                if (rimEdge(entry, from + t * along) < 0.0) {
                    float2 bracket = float2(0.0, t);
                    for (int i = 0; i < 30; ++i) {
                        const float middle = 0.5 * (bracket.x + bracket.y);
                        if (rimEdge(entry, from + middle * along) >= 0.0) {
                            bracket.x = middle;
                        } else {
                            bracket.y = middle;
                        }
                    }
                    t = bracket.x;
                }
            }
            t = t > 1e-3 ? t : 0.0;
        }
    }
    return t;
}

// The meshes' aims, one ray a turn as the outlines'. First every vertex from the fine rays; then a sweep's
// from the neighbours the pass before solved; last the rim's, each vertex's edges one after another.
[numthreads(64, 1, 1)]
void lensdelta_aim(uint3 id: SV_DispatchThreadID)
{
    const uint perEntry = params.meshN * params.meshN, taking = 2 * params.pass + 1;
    const uint phase = params.phase;
    const uint items = phase == kPhaseFirst ? params.entries * params.vertices : counts[2 * params.pass];
    uint next = 0, end = 0, entry = 0, first = 0, v = 0, aimed = 0;
    // Of a rim vertex: the edge it is at, its inside vertex, the shares of it up to the crossing and the aim,
    // and the sum of what its edges give.
    uint side = 0, inside = 0;
    float crossing = 0.0, share = 1.0, edges = 0.0;
    float2 values = 0.0;
    float4 more = 0.0;
    int activity = kIdle;
    bool live = true;
    Entry e = entries[0];
    Aim aim = startAim(0.0, 1.0, 0.0, 0.0);
    while (live) {
        if (activity == kIdle) {
            if (next == end) {
                if (items > 0) {
                    InterlockedAdd(counts[taking], params.chunk, next);
                }
                next = min(next, items);
                end = min(next + params.chunk, items);
            }
            live = next < end;
            if (live) {
                uint start = 0;
                bool wanted = true;
                if (phase == kPhaseFirst) {
                    entry = next / params.vertices;
                    v = tables[kDirections + next % params.vertices];
                    wanted = results[entry * kResultWords + kWordMade] != 0;
                } else {
                    const uint word = work[next];
                    entry = word / 4 / perEntry;
                    v = word / 4 % perEntry;
                    start = word % 4;
                }
                ++next;
                first = entry * perEntry;
                if (wanted) {
                    e = entries[entry];
                    wanted = (e.flags & kSymmetric) == 0 || v >= (params.meshN - 1) / 2 * params.meshN;
                }
                if (wanted) {
                    float2 target = vertexPlace(v);
                    target /= max(1.0, length(target));
                    if (phase == kPhaseFirst) {
                        activity = aimFromRays(e, entry, target, false, float2(0.0, 0.0), aim) ? kTracing : kIdle;
                    } else if (phase == kPhaseSweep) {
                        const uint from = first + neighbourOf(e, v, start);
                        aim = startAim(target, cellOf(e, entry), jacobians[from], vertices[from].xy);
                        activity = kTracing;
                    } else {
                        side = 0;
                        edges = 0.0;
                        values = 0.0;
                        more = 0.0;
                        activity = kPlacing;
                    }
                }
            }
        }
        if (activity == kPlacing) {
            crossing = 0.0;
            for (; side < 4 && crossing == 0.0; ++side) {
                inside = neighbourOf(e, v, side);
                crossing = edgeCrossing(entry, first, v, inside);
            }
            if (crossing > 0.0) {
                // A shorter step would divide the aim's error by next to nothing.
                share = max(crossing, 0.1);
                const float2 from = vertexPlace(inside);
                aim = startAim(from + share * (vertexPlace(v) - from), cellOf(e, entry), jacobians[first + inside], vertices[first + inside].xy);
                activity = kTracing;
            } else {
                if (edges > 0.0) {
                    vertices[first + v].zw = values / edges;
                    if (params.wanted != 0) {
                        extras[first + v] = more / edges;
                    }
                    states[first + v] = kSolved;
                }
                activity = kIdle;
            }
        }
        if (activity == kTracing) {
            takeRay(aim, traceOffset(e, aim.next));
            ++aimed;
            if (aim.done && phase != kPhaseRim) {
                if (aim.found) {
                    vertices[first + v] = float4(aim.bestFront, aim.best.landing);
                    jacobians[first + v] = aim.jacobian;
                    if (params.wanted != 0) {
                        extras[first + v] = float4(aim.best.slope, aim.best.foot);
                    }
                    states[first + v] = kSolved;
                    results[entry * kResultWords + kWordGrown] = params.pass;
                }
                activity = kIdle;
            } else if (aim.done && !aim.found && share != crossing) {
                // Past a heavy cut no ray reaches the longer step's end: as long a step inwards comes next,
                // and last the crossing itself.
                share = share == 0.1 ? -0.1 : crossing;
                const float2 from = vertexPlace(inside);
                aim = startAim(from + share * (vertexPlace(v) - from), cellOf(e, entry), jacobians[first + inside], vertices[first + inside].xy);
            } else if (aim.done) {
                if (aim.found) {
                    // Where the middle row of a symmetric entry has an edge upwards, it has its mirror below.
                    const bool twice = (e.flags & kSymmetric) != 0 && v / params.meshN == (params.meshN - 1) / 2 && side == 4;
                    const float4 weight = twice ? float4(2.0, 0.0, 2.0, 0.0) : float4(1.0, 1.0, 1.0, 1.0);
                    const float4 a = vertices[first + inside];
                    values += weight.xy * (a.zw + (aim.best.landing - a.zw) / share);
                    if (params.wanted != 0) {
                        const float4 b = extras[first + inside];
                        more += weight * (b + (float4(aim.best.slope, aim.best.foot) - b) / share);
                    }
                    edges += weight.x;
                }
                activity = kPlacing;
            }
            if (activity == kIdle || activity == kPlacing) {
                InterlockedAdd(results[entry * kResultWords + kWordAimed], aimed);
                aimed = 0;
            }
        }
    }
}

// meshAgreement()'s samples and cells a side.
static const uint kAgreementSamples = 160;
static const uint kCover = 64;

groupshared uint gCover[2 * kCover * kCover / 32];
groupshared uint gInner;
groupshared uint gMissing;
groupshared uint gBoth;
groupshared uint gEither;

struct Drawn
{
    bool inside;
    bool found;
    // By the outline's map, and by the mesh.
    float4 landing;
};

Drawn drawSample(uint entry, uint sample, float4 map, float2 shift, float squaredInner, bool cuts)
{
    const float2 stop = -1.0 + 2.0 * (float2(sample % kAgreementSamples, sample / kAgreementSamples) + 0.5) / float(kAgreementSamples);
    Drawn drawn;
    drawn.landing = 0.0;
    drawn.found = false;
    drawn.inside = dot(stop, stop) <= 1.0;
    if (drawn.inside && cuts) {
        const float x = stop.x - loadFloat(entry * kResultWords + kWordCentre);
        if (x * x + stop.y * stop.y >= squaredInner) {
            drawn.inside = rimEdge(entry, stop) >= 0.0;
        }
    }
    if (drawn.inside) {
        const uint n = params.meshN;
        const float2 at = clamp((stop + 1.0) * (0.5 * float(n - 1)), 0.0, float(n - 1));
        const uint2 cell = min(uint2(at), n - 2);
        const float2 w = at - float2(cell);
        const uint v = entry * n * n + cell.y * n + cell.x;
        drawn.found = states[v] == kSolved && states[v + 1] == kSolved && states[v + n] == kSolved && states[v + n + 1] == kSolved;
        const float2 below = lerp(vertices[v].zw, vertices[v + 1].zw, w.x), above = lerp(vertices[v + n].zw, vertices[v + n + 1].zw, w.x);
        drawn.landing = float4(float2(dot(map.xy, stop), dot(map.zw, stop)) + shift, lerp(below, above, w.y));
    }
    return drawn;
}

// How well the outline's map covers what the mesh covers: the cells either's samples land in, over a box round
// both.
[numthreads(64, 1, 1)]
void lensdelta_agreement(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const Entry e = entries[group.x];
    const uint base = group.x * kResultWords;
    const bool made = results[base + kWordMade] != 0, symmetric = (e.flags & kSymmetric) != 0, cuts = results[base + kWordCuts] != 0;
    const float4 map = loadFloat(base + kWordTail) * float4(loadFloat2(base + kWordMap), loadFloat2(base + kWordMap + 2));
    // A radial table's kernels drop the sagittal shift, so their meshes are measured without it.
    const float2 shift = loadFloat2(base + kWordOffset) * float2(1.0, (e.flags & kRadial) != 0 ? 0.0 : 1.0);
    if (local == 0) {
        gInner = asuint(kReach);
        gInside = 0;
        gMissing = 0;
        gBoth = 0;
        gEither = 0;
    }
    [unroll]
    for (uint z = 0; z < 4; ++z) {
        gCover[4 * local + z] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint o = local; o < kDirections; o += kGroup) {
        InterlockedMin(gInner, asuint(outlines[group.x * kDirections + o]));
    }
    GroupMemoryBarrierWithGroupSync();
    const float inner = asfloat(gInner), squaredInner = inner * inner;
    const uint samples = kAgreementSamples * kAgreementSamples, start = (symmetric ? samples / 2 : 0) + local;
    float4 box = float4(1e30, 1e30, -1e30, -1e30);
    uint inside = 0, missing = 0;
    for (uint s = start; s < samples && made; s += kGroup) {
        const Drawn d = drawSample(group.x, s, map, shift, squaredInner, cuts);
        if (d.inside) {
            ++inside;
            if (d.found) {
                box.xy = min(box.xy, min(d.landing.xy, d.landing.zw));
                box.zw = max(box.zw, max(d.landing.xy, d.landing.zw));
            } else {
                ++missing;
            }
        }
    }
    gSum[local] = box;
    InterlockedAdd(gInside, inside);
    InterlockedAdd(gMissing, missing);
    GroupMemoryBarrierWithGroupSync();
    if (local == 0) {
        for (uint i = 1; i < kGroup; ++i) {
            box.xy = min(box.xy, gSum[i].xy);
            box.zw = max(box.zw, gSum[i].zw);
        }
        if (symmetric) {
            const float height = max(box.w, -box.y);
            box.y = -height;
            box.w = height;
        }
        gSum2[0] = box;
    }
    GroupMemoryBarrierWithGroupSync();
    const float4 whole = gSum2[0];
    const float2 perCell = float(kCover) * (1.0 - 1e-6) / max(whole.zw - whole.xy, 1e-12);
    for (uint t = start; t < samples && made; t += kGroup) {
        const Drawn d = drawSample(group.x, t, map, shift, squaredInner, cuts);
        if (d.inside && d.found) {
            for (uint m = 0; m < (symmetric ? 4 : 2); ++m) {
                float2 landing = (m & 1) == 0 ? d.landing.xy : d.landing.zw;
                landing.y = m < 2 ? landing.y : -landing.y;
                const uint2 cell = uint2(clamp(int2((landing - whole.xy) * perCell), 0, int(kCover) - 1));
                InterlockedOr(gCover[2 * kCover * (m & 1) + 2 * cell.y + cell.x / 32], 1u << (cell.x % 32));
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    uint both = 0, either = 0;
    for (uint c = 0; c < 2; ++c) {
        const uint a = gCover[2 * local + c], b = gCover[2 * kGroup + 2 * local + c];
        both += countbits(a & b);
        either += countbits(a | b);
    }
    InterlockedAdd(gBoth, both);
    InterlockedAdd(gEither, either);
    GroupMemoryBarrierWithGroupSync();
    if (local == 0) {
        results[base + kWordAgreement] = asuint(gEither > 0 ? float(gBoth) / float(gEither) : 1.0);
        results[base + kWordDraws] = gMissing < gInside ? 1 : 0;
    }
}

void storeVertex(uint at, float2 v, bool found)
{
    meshes[2 * at] = found ? asuint(v.x) : 0x7fc00000u;
    meshes[2 * at + 1] = found ? asuint(v.y) : 0x7fc00000u;
}

[numthreads(64, 1, 1)]
void lensdelta_pack(uint3 id: SV_DispatchThreadID)
{
    if (id.x < params.vertices && id.y < params.entries) {
        const Entry e = entries[id.y];
        if (id.x < ((e.flags & kSymmetric) != 0 ? params.upperVertices : params.vertices)) {
            const uint v = id.y * params.meshN * params.meshN + tables[kDirections + id.x], at = e.firstPacked + id.x;
            const bool found = states[v] == kSolved;
            storeVertex(at, vertices[v].zw, found);
            uint next = at + params.packedVertices;
            if ((params.wanted & 1) != 0) {
                storeVertex(next, extras[v].xy, found);
                next += params.packedVertices;
            }
            if ((params.wanted & 2) != 0) {
                storeVertex(next, extras[v].zw, found);
            }
        }
    }
}

// TracedKernel::kMeshHigh squared, the most vertices a mesh has.
static const uint kMeshVertices = 41 * 41;
static const uint kMaskWords = (kMeshVertices + 31) / 32;
static const uint kNone = 0xffffffffu;
// The light of an entry that only the CPU can make.
static const uint kWaits = 0xfffffffeu;
// An item next to light that is left to the CPU, which its extension has to know.
static const uint kUnfinished = 0xffffffffu;
static const uint kNoPlace = 0x7fffffffu;
static const uint kInStop = 0x80000000u;

groupshared float2 gMesh[kMeshVertices];
// A bit a vertex: the mesh has it, an outline nearby passes it, it is still to be found, and it was found by
// this pass.
groupshared uint gHas[kMaskWords];
groupshared uint gLitAt[kMaskWords];
groupshared uint gOpen[kMaskWords];
groupshared uint gGrown[kMaskWords];
groupshared uint gMore[2];
groupshared uint gLeftNear;

bool isNumber(uint word)
{
    return (word & 0x7fffffffu) <= 0x7f800000u;
}

bool isDrawn(uint entry)
{
    return results[entry * kResultWords + kWordMade] != 0 && results[entry * kResultWords + kWordDraws] != 0;
}

// Whether entry's outline passes a point known to be in the stop.
bool passesRims(uint entry, float2 stop)
{
    bool passes = true;
    if (results[entry * kResultWords + kWordCuts] != 0) {
        passes = rimEdge(entry, stop) >= 0.0;
    }
    return passes;
}

uint vertexWord(uint v)
{
    return tables[kDirections + params.vertices + v];
}

// Where a list of the first kept vertices has v, with 1 in y when that is its mirror image's.
uint2 listPlace(uint v, uint kept)
{
    const uint n = params.meshN;
    uint2 place = uint2(vertexWord(v) & kNoPlace, 0);
    if (place.x != kNoPlace && place.x >= kept) {
        place = uint2(vertexWord((n - 1 - v / n) * n + v % n) & kNoPlace, 1);
    }
    return place;
}

// What one of the 27 places around place holds of sources, or kNone outside the table.
uint heldNear(uint place, uint which)
{
    const int3 by = int3(which % 3, which / 3 % 3, which / 9) - 1;
    const int along = int(place % params.rowPlaces), side = int(params.fieldSide);
    const int row = int(place / params.rowPlaces) + by.x;
    bool within = row >= 0 && row < int(params.places / params.rowPlaces);
    int to = along + by.y;
    if (side != 0) {
        const int x = along % side + by.y, y = along / side + by.z;
        within = within && x >= 0 && x < side && y >= 0 && y < side;
        to = y * side + x;
    } else {
        within = within && by.z == 0 && to >= 0 && to < int(params.rowPlaces);
    }
    uint held = kNone;
    if (within) {
        held = sources[uint(row) * params.rowPlaces + uint(to)];
    }
    return held;
}

// The entry whose light one of the 27 places around place holds, or kNone when it draws none.
uint sourceNear(uint place, uint which)
{
    uint source = heldNear(place, which);
    if (source < kWaits) {
        source = isDrawn(source) ? source : kNone;
    }
    return source;
}

// Whether the CPU makes the light held: the entry has some, but too little to fit a kernel to, or none was
// found.
bool isLeft(uint held)
{
    bool left = held == kWaits;
    if (held < kWaits) {
        const uint base = held * kResultWords;
        left = results[base + kWordMade] == 0 && (results[base + kWordFound] == 0 || results[base + kWordLit] != 0);
    }
    return left;
}

bool isLitNear(int2 at)
{
    const int n = int(params.meshN);
    bool lit = false;
    for (int k = 0; k < 25 && !lit; ++k) {
        const int2 to = at + int2(k % 5, k / 5) - 2;
        if (all(to >= 0) && all(to < n)) {
            const uint v = uint(to.y * n + to.x);
            lit = (gLitAt[v / 32] >> (v % 32) & 1) != 0;
        }
    }
    return lit;
}

bool hasVertex(int2 at)
{
    const int n = int(params.meshN);
    bool has = false;
    if (all(at >= 0) && all(at < n)) {
        const uint v = uint(at.y * n + at.x);
        has = (gHas[v / 32] >> (v % 32) & 1) != 0;
    }
    return has;
}

// extendMesh(): the vertices the mesh lacks next to light that a lookup can blend in from around it follow the
// slope of those it has, one row further a pass. Also what brings an entry's mesh to where it is read back.
[numthreads(64, 1, 1)]
void lensdelta_extend(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const uint place = sources[params.places + params.firstItem + group.x], source = sources[place];
    const Entry e = entries[source - params.firstEntry];
    const int n = int(params.meshN);
    const uint kept = (e.flags & kSymmetric) != 0 ? params.upperVertices : params.vertices;
    if (local < kMaskWords) {
        gLitAt[local] = 0;
        gGrown[local] = 0;
    }
    if (local == 0) {
        gLeftNear = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    if (local < 27 && params.finish != 0) {
        if (isLeft(heldNear(place, local))) {
            InterlockedOr(gLeftNear, 1);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const bool waits = gLeftNear != 0, extends = params.finish != 0 && !waits && isDrawn(source);
    if (local == 0 && waits) {
        finished[params.firstItem + group.x] = kUnfinished;
    }
    for (uint l = local; l < kMeshVertices && extends; l += kGroup) {
        const uint v = tables[kDirections + min(l, params.vertices - 1)];
        if (l < params.vertices && (vertexWord(v) & kInStop) != 0) {
            const float2 stop = vertexPlace(v);
            bool lit = passesRims(source, stop);
            for (uint m = 0; m < 27 && !lit; ++m) {
                const uint other = sourceNear(place, m);
                if (other < kWaits) {
                    lit = passesRims(other, stop);
                }
            }
            if (lit) {
                InterlockedOr(gLitAt[v / 32], 1u << (v % 32));
            }
        }
    }
    uint layer = 0;
    for (uint kind = 0; kind < 3; ++kind) {
        const bool wanted = kind == 0 || (params.wanted & kind) != 0;
        if (local < kMaskWords) {
            gHas[local] = 0;
            gOpen[local] = 0;
        }
        if (local == 0) {
            gMore[0] = 0;
            gMore[1] = 0;
        }
        GroupMemoryBarrierWithGroupSync();
        for (uint k = local; k < kMeshVertices && wanted; k += kGroup) {
            if (k < params.vertices) {
                const uint v = tables[kDirections + k];
                const uint2 from = listPlace(v, kept);
                const uint at = e.firstPacked + from.x + layer * params.packedVertices;
                const uint2 words = uint2(meshes[2 * at], meshes[2 * at + 1]);
                if (isNumber(words.x)) {
                    gMesh[v] = float2(asfloat(words.x), from.y != 0 ? -asfloat(words.y) : asfloat(words.y));
                    InterlockedOr(gHas[v / 32], 1u << (v % 32));
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
        for (uint o = local; o < kMeshVertices && wanted && extends; o += kGroup) {
            if (o < params.vertices) {
                const uint v = tables[kDirections + o];
                const int2 at = int2(int(v) % n, int(v) / n);
                bool open = !hasVertex(at);
                if (open && (vertexWord(v) & kInStop) != 0) {
                    open = !passesRims(source, vertexPlace(v));
                }
                if (open) {
                    open = isLitNear(at);
                }
                if (open) {
                    InterlockedOr(gOpen[v / 32], 1u << (v % 32));
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
        bool more = wanted && extends;
        for (uint pass = 0; pass < 82 && more; ++pass) {
            for (uint g = local; g < kMeshVertices; g += kGroup) {
                const uint v = tables[kDirections + min(g, params.vertices - 1)];
                if (g < params.vertices && (gOpen[v / 32] >> (v % 32) & 1) != 0) {
                    const int2 at = int2(int(v) % n, int(v) / n);
                    float2 sum = 0.0;
                    float found = 0.0;
                    for (int side = 0; side < 4; ++side) {
                        const int by = 2 * (side & 1) - 1;
                        const int2 step = side < 2 ? int2(by, 0) : int2(0, by);
                        if (hasVertex(at + step)) {
                            const float2 near = gMesh[(at.y + step.y) * n + at.x + step.x];
                            float2 next = near;
                            if (hasVertex(at + 2 * step)) {
                                next = 2.0 * near - gMesh[(at.y + 2 * step.y) * n + at.x + 2 * step.x];
                            }
                            sum += next;
                            found += 1.0;
                        }
                    }
                    if (found > 0.0) {
                        gMesh[v] = sum / found;
                        InterlockedOr(gGrown[v / 32], 1u << (v % 32));
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
            if (local < kMaskWords) {
                const uint grown = gGrown[local];
                gGrown[local] = 0;
                gHas[local] |= grown;
                gOpen[local] &= ~grown;
                if (grown != 0) {
                    InterlockedOr(gMore[pass & 1], 1);
                }
            }
            GroupMemoryBarrierWithGroupSync();
            more = gMore[pass & 1] != 0;
            if (local == 0) {
                gMore[(pass + 1) & 1] = 0;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        for (uint t = local; t < kMeshVertices && wanted; t += kGroup) {
            if (t < params.outVertices) {
                const uint v = tables[kDirections + t], at = params.outVertices * (group.x + layer * params.items) + t;
                const bool found = hasVertex(int2(int(v) % n, int(v) / n));
                const float2 value = gMesh[v];
                extended[2 * at] = found ? asuint(value.x) : 0x7fc00000u;
                extended[2 * at + 1] = found ? asuint(value.y) : 0x7fc00000u;
            }
        }
        layer += wanted ? 1 : 0;
        GroupMemoryBarrierWithGroupSync();
    }
}

// Mesh cells of the most vertices, and samples of a cell a side: LensTable.cpp's kReachSamples.
static const uint kMeshCells = 40 * 40;
static const uint kReachSamples = 8;
static const uint kCharacters = 10;
// What a blend of a cell's corners may pass the farthest of them by, rounded.
static const float kSquaredRounding = 2e-6;

// Of a mesh cell the squared length of its farthest corner, or -1 when none of its samples counts.
groupshared float gBound[kMeshCells];
groupshared float4 gFarthest[64];
groupshared uint gLandings;
groupshared uint gPast;
groupshared uint gIdled;

struct ReachCell
{
    float2 corners[4];
    bool found;
};

ReachCell reachCell(uint item, uint cell)
{
    const uint n = params.meshN, v = cell / (n - 1) * n + cell % (n - 1);
    ReachCell c;
    c.found = true;
    [unroll]
    for (uint k = 0; k < 4; ++k) {
        const uint2 from = listPlace(v + (k & 1) + (k >> 1) * n, params.outVertices);
        uint2 words = 0x7fc00000u;
        if (from.x != kNoPlace) {
            const uint at = item * params.outVertices + from.x;
            words = uint2(extended[2 * at], extended[2 * at + 1]);
        }
        c.found = c.found && isNumber(words.x);
        c.corners[k] = float2(asfloat(words.x), from.y != 0 ? -asfloat(words.y) : asfloat(words.y));
    }
    return c;
}

// A sample's place in the stop, in samples from its middle, as whole numbers: halves of them.
int2 samplePlace(uint cell, uint sample)
{
    const uint side = params.meshN - 1;
    const uint2 at = kReachSamples * uint2(cell % side, cell / side) + uint2(sample % kReachSamples, sample / kReachSamples);
    return 2 * int2(at) + 1 - int(kReachSamples * side);
}

float2 sampleStop(int2 at)
{
    return float2(at) / float(kReachSamples * (params.meshN - 1));
}

bool sampleInStop(int2 at)
{
    const int most = int(kReachSamples * (params.meshN - 1));
    return dot(at, at) <= most * most;
}

float landingSquared(ReachCell c, uint sample)
{
    const float2 w = (float2(sample % kReachSamples, sample / kReachSamples) + 0.5) / float(kReachSamples);
    const float2 at = lerp(lerp(c.corners[0], c.corners[1], w.x), lerp(c.corners[2], c.corners[3], w.x), w.y);
    return dot(at, at);
}

// The four largest, largest first.
float4 withLargest(float4 most, float r)
{
    float4 to = most;
    if (r > most.x) {
        to = float4(r, most.xyz);
    } else if (r > most.y) {
        to = float4(most.x, r, most.yz);
    } else if (r > most.z) {
        to = float4(most.xy, r, most.z);
    } else if (r > most.w) {
        to = float4(most.xyz, r);
    }
    return to;
}

float rankOf(float4 most, uint rank)
{
    return rank == 0 ? most.x : rank == 1 ? most.y : rank == 2 ? most.z : most.w;
}

// meshEnergyReach() of an extended mesh: of the stop's samples that the outline passes, shrunk to each of the
// lens characters, how far all but the tail land, at the character that puts them farthest.
[numthreads(64, 1, 1)]
void lensdelta_reach(uint3 group: SV_GroupID, uint local: SV_GroupIndex)
{
    const uint item = params.firstItem + group.x, source = sources[sources[params.places + item]];
    const bool waits = finished[item] == kUnfinished, reaches = params.finish != 0 && !waits && isDrawn(source);
    const uint cells = (params.meshN - 1) * (params.meshN - 1);
    const bool rims = results[source * kResultWords + kWordCuts] != 0;
    if (local == 0) {
        gLandings = 0;
        gLit = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    uint landings = 0, lit = 0;
    for (uint k = local; k < kMeshCells; k += kGroup) {
        gBound[k] = -1.0;
        if (k < cells && reaches) {
            const ReachCell c = reachCell(group.x, k);
            uint inside = 0;
            for (uint s = 0; s < kReachSamples * kReachSamples && c.found; ++s) {
                const int2 at = samplePlace(k, s);
                if (sampleInStop(at)) {
                    ++inside;
                    // As the light only sets how many landings the tail leaves out, a handful at most, every
                    // other sample a side counts it.
                    if (rims && ((s | (s / kReachSamples)) & 1) == 0) {
                        lit += passesRims(source, sampleStop(at)) ? 1 : 0;
                    }
                }
            }
            if (inside > 0) {
                const float2 below = float2(dot(c.corners[0], c.corners[0]), dot(c.corners[1], c.corners[1]));
                const float2 above = float2(dot(c.corners[2], c.corners[2]), dot(c.corners[3], c.corners[3]));
                const float2 farthest = max(below, above);
                gBound[k] = max(farthest.x, farthest.y) * (1.0 + kSquaredRounding);
                landings += inside;
            }
        }
    }
    InterlockedAdd(gLandings, landings);
    InterlockedAdd(gLit, lit);
    GroupMemoryBarrierWithGroupSync();
    // A cut that leaves no light is dropped, as the kernel then drops it.
    const bool cuts = rims && gLit > 0;
    const uint rank = min(uint(floor(params.tail * float(cuts ? 4 * gLit : gLandings))), 3u);
    const bool lands = gLandings > 0;
    float reach = 0.0;
    for (uint character = 0; character < kCharacters; ++character) {
        // Without a cut, a lower character only shrinks the reach.
        const bool counts = lands && (character == 0 || cuts);
        const float ch = 1.0 - 0.1 * float(character), scale = ch / (1.0 - (1.0 - ch) * 0.70710678118654752);
        // Landings no farther than this leave the reach as the characters before have it.
        const float idle = reach / scale * (reach / scale) * (1.0 - kSquaredRounding);
        if (local == 0) {
            gPast = asuint(idle);
            gIdled = 0;
        }
        GroupMemoryBarrierWithGroupSync();
        float4 most = -1.0;
        for (uint m = local; m < kMeshCells && counts; m += kGroup) {
            float past = asfloat(gPast);
            if (gBound[m] >= past) {
                const ReachCell c = reachCell(group.x, m);
                for (uint s = 0; s < kReachSamples * kReachSamples; ++s) {
                    const float squared = landingSquared(c, s);
                    const int2 at = samplePlace(m, s);
                    bool lands = squared >= past && squared > most.w && sampleInStop(at);
                    if (lands && cuts) {
                        lands = passesRims(source, ch * sampleStop(at));
                    }
                    if (lands) {
                        most = withLargest(most, squared);
                        past = max(past, rankOf(most, rank));
                    }
                }
                InterlockedMax(gPast, asuint(past));
            }
        }
        gFarthest[local] = most;
        GroupMemoryBarrierWithGroupSync();
        if (local == 0) {
            for (uint i = 1; i < kGroup; ++i) {
                const float4 other = gFarthest[i];
                most = withLargest(withLargest(withLargest(withLargest(most, other.x), other.y), other.z), other.w);
            }
            gFarthest[0] = most;
        }
        GroupMemoryBarrierWithGroupSync();
        const float4 farthest = gFarthest[0];
        float squared = rankOf(farthest, rank);
        const bool few = squared < 0.0 && farthest.x >= 0.0;
        // With fewer landings than the tail leaves out, the nearest of all of them counts: these hold it only
        // when none is idle.
        for (uint w = local; w < kMeshCells && few && reach > 0.0; w += kGroup) {
            if (gBound[w] >= 0.0 && gIdled == 0) {
                const ReachCell c = reachCell(group.x, w);
                bool idles = false;
                for (uint s = 0; s < kReachSamples * kReachSamples && !idles; ++s) {
                    const int2 at = samplePlace(w, s);
                    idles = landingSquared(c, s) < idle && sampleInStop(at);
                    if (idles) {
                        idles = passesRims(source, ch * sampleStop(at));
                    }
                }
                if (idles) {
                    InterlockedOr(gIdled, 1);
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
        if (few && gIdled == 0) {
            squared = farthest.w >= 0.0 ? farthest.w : farthest.z >= 0.0 ? farthest.z : farthest.y >= 0.0 ? farthest.y : farthest.x;
        }
        if (squared >= 0.0) {
            reach = max(reach, sqrt(squared) * scale);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (local == 0) {
        finished[item] = waits ? kUnfinished : asuint(reach);
    }
}
