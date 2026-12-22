// The births of ParticleEmit (Engine/Nodes/Particles/ParticleEmit.cpp, placeParticles(),
// placeInVolumes() and writeBirths()) written straight into the resident columns of a
// ParticleGpuState chunk: column c of element e is data[c * stride + e], floats as their bits.
// The placements match the CPU's exactly, since GeoParticleRandom and GeoParticleCdf are
// reproduced here in 64-bit integers; the values they lead to are computed in float.
//
// ParticleGpuBirthTables.cpp lays out the item, table and grid words. Every entry point binds all
// seven buffers. The parameters sit in storage buffers rather than push constants: lavapipe
// miscompiles loops over push constants.

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
// take, stride, row, words, first, item, originColumn, originBase: births first..first + take of
// the item whose block starts at word item of items go to elements meta[0]..meta[0] + take, one
// per thread, with row threads to a row of the dispatch. take comes first so that
// particles_append_count reads it as its own.
[[vk::binding(2, 0)]] StructuredBuffer<uint> slice;
// The items of a frame: each a header, its inherited attributes and, for volumes, its grids and
// their split. For particles_birth_defaults, a default word per column from word item on.
[[vk::binding(3, 0)]] StructuredBuffer<uint> items;
// The source tables of the nearer and the other frame of an interpolated source, the same table
// when the source is not interpolated: point positions, attribute values, elements and their pick.
[[vk::binding(4, 0)]] StructuredBuffer<uint> nearer;
[[vk::binding(5, 0)]] StructuredBuffer<uint> other;
// The boxes, box picks and index-to-world transforms of the grids a volume item gives birth in.
[[vk::binding(6, 0)]] StructuredBuffer<uint> grids;

static const uint kNone = 0xFFFFFFFFu;

static const uint kSliceTake = 0;
static const uint kSliceStride = 1;
static const uint kSliceRow = 2;
static const uint kSliceWords = 3;
static const uint kSliceFirst = 4;
static const uint kSliceItem = 5;
static const uint kSliceOriginColumn = 6;
static const uint kSliceOriginBase = 7;

static const uint kItemCount = 0;
static const uint kItemBaseLow = 1;
static const uint kItemBaseHigh = 2;
static const uint kItemNextId = 3;
static const uint kItemOptions = 4;
static const uint kItemBlend = 5;
static const uint kItemLife = 6;
static const uint kItemLifeVariance = 7;
static const uint kItemInitial = 8;
static const uint kItemVariance = 11;
static const uint kItemInheritVelocity = 14;
static const uint kItemPscale = 15;
static const uint kItemPscaleTuple = 16;
static const uint kItemColP = 17;
static const uint kItemColId = 18;
static const uint kItemColAge = 19;
static const uint kItemColLife = 20;
static const uint kItemColForce = 21;
static const uint kItemColDead = 22;
static const uint kItemColMass = 23;
static const uint kItemColV = 24;
static const uint kItemColPscale = 25;
static const uint kItemCdf = 26;
static const uint kItemCdfInItems = 27;
static const uint kItemCdfSize = 28;
static const uint kItemElements = 29;
static const uint kItemPositionsNearer = 30;
static const uint kItemPositionsOther = 31;
static const uint kItemVelClass = 32;
static const uint kItemVelTuple = 33;
static const uint kItemVelNearer = 34;
static const uint kItemVelOther = 35;
static const uint kItemVelBlended = 36;
static const uint kItemInheritedCount = 37;
static const uint kItemInheritedList = 38;
static const uint kItemGridCount = 39;
static const uint kItemGridList = 40;
static const uint kItemSplit = 41;

static const uint kOptionPlanar = 1u;
static const uint kOptionWriteMass = 2u;
static const uint kOptionBlended = 4u;

// An inherited attribute: class, source tuple, destination tuple, destination column, its values
// in the nearer and the other table, and whether they blend.
static const uint kInheritedWords = 8;
// A grid: its boxes, its box pick, its box count, its transform, its primitive and its point.
static const uint kGridWords = 8;

static const uint kClassPoint = 0;
static const uint kClassVertex = 1;
static const uint kClassPrimitive = 2;

// Where read64() reads.
static const uint kInItems = 0;
static const uint kInNearer = 1;
static const uint kInGrids = 2;

static const uint kDimensionPick = 0;
static const uint kDimensionLife = 1;
static const uint kDimensionVelocity = 2;
static const uint kDimensionPlacement = 5;

static const uint64_t kLow32 = 0xFFFFFFFFull;

uint itemWord(uint at)
{
    return items[slice[kSliceItem] + at];
}

float itemFloat(uint at)
{
    return asfloat(itemWord(at));
}

uint64_t read64(uint where, uint at)
{
    uint lowWord = 0;
    uint highWord = 0;
    if (where == kInItems)
    {
        lowWord = items[at];
        highWord = items[at + 1];
    }
    else if (where == kInNearer)
    {
        lowWord = nearer[at];
        highWord = nearer[at + 1];
    }
    else
    {
        lowWord = grids[at];
        highWord = grids[at + 1];
    }
    return (uint64_t(highWord) << 32) | uint64_t(lowWord);
}

// GeoParticleRandom::mix64, splitmix64's finaliser.
uint64_t mix64(uint64_t value)
{
    uint64_t z = value + 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// GeoParticleRandom::bits() of the item's random, whose base the host works out.
uint64_t randomBits(uint particle, uint dimension)
{
    const uint64_t base = (uint64_t(itemWord(kItemBaseHigh)) << 32) | uint64_t(itemWord(kItemBaseLow));
    return mix64(mix64(base ^ mix64(uint64_t(particle))) + uint64_t(dimension));
}

// GeoParticleRandom::operator(), rounded to float from its 53 bits, so small values keep their
// relative precision.
float uniform(uint particle, uint dimension)
{
    return float(randomBits(particle, dimension) >> 11) * asfloat(0x25000000u);
}

// The high 64 bits of a * b.
uint64_t mulHigh(uint64_t a, uint64_t b)
{
    const uint64_t a0 = a & kLow32;
    const uint64_t a1 = a >> 32;
    const uint64_t b0 = b & kLow32;
    const uint64_t b1 = b >> 32;
    const uint64_t p00 = a0 * b0;
    const uint64_t p01 = a0 * b1;
    const uint64_t p10 = a1 * b0;
    const uint64_t mid = (p00 >> 32) + (p01 & kLow32) + (p10 & kLow32);
    return a1 * b1 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

// The low 64 bits of a * b.
uint64_t mulLow(uint64_t a, uint64_t b)
{
    return a * b;
}

// GeoParticleCdf::stratified() for a count below 2^32: (index * 2^64 + bits) / count as two
// divisions of 64 bits by 32.
uint64_t stratified(uint index, uint count, uint64_t bits)
{
    const uint64_t d = uint64_t(count);
    const uint64_t upper = (uint64_t(index) << 32) | (bits >> 32);
    const uint64_t high = upper / d;
    const uint64_t rest = upper - high * d;
    const uint64_t lower = (rest << 32) | (bits & kLow32);
    return (high << 32) | (lower / d);
}

// GeoParticleCdf::find(): the first of size cumulative weights at word at of where above target,
// or the last.
uint findIn(uint where, uint at, uint size, uint64_t target)
{
    uint low = 0;
    uint high = size;
    while (low < high)
    {
        const uint middle = low + (high - low) / 2;
        if (read64(where, at + 2 * middle) <= target)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return min(low, size - 1);
}

uint64_t totalOf(uint where, uint at, uint size)
{
    return read64(where, at + 2 * (size - 1));
}

// GeoParticleCdf::pick(uniform).
uint pickIn(uint where, uint at, uint size, uint64_t value)
{
    return findIn(where, at, size, mulHigh(value, totalOf(where, at, size)));
}

// The pick of an element by the item's own cumulative weights, or by those of its table.
uint pickElement(uint i)
{
    const uint64_t u = stratified(i, itemWord(kItemCount), randomBits(i, kDimensionPick));
    const uint where = (itemWord(kItemCdfInItems) != 0u) ? kInItems : kInNearer;
    const uint at = (where == kInItems) ? slice[kSliceItem] + itemWord(kItemCdf) : itemWord(kItemCdf);
    return pickIn(where, at, itemWord(kItemCdfSize), u);
}

// A float of a tuple block of the nearer or the other table.
float nearerValue(uint block, uint tuple, uint element, uint component)
{
    return asfloat(nearer[block + element * tuple + component]);
}

float otherValue(uint block, uint tuple, uint element, uint component)
{
    return asfloat(other[block + element * tuple + component]);
}

// particleEmitInterpolate()'s value: the nearer frame's, moved towards the other's when blended.
float sourceValue(uint blockNearer, uint blockOther, bool blended, uint tuple, uint element, uint component)
{
    const float n = nearerValue(blockNearer, tuple, element, component);
    float value = n;
    if (blended)
    {
        value = n + itemFloat(kItemBlend) * (otherValue(blockOther, tuple, element, component) - n);
    }
    return value;
}

float3 pointPosition(uint point)
{
    const bool blended = (itemWord(kItemOptions) & kOptionBlended) != 0u;
    const uint a = itemWord(kItemPositionsNearer);
    const uint b = itemWord(kItemPositionsOther);
    return float3(sourceValue(a, b, blended, 3, point, 0), sourceValue(a, b, blended, 3, point, 1), sourceValue(a, b, blended, 3, point, 2));
}

// Where a birth is placed and what it is interpolated from, as ParticleEmit's Placement.
struct Placement
{
    float3 p;
    uint corners;
    uint point0;
    uint point1;
    uint point2;
    uint vertex0;
    uint vertex1;
    uint vertex2;
    uint primitive;
    float w0;
    float w1;
    float w2;
};

Placement emptyPlacement()
{
    Placement placement;
    placement.p = float3(0.0, 0.0, 0.0);
    placement.corners = 1;
    placement.point0 = kNone;
    placement.point1 = kNone;
    placement.point2 = kNone;
    placement.vertex0 = kNone;
    placement.vertex1 = kNone;
    placement.vertex2 = kNone;
    placement.primitive = kNone;
    placement.w0 = 1.0;
    placement.w1 = 0.0;
    placement.w2 = 0.0;
    return placement;
}

// cornersOf(): the offset of corner k of the class, the primitive for every corner of a
// primitive attribute.
uint cornerOffset(Placement placement, uint cls, uint k)
{
    uint offset = placement.primitive;
    if (cls == kClassPoint)
    {
        offset = (k == 0) ? placement.point0 : ((k == 1) ? placement.point1 : placement.point2);
    }
    else if (cls == kClassVertex)
    {
        offset = (k == 0) ? placement.vertex0 : ((k == 1) ? placement.vertex1 : placement.vertex2);
    }
    return offset;
}

uint cornerCount(Placement placement, uint cls)
{
    return (cls == kClassPrimitive) ? 1u : placement.corners;
}

float cornerWeight(Placement placement, uint cls, uint k)
{
    float w = (k == 0) ? placement.w0 : ((k == 1) ? placement.w1 : placement.w2);
    if (cls == kClassPrimitive)
    {
        w = 1.0;
    }
    return w;
}

void put(uint column, uint e, uint value)
{
    data[column * slice[kSliceStride] + e] = value;
}

void putFloat(uint column, uint e, float value)
{
    put(column, e, asuint(value));
}

// writeBirths() for birth i of the item at element e.
void writeBirth(uint i, uint e, Placement placement)
{
    const uint options = itemWord(kItemOptions);
    const bool planar = (options & kOptionPlanar) != 0u;
    const bool blended = (options & kOptionBlended) != 0u;

    const uint colP = itemWord(kItemColP);
    putFloat(colP, e, placement.p.x);
    putFloat(colP + 1, e, placement.p.y);
    putFloat(colP + 2, e, planar ? 0.0 : placement.p.z);

    const uint colId = itemWord(kItemColId);
    if (colId != kNone)
    {
        put(colId, e, itemWord(kItemNextId) + i);
    }
    const uint colAge = itemWord(kItemColAge);
    if (colAge != kNone)
    {
        putFloat(colAge, e, 0.0);
    }
    const uint colLife = itemWord(kItemColLife);
    if (colLife != kNone)
    {
        const float life = itemFloat(kItemLife) + itemFloat(kItemLifeVariance) * (2.0 * uniform(i, kDimensionLife) - 1.0);
        putFloat(colLife, e, max(0.0, life));
    }
    const uint colForce = itemWord(kItemColForce);
    if (colForce != kNone)
    {
        putFloat(colForce, e, 0.0);
        putFloat(colForce + 1, e, 0.0);
        putFloat(colForce + 2, e, 0.0);
    }
    const uint colDead = itemWord(kItemColDead);
    if (colDead != kNone)
    {
        put(colDead, e, 0u);
    }
    const uint colMass = itemWord(kItemColMass);
    if ((colMass != kNone) && ((options & kOptionWriteMass) != 0u))
    {
        putFloat(colMass, e, 1.0);
    }

    const uint colV = itemWord(kItemColV);
    if (colV != kNone)
    {
        const uint velClass = itemWord(kItemVelClass);
        const bool inherits = (velClass != kNone) && (cornerOffset(placement, velClass, 0) != kNone);
        const uint velTuple = itemWord(kItemVelTuple);
        const float inherit = itemFloat(kItemInheritVelocity);
        const bool velBlended = blended && (itemWord(kItemVelBlended) != 0u);
        for (uint c = 0; c < 3; ++c)
        {
            float v = itemFloat(kItemInitial + c) + itemFloat(kItemVariance + c) * (2.0 * uniform(i, kDimensionVelocity + c) - 1.0);
            if (inherits && (c < velTuple))
            {
                const uint corners = cornerCount(placement, velClass);
                for (uint k = 0; k < corners; ++k)
                {
                    const float value = sourceValue(itemWord(kItemVelNearer), itemWord(kItemVelOther), velBlended, velTuple,
                                                    cornerOffset(placement, velClass, k), c);
                    v += inherit * cornerWeight(placement, velClass, k) * value;
                }
            }
            putFloat(colV + c, e, (planar && (c == 2)) ? 0.0 : v);
        }
    }

    const uint colPscale = itemWord(kItemColPscale);
    if (colPscale != kNone)
    {
        const uint tuple = itemWord(kItemPscaleTuple);
        for (uint c = 0; c < tuple; ++c)
        {
            putFloat(colPscale + c, e, itemFloat(kItemPscale));
        }
    }

    const uint inherited = itemWord(kItemInheritedCount);
    const uint list = slice[kSliceItem] + itemWord(kItemInheritedList);
    for (uint a = 0; a < inherited; ++a)
    {
        const uint at = list + a * kInheritedWords;
        const uint cls = items[at];
        const uint sourceTuple = items[at + 1];
        const uint tuple = items[at + 2];
        const uint column = items[at + 3];
        const uint blockNearer = items[at + 4];
        const uint blockOther = items[at + 5];
        const bool valueBlended = blended && (items[at + 6] != 0u);
        if (cornerOffset(placement, cls, 0) != kNone)
        {
            const uint corners = cornerCount(placement, cls);
            for (uint c = 0; c < tuple; ++c)
            {
                float sum = 0.0;
                if (c < sourceTuple)
                {
                    for (uint k = 0; k < corners; ++k)
                    {
                        sum += cornerWeight(placement, cls, k)
                            * sourceValue(blockNearer, blockOther, valueBlended, sourceTuple, cornerOffset(placement, cls, k), c);
                    }
                }
                putFloat(column + c, e, sum);
            }
        }
    }
}

// The birth index and the element of this thread, or kNone past the slice.
uint birthOf(uint3 tid)
{
    uint j = tid.y * slice[kSliceRow] + tid.x;
    if ((tid.x >= slice[kSliceRow]) || (j >= slice[kSliceTake]))
    {
        j = kNone;
    }
    return j;
}

// The rows of a slice of births: each column's default, the origin column numbered from originBase.
[shader("compute")]
[numthreads(64, 1, 1)]
void particles_birth_defaults(uint3 tid : SV_DispatchThreadID)
{
    const uint w = tid.y * slice[kSliceRow] + tid.x;
    if ((tid.x < slice[kSliceRow]) && (w < slice[kSliceWords]))
    {
        const uint take = slice[kSliceTake];
        const uint c = w / take;
        const uint j = w - c * take;
        const uint value = (c == slice[kSliceOriginColumn]) ? slice[kSliceOriginBase] + j : items[slice[kSliceItem] + c];
        data[c * slice[kSliceStride] + meta[0] + j] = value;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void particles_birth_points(uint3 tid : SV_DispatchThreadID)
{
    const uint j = birthOf(tid);
    if (j != kNone)
    {
        const uint i = slice[kSliceFirst] + j;
        Placement placement = emptyPlacement();
        placement.point0 = nearer[itemWord(kItemElements) + pickElement(i)];
        placement.p = pointPosition(placement.point0);
        writeBirth(i, meta[0] + j, placement);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void particles_birth_surface(uint3 tid : SV_DispatchThreadID)
{
    const uint j = birthOf(tid);
    if (j != kNone)
    {
        const uint i = slice[kSliceFirst] + j;
        const uint at = itemWord(kItemElements) + 7 * pickElement(i);
        Placement placement = emptyPlacement();
        placement.corners = 3;
        placement.point0 = nearer[at];
        placement.point1 = nearer[at + 1];
        placement.point2 = nearer[at + 2];
        placement.vertex0 = nearer[at + 3];
        placement.vertex1 = nearer[at + 4];
        placement.vertex2 = nearer[at + 5];
        placement.primitive = nearer[at + 6];
        // GeoSurfaceSampler::uniformBarycentric().
        const float s = sqrt(uniform(i, kDimensionPlacement));
        const float v = uniform(i, kDimensionPlacement + 1);
        placement.w0 = 1.0 - s;
        placement.w1 = s * (1.0 - v);
        placement.w2 = s * v;
        placement.p = placement.w0 * pointPosition(placement.point0) + placement.w1 * pointPosition(placement.point1)
            + placement.w2 * pointPosition(placement.point2);
        writeBirth(i, meta[0] + j, placement);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void particles_birth_curves(uint3 tid : SV_DispatchThreadID)
{
    const uint j = birthOf(tid);
    if (j != kNone)
    {
        const uint i = slice[kSliceFirst] + j;
        const uint at = itemWord(kItemElements) + 5 * pickElement(i);
        Placement placement = emptyPlacement();
        placement.corners = 2;
        placement.point0 = nearer[at];
        placement.point1 = nearer[at + 1];
        placement.point2 = placement.point1;
        placement.vertex0 = nearer[at + 2];
        placement.vertex1 = nearer[at + 3];
        placement.vertex2 = placement.vertex1;
        placement.primitive = nearer[at + 4];
        const float t = uniform(i, kDimensionPlacement);
        placement.w0 = 1.0 - t;
        placement.w1 = t;
        placement.w2 = 0.0;
        placement.p = placement.w0 * pointPosition(placement.point0) + placement.w1 * pointPosition(placement.point1);
        writeBirth(i, meta[0] + j, placement);
    }
}

// placeInVolumes(): the grid by the split of the volumes, then, with what is left of the pick,
// the box by the grid's own pick, as GeoParticleCdf::pick(uniform, rest) and
// GeoParticleVolume::position() do.
[shader("compute")]
[numthreads(64, 1, 1)]
void particles_birth_volume(uint3 tid : SV_DispatchThreadID)
{
    const uint j = birthOf(tid);
    if (j != kNone)
    {
        const uint i = slice[kSliceFirst] + j;
        const uint itemBase = slice[kSliceItem];
        const uint gridCount = itemWord(kItemGridCount);
        const uint split = itemBase + itemWord(kItemSplit);
        const uint64_t u = stratified(i, itemWord(kItemCount), randomBits(i, kDimensionPick));
        const uint64_t total = totalOf(kInItems, split, gridCount);
        const uint64_t high = mulHigh(u, total);
        const uint64_t low = mulLow(u, total);
        const uint k = findIn(kInItems, split, gridCount, high);
        const uint64_t start = (k == 0) ? 0ull : read64(kInItems, split + 2 * (k - 1));
        const uint64_t weight = read64(kInItems, split + 2 * k) - start;
        // (high - start) * 2^64 + low over weight by restoring division: high - start is below the
        // weight, so the remainder stays below twice the weight, within 64 bits.
        uint64_t remainder = high - start;
        uint64_t inGrid = 0;
        for (uint b = 0; b < 64; ++b)
        {
            remainder = (remainder << 1) | ((low >> uint64_t(63 - b)) & 1ull);
            inGrid = inGrid << 1;
            if (remainder >= weight)
            {
                remainder -= weight;
                inGrid = inGrid | 1ull;
            }
        }

        const uint grid = itemBase + itemWord(kItemGridList) + k * kGridWords;
        const uint boxes = items[grid];
        const uint boxPick = items[grid + 1];
        const uint boxCount = items[grid + 2];
        const uint transform = items[grid + 3];
        const uint box = boxes + 4 * pickIn(kInGrids, boxPick, boxCount, inGrid);
        const float dim = float(int(grids[box + 3]));
        const float3 index = float3(float(int(grids[box])) - 0.5 + uniform(i, kDimensionPlacement) * dim,
                                    float(int(grids[box + 1])) - 0.5 + uniform(i, kDimensionPlacement + 1) * dim,
                                    float(int(grids[box + 2])) - 0.5 + uniform(i, kDimensionPlacement + 2) * dim);
        const float3 origin = float3(asfloat(grids[transform]), asfloat(grids[transform + 1]), asfloat(grids[transform + 2]));
        const float3 ex = float3(asfloat(grids[transform + 3]), asfloat(grids[transform + 4]), asfloat(grids[transform + 5]));
        const float3 ey = float3(asfloat(grids[transform + 6]), asfloat(grids[transform + 7]), asfloat(grids[transform + 8]));
        const float3 ez = float3(asfloat(grids[transform + 9]), asfloat(grids[transform + 10]), asfloat(grids[transform + 11]));

        Placement placement = emptyPlacement();
        placement.p = origin + index.x * ex + index.y * ey + index.z * ez;
        placement.primitive = items[grid + 4];
        placement.point0 = items[grid + 5];
        writeBirth(i, meta[0] + j, placement);
    }
}
