// The rays of a lens table's entries, each traced as its exact difference from the entry's chief ray,
// which the CPU recorded in double precision: Optics::traceDeltas() equation by equation. Then the
// measurements LensTableBuilder fits a kernel from. No helper returns early and no loop is bounded by a
// push constant: some releases of the CI's software driver crash compiling either.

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
    uint pad;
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
};

struct Push
{
    uint entries;
    // Rays between one entry's first and the next's.
    uint raysPerEntry;
    // The coarse grid's extent in this pass, of the first's.
    float narrowed;
    uint pad;
};

StructuredBuffer<Entry> entries;
StructuredBuffer<Surface> surfaces;
StructuredBuffer<float> termValues;
// kResultWords an entry; see the kWord constants.
RWStructuredBuffer<uint> results;
// Stop crossing in stop radii, and landing from the chief ray's in mm.
RWStructuredBuffer<float4> rays;
// A coarse ray's hit, then a fine ray as packRay() writes it.
RWStructuredBuffer<uint> packed;
[[vk::push_constant]] ConstantBuffer<Push> params;

static const uint kSymmetric = 1;
static const uint kPupil = 2;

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
static const uint kResultWords = 120;
static const uint kWordFound = 0;
static const uint kWordInside = 1;
static const uint kWordLit = 2;
static const uint kWordTail = 3;
static const uint kWordMap = 4;
static const uint kWordOffset = 8;
static const uint kWordBox = 10;
static const uint kWordRings = 16;
static const uint kWordMeanStop = 112;
static const uint kWordMeanLanding = 114;
static const uint kWordBracket = 116;
static const uint kMaxRings = 32;

static const uint kGroup = 64;
static const uint kInvalidRay = 0x80000000u;
static const float kPackedReach = 4.0;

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
    float2 stop = 0.0;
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
    if ((e.flags & kPupil) != 0) {
        hit.landing += pupilDefocus(e, hit.stop) * (e.slopeWindow.xy + fromLens(e, slope));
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

uint packRay(Hit hit)
{
    const float2 stop = clamp(hit.stop, -kPackedReach, kPackedReach) / kPackedReach;
    const int x = int(round(stop.x * 32767.0)), y = int(round(stop.y * 16383.0));
    return hit.valid ? (uint(x) << 16) | ((uint(y) & 0x7fffu) << 1) | (hit.blocked ? 1u : 0u) : kInvalidRay;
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
                ray = packRay(hit);
                rays[at] = float4(hit.stop, hit.landing);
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
