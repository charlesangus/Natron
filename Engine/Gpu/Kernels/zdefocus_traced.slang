// LensTable::lookup() and lookupAtAngle() of Engine/Nodes/Filter/LensTable.cpp on the device, over
// the words of LensTable::gpuLayout(), whose offsets and records LensTableGpu in LensTable.h lays
// out. The CPU blends in double; here every value is a float. The device's sin, cos and atan2 are
// far less exact than its arithmetic, so none is used: the CPU's angles arrive as directions, the
// table's entry directions are baked in double, and a turn by m times an angle is the direction's
// m-th complex power.
//
// A lookup is a query of kQueryFloats: u, the field radius rho and the field direction of a radial
// table's lookupAtAngle(), the field position x, y of a 2D table's lookup(), the channel, the stop
// scale the map and the shift are multiplied by, and LobeLookup's frameRadius and halfTurn.

static const uint kNone = 0xFFFFFFFFu;
static const uint kMaxAxis = 64;
static const uint kMaxLobeCount = 16;
static const uint kMeshMax = 41;
static const uint kMaxRings = 32;
static const uint kRimSamples = 65;

static const uint kHdrFlags = 1;
static const uint kHdrPlain = 2;
static const uint kHdrCos = 3;
static const uint kHdrSin = 4;
static const uint kHdrLobeCount = 5;
static const uint kHdrLobeX = 6;
static const uint kHdrLobeY = 7;
static const uint kHdrPhaseStrength = 8;
static const uint kHdrPhaseSize = 9;
static const uint kHdrPhaseMean = 10;
static const uint kHdrPhaseWidth = 11;
static const uint kHdrPhaseHeight = 12;
static const uint kHdrPhaseImage = 13;
static const uint kHdrRInf = 14;

static const uint kFlagGrid = 1;
static const uint kFlagLobes = 2;
static const uint kFlagFaceCenter = 4;
static const uint kFlagPhase = 8;

static const uint kBlkU = 0;
static const uint kBlkAxis = 1;
static const uint kBlkPerU = 2;
static const uint kBlkRings = 3;
static const uint kBlkMeshN = 4;
static const uint kBlkRInf = 5;
static const uint kBlkUOffset = 6;
static const uint kBlkAxisOffset = 7;
static const uint kBlkEntries = 8;
static const uint kBlkLastLit = 9;
static const uint kBlkBeyond = 10;
static const uint kBlkDirections = 11;

static const uint kEntA = 0;
static const uint kEntShift = 4;
static const uint kEntCentroid = 5;
static const uint kEntEnergy = 6;
static const uint kEntRimCx = 7;
static const uint kEntRimCuts = 8;
static const uint kEntMesh = 9;
static const uint kEntDensity = 12;
static const uint kEntRimR = kEntDensity + kMaxRings;
static const uint kEntRimRLow = kEntRimR + kRimSamples;
static const uint kEntryWords = kEntRimRLow + kRimSamples;

static const uint kFieldMesh = 0;
static const uint kFieldFootprint = 1;
static const uint kFieldSlope = 2;

// The CPU skips the frame turn of an entry whose direction is the lookup's exactly; the two
// directions' float rounding leaves a sine of a few ulps there, which must not turn the mesh and
// drop its rim vertices.
static const float kNoTurn = 1e-6;
// meshAtPresent()'s tolerance, in mesh cells, for a turned vertex on the mesh's edge. The CPU's is
// 1e-9 in double; a float turn lands up to a few ulps of the cell count outside.
static const float kEdgeSlack = 1e-5;

[[vk::binding(0, 0)]] StructuredBuffer<uint> lensWords;

uint word(uint at)
{
    return lensWords[at];
}

float wordF(uint at)
{
    return asfloat(lensWords[at]);
}

float nanF()
{
    return asfloat(0x7FC00000u);
}

float lobedValue(float base, float c, float s, float wc, float ws)
{
    return base + wc * (c - base) + ws * (s - base);
}

// addLobeOffsets() for one value: one missing from any of the three keeps base.
float lobedOffset(float base, float c, float s, float wc, float ws)
{
    bool missing = isnan(base) || isnan(c) || isnan(s);
    return missing ? base : lobedValue(base, c, s, wc, ws);
}

// lobedProfileWeights(): the plain, cosine and sine weights of the ring profile.
float3 profileWeights(float wc, float ws)
{
    float len = sqrt(wc * wc + ws * ws);
    float strength = min(1.0, len);
    float3 r = float3(1.0, 0.0, 0.0);
    if (len > 1e-12)
    {
        r = float3(1.0 - strength, strength * wc * wc / (len * len), strength * ws * ws / (len * len));
    }
    return r;
}

float2 turnPower(float2 d, uint m)
{
    float2 p = float2(1.0, 0.0);
    for (uint i = 0; i < kMaxLobeCount; ++i)
    {
        if (i < m)
        {
            p = float2(p.x * d.x - p.y * d.y, p.x * d.y + p.y * d.x);
        }
    }
    return p;
}

struct LensBlock
{
    uint base;
    uint nU;
    uint nAxis;
    uint perU;
    uint rings;
    uint meshN;
    float rInf;
    uint uOffset;
    uint axisOffset;
    uint entries;
    uint lastLit;
    bool beyond;
    uint directions;
};

LensBlock readBlock(uint base, uint at)
{
    LensBlock b;
    b.base = base;
    b.nU = word(at + kBlkU);
    b.nAxis = word(at + kBlkAxis);
    b.perU = word(at + kBlkPerU);
    b.rings = word(at + kBlkRings);
    b.meshN = word(at + kBlkMeshN);
    b.rInf = wordF(at + kBlkRInf);
    b.uOffset = base + word(at + kBlkUOffset);
    b.axisOffset = base + word(at + kBlkAxisOffset);
    b.entries = base + word(at + kBlkEntries);
    b.lastLit = base + word(at + kBlkLastLit);
    b.beyond = word(at + kBlkBeyond) != 0;
    b.directions = base + word(at + kBlkDirections);
    return b;
}

// The CPU's scan stops at the first axis value v does not pass; the axes increase, so counting
// every value it passes finds the same cell.
uint cellOn(uint axis, uint n, float v)
{
    uint cell = 0;
    for (uint i = 0; i + 1 < kMaxAxis; ++i)
    {
        if (i + 2 < n)
        {
            if (v > wordF(axis + i + 1))
            {
                cell = i + 1;
            }
        }
    }
    return cell;
}

float fractionOn(uint axis, uint cell, float v)
{
    float a0 = wordF(axis + cell);
    float a1 = wordF(axis + cell + 1);
    return clamp((v - a0) / (a1 - a0), 0.0, 1.0);
}

// Where a lookup falls in one table: its u row iu, and the field radius cell i1 of a radial table
// or the field axis cells i1, i2 along x and y of a 2D one, folded into the first quadrant.
struct LensCell
{
    LensBlock blk;
    bool grid;
    uint ch;
    uint iu;
    float fu;
    uint i1;
    float f1;
    uint i2;
    float f2;
    float uq;
    bool inTable;
    float2 folded;
};

float withinImageCircle(LensBlock blk, uint ch, uint iu, float rho)
{
    float last = -1.0;
    for (uint d = 0; d < 2; ++d)
    {
        int ir = asint(word(blk.lastLit + ch * blk.nU + iu + d));
        if (ir >= 0)
        {
            float r = wordF(blk.axisOffset + uint(ir));
            last = (last < 0.0) ? r : min(last, r);
        }
    }
    float held = (last >= 0.0) ? min(rho, last) : rho;
    return (rho <= 1.0) ? rho : held;
}

LensCell locate(LensBlock blk, bool grid, uint ch, float u, float rho, float2 xy)
{
    LensCell c;
    c.blk = blk;
    c.grid = grid;
    c.ch = ch;
    c.iu = cellOn(blk.uOffset, blk.nU, u);
    c.fu = fractionOn(blk.uOffset, c.iu, u);
    c.uq = (abs(u) > 1e-6) ? u : ((u < 0.0) ? -1e-6 : 1e-6);
    c.inTable = (u >= wordF(blk.uOffset)) && (u <= wordF(blk.uOffset + blk.nU - 1));
    float2 a = abs(xy);
    float len = sqrt(a.x * a.x + a.y * a.y);
    c.folded = (len > 0.0) ? a / len : float2(1.0, 0.0);
    if (grid)
    {
        c.i1 = cellOn(blk.axisOffset, blk.nAxis, a.x);
        c.f1 = fractionOn(blk.axisOffset, c.i1, a.x);
        c.i2 = cellOn(blk.axisOffset, blk.nAxis, a.y);
        c.f2 = fractionOn(blk.axisOffset, c.i2, a.y);
    }
    else
    {
        float r = max(0.0, rho);
        if (blk.beyond)
        {
            r = withinImageCircle(blk, ch, c.iu, r);
        }
        c.i1 = cellOn(blk.axisOffset, blk.nAxis, r);
        c.f1 = fractionOn(blk.axisOffset, c.i1, r);
        c.i2 = 0;
        c.f2 = 0.0;
    }
    return c;
}

uint cellEntries(LensCell c)
{
    return c.grid ? 8u : 4u;
}

// A 2D table's lobes in the folded lookup's frame: the plain table's entries take their lobe
// tables' entries at the same index, turned by the lobe count times the entry's frame turn.
struct GridLobes
{
    bool on;
    float lc;
    float ls;
    uint m;
    uint cosEntries;
    uint sinEntries;
};

// One entry of the blend: its record, its lobe tables' records, its weight, and the frame turn and
// lobe weights a 2D table gives it.
struct LensEntry
{
    uint base;
    uint at;
    uint cosAt;
    uint sinAt;
    float w;
    float uu;
    float uE;
    bool turn;
    float2 cs;
    bool lobed;
    float wc;
    float ws;
};

LensEntry entryOf(LensCell c, GridLobes lobes, uint b)
{
    LensEntry e;
    e.base = c.blk.base;
    uint du = b & 1u;
    uint row = c.iu + du;
    float wu = (du != 0) ? c.fu : 1.0 - c.fu;
    uint index = 0;
    uint direction = 0;
    if (c.grid)
    {
        uint dx = (b >> 1) & 1u;
        uint dy = (b >> 2) & 1u;
        float wx = (dx != 0) ? c.f1 : 1.0 - c.f1;
        float wy = (dy != 0) ? c.f2 : 1.0 - c.f2;
        e.w = wu * wx * wy;
        direction = (c.i2 + dy) * c.blk.nAxis + c.i1 + dx;
        index = (c.ch * c.blk.nU + row) * c.blk.perU + direction;
    }
    else
    {
        uint dr = (b >> 1) & 1u;
        float wr = (dr != 0) ? c.f1 : 1.0 - c.f1;
        e.w = wu * wr;
        index = (c.ch * c.blk.nU + row) * c.blk.perU + c.i1 + dr;
    }
    e.at = c.blk.entries + index * kEntryWords;
    e.cosAt = lobes.cosEntries + index * kEntryWords;
    e.sinAt = lobes.sinEntries + index * kEntryWords;
    e.uE = wordF(c.blk.uOffset + row);
    e.uu = c.inTable ? e.uE : c.uq;
    e.turn = false;
    e.cs = float2(1.0, 0.0);
    e.lobed = false;
    e.wc = 0.0;
    e.ws = 0.0;
    if (c.grid && (e.w > 0.0))
    {
        float2 ed = float2(wordF(c.blk.directions + 2 * direction), wordF(c.blk.directions + 2 * direction + 1));
        float2 q = c.folded;
        float2 d = float2(ed.x * q.x + ed.y * q.y, ed.y * q.x - ed.x * q.y);
        e.turn = !((abs(d.y) < kNoTurn) && (d.x > 0.0));
        e.cs = e.turn ? d : float2(1.0, 0.0);
        if (lobes.on)
        {
            float2 p = turnPower(e.cs, lobes.m);
            e.lobed = true;
            e.wc = lobes.lc * p.x + lobes.ls * p.y;
            e.ws = lobes.ls * p.x - lobes.lc * p.y;
        }
    }
    return e;
}

float entryScalar(LensEntry e, uint slot)
{
    float p = wordF(e.at + slot);
    float r = p;
    if (e.lobed)
    {
        r = lobedValue(p, wordF(e.cosAt + slot), wordF(e.sinAt + slot), e.wc, e.ws);
    }
    return r;
}

// toFrame(): the map turns with the frame.
float4 entryMap(LensEntry e)
{
    float4 a = float4(entryScalar(e, kEntA), entryScalar(e, kEntA + 1), entryScalar(e, kEntA + 2), entryScalar(e, kEntA + 3));
    float4 r = a;
    if (e.turn)
    {
        float c = e.cs.x;
        float s = e.cs.y;
        float r00 = c * a.x - s * a.z;
        float r01 = c * a.y - s * a.w;
        float r10 = s * a.x + c * a.z;
        float r11 = s * a.y + c * a.w;
        r = float4(r00 * c - r01 * s, r00 * s + r01 * c, r10 * c - r11 * s, r10 * s + r11 * c);
    }
    return r;
}

float entryDensity(LensEntry e, uint i)
{
    float p = wordF(e.at + kEntDensity + i);
    float r = p;
    if (e.lobed)
    {
        float3 pw = profileWeights(e.wc, e.ws);
        r = pw.x * p + pw.y * wordF(e.cosAt + kEntDensity + i) + pw.z * wordF(e.sinAt + kEntDensity + i);
    }
    return r;
}

uint fieldAt(uint base, uint record, uint f)
{
    uint o = word(record + kEntMesh + f);
    return (o == kNone) ? kNone : base + o;
}

float2 vertexAt(uint field, uint v)
{
    return float2(wordF(field + 2 * v), wordF(field + 2 * v + 1));
}

// The entry's mesh, footprint or slope at vertex v with its lobes, the slope having none.
float2 lobedVertex(LensEntry e, uint f, uint v)
{
    float2 p = vertexAt(fieldAt(e.base, e.at, f), v);
    if (e.lobed && (f != kFieldSlope))
    {
        uint co = fieldAt(e.base, e.cosAt, f);
        uint so = fieldAt(e.base, e.sinAt, f);
        if ((co != kNone) && (so != kNone))
        {
            float2 c = vertexAt(co, v);
            float2 s = vertexAt(so, v);
            p = float2(lobedOffset(p.x, c.x, s.x, e.wc, e.ws), lobedOffset(p.y, c.y, s.y, e.wc, e.ws));
        }
    }
    return p;
}

// meshAtPresent() at (fx, fy) in mesh cells.
bool presentAt(LensEntry e, uint f, uint n, float fx, float fy, out float2 h)
{
    float top = float(n - 1) + kEdgeSlack;
    bool inside = (fx >= -kEdgeSlack) && (fy >= -kEdgeSlack) && (fx <= top) && (fy <= top);
    int i = clamp(int(fx), 0, int(n) - 2);
    int j = clamp(int(fy), 0, int(n) - 2);
    float a = clamp(fx - float(i), 0.0, 1.0);
    float b = clamp(fy - float(j), 0.0, 1.0);
    float4 w = float4((1.0 - a) * (1.0 - b), a * (1.0 - b), (1.0 - a) * b, a * b);
    uint v0 = uint(j) * n + uint(i);
    uint4 vs = uint4(v0, v0 + 1, v0 + n, v0 + n + 1);
    float sw = 0.0;
    float2 acc = float2(0.0, 0.0);
    for (uint c = 0; c < 4; ++c)
    {
        if (inside && (w[c] > 0.0))
        {
            float2 q = lobedVertex(e, f, vs[c]);
            if (!isnan(q.x))
            {
                sw += w[c];
                acc += w[c] * q;
            }
        }
    }
    bool ok = inside && (sw >= 0.25);
    h = ok ? acc / sw : float2(0.0, 0.0);
    return ok;
}

float2 turned(float2 cs, float2 h)
{
    return float2(cs.x * h.x - cs.y * h.y, cs.y * h.x + cs.x * h.y);
}

// toFrame() at vertex v. A vertex the turned mesh misses keeps the entry's own footprint and slope
// there, as the CPU's does; NaN marks a missing value.
float2 entryVertex(LensEntry e, uint f, uint n, uint v)
{
    float2 r = lobedVertex(e, f, v);
    if (e.turn && (fieldAt(e.base, e.at, kFieldMesh) != kNone))
    {
        float h0 = 0.5 * float(n - 1);
        float x = float(v % n) - h0;
        float y = float(v / n) - h0;
        float fx = h0 + e.cs.x * x + e.cs.y * y;
        float fy = h0 - e.cs.y * x + e.cs.x * y;
        bool atMesh = true;
        for (uint k = 0; k < 2; ++k)
        {
            if (atMesh && ((k == 0) || (f != kFieldMesh)))
            {
                float2 h;
                bool present = presentAt(e, (k == 0) ? kFieldMesh : f, n, fx, fy, h);
                atMesh = (k == 0) ? present : atMesh;
                if ((k == 1) || (f == kFieldMesh) || !present)
                {
                    r = ((k == 1) || (f == kFieldMesh)) ? (present ? turned(e.cs, h) : float2(nanF(), nanF())) : r;
                }
            }
        }
    }
    return r;
}

bool cellUses(LensCell c, GridLobes lobes, uint f)
{
    bool any = false;
    for (uint b = 0; b < 8; ++b)
    {
        if (b < cellEntries(c))
        {
            LensEntry e = entryOf(c, lobes, b);
            any = any || ((e.w > 0.0) && (fieldAt(e.base, e.at, f) != kNone));
        }
    }
    return any;
}

struct LensFlags
{
    bool mesh;
    bool footprint;
    bool slope;
};

LensFlags cellFlags(LensCell c, GridLobes lobes)
{
    LensFlags r;
    r.mesh = cellUses(c, lobes, kFieldMesh);
    r.footprint = r.mesh && cellUses(c, lobes, kFieldFootprint);
    r.slope = r.mesh && cellUses(c, lobes, kFieldSlope);
    return r;
}

// blendLookup() at vertex v of the mesh, footprint or slope.
float2 cellVertex(LensCell c, GridLobes lobes, uint f, uint v)
{
    uint n = c.blk.meshN;
    float step = 2.0 / float(n - 1);
    float x = -1.0 + float(v % n) * step;
    float y = -1.0 + float(v / n) * step;
    float sw = 0.0;
    float2 acc = float2(0.0, 0.0);
    for (uint b = 0; b < 8; ++b)
    {
        if (b < cellEntries(c))
        {
            LensEntry e = entryOf(c, lobes, b);
            bool has = fieldAt(e.base, e.at, f) != kNone;
            float2 h = float2(nanF(), nanF());
            if (e.w > 0.0)
            {
                if (has)
                {
                    h = entryVertex(e, f, n, v);
                    if (f == kFieldMesh)
                    {
                        h *= e.uu / e.uE;
                    }
                }
                else if (f == kFieldMesh)
                {
                    float4 a = entryMap(e);
                    float shift = entryScalar(e, kEntShift);
                    float r = c.blk.rInf * e.uu;
                    h = float2(r * (a.x * x + a.y * y + shift), r * (a.z * x + a.w * y));
                }
            }
            if (!isnan(h.x))
            {
                sw += e.w;
                acc += e.w * h;
            }
        }
    }
    float2 r = float2(nanF(), nanF());
    if (sw > 0.0)
    {
        r = (f == kFieldMesh) ? acc * (1.0 / (sw * c.blk.rInf)) : acc / sw;
    }
    return r;
}

struct LensScalars
{
    float4 a;
    float shift;
    float centroid;
    float energy;
    float rimCx;
    bool cuts;
};

LensScalars cellScalars(LensCell c, GridLobes lobes)
{
    LensScalars r;
    float4 a = float4(0.0, 0.0, 0.0, 0.0);
    float shift = 0.0;
    r.centroid = 0.0;
    r.energy = 0.0;
    r.rimCx = 0.0;
    r.cuts = false;
    for (uint b = 0; b < 8; ++b)
    {
        if (b < cellEntries(c))
        {
            LensEntry e = entryOf(c, lobes, b);
            a += e.w * entryMap(e) * e.uu;
            shift += e.w * entryScalar(e, kEntShift) * e.uu;
            r.energy += e.w * entryScalar(e, kEntEnergy);
            r.centroid += e.w * entryScalar(e, kEntCentroid);
            if (e.w > 0.0)
            {
                r.cuts = r.cuts || (word(e.at + kEntRimCuts) != 0);
                r.rimCx += e.w * wordF(e.at + kEntRimCx);
            }
        }
    }
    r.a = a / c.uq;
    r.shift = shift / c.uq;
    return r;
}

// The blended density at ring i, zero past the last ring.
float cellDensity(LensCell c, GridLobes lobes, uint i)
{
    float d = 0.0;
    for (uint b = 0; b < 8; ++b)
    {
        if ((b < cellEntries(c)) && (i < c.blk.rings))
        {
            LensEntry e = entryOf(c, lobes, b);
            d += e.w * entryDensity(e, i);
        }
    }
    return d;
}

float cellRingWeight(LensCell c, GridLobes lobes, uint i)
{
    return cellDensity(c, lobes, i) - cellDensity(c, lobes, i + 1);
}

float cellRim(LensCell c, GridLobes lobes, uint slot)
{
    float r = 0.0;
    for (uint b = 0; b < 8; ++b)
    {
        if (b < cellEntries(c))
        {
            LensEntry e = entryOf(c, lobes, b);
            if (e.w > 0.0)
            {
                r += e.w * wordF(e.at + slot);
            }
        }
    }
    return r;
}

struct TracedQuery
{
    float u;
    float rho;
    float2 direction;
    float2 position;
    uint channel;
    float stopScale;
    float frameRadius;
    bool halfTurn;
};

// One lookup's cells in the plain table and, for a radial table with lobes, the two lobe tables,
// with the lobe weights addLobes() and lobedEntry() take.
struct TracedSetup
{
    uint base;
    uint flags;
    bool grid;
    bool radialLobes;
    bool mirrored;
    float2 direction;
    float wc;
    float ws;
    LensCell plain;
    LensCell cosine;
    LensCell sine;
    GridLobes lobes;
    GridLobes none;
    LensFlags use;
    LensFlags cosUse;
    LensFlags sinUse;
};

// lobeWeightsAt() for the field direction d.
float2 lobeWeightsAt(uint base, uint flags, float2 d, float h, bool halfTurn)
{
    uint m = word(base + kHdrLobeCount);
    float2 ax = float2(wordF(base + kHdrLobeX), wordF(base + kHdrLobeY));
    if ((flags & kFlagFaceCenter) != 0)
    {
        float t = clamp(h, 0.0, 1.0);
        ax = (1.0 - t) * ax + t * turnPower(-d, m);
    }
    float2 cs = turnPower(d, m);
    float2 w = float2(ax.x * cs.x + ax.y * cs.y, ax.y * cs.x - ax.x * cs.y);
    return (halfTurn && ((m & 1u) != 0)) ? -w : w;
}

TracedSetup setUp(uint base, TracedQuery q)
{
    TracedSetup S;
    S.base = base;
    S.flags = word(base + kHdrFlags);
    S.grid = (S.flags & kFlagGrid) != 0;
    bool lobed = (S.flags & kFlagLobes) != 0;
    S.radialLobes = lobed && !S.grid;
    uint ch = min(q.channel, 2u);
    LensBlock plain = readBlock(base, base + word(base + kHdrPlain));
    float h = 0.0;
    float2 xy = q.position;
    if (S.grid)
    {
        float len = sqrt(xy.x * xy.x + xy.y * xy.y);
        S.direction = (len > 0.0) ? xy / len : float2(1.0, 0.0);
        h = len;
        S.mirrored = (xy.x < 0.0) != (xy.y < 0.0);
    }
    else
    {
        S.direction = q.direction;
        h = q.rho;
        S.mirrored = false;
    }
    if (q.frameRadius >= 0.0)
    {
        h = q.frameRadius;
    }
    S.wc = 0.0;
    S.ws = 0.0;
    if (lobed)
    {
        float2 w = lobeWeightsAt(base, S.flags, S.direction, h, q.halfTurn);
        S.wc = w.x;
        S.ws = w.y;
    }
    S.none.on = false;
    S.none.lc = 0.0;
    S.none.ls = 0.0;
    S.none.m = 0;
    S.none.cosEntries = 0;
    S.none.sinEntries = 0;
    S.lobes = S.none;
    LensBlock cosBlock = plain;
    LensBlock sinBlock = plain;
    if (lobed)
    {
        cosBlock = readBlock(base, base + word(base + kHdrCos));
        sinBlock = readBlock(base, base + word(base + kHdrSin));
    }
    if (S.grid && lobed)
    {
        S.lobes.on = true;
        S.lobes.lc = S.wc;
        S.lobes.ls = S.mirrored ? -S.ws : S.ws;
        S.lobes.m = word(base + kHdrLobeCount);
        S.lobes.cosEntries = cosBlock.entries;
        S.lobes.sinEntries = sinBlock.entries;
    }
    S.plain = locate(plain, S.grid, ch, q.u, q.rho, xy);
    S.cosine = S.plain;
    S.sine = S.plain;
    S.use = cellFlags(S.plain, S.lobes);
    S.cosUse = S.use;
    S.sinUse = S.use;
    if (S.radialLobes)
    {
        S.cosine = locate(cosBlock, false, ch, q.u, q.rho, xy);
        S.sine = locate(sinBlock, false, ch, q.u, q.rho, xy);
        S.cosUse = cellFlags(S.cosine, S.none);
        S.sinUse = cellFlags(S.sine, S.none);
    }
    return S;
}

// The lookup's mesh, footprint or slope at vertex v, before the pupil phase moves the mesh.
float2 lookupVertex(TracedSetup S, uint f, uint v)
{
    uint n = S.plain.blk.meshN;
    uint src = v;
    if (S.mirrored)
    {
        src = (n - 1 - v / n) * n + v % n;
    }
    bool lobes = S.radialLobes && (f != kFieldSlope) && S.use.mesh && S.cosUse.mesh && S.sinUse.mesh;
    if (f == kFieldFootprint)
    {
        lobes = lobes && S.use.footprint && S.cosUse.footprint && S.sinUse.footprint;
    }
    float2 r = float2(0.0, 0.0);
    float2 c = r;
    for (uint t = 0; t < 3; ++t)
    {
        if ((t == 0) || lobes)
        {
            LensCell cell = S.plain;
            GridLobes cellLobes = S.lobes;
            if (t != 0)
            {
                cell = (t == 1) ? S.cosine : S.sine;
                cellLobes = S.none;
            }
            float2 h = cellVertex(cell, cellLobes, f, src);
            if (t == 0)
            {
                r = h;
            }
            else if (t == 1)
            {
                c = h;
            }
            else
            {
                r = float2(lobedOffset(r.x, c.x, h.x, S.wc, S.ws), lobedOffset(r.y, c.y, h.y, S.wc, S.ws));
            }
        }
    }
    if (S.mirrored)
    {
        r.y = -r.y;
    }
    return r;
}

float phaseDeltaZ(uint base, float2 p)
{
    float strength = wordF(base + kHdrPhaseStrength);
    float size = wordF(base + kHdrPhaseSize);
    float mean = wordF(base + kHdrPhaseMean);
    int width = int(word(base + kHdrPhaseWidth));
    int height = int(word(base + kHdrPhaseHeight));
    uint image = base + word(base + kHdrPhaseImage);
    float scale = 1.0 / max(size, 1e-6);
    int longer = max(width, height);
    float u = min(float(width - 1), max(0.0, 0.5 * (p.x * scale + 1.0) * float(longer - 1) - 0.5 * float(longer - width)));
    float v = min(float(height - 1), max(0.0, 0.5 * (p.y * scale + 1.0) * float(longer - 1) - 0.5 * float(longer - height)));
    int i = min(int(u), max(0, width - 2));
    int j = min(int(v), max(0, height - 2));
    float fu = (width > 1) ? u - float(i) : 0.0;
    float fv = (height > 1) ? v - float(j) : 0.0;
    int i1 = min(i + 1, width - 1);
    int j1 = min(j + 1, height - 1);
    float p00 = wordF(image + uint(j * width + i));
    float p10 = wordF(image + uint(j * width + i1));
    float p01 = wordF(image + uint(j1 * width + i));
    float p11 = wordF(image + uint(j1 * width + i1));
    float sampled = (1.0 - fv) * ((1.0 - fu) * p00 + fu * p10) + fv * ((1.0 - fu) * p01 + fu * p11);
    return 2.0 * strength * (sampled - mean);
}

bool phaseMoves(TracedSetup S)
{
    return ((S.flags & kFlagPhase) != 0) && S.use.mesh && S.use.slope;
}

// The lookup's mesh, footprint and slope at vertex v, the mesh moved by the pupil phase as
// addPhase() moves it. One loop serves all four blends so that the inlined blend appears once.
struct TracedVertex
{
    float2 mesh;
    float2 footprint;
    float2 slope;
};

TracedVertex lookupAt(TracedSetup S, TracedQuery q, uint v)
{
    uint n = S.plain.blk.meshN;
    uint centre = (n / 2) * n + n / 2;
    bool phase = phaseMoves(S);
    TracedVertex r;
    r.mesh = float2(nanF(), nanF());
    r.footprint = r.mesh;
    r.slope = r.mesh;
    float2 k0 = r.mesh;
    for (uint k = 0; k < 4; ++k)
    {
        bool wanted = (k == 0) ? phase : ((k == 1) ? S.use.mesh : ((k == 2) ? S.use.footprint : S.use.slope));
        if (wanted)
        {
            float2 h = lookupVertex(S, (k == 0) ? kFieldSlope : k - 1, (k == 0) ? centre : v);
            if (k == 0)
            {
                k0 = h;
            }
            else if (k == 1)
            {
                r.mesh = h;
            }
            else if (k == 2)
            {
                r.footprint = h;
            }
            else
            {
                r.slope = h;
            }
        }
    }
    if (phase && !isnan(r.mesh.x) && !isnan(r.slope.x))
    {
        float z0 = phaseDeltaZ(S.base, float2(0.0, 0.0));
        float2 c0 = (isnan(k0.x) || isnan(k0.y)) ? float2(0.0, 0.0) : z0 * k0;
        float2 d = q.halfTurn ? -S.direction : S.direction;
        float step = 2.0 / float(n - 1);
        float x = -1.0 + float(v % n) * step;
        float y = -1.0 + float(v / n) * step;
        float z = phaseDeltaZ(S.base, float2(d.x * x - d.y * y, d.y * x + d.x * y));
        float2 delta = z * r.slope - c0;
        float toRInf = 1.0 / wordF(S.base + kHdrRInf);
        if (delta.x != 0.0)
        {
            r.mesh.x = r.mesh.x + delta.x * toRInf;
        }
        if (delta.y != 0.0)
        {
            r.mesh.y = r.mesh.y + delta.y * toRInf;
        }
    }
    return r;
}

// The test entry's lookups: kQueryFloats per query in, kLookupFloats per lookup out, laid out as
// LensLookupGpu_Test.cpp reads them. Thread x = 0 writes a lookup's scalars, ring profile and rim;
// thread x = 1 + v writes mesh vertex v. Fields the lookup does not use are left as they are.
static const uint kQueryFloats = 12;
static const uint kOutA = 0;
static const uint kOutShift = 4;
static const uint kOutCentroid = 5;
static const uint kOutEnergy = 6;
static const uint kOutRimCx = 7;
static const uint kOutRimCuts = 8;
static const uint kOutRings = 9;
static const uint kOutUseMesh = 10;
static const uint kOutMeshSize = 11;
static const uint kOutUseFootprint = 12;
static const uint kOutUseSlope = 13;
static const uint kOutRingS = 16;
static const uint kOutRingW = kOutRingS + kMaxRings;
static const uint kOutRimR = kOutRingW + kMaxRings;
static const uint kOutRimRLow = kOutRimR + kRimSamples;
static const uint kOutMesh = kOutRimRLow + kRimSamples;
static const uint kOutFootprint = kOutMesh + 2 * kMeshMax * kMeshMax;
static const uint kOutSlope = kOutFootprint + 2 * kMeshMax * kMeshMax;
static const uint kLookupFloats = kOutSlope + 2 * kMeshMax * kMeshMax;

struct TracedTestParams
{
    uint count;
    uint tableBase;
    uint padding0;
    uint padding1;
};

[[vk::binding(1, 0)]] StructuredBuffer<float> queryBuf;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> lookupBuf;
[[vk::push_constant]] ConstantBuffer<TracedTestParams> tp;

TracedQuery readQuery(uint i)
{
    uint at = i * kQueryFloats;
    TracedQuery q;
    q.u = queryBuf[at];
    q.rho = queryBuf[at + 1];
    q.direction = float2(queryBuf[at + 2], queryBuf[at + 3]);
    q.position = float2(queryBuf[at + 4], queryBuf[at + 5]);
    q.channel = uint(queryBuf[at + 6]);
    q.stopScale = queryBuf[at + 7];
    q.frameRadius = queryBuf[at + 8];
    q.halfTurn = queryBuf[at + 9] != 0.0;
    return q;
}

void writeScalars(TracedSetup S, TracedQuery q, uint at)
{
    LensScalars s = cellScalars(S.plain, S.lobes);
    uint rings = S.plain.blk.rings;
    bool ringLobes = false;
    float3 pw = float3(1.0, 0.0, 0.0);
    if (S.radialLobes)
    {
        LensScalars c = cellScalars(S.cosine, S.none);
        LensScalars n = cellScalars(S.sine, S.none);
        s.a = float4(lobedValue(s.a.x, c.a.x, n.a.x, S.wc, S.ws), lobedValue(s.a.y, c.a.y, n.a.y, S.wc, S.ws),
                     lobedValue(s.a.z, c.a.z, n.a.z, S.wc, S.ws), lobedValue(s.a.w, c.a.w, n.a.w, S.wc, S.ws));
        s.shift = lobedValue(s.shift, c.shift, n.shift, S.wc, S.ws);
        s.centroid = lobedValue(s.centroid, c.centroid, n.centroid, S.wc, S.ws);
        s.energy = lobedValue(s.energy, c.energy, n.energy, S.wc, S.ws);
        ringLobes = (S.cosine.blk.rings == rings) && (S.sine.blk.rings == rings);
        pw = profileWeights(S.wc, S.ws);
    }
    if (S.mirrored)
    {
        s.a.y = -s.a.y;
        s.a.z = -s.a.z;
    }
    lookupBuf[at + kOutA] = s.a.x * q.stopScale;
    lookupBuf[at + kOutA + 1] = s.a.y * q.stopScale;
    lookupBuf[at + kOutA + 2] = s.a.z * q.stopScale;
    lookupBuf[at + kOutA + 3] = s.a.w * q.stopScale;
    lookupBuf[at + kOutShift] = s.shift * q.stopScale;
    lookupBuf[at + kOutCentroid] = s.centroid;
    lookupBuf[at + kOutEnergy] = s.energy;
    lookupBuf[at + kOutRimCx] = s.rimCx;
    lookupBuf[at + kOutRimCuts] = s.cuts ? 1.0 : 0.0;
    lookupBuf[at + kOutRings] = float(rings);
    lookupBuf[at + kOutUseMesh] = S.use.mesh ? 1.0 : 0.0;
    lookupBuf[at + kOutMeshSize] = S.use.mesh ? float(S.plain.blk.meshN) : 0.0;
    lookupBuf[at + kOutUseFootprint] = S.use.footprint ? 1.0 : 0.0;
    lookupBuf[at + kOutUseSlope] = S.use.slope ? 1.0 : 0.0;
    for (uint i = 0; i < kMaxRings; ++i)
    {
        if (i < rings)
        {
            float w = cellRingWeight(S.plain, S.lobes, i);
            if (ringLobes)
            {
                w = pw.x * w + pw.y * cellRingWeight(S.cosine, S.none, i) + pw.z * cellRingWeight(S.sine, S.none, i);
            }
            lookupBuf[at + kOutRingS + i] = float(i + 1) / float(rings);
            lookupBuf[at + kOutRingW + i] = w;
        }
    }
    for (uint i = 0; i < kRimSamples; ++i)
    {
        float r = cellRim(S.plain, S.lobes, kEntRimR + i);
        float low = cellRim(S.plain, S.lobes, kEntRimRLow + i);
        lookupBuf[at + kOutRimR + i] = S.mirrored ? low : r;
        lookupBuf[at + kOutRimRLow + i] = S.mirrored ? r : low;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void zdefocus_traced_lookup_test(uint3 id : SV_DispatchThreadID)
{
    uint slot = id.x;
    uint query = id.y;
    if ((query < tp.count) && (slot <= kMeshMax * kMeshMax))
    {
        TracedQuery q = readQuery(query);
        TracedSetup S = setUp(tp.tableBase, q);
        uint at = query * kLookupFloats;
        uint n = S.plain.blk.meshN;
        if (slot == 0)
        {
            writeScalars(S, q, at);
        }
        else if (S.use.mesh && (slot - 1 < n * n))
        {
            uint v = slot - 1;
            TracedVertex r = lookupAt(S, q, v);
            lookupBuf[at + kOutMesh + 2 * v] = r.mesh.x;
            lookupBuf[at + kOutMesh + 2 * v + 1] = r.mesh.y;
            if (S.use.footprint)
            {
                lookupBuf[at + kOutFootprint + 2 * v] = r.footprint.x;
                lookupBuf[at + kOutFootprint + 2 * v + 1] = r.footprint.y;
            }
            if (S.use.slope)
            {
                lookupBuf[at + kOutSlope + 2 * v] = r.slope.x;
                lookupBuf[at + kOutSlope + 2 * v + 1] = r.slope.y;
            }
        }
    }
}
