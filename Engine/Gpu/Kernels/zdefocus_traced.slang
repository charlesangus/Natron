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
static const uint kEntShiftY = 12;
static const uint kEntCentroidY = 13;
static const uint kEntDensity = 14;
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

// toFrame() for the entry's v: the shift, the centroid and the rim centre turn with the frame, as
// the map does.
float2 entryTurned(LensEntry e, float2 v)
{
    return e.turn ? float2(e.cs.x * v.x - e.cs.y * v.y, e.cs.y * v.x + e.cs.x * v.y) : v;
}

float2 entryShift(LensEntry e)
{
    return entryTurned(e, float2(entryScalar(e, kEntShift), entryScalar(e, kEntShiftY)));
}

float2 entryCentroid(LensEntry e)
{
    return entryTurned(e, float2(entryScalar(e, kEntCentroid), entryScalar(e, kEntCentroidY)));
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
                    float2 shift = entryShift(e);
                    float r = c.blk.rInf * e.uu;
                    h = float2(r * (a.x * x + a.y * y + shift.x), r * (a.z * x + a.w * y + shift.y));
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
    float2 shift;
    float2 centroid;
    float energy;
    float2 rim;
    bool cuts;
};

LensScalars cellScalars(LensCell c, GridLobes lobes)
{
    LensScalars r;
    float4 a = float4(0.0, 0.0, 0.0, 0.0);
    float2 shift = float2(0.0, 0.0);
    r.centroid = float2(0.0, 0.0);
    r.energy = 0.0;
    r.rim = float2(0.0, 0.0);
    r.cuts = false;
    for (uint b = 0; b < 8; ++b)
    {
        if (b < cellEntries(c))
        {
            LensEntry e = entryOf(c, lobes, b);
            a += e.w * entryMap(e) * e.uu;
            shift += e.w * entryShift(e) * e.uu;
            r.energy += e.w * entryScalar(e, kEntEnergy);
            r.centroid += e.w * entryCentroid(e);
            if (e.w > 0.0)
            {
                r.cuts = r.cuts || (word(e.at + kEntRimCuts) != 0);
                r.rim += e.w * entryTurned(e, float2(wordF(e.at + kEntRimCx), 0.0));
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

// RimOutline::radius() of the entry's own outline.
float entryRim(LensEntry e, float t, bool lower)
{
    float f = clamp(t, 0.0, kPi) * (float(kRimSamples - 1) / kPi);
    uint i = min(kRimSamples - 2, uint(f));
    uint at = e.at + (lower ? kEntRimRLow : kEntRimR) + i;
    float a = wordF(at);
    return a + (f - float(i)) * (wordF(at + 1) - a);
}

// The blended radius at sample i of the upper or lower side. A turned entry's outline is read, as
// turnOutline() does, at the sample's angle less the turn, over the whole turn.
float cellRim(LensCell c, GridLobes lobes, uint i, bool lower)
{
    float t = kPi * float(i) / float(kRimSamples - 1);
    float r = 0.0;
    for (uint b = 0; b < 8; ++b)
    {
        if (b < cellEntries(c))
        {
            LensEntry e = entryOf(c, lobes, b);
            if (e.w > 0.0)
            {
                float v = wordF(e.at + (lower ? kEntRimRLow : kEntRimR) + i);
                if (e.turn)
                {
                    float delta = (e.cs.y < 0.0) ? -atan2Upper(-e.cs.y, e.cs.x) : atan2Upper(e.cs.y, e.cs.x);
                    float a = (lower ? -t : t) - delta;
                    a = (a > kPi) ? a - 2.0 * kPi : ((a < -kPi) ? a + 2.0 * kPi : a);
                    v = entryRim(e, abs(a), a < 0.0);
                }
                r += e.w * v;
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

// The lookups: kQueryFloats per query in, kLookupFloats per lookup out, laid out as
// LensLookupGpu_Test.cpp reads them. Thread x = 0 writes a lookup's scalars, ring profile and rim;
// thread x = 1 + v writes mesh vertex v. Fields the lookup does not use are left as they are.
// A query's floats past the lookup's are the build's: BokehTracedParams' field position and chief
// ray slope.
static const uint kQueryFloats = 16;
static const uint kQueryFieldX = 10;
static const uint kQueryFieldY = 11;
static const uint kQuerySlopeX = 12;
static const uint kQuerySlopeY = 13;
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
static const uint kOutShiftY = 14;
static const uint kOutCentroidY = 15;
static const uint kOutRimCy = 16;
static const uint kOutRingS = 17;
static const uint kOutRingW = kOutRingS + kMaxRings;
static const uint kOutRimR = kOutRingW + kMaxRings;
static const uint kOutRimRLow = kOutRimR + kRimSamples;
static const uint kOutMesh = kOutRimRLow + kRimSamples;
static const uint kOutFootprint = kOutMesh + 2 * kMeshMax * kMeshMax;
static const uint kOutSlope = kOutFootprint + 2 * kMeshMax * kMeshMax;
static const uint kLookupFloats = kOutSlope + 2 * kMeshMax * kMeshMax;

// Every entry's push constants. A dispatch's kernels are one band's (group, cell row, cell column)
// cells, row-major from group 0: kernel k's query, lookup, mask entry and slot are the k-th.
struct TracedParams
{
    uint count;
    uint tableBase;
    uint slice;
    uint flags;
    // The slice's record of kSliceWords in workBuf.
    uint sliceOffset;
    // Of the band's cell mask in workBuf, one float per kernel.
    uint maskOffset;
    // Of kernel 0's slot in workBuf, and the floats between two kernels' slots.
    uint slotOffset;
    uint slotStride;
    uint cellColumns;
    uint cellRows;
    uint groups;
    // The channel groups whose kernels the slice draws, a bit each.
    uint groupMask;
    // The needed tiles: tile x tile pixels, tileColumns x tileRows of them per group from
    // tileOffset in workBuf, marked with the slice's mark.
    uint tileOffset;
    uint tileColumns;
    uint tileRows;
    uint tile;
    // In workBits, as ints: per window column x1..x2 the lowest then the highest cell column it
    // reads, then per band row y1..y2 the lowest then the highest cell row.
    uint rangeOffset;
    int x1;
    int x2;
    int y1;
    int y2;
    // The band's held cell column and row 0.
    int iBase;
    int jBase;
    // Of the spot mesh kernels' scratch in workBuf: kMeshHeaderFloats per kernel, then
    // kMeshParts partial sums of kMeshPartFloats per kernel.
    uint meshOffset;
    // The kMeshTile x kMeshTile tiles zdefocus_traced_mesh_splat is dispatched per kernel.
    uint meshTiles;
    // With kListed, of zdefocus_traced_list's count of the kernels drawn then their indices, in
    // workBits, and the workgroups along y that the spot mesh entries take them in turn over.
    uint listOffset;
    uint listStride;
    uint padding0;
};

static const uint kSkipCells = 1;
// The spot mesh sums and splat take their kernels from zdefocus_traced_list's list instead of
// their workgroup's y, so that they need workgroups for the kernels drawn only.
static const uint kListed = 2;

[[vk::binding(1, 0)]] StructuredBuffer<float> queryBuf;
[[vk::binding(2, 0)]] RWStructuredBuffer<float> lookupBuf;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> workBuf;
// workBuf's buffer again, for its words that are ints and offsets.
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> workBits;
[[vk::push_constant]] ConstantBuffer<TracedParams> tp;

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
        s.shift = float2(lobedValue(s.shift.x, c.shift.x, n.shift.x, S.wc, S.ws), lobedValue(s.shift.y, c.shift.y, n.shift.y, S.wc, S.ws));
        s.centroid = float2(lobedValue(s.centroid.x, c.centroid.x, n.centroid.x, S.wc, S.ws),
                            lobedValue(s.centroid.y, c.centroid.y, n.centroid.y, S.wc, S.ws));
        s.energy = lobedValue(s.energy, c.energy, n.energy, S.wc, S.ws);
        ringLobes = (S.cosine.blk.rings == rings) && (S.sine.blk.rings == rings);
        pw = profileWeights(S.wc, S.ws);
    }
    if (S.mirrored)
    {
        s.a.y = -s.a.y;
        s.a.z = -s.a.z;
        s.shift.y = -s.shift.y;
        s.centroid.y = -s.centroid.y;
        s.rim.y = -s.rim.y;
    }
    lookupBuf[at + kOutA] = s.a.x * q.stopScale;
    lookupBuf[at + kOutA + 1] = s.a.y * q.stopScale;
    lookupBuf[at + kOutA + 2] = s.a.z * q.stopScale;
    lookupBuf[at + kOutA + 3] = s.a.w * q.stopScale;
    lookupBuf[at + kOutShift] = s.shift.x * q.stopScale;
    lookupBuf[at + kOutShiftY] = s.shift.y * q.stopScale;
    lookupBuf[at + kOutCentroid] = s.centroid.x;
    lookupBuf[at + kOutCentroidY] = s.centroid.y;
    lookupBuf[at + kOutEnergy] = s.energy;
    lookupBuf[at + kOutRimCx] = s.rim.x;
    lookupBuf[at + kOutRimCy] = s.rim.y;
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
        float r = cellRim(S.plain, S.lobes, i, false);
        float low = cellRim(S.plain, S.lobes, i, true);
        lookupBuf[at + kOutRimR + i] = S.mirrored ? low : r;
        lookupBuf[at + kOutRimRLow + i] = S.mirrored ? r : low;
    }
}

void lookUp(uint slot, uint query)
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

[shader("compute")]
[numthreads(64, 1, 1)]
void zdefocus_traced_lookup_test(uint3 id : SV_DispatchThreadID)
{
    if ((id.y < tp.count) && (id.x <= kMeshMax * kMeshMax))
    {
        lookUp(id.x, id.y);
    }
}

float cellMark()
{
    return float(tp.slice + 1u);
}

// Whether the band's kernel k is drawn: every one unless the cells are skipped, else the ones
// zdefocus_traced_cells marked.
bool kernelWanted(uint k)
{
    bool wanted = k < tp.count;
    if (wanted && ((tp.flags & kSkipCells) != 0u))
    {
        wanted = workBuf[tp.maskOffset + k] == cellMark();
    }
    return wanted;
}

// Thread k lists kernel k when it is drawn, after workBits[tp.listOffset], which the host zeroes and
// which ends as the count. The order is the device's, and no kernel's result depends on it.
[shader("compute")]
[numthreads(64, 1, 1)]
void zdefocus_traced_list(uint3 id : SV_DispatchThreadID)
{
    if (kernelWanted(id.x))
    {
        uint n;
        InterlockedAdd(workBits[tp.listOffset], 1u, n);
        workBits[tp.listOffset + 1u + n] = id.x;
    }
}

// The kernels the spot mesh entry's workgroup at y takes: every listed one from the y-th, listStride
// apart, with kListed, and kernel y alone otherwise.
uint meshKernelsEnd(uint y)
{
    return ((tp.flags & kListed) != 0u) ? workBits[tp.listOffset] : y + 1u;
}

uint meshKernelsStep()
{
    return ((tp.flags & kListed) != 0u) ? max(1u, tp.listStride) : 1u;
}

uint meshKernelAt(uint n)
{
    return ((tp.flags & kListed) != 0u) ? workBits[tp.listOffset + 1u + n] : n;
}

// The lookups of the kernels drawn; the others' are left as they are.
[shader("compute")]
[numthreads(64, 1, 1)]
void zdefocus_traced_lookup(uint3 id : SV_DispatchThreadID)
{
    if ((id.x <= kMeshMax * kMeshMax) && kernelWanted(id.y))
    {
        lookUp(id.x, id.y);
    }
}

// ZDefocus.cpp's findNeededCells() for one band: thread (x, y, g) is the band's needed tile
// (x1 / tile + x, y1 / tile + y) of group g, which marks every held cell its pixels read. The
// host's per-column and per-row cell ranges are the lens's geometry, which no slice changes. Two
// tiles marking one cell write the same mark.
static const uint kMaxTile = 64;
// The most cells a tile's pixels read along an axis: one per pixel, and the blend's next.
static const uint kMaxTileCells = kMaxTile + 2;

[shader("compute")]
[numthreads(8, 8, 1)]
void zdefocus_traced_cells(uint3 id : SV_DispatchThreadID)
{
    int tile = int(min(tp.tile, kMaxTile));
    int tx = tp.x1 / tile + int(id.x);
    int ty = tp.y1 / tile + int(id.y);
    uint g = id.z;
    bool needed = (tile > 0) && (tx * tile < tp.x2) && (ty * tile < tp.y2) && (g < tp.groups) && (((tp.groupMask >> g) & 1u) != 0u)
        && (uint(tx) < tp.tileColumns) && (uint(ty) < tp.tileRows);
    if (needed)
    {
        needed = workBuf[tp.tileOffset + (g * tp.tileRows + uint(ty)) * tp.tileColumns + uint(tx)] == cellMark();
    }
    if (needed)
    {
        uint nx = uint(tp.x2 - tp.x1);
        uint ny = uint(tp.y2 - tp.y1);
        int iMin = 0x7FFFFFFF;
        int iMax = -0x7FFFFFFF;
        int jMin = 0x7FFFFFFF;
        int jMax = -0x7FFFFFFF;
        for (uint t = 0; t < kMaxTile; ++t)
        {
            int x = tx * tile + int(t);
            if ((int(t) < tile) && (x >= tp.x1) && (x < tp.x2))
            {
                iMin = min(iMin, int(workBits[tp.rangeOffset + uint(x - tp.x1)]));
                iMax = max(iMax, int(workBits[tp.rangeOffset + nx + uint(x - tp.x1)]));
            }
            int y = ty * tile + int(t);
            if ((int(t) < tile) && (y >= tp.y1) && (y < tp.y2))
            {
                jMin = min(jMin, int(workBits[tp.rangeOffset + 2u * nx + uint(y - tp.y1)]));
                jMax = max(jMax, int(workBits[tp.rangeOffset + 2u * nx + ny + uint(y - tp.y1)]));
            }
        }
        int j0 = max(jMin, tp.jBase);
        int j1 = min(jMax, tp.jBase + int(tp.cellRows) - 1);
        int i0 = max(iMin, tp.iBase);
        int i1 = min(iMax, tp.iBase + int(tp.cellColumns) - 1);
        for (uint a = 0; a < kMaxTileCells; ++a)
        {
            int j = j0 + int(a);
            if (j <= j1)
            {
                for (uint b = 0; b < kMaxTileCells; ++b)
                {
                    int i = i0 + int(b);
                    if (i <= i1)
                    {
                        uint cell = (g * tp.cellRows + uint(j - tp.jBase)) * tp.cellColumns + uint(i - tp.iBase);
                        workBuf[tp.maskOffset + cell] = cellMark();
                    }
                }
            }
        }
    }
}

// BokehKernel::fromTracedExact() (Engine/Nodes/Filter/BokehKernel.cpp) of each kernel drawn, one
// workgroup a kernel, into its slot: kSlotHeader floats of BokehDenseKernel's halo and
// lensCellCentre(), then the weights, row by row from dy = -haloY. A haloX of -1 is a kernel the
// device does not draw: the spot mesh's, the ideal lens's at character 0, and every kernel of a
// slice with kSlHost set (aperture layers, or more blades than kMaxBlades), which the host draws.
//
// The slice record, kSliceWords from TracedParams::sliceOffset, holds what BokehShapeParams and
// BokehTracedParams give every kernel of the slice: radii and caps, makeShapeTest()'s polygon with
// the directions of its sectors' middles, makeTexture()'s texture, which groups' iris map is
// blocked or read, and the front filter. Floats are read from workBuf, ints and bits from
// workBits.
static const uint kSlRadiusX = 0;
static const uint kSlRadiusY = 1;
static const uint kSlCharacter = 2;
static const uint kSlSoftness = 3;
static const uint kSlInfX = 4;
static const uint kSlInfY = 5;
static const uint kSlCapX = 6;
static const uint kSlCapY = 7;
static const uint kSlFlags = 8;
static const uint kSlBlades = 9;
static const uint kSlRoundness = 10;
static const uint kSlApothem = 11;
static const uint kSlInner = 12;
static const uint kSlDiscMix = 13;
static const uint kSlHoleRadius = 14;
static const uint kSlRingInner = 15;
static const uint kSlRingOuter = 16;
static const uint kSlRingBrightness = 17;
static const uint kSlSpherical = 18;
static const uint kSlGaussScale = 19;
static const uint kSlBlocked = 20;
static const uint kSlMapRead = 21;
static const uint kSlMapOffset = 22;
static const uint kSlFilterShape = 23;
static const uint kSlFilterSize = 24;
static const uint kSlFilterParallax = 25;
static const uint kSlFilterSoftness = 26;
static const uint kSlFilterImage = 27;
static const uint kSlFilterWidth = 28;
static const uint kSlFilterHeight = 29;
static const uint kSlMids = 32;
static const uint kMaxBlades = 16;
static const uint kSliceWords = kSlMids + 2 * kMaxBlades;

static const uint kSlBeyondFocus = 1;
static const uint kSlFlip = 2;
static const uint kSlPolygon = 4;
static const uint kSlHole = 8;
static const uint kSlRing = 16;
static const uint kSlTexture = 32;
static const uint kSlGaussian = 64;
static const uint kSlHost = 128;
static const uint kSlFilterAtStop = 256;

static const uint kFilterOff = 0;
static const uint kFilterImage = 1;
static const uint kFilterRound = 2;
static const uint kFilterSquare = 3;

// BokehApertureMap::kSize.
static const uint kMapSize = 256;

static const uint kSlotHeader = 8;

// BokehKernel.cpp's kEdgeSamples, kMaxRadius, kTracedMinThickness.
static const uint kEdgeSamples = 16;
static const float kMaxRadius = 1e5;
static const float kMinThickness = 0.33;
static const float kPi = 3.14159265358979323846;

// A window whose pixels no uint indexes is not drawn.
static const int kMaxHalo = 23000;

static const uint kBuildThreads = 256;

static const uint kPathIdentity = 0;
static const uint kPathLightless = 1;
static const uint kPathTraced = 2;
static const uint kPathHost = 3;
// shaped()'s ideal kernel, at character 0.
static const uint kPathShaped = 4;
// A spot mesh's splat, which the zdefocus_traced_mesh_* entries draw.
static const uint kPathMesh = 5;

float slF(uint i)
{
    return workBuf[tp.sliceOffset + i];
}

uint slU(uint i)
{
    return workBits[tp.sliceOffset + i];
}

bool slFlag(uint bit)
{
    return (slU(kSlFlags) & bit) != 0u;
}

float finiteOr(float v, float fallback)
{
    return isfinite(v) ? v : fallback;
}

// Veltkamp's split: hi carries the top 12 bits of the significand, so products of halves are exact.
void splitFloat(float a, out float hi, out float lo)
{
    precise float t = a * 4097.0;
    precise float h = t - (t - a);
    precise float l = a - h;
    hi = h;
    lo = l;
}

// The rounding error of p = a * b by Dekker's exact product, as Vulkan does not require fma() to
// round once (lavapipe does not).
float productError(float a, float b, float p)
{
    float ah;
    float al;
    float bh;
    float bl;
    splitFloat(a, ah, al);
    splitFloat(b, bh, bl);
    precise float e = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
    return e;
}

// a b - c d, with the rounding of the products cancelled: a thin kernel's determinant is a small
// difference of large products.
float diffOfProducts(float a, float b, float c, float d)
{
    precise float ab = a * b;
    precise float cd = c * d;
    precise float r = (ab - cd) + (productError(a, b, ab) - productError(c, d, cd));
    return r;
}

// atan2(y, x) for y >= 0, to a few float ulps of pi: the device's atan2 may be thousands of ulps
// off, and the rim's radius is read at the angle. Halving to |w| <= tan(pi / 12) keeps the series'
// first omitted term below 3e-9.
float atan2Upper(float y, float x)
{
    float ax = abs(x);
    float hi = max(ax, y);
    float lo = min(ax, y);
    float z = (hi > 0.0) ? lo / hi : 0.0;
    bool reduced = z > 0.26794919;
    float w = reduced ? (z * 1.7320508 - 1.0) / (z + 1.7320508) : z;
    float w2 = w * w;
    float a = w * (1.0 + w2 * (-1.0 / 3.0 + w2 * (1.0 / 5.0 + w2 * (-1.0 / 7.0 + w2 * (1.0 / 9.0 + w2 * (-1.0 / 11.0))))));
    a = reduced ? kPi / 6.0 + a : a;
    a = (y > ax) ? kPi / 2.0 - a : a;
    return (x < 0.0) ? kPi - a : a;
}

// One kernel's map from pixel offsets to the iris's q and what draws it, TracedShape's.
struct TracedKern
{
    uint path;
    uint lookup;
    uint group;
    float4 inv;
    float2 off;
    int hx;
    int hy;
    int cropX;
    int cropY;
    float reach;
    float sReach;
    float c;
    float s;
    float o;
    float character;
    uint rings;
    bool rim;
    float rimCx;
    float rimCy;
    float rimMin;
    float rimMax;
    float rimSlope;
    float soft;
    bool map;
    bool filter;
    float2 parallax;
    float2 radius;
};

// TracedShape::density() and ringEdgeWithin().
float density(TracedKern K, float s)
{
    float d = 0.0;
    for (uint i = 0; i < kMaxRings; ++i)
    {
        if ((i < K.rings) && (s <= lookupBuf[K.lookup + kOutRingS + i]))
        {
            d += lookupBuf[K.lookup + kOutRingW + i];
        }
    }
    return K.character * max(0.0, d) + (1.0 - K.character);
}

bool ringEdgeWithin(TracedKern K, float s0, float s1)
{
    bool within = false;
    for (uint i = 0; i < kMaxRings; ++i)
    {
        if (i < K.rings)
        {
            float r = lookupBuf[K.lookup + kOutRingS + i];
            within = within || ((lookupBuf[K.lookup + kOutRingW + i] != 0.0) && (r < 1.0) && (r > s0) && (r < s1));
        }
    }
    return within;
}

// shapeRadius(): the polygon's boundary along q is apothem / cos of q's angle from its sector's
// middle, the nearest middle, so q's distance over it needs no angle.
float shapeRadius(float2 q)
{
    float rho = sqrt(q.x * q.x + q.y * q.y);
    float s = rho;
    if (slFlag(kSlPolygon) && (rho > 0.0))
    {
        uint blades = slU(kSlBlades);
        float d = -1e30;
        for (uint i = 0; i < kMaxBlades; ++i)
        {
            if (i < blades)
            {
                d = max(d, q.x * slF(kSlMids + 2 * i) + q.y * slF(kSlMids + 2 * i + 1));
            }
        }
        float r = slF(kSlRoundness);
        s = rho * d / ((1.0 - r) * slF(kSlApothem) * rho + r * d);
    }
    return s;
}

// Texture::value(), changesWithin() and gauss().
float textureValue(float rho, float s)
{
    float t = 1.0;
    if (slFlag(kSlRing))
    {
        float inner = slF(kSlRingInner);
        float outer = slF(kSlRingOuter);
        float b = slF(kSlRingBrightness);
        if (s <= inner)
        {
            t = b;
        }
        else if (s < outer)
        {
            t = b + (1.0 - b) * (s - inner) / (outer - inner);
        }
    }
    float spherical = slF(kSlSpherical);
    if (spherical != 0.0)
    {
        t *= max(0.0, 1.0 + spherical * (2.0 * rho * rho - 1.0));
    }
    return (slFlag(kSlHole) && (rho <= slF(kSlHoleRadius))) ? 0.0 : t;
}

bool straddles(float a, float b, float e)
{
    return (a < e) && (b > e);
}

bool textureChanges(float rho0, float rho1, float s0, float s1)
{
    return (slFlag(kSlHole) && straddles(rho0, rho1, slF(kSlHoleRadius)))
        || (slFlag(kSlRing) && (straddles(s0, s1, slF(kSlRingInner)) || straddles(s0, s1, slF(kSlRingOuter))));
}

float gaussAt(float rho)
{
    return exp(-rho * rho * slF(kSlGaussScale));
}

// RimOutline::radius() and edge(), through TracedShape::rimEdge(); dist gets q's distance from the
// outline's centre.
float rimRadius(TracedKern K, float t, bool lower)
{
    float f = clamp(t, 0.0, kPi) * (float(kRimSamples - 1) / kPi);
    uint i = min(kRimSamples - 2, uint(f));
    uint at = K.lookup + (lower ? kOutRimRLow : kOutRimR) + i;
    float a = lookupBuf[at];
    return a + (f - float(i)) * (lookupBuf[at + 1] - a);
}

float rimEdge(TracedKern K, float2 q, out float dist)
{
    float x = K.character * K.o * (K.c * q.x + K.s * q.y);
    float y = K.character * K.o * (-K.s * q.x + K.c * q.y);
    float dx = x - K.rimCx;
    float dy = abs(y - K.rimCy);
    float r = sqrt(dx * dx + dy * dy);
    dist = r / K.character;
    return (rimRadius(K, atan2Upper(dy, dx), y < K.rimCy) - r) / K.character;
}

float clipValue(TracedKern K, float2 q)
{
    float dist;
    float e = rimEdge(K, q, dist);
    return (K.soft <= 0.0) ? ((e >= 0.0) ? 1.0 : 0.0) : clamp(0.5 + e / K.soft, 0.0, 1.0);
}

// The analytic kernel's setup in buildTraced(): the lens's map relative to the ideal lens, turned
// to the field's direction and scaled to the radius, thickened to kMinThickness across a line
// focus, and inverted.
TracedKern setUpKernel(uint k)
{
    TracedKern K;
    K.path = kPathIdentity;
    K.lookup = k * kLookupFloats;
    K.group = k / max(1u, tp.cellRows * tp.cellColumns);
    K.inv = float4(1.0, 0.0, 0.0, 1.0);
    K.off = float2(0.0, 0.0);
    K.hx = 0;
    K.hy = 0;
    K.cropX = 0;
    K.cropY = 0;
    K.reach = 0.0;
    K.sReach = 0.0;
    K.c = 1.0;
    K.s = 0.0;
    K.o = slFlag(kSlBeyondFocus) ? -1.0 : 1.0;
    K.character = clamp(finiteOr(slF(kSlCharacter), 1.0), 0.0, 1.0);
    K.rings = 0;
    K.rim = false;
    K.rimCx = 0.0;
    K.rimCy = 0.0;
    K.rimMin = 0.0;
    K.rimMax = 0.0;
    K.rimSlope = 0.0;
    K.soft = max(0.0, finiteOr(slF(kSlSoftness), 0.0));
    K.map = ((slU(kSlMapRead) >> min(K.group, 3u)) & 1u) != 0u;
    K.filter = slU(kSlFilterShape) != kFilterOff;
    K.parallax = float2(0.0, 0.0);
    K.radius = float2(1.0, 1.0);

    uint q = k * kQueryFloats;
    float fx = queryBuf[q + kQueryFieldX];
    float fy = queryBuf[q + kQueryFieldY];
    float field = sqrt(finiteOr(fx, 0.0) * finiteOr(fx, 0.0) + finiteOr(fy, 0.0) * finiteOr(fy, 0.0));
    if (field > 1e-9)
    {
        K.c = fx / field;
        K.s = fy / field;
    }
    if (K.filter && !slFlag(kSlFilterAtStop))
    {
        float m = -2.0 * slF(kSlFilterParallax) / max(slF(kSlFilterSize), 1e-6);
        K.parallax = float2(m * queryBuf[q + kQuerySlopeX], m * queryBuf[q + kQuerySlopeY]);
    }

    float radiusX = slF(kSlRadiusX);
    float radiusY = slF(kSlRadiusY);
    float rx = min(kMaxRadius, abs(radiusX));
    float ry = min(kMaxRadius, abs(radiusY));
    float infX = finiteOr(slF(kSlInfX), 0.0);
    float infY = finiteOr(slF(kSlInfY), 0.0);
    bool mesh = (lookupBuf[K.lookup + kOutUseMesh] != 0.0) && (infX != 0.0) && (infY != 0.0);
    bool blocked = ((slU(kSlBlocked) >> min(K.group, 3u)) & 1u) != 0u;

    float4 p = float4(0.0, 0.0, 0.0, 0.0);
    float det = 0.0;
    if (blocked)
    {
        K.path = kPathLightless;
    }
    else if (slFlag(kSlHost))
    {
        K.path = kPathHost;
    }
    else if (K.character <= 0.0)
    {
        // BokehKernel::isIdentityRadius() and clampRadius().
        bool wideX = isfinite(radiusX) && (radiusX >= 0.5);
        bool wideY = isfinite(radiusY) && (radiusY >= 0.5);
        if (wideX || wideY)
        {
            K.path = kPathShaped;
            K.radius = float2(isfinite(radiusX) ? min(kMaxRadius, max(0.5, radiusX)) : 0.5,
                              isfinite(radiusY) ? min(kMaxRadius, max(0.5, radiusY)) : 0.5);
            K.hx = halo(K.radius.x);
            K.hy = halo(K.radius.y);
            K.cropX = K.hx;
            K.cropY = K.hy;
            // The extras read the filter unturned at q itself.
            K.c = 1.0;
            K.s = 0.0;
            K.o = 1.0;
            if ((K.hx > kMaxHalo) || (K.hy > kMaxHalo))
            {
                K.path = kPathHost;
            }
        }
    }
    else if (isfinite(radiusX) && isfinite(radiusY))
    {
        K.path = mesh ? kPathMesh : kPathTraced;
    }
    if (K.path == kPathTraced)
    {
        float ch = K.character;
        float4 a = float4(finiteOr(lookupBuf[K.lookup + kOutA], -1.0), finiteOr(lookupBuf[K.lookup + kOutA + 1], 0.0),
                          finiteOr(lookupBuf[K.lookup + kOutA + 2], 0.0), finiteOr(lookupBuf[K.lookup + kOutA + 3], -1.0));
        float4 l = float4(1.0 - ch, 0.0, 0.0, 1.0 - ch) - ch * a;
        float c = K.c;
        float s = K.s;
        float t0 = c * l.x - s * l.z;
        float t1 = c * l.y - s * l.w;
        float t2 = s * l.x + c * l.z;
        float t3 = s * l.y + c * l.w;
        p = float4(rx * (t0 * c - t1 * s), rx * (t0 * s + t1 * c), ry * (t2 * c - t3 * s), ry * (t2 * s + t3 * c));

        float e00 = p.x * p.x + p.y * p.y;
        float e01 = p.x * p.z + p.y * p.w;
        float e11 = p.z * p.z + p.w * p.w;
        float mean = 0.5 * (e00 + e11);
        float hd = 0.5 * (e00 - e11);
        float spread = sqrt(hd * hd + e01 * e01);
        float sMax = sqrt(max(0.0, mean + spread));
        // The product of the singular values is |det|, which loses nothing to mean - spread's
        // cancellation along a thin line.
        float sMin = (sMax > 0.0) ? abs(diffOfProducts(p.x, p.w, p.y, p.z)) / sMax : 0.0;
        if (!(sMax >= 0.5))
        {
            K.path = kPathIdentity;
        }
        else if (sMin < kMinThickness)
        {
            // e00 - (mean + spread), without its cancellation when e00 is the larger.
            float ux = -e01;
            float uy = (hd <= 0.0) ? hd - spread : -e01 * e01 / (hd + spread);
            if (sqrt(ux * ux + uy * uy) < 1e-12 * max(1.0, e00))
            {
                ux = (hd >= 0.0) ? -hd - spread : -e01 * e01 / (spread - hd);
                uy = -e01;
            }
            if (sqrt(ux * ux + uy * uy) < 1e-12 * max(1.0, e11))
            {
                ux = 0.0;
                uy = 1.0;
            }
            float ul = sqrt(ux * ux + uy * uy);
            float ax = -uy / ul;
            float ay = ux / ul;
            float vx = p.x * ax + p.z * ay;
            float vy = p.y * ax + p.w * ay;
            if (sMin > 1e-9)
            {
                vx /= sMin;
                vy /= sMin;
            }
            else
            {
                float lx = p.x * ux + p.z * uy;
                float ly = p.y * ux + p.w * uy;
                float ll = max(1e-30, sqrt(lx * lx + ly * ly));
                vx = -ly / ll;
                vy = lx / ll;
            }
            float add = kMinThickness - sMin;
            p += float4(add * ax * vx, add * ax * vy, add * ay * vx, add * ay * vy);
        }
        det = diffOfProducts(p.x, p.w, p.y, p.z);
        if (!(abs(det) > 0.0) || !isfinite(det))
        {
            K.path = kPathIdentity;
        }
    }
    if (K.path == kPathTraced)
    {
        K.inv = float4(p.w / det, -p.y / det, -p.z / det, p.x / det);
        // The shift is in the field direction's frame: turned by (c, s) like the map, then scaled per axis.
        float sign = (slFlag(kSlBeyondFocus) ? 1.0 : -1.0) * K.character;
        float shiftX = sign * finiteOr(lookupBuf[K.lookup + kOutShift], 0.0);
        float shiftY = sign * finiteOr(lookupBuf[K.lookup + kOutShiftY], 0.0);
        K.off = float2(rx * shiftX * K.c - rx * shiftY * K.s, ry * shiftX * K.s + ry * shiftY * K.c);
        K.rings = uint(max(0.0, lookupBuf[K.lookup + kOutRings]));
        K.rings = min(K.rings, kMaxRings);
        K.hx = halo(sqrt(p.x * p.x + p.y * p.y) + abs(K.off.x));
        K.hy = halo(sqrt(p.z * p.z + p.w * p.w) + abs(K.off.y));
        K.cropX = clamp(int(slU(kSlCapX)), 0, K.hx);
        K.cropY = clamp(int(slU(kSlCapY)), 0, K.hy);
        K.reach = 0.5 * (sqrt(K.inv.x * K.inv.x + K.inv.z * K.inv.z) + sqrt(K.inv.y * K.inv.y + K.inv.w * K.inv.w));
        K.sReach = K.reach / max(1e-6, slF(kSlInner));
        if ((K.hx > kMaxHalo) || (K.hy > kMaxHalo))
        {
            K.path = kPathHost;
        }
    }
    if ((K.path == kPathTraced) || (K.path == kPathMesh))
    {
        bool finite = isfinite(lookupBuf[K.lookup + kOutRimCx]) && isfinite(lookupBuf[K.lookup + kOutRimCy]);
        float lo = 1e30;
        float hi = -1e30;
        float slope = 0.0;
        for (uint i = 0; i < kRimSamples; ++i)
        {
            float r = lookupBuf[K.lookup + kOutRimR + i];
            float rl = lookupBuf[K.lookup + kOutRimRLow + i];
            finite = finite && isfinite(r) && isfinite(rl);
            lo = min(lo, min(r, rl));
            hi = max(hi, max(r, rl));
            if (i + 1 < kRimSamples)
            {
                slope = max(slope, max(abs(lookupBuf[K.lookup + kOutRimR + i + 1] - r), abs(lookupBuf[K.lookup + kOutRimRLow + i + 1] - rl)));
            }
        }
        K.rim = (lookupBuf[K.lookup + kOutRimCuts] != 0.0) && finite;
        K.rimCx = lookupBuf[K.lookup + kOutRimCx];
        K.rimCy = lookupBuf[K.lookup + kOutRimCy];
        K.rimMin = lo;
        K.rimMax = hi;
        K.rimSlope = slope * (float(kRimSamples - 1) / kPi);
    }
    return K;
}

// BokehKernel::extent().
int halo(float radius)
{
    int h = 0;
    if (isfinite(radius) && (radius >= 0.5))
    {
        h = max(0, int(ceil(min(radius, kMaxRadius) + 0.5)) - 1);
    }
    return h;
}

float2 toQ(TracedKern K, float2 p)
{
    return float2(K.inv.x * p.x + K.inv.y * p.y, K.inv.z * p.x + K.inv.w * p.y);
}

// tracedWeights()' value of pixel (dx, dy) before the Gaussian's mix: x the disc's, y the
// Gaussian's. Pixels whose footprint crosses no edge take their centre's value, the others
// kEdgeSamples^2 samples' mean.
float2 tracedPixel(TracedKern K, bool clips, bool textured, int dx, int dy)
{
    bool clip = clips && K.rim;
    bool tex = textured && slFlag(kSlTexture);
    bool gaussian = textured && slFlag(kSlGaussian);
    float halfSoft = 0.5 * K.soft;
    float2 p = float2(float(dx), float(dy)) - K.off;
    float2 q = toQ(K, p);
    float rho = sqrt(q.x * q.x + q.y * q.y);
    float2 v = float2(0.0, 0.0);
    if (rho - K.reach < 1.0)
    {
        float s = shapeRadius(q);
        float s0 = max(0.0, s - K.sReach);
        float s1 = s + K.sReach;
        if (s0 < 1.0)
        {
            bool even = (s1 <= 1.0) && !ringEdgeWithin(K, s0, s1)
                && !(textured && textureChanges(max(0.0, rho - K.reach), rho + K.reach, s0, s1));
            bool dark = false;
            if (clip)
            {
                // TracedShape::rimEdgeWithin().
                float d;
                float e = rimEdge(K, q, d);
                float lo = K.rimMin / K.character - (d + K.reach);
                float hi = K.rimMax / K.character - max(0.0, d - K.reach);
                if (d > K.reach)
                {
                    float m = K.reach * (1.0 + K.rimSlope / (K.character * (d - K.reach)));
                    lo = max(lo, e - m);
                    hi = min(hi, e + m);
                }
                dark = hi <= -halfSoft;
                if (straddles(lo, hi, -halfSoft) || ((halfSoft > 0.0) && straddles(lo, hi, halfSoft)))
                {
                    even = false;
                }
            }
            if (!dark && even)
            {
                float w = density(K, s) * (tex ? textureValue(rho, s) : 1.0);
                if (clip)
                {
                    w *= clipValue(K, q);
                }
                v = float2(w, gaussian ? w * gaussAt(rho) : 0.0);
            }
            else if (!dark)
            {
                float acc = 0.0;
                float gaussAcc = 0.0;
                for (uint j = 0; j < kEdgeSamples; ++j)
                {
                    float sy = p.y + ((float(j) + 0.5) / float(kEdgeSamples) - 0.5);
                    for (uint i = 0; i < kEdgeSamples; ++i)
                    {
                        float sx = p.x + ((float(i) + 0.5) / float(kEdgeSamples) - 0.5);
                        float2 u = toQ(K, float2(sx, sy));
                        float r = sqrt(u.x * u.x + u.y * u.y);
                        float f = shapeRadius(u);
                        if (slFlag(kSlPolygon) ? (f <= 1.0) : (r <= 1.0))
                        {
                            float w = density(K, f) * (tex ? textureValue(r, f) : 1.0);
                            if (clip && (w > 0.0))
                            {
                                w *= clipValue(K, u);
                            }
                            acc += w;
                            gaussAcc += gaussian ? w * gaussAt(r) : 0.0;
                        }
                    }
                }
                float samples = float(kEdgeSamples * kEdgeSamples);
                v = float2(acc / samples, gaussAcc / samples);
            }
        }
    }
    return v;
}

// shapeWeights()' value of pixel (dx, dy) of shaped()'s kernel before the Gaussian's mix, as
// tracedPixel() gives it. The radii divide rather than scale, as the CPU's do, so that a supersample
// on the boundary falls on the CPU's side of it.
float2 shapedPixel(TracedKern K, bool textured, int dx, int dy)
{
    bool tex = textured && slFlag(kSlTexture);
    bool gaussian = textured && slFlag(kSlGaussian);
    float rx = K.radius.x;
    float ry = K.radius.y;
    float u0 = (float(dx) - 0.5) / rx;
    float u1 = (float(dx) + 0.5) / rx;
    float v0 = (float(dy) - 0.5) / ry;
    float v1 = (float(dy) + 0.5) / ry;
    float nearU = (u0 > 0.0) ? u0 : ((u1 < 0.0) ? -u1 : 0.0);
    float nearV = (v0 > 0.0) ? v0 : ((v1 < 0.0) ? -v1 : 0.0);
    float farU = max(abs(u0), abs(u1));
    float farV = max(abs(v0), abs(v1));
    float2 v = float2(0.0, 0.0);
    if (nearU * nearU + nearV * nearV < 1.0)
    {
        float rhoNear = sqrt(nearU * nearU + nearV * nearV);
        float rhoFar = sqrt(farU * farU + farV * farV);
        float inner = slF(kSlInner);
        if ((rhoFar <= inner) && !(textured && textureChanges(rhoNear, rhoFar, rhoNear, rhoFar / inner)))
        {
            float u = float(dx) / rx;
            float w = float(dy) / ry;
            float rho = sqrt(u * u + w * w);
            float t = tex ? textureValue(rho, shapeRadius(float2(u, w))) : 1.0;
            v = float2(t, gaussian ? t * gaussAt(rho) : 0.0);
        }
        else
        {
            float acc = 0.0;
            float gaussAcc = 0.0;
            for (uint j = 0; j < kEdgeSamples; ++j)
            {
                float w = (float(dy) + ((float(j) + 0.5) / float(kEdgeSamples) - 0.5)) / ry;
                for (uint i = 0; i < kEdgeSamples; ++i)
                {
                    float u = (float(dx) + ((float(i) + 0.5) / float(kEdgeSamples) - 0.5)) / rx;
                    float r = sqrt(u * u + w * w);
                    float f = shapeRadius(float2(u, w));
                    if (slFlag(kSlPolygon) ? (f <= 1.0) : (r <= 1.0))
                    {
                        float t = tex ? textureValue(r, f) : 1.0;
                        acc += t;
                        gaussAcc += gaussian ? t * gaussAt(r) : 0.0;
                    }
                }
            }
            float samples = float(kEdgeSamples * kEdgeSamples);
            v = float2(acc / samples, gaussAcc / samples);
        }
    }
    return v;
}

float2 pixelValue(TracedKern K, bool clips, bool textured, int dx, int dy)
{
    float2 v;
    if (K.path == kPathShaped)
    {
        v = shapedPixel(K, textured, dx, dy);
    }
    else
    {
        v = tracedPixel(K, clips, textured, dx, dy);
    }
    return v;
}

bool drawsHere(TracedKern K)
{
    return (K.path == kPathTraced) || (K.path == kPathShaped);
}

// BokehApertureMap's plane, through Optics::sampleApertureAtStop().
float mapAt(uint plane, float x, float y)
{
    float m = 0.0;
    if ((abs(x) <= 1.0) && (abs(y) <= 1.0))
    {
        float last = float(kMapSize - 1);
        float px = clamp((x + 1.0) * 0.5 * float(kMapSize) - 0.5, 0.0, last);
        float py = clamp((y + 1.0) * 0.5 * float(kMapSize) - 0.5, 0.0, last);
        uint x0 = uint(px);
        uint y0 = uint(py);
        uint x1 = min(x0 + 1u, kMapSize - 1u);
        uint y1 = min(y0 + 1u, kMapSize - 1u);
        float fx = px - float(x0);
        float fy = py - float(y0);
        float a = workBuf[plane + y0 * kMapSize + x0];
        float b = workBuf[plane + y0 * kMapSize + x1];
        float c = workBuf[plane + y1 * kMapSize + x0];
        float d = workBuf[plane + y1 * kMapSize + x1];
        float bottom = a + (b - a) * fx;
        float top = c + (d - c) * fx;
        m = bottom + (top - bottom) * fy;
    }
    return m;
}

float filterEdge(float d)
{
    float softness = slF(kSlFilterSoftness);
    float t = clamp((1.0 - d) / softness, 0.0, 1.0);
    return (softness > 0.0) ? t * t * (3.0 - 2.0 * t) : ((d <= 1.0) ? 1.0 : 0.0);
}

float filterImagePixel(int ix, int iy, int width, int height)
{
    bool inside = (ix >= 0) && (iy >= 0) && (ix < width) && (iy < height);
    return inside ? workBuf[slU(kSlFilterImage) + uint(iy) * uint(width) + uint(ix)] : 1.0;
}

// BokehFrontFilter::at().
float filterAt(float x, float y)
{
    uint shape = slU(kSlFilterShape);
    float t = 1.0;
    if (shape == kFilterRound)
    {
        t = filterEdge(sqrt(x * x + y * y));
    }
    else if (shape == kFilterSquare)
    {
        t = filterEdge(max(abs(x), abs(y)));
    }
    else if (shape == kFilterImage)
    {
        int width = int(slU(kSlFilterWidth));
        int height = int(slU(kSlFilterHeight));
        float longer = float(max(width, height));
        float u = 0.5 * (x + 1.0) * (longer - 1.0) - 0.5 * (longer - float(width));
        float v = 0.5 * (y + 1.0) * (longer - 1.0) - 0.5 * (longer - float(height));
        if ((u > -1.0) && (v > -1.0) && (u < float(width)) && (v < float(height)))
        {
            int i = int(floor(u));
            int j = int(floor(v));
            float fu = u - float(i);
            float fv = v - float(j);
            t = (1.0 - fv) * ((1.0 - fu) * filterImagePixel(i, j, width, height) + fu * filterImagePixel(i + 1, j, width, height))
                + fv * ((1.0 - fu) * filterImagePixel(i, j + 1, width, height) + fu * filterImagePixel(i + 1, j + 1, width, height));
        }
    }
    return t;
}

// ApertureExtras::at() and frontAt() at pixel (dx, dy)'s q, as applyApertureExtras() reads them:
// without a mesh's footprints the filter is read at the stop point q = o R s comes from.
float extrasAt(TracedKern K, int dx, int dy)
{
    float2 q;
    if (K.path == kPathShaped)
    {
        q = float2(float(dx) / K.radius.x, float(dy) / K.radius.y);
    }
    else
    {
        q = toQ(K, float2(float(dx), float(dy)) - K.off);
    }
    float t = 1.0;
    if (K.map)
    {
        t = mapAt(slU(kSlMapOffset) + min(K.group, 3u) * kMapSize * kMapSize, clamp(q.x, -1.0, 1.0), clamp(q.y, -1.0, 1.0));
    }
    if (K.filter && (t > 0.0))
    {
        float hx = K.o * (K.c * q.x + K.s * q.y);
        float hy = K.o * (-K.s * q.x + K.c * q.y);
        float scale = 1.0 / max(slF(kSlFilterSize), 1e-6);
        float ix = K.c * hx - K.s * hy;
        float iy = K.s * hx + K.c * hy;
        t *= filterAt(ix * scale + K.parallax.x, iy * scale + K.parallax.y);
    }
    return t;
}

groupshared float gsSum[kBuildThreads];
groupshared float gsSumX[kBuildThreads];
groupshared float gsSumY[kBuildThreads];
groupshared int4 gsBounds[kBuildThreads];

// A float sum compensated for the rounding of each addition, as the CPU sums a kernel in double.
struct Compensated
{
    float sum;
    float lost;
};

Compensated compensated()
{
    Compensated c;
    c.sum = 0.0;
    c.lost = 0.0;
    return c;
}

Compensated added(Compensated c, float v)
{
    float y = v - c.lost;
    float t = c.sum + y;
    Compensated r;
    r.lost = (t - c.sum) - y;
    r.sum = t;
    return r;
}

// The workgroup's sums of v, pairwise.
float3 groupSum(uint tid, float3 v)
{
    gsSum[tid] = v.x;
    gsSumX[tid] = v.y;
    gsSumY[tid] = v.z;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint w = kBuildThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            gsSum[tid] += gsSum[tid + w];
            gsSumX[tid] += gsSumX[tid + w];
            gsSumY[tid] += gsSumY[tid + w];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    float3 r = float3(gsSum[0], gsSumX[0], gsSumY[0]);
    GroupMemoryBarrierWithGroupSync();
    return r;
}

// The workgroup's lowest x, highest y, lowest z and highest w.
int4 groupBounds(uint tid, int4 v)
{
    gsBounds[tid] = v;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint w = kBuildThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            int4 a = gsBounds[tid];
            int4 b = gsBounds[tid + w];
            gsBounds[tid] = int4(min(a.x, b.x), max(a.y, b.y), min(a.z, b.z), max(a.w, b.w));
        }
        GroupMemoryBarrierWithGroupSync();
    }
    int4 r = gsBounds[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

// The sums of tracedWeights()' disc and Gaussian values over the whole window, and of the extras'
// scaling of the mixed weights when mixed is set.
float2 windowSums(TracedKern K, uint tid, bool clips, bool textured, bool mixed, float2 mix)
{
    int w = 2 * K.hx + 1;
    uint n = uint(w) * uint(2 * K.hy + 1);
    Compensated a = compensated();
    Compensated b = compensated();
    for (uint i = tid; i < n; i += kBuildThreads)
    {
        int dx = int(i % uint(w)) - K.hx;
        int dy = int(i / uint(w)) - K.hy;
        float2 v = pixelValue(K, clips, textured, dx, dy);
        if (mixed)
        {
            float m = mixedWeight(v, mix);
            a = added(a, (m != 0.0) ? m * extrasAt(K, dx, dy) : 0.0);
        }
        else
        {
            a = added(a, v.x);
            b = added(b, v.y);
        }
    }
    float3 s = groupSum(tid, float3(a.sum, b.sum, 0.0));
    return s.xy;
}

// The disc's weight mixed with the Gaussian's: mix is (disc sum, Gaussian sum), x 0 for no mix.
float mixedWeight(float2 v, float2 mix)
{
    float d = slF(kSlDiscMix);
    return (mix.x > 0.0) ? d * v.x / mix.x + (1.0 - d) * v.y / mix.y : v.x;
}

void writeHeader(uint at, int hx, int hy, float cx, float cy, int4 lohi)
{
    workBuf[at] = float(hx);
    workBuf[at + 1] = float(hy);
    workBuf[at + 2] = cx;
    workBuf[at + 3] = cy;
    workBuf[at + 4] = float(lohi.x);
    workBuf[at + 5] = float(lohi.y);
    workBuf[at + 6] = float(lohi.z);
    workBuf[at + 7] = float(lohi.w);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void zdefocus_traced_build(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint k = group.y;
    uint tid = local.x;
    // Every thread reads the same mask entry and sets the kernel up alike, so each branch below is
    // the whole workgroup's.
    if (kernelWanted(k))
    {
        TracedKern K = setUpKernel(k);
        uint slot = tp.slotOffset + k * tp.slotStride;
        int capX = int(slU(kSlCapX));
        int capY = int(slU(kSlCapY));
        uint need = kSlotHeader + uint(2 * K.cropX + 1) * uint(2 * K.cropY + 1);
        if (drawsHere(K) && (need > tp.slotStride))
        {
            K.path = kPathHost;
        }

        // tracedWeights() with the rims, then without, then without the texture, until one draws
        // anything; then the extras' sum over that. One call site keeps the kernel's code small.
        bool found = false;
        bool textured = true;
        bool clips = true;
        float2 mix = float2(0.0, 0.0);
        bool extras = false;
        for (uint pass = 0; pass < 4; ++pass)
        {
            bool run = false;
            bool passClips = false;
            bool passTextured = true;
            if (drawsHere(K))
            {
                if (pass == 0)
                {
                    run = true;
                    passClips = true;
                }
                else if (pass == 1)
                {
                    run = !found && K.rim;
                }
                else if (pass == 2)
                {
                    run = !found && (slFlag(kSlTexture) || slFlag(kSlGaussian));
                    passTextured = false;
                }
                else if (!found)
                {
                    K.path = kPathIdentity;
                }
                else
                {
                    run = K.map || K.filter;
                    passClips = clips;
                    passTextured = textured;
                }
            }
            if (run)
            {
                float2 r = windowSums(K, tid, passClips, passTextured, pass == 3, mix);
                if (pass == 3)
                {
                    extras = r.x > 0.0;
                }
                else
                {
                    found = r.x > 0.0;
                    clips = passClips;
                    textured = passTextured;
                    mix = (passTextured && slFlag(kSlGaussian) && (r.y > 0.0)) ? r : float2(0.0, 0.0);
                }
            }
        }

        // The cropped weights, turned half around for the flip, then normalised; the centre and
        // bounds lensCellCentre() takes from the normalised kernel's runs.
        Compensated sum = compensated();
        Compensated sumX = compensated();
        Compensated sumY = compensated();
        int4 bounds = int4(0x7FFFFFFF, -0x7FFFFFFF, 0x7FFFFFFF, -0x7FFFFFFF);
        bool flip = slFlag(kSlFlip) && (K.path != kPathShaped);
        int w = 2 * K.cropX + 1;
        uint n = uint(w) * uint(2 * K.cropY + 1);
        if (drawsHere(K))
        {
            for (uint i = tid; i < n; i += kBuildThreads)
            {
                int dx = int(i % uint(w)) - K.cropX;
                int dy = int(i / uint(w)) - K.cropY;
                float v = mixedWeight(pixelValue(K, clips, textured, dx, dy), mix);
                if (extras && (v != 0.0))
                {
                    v = v * extrasAt(K, dx, dy);
                }
                int ox = flip ? -dx : dx;
                int oy = flip ? -dy : dy;
                uint at = flip ? n - 1u - i : i;
                workBuf[slot + kSlotHeader + at] = v;
                sum = added(sum, v);
                sumX = added(sumX, v * float(ox));
                sumY = added(sumY, v * float(oy));
                if (v != 0.0)
                {
                    bounds = int4(min(bounds.x, ox), max(bounds.y, ox), min(bounds.z, oy), max(bounds.w, oy));
                }
            }
            float3 total = groupSum(tid, float3(sum.sum, sumX.sum, sumY.sum));
            bounds = groupBounds(tid, bounds);
            if ((total.x > 0.0) && isfinite(total.x))
            {
                for (uint i = tid; i < n; i += kBuildThreads)
                {
                    uint at = flip ? n - 1u - i : i;
                    workBuf[slot + kSlotHeader + at] = workBuf[slot + kSlotHeader + at] / total.x;
                }
                if (tid == 0)
                {
                    int4 lohi = int4(min(0, -capX - bounds.x), max(0, capX - bounds.y), min(0, -capY - bounds.z), max(0, capY - bounds.w));
                    writeHeader(slot, K.cropX, K.cropY, total.y / total.x, total.z / total.x, lohi);
                }
            }
            else
            {
                K.path = kPathIdentity;
            }
        }
        if (tid == 0)
        {
            if (K.path == kPathIdentity)
            {
                writeHeader(slot, 0, 0, 0.0, 0.0, int4(min(0, -capX), max(0, capX), min(0, -capY), max(0, capY)));
                workBuf[slot + kSlotHeader] = 1.0;
            }
            else if (K.path == kPathHost)
            {
                writeHeader(slot, -1, -1, 0.0, 0.0, int4(0, 0, 0, 0));
            }
            else if (K.path == kPathLightless)
            {
                writeHeader(slot, 1, 1, 0.0, 0.0, int4(0, 0, 0, 0));
            }
        }
        if ((K.path == kPathLightless) && (tid < 9))
        {
            workBuf[slot + kSlotHeader + tid] = 0.0;
        }
    }
}

// A spot mesh kernel is drawn in four dispatches, none of which adds floats in an order the
// scheduler picks, so a kernel is the same bit for bit on every run:
//   zdefocus_traced_mesh_sums, (kMeshParts, kernels) workgroups: the whole stop's sums of each of
//     meshWeights()' four fallbacks, kMeshCellsPerPart cells a workgroup;
//   zdefocus_traced_mesh_pass, (1, kernels): the fallback that draws, and the window;
//   zdefocus_traced_mesh_splat, (tp.meshTiles, kernels): a gather, each thread one weight of a
//     kMeshTile square of the window, over the samples whose tents reach the tile;
//   zdefocus_traced_mesh_finish, (1, kernels): the normalisation and the slot's header.
// A splat would have threads adding into one weight at once, whose float sum then depends on
// the order the adds land in.
static const uint kMeshTile = 16;
static const uint kMeshBlockSide = 16;
static const uint kMeshCells = (kMeshMax - 1) * (kMeshMax - 1);
static const uint kMeshCellsPerPart = 16;
static const uint kMeshParts = (kMeshCells + kMeshCellsPerPart - 1) / kMeshCellsPerPart;
static const uint kMeshCellRounds = (kMeshCells + kBuildThreads - 1) / kBuildThreads;
static const uint kMeshVertexRounds = (kMeshMax * kMeshMax + kBuildThreads - 1) / kBuildThreads;
static const uint kMeshHeaderFloats = 8;
static const uint kMeshPartFloats = 8;
// Past this many samples a kernel is left to the host, which bounds each dispatch's time.
static const uint kMeshSampleBudget = 1u << 24;
static const float kMeshSplatStep = 0.5;
static const float kWindowSlack = 1e-3;
static const uint kMeshDraw = 0;
static const uint kMeshIdentity = 1;
static const uint kMeshHost = 2;

// The mesh's map from stop points to pixel offsets, buildTraced()'s vx and vy.
struct MeshKern
{
    uint state;
    uint n;
    float step;
    float cap;
    float2 ideal;
    float2 inf;
    bool feet;
    int hx;
    int hy;
};

// One cell of the mesh: its corners' offsets, its stop square's corner, its m x m samples (0 when
// it is skipped).
struct MeshCell
{
    float2 p00;
    float2 p10;
    float2 p01;
    float2 p11;
    uint ci;
    uint cj;
    float x0;
    float y0;
    uint m;
    float scale;
};

struct MeshSample
{
    float2 p;
    // The sample's weight under meshWeights()' clipped, unclipped, untextured and plain passes.
    float4 v;
    // The Gaussian's of the first two.
    float2 g;
};

MeshKern meshBase(TracedKern K)
{
    MeshKern M;
    M.state = kMeshDraw;
    M.n = clamp(uint(max(0.0, finiteOr(lookupBuf[K.lookup + kOutMeshSize], 0.0))), 2u, kMeshMax);
    M.step = 2.0 / float(M.n - 1u);
    M.cap = 1.0;
    float ch = K.character;
    float rx = min(kMaxRadius, abs(slF(kSlRadiusX)));
    float ry = min(kMaxRadius, abs(slF(kSlRadiusY)));
    M.ideal = float2((1.0 - ch) * rx * K.o, (1.0 - ch) * ry * K.o);
    M.inf = float2(ch * finiteOr(slF(kSlInfX), 0.0), ch * finiteOr(slF(kSlInfY), 0.0));
    M.feet = K.filter && !slFlag(kSlFilterAtStop) && (lookupBuf[K.lookup + kOutUseFootprint] != 0.0);
    M.hx = 0;
    M.hy = 0;
    return M;
}

// Vertex (i, j)'s offset, and z 1 where the mesh has it.
float3 meshVertex(TracedKern K, MeshKern M, uint i, uint j)
{
    uint v = j * M.n + i;
    float mx = lookupBuf[K.lookup + kOutMesh + 2u * v];
    float my = lookupBuf[K.lookup + kOutMesh + 2u * v + 1u];
    float sx = -1.0 + float(i) * M.step;
    float sy = -1.0 + float(j) * M.step;
    float px = M.ideal.x * (K.c * sx - K.s * sy) + M.inf.x * (K.c * mx - K.s * my);
    float py = M.ideal.y * (K.s * sx + K.c * sy) + M.inf.y * (K.s * mx + K.c * my);
    bool known = isfinite(mx) && isfinite(my);
    return known ? float3(px * M.cap, py * M.cap, 1.0) : float3(0.0, 0.0, 0.0);
}

float2 meshFoot(TracedKern K, MeshKern M, uint i, uint j)
{
    uint v = j * M.n + i;
    float fx = lookupBuf[K.lookup + kOutFootprint + 2u * v];
    float fy = lookupBuf[K.lookup + kOutFootprint + 2u * v + 1u];
    bool known = isfinite(fx) && isfinite(fy);
    return known ? float2(fx, fy) : float2(-1.0 + float(i) * M.step, -1.0 + float(j) * M.step);
}

float2 bilinear(float2 a, float2 b, float2 c, float2 d, float al, float be)
{
    float w00 = (1.0 - al) * (1.0 - be);
    float w10 = al * (1.0 - be);
    float w01 = (1.0 - al) * be;
    float w11 = al * be;
    return w00 * a + w10 * b + w01 * c + w11 * d;
}

float edgeLength(float2 a, float2 b)
{
    float2 d = a - b;
    return sqrt(d.x * d.x + d.y * d.y);
}

// meshWeights()' cell: skipped where its stop square lies outside the unit circle or a corner is
// missing, else split into m x m samples no further apart than kMeshSplatStep.
MeshCell meshCell(TracedKern K, MeshKern M, uint cell)
{
    MeshCell C;
    uint side = M.n - 1u;
    C.ci = cell % side;
    C.cj = cell / side;
    C.x0 = -1.0 + float(C.ci) * M.step;
    C.y0 = -1.0 + float(C.cj) * M.step;
    float nx = min(max(0.0, C.x0 + M.step), max(C.x0, 0.0));
    float ny = min(max(0.0, C.y0 + M.step), max(C.y0, 0.0));
    float3 a = meshVertex(K, M, C.ci, C.cj);
    float3 b = meshVertex(K, M, C.ci + 1u, C.cj);
    float3 c = meshVertex(K, M, C.ci, C.cj + 1u);
    float3 d = meshVertex(K, M, C.ci + 1u, C.cj + 1u);
    C.p00 = a.xy;
    C.p10 = b.xy;
    C.p01 = c.xy;
    C.p11 = d.xy;
    float edge = max(max(max(edgeLength(a.xy, b.xy), edgeLength(c.xy, d.xy)), max(edgeLength(a.xy, c.xy), edgeLength(b.xy, d.xy))),
                     max(edgeLength(a.xy, d.xy), edgeLength(b.xy, c.xy)));
    bool valid = (nx * nx + ny * ny <= 1.0) && (a.z != 0.0) && (b.z != 0.0) && (c.z != 0.0) && (d.z != 0.0) && isfinite(edge);
    C.m = valid ? uint(min(1024.0, max(1.0, ceil(edge / kMeshSplatStep)))) : 0u;
    float4 big = max(abs(float4(a.xy, b.xy)), abs(float4(c.xy, d.xy)));
    C.scale = max(max(big.x, big.y), max(big.z, big.w));
    return C;
}

// meshWeights()' stopValue() of sample (a, b) of the cell under each pass, and where it lands.
MeshSample meshSample(TracedKern K, MeshKern M, MeshCell C, uint a, uint b)
{
    float m = float(C.m);
    float al = (float(a) + 0.5) / m;
    float be = (float(b) + 0.5) / m;
    float sx = C.x0 + al * M.step;
    float sy = C.y0 + be * M.step;
    float2 q = K.o * float2(K.c * sx - K.s * sy, K.s * sx + K.c * sy);
    float rho = sqrt(q.x * q.x + q.y * q.y);
    float sr = shapeRadius(q);
    bool inside = slFlag(kSlPolygon) ? (sr <= 1.0) : (rho <= 1.0);
    float area = 1.0 / (m * m);
    float textured = area;
    if (slFlag(kSlTexture))
    {
        textured *= textureValue(rho, sr);
    }
    float clipped = textured;
    if (K.rim && (clipped > 0.0))
    {
        clipped *= clipValue(K, q);
    }
    float mapped = 1.0;
    if (K.map)
    {
        mapped = mapAt(slU(kSlMapOffset) + min(K.group, 3u) * kMapSize * kMapSize, clamp(q.x, -1.0, 1.0), clamp(q.y, -1.0, 1.0));
    }
    float front = 1.0;
    if (K.filter)
    {
        float2 g = float2(sx, sy);
        if (M.feet)
        {
            g = bilinear(meshFoot(K, M, C.ci, C.cj), meshFoot(K, M, C.ci + 1u, C.cj), meshFoot(K, M, C.ci, C.cj + 1u),
                         meshFoot(K, M, C.ci + 1u, C.cj + 1u), al, be);
        }
        float scale = 1.0 / max(slF(kSlFilterSize), 1e-6);
        float ix = K.c * g.x - K.s * g.y;
        float iy = K.s * g.x + K.c * g.y;
        front = filterAt(ix * scale + K.parallax.x, iy * scale + K.parallax.y);
    }
    MeshSample S;
    S.p = bilinear(C.p00, C.p10, C.p01, C.p11, al, be);
    S.v = float4(0.0, 0.0, 0.0, 0.0);
    S.g = float2(0.0, 0.0);
    if (inside)
    {
        bool extras = K.map || K.filter;
        S.v = float4(extras ? clipped * mapped * front : clipped, extras ? textured * mapped * front : textured,
                     extras ? area * mapped * front : area, area);
        float gauss = slFlag(kSlGaussian) ? gaussAt(rho) : 0.0;
        S.g = float2(S.v.x * gauss, S.v.y * gauss);
    }
    return S;
}

groupshared uint gsCount[kBuildThreads];

uint groupSumCount(uint tid, uint v)
{
    gsCount[tid] = v;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint w = kBuildThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            gsCount[tid] += gsCount[tid + w];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    uint r = gsCount[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

float2 groupMax(uint tid, float2 v)
{
    gsSum[tid] = v.x;
    gsSumX[tid] = v.y;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint w = kBuildThreads / 2; w > 0; w >>= 1)
    {
        if (tid < w)
        {
            gsSum[tid] = max(gsSum[tid], gsSum[tid + w]);
            gsSumX[tid] = max(gsSumX[tid], gsSumX[tid + w]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    float2 r = float2(gsSum[0], gsSumX[0]);
    GroupMemoryBarrierWithGroupSync();
    return r;
}

// buildTraced()'s reach of the mesh, its cap to kMaxRadius and the window; identity when the mesh
// reaches no half pixel.
MeshKern meshSetUp(TracedKern K, uint tid)
{
    MeshKern M = meshBase(K);
    float2 reach = float2(0.0, 0.0);
    for (uint r = 0; r < kMeshVertexRounds; ++r)
    {
        uint v = r * kBuildThreads + tid;
        if (v < M.n * M.n)
        {
            float3 p = meshVertex(K, M, v % M.n, v / M.n);
            if (p.z != 0.0)
            {
                reach = max(reach, abs(p.xy));
            }
        }
    }
    reach = groupMax(tid, reach);
    if (!(max(reach.x, reach.y) >= 0.5))
    {
        M.state = kMeshIdentity;
    }
    int capX = int(slU(kSlCapX));
    int capY = int(slU(kSlCapY));
    float drawn = min(max(reach.x, reach.y), float(max(capX, capY)));
    M.cap = (drawn > kMaxRadius) ? kMaxRadius / drawn : 1.0;
    M.hx = clamp(capX, 0, int(ceil(min(reach.x * M.cap, 1e9))));
    M.hy = clamp(capY, 0, int(ceil(min(reach.y * M.cap, 1e9))));
    return M;
}

// The samples of every cell the mesh draws.
uint meshSamples(TracedKern K, MeshKern M, uint tid)
{
    uint cells = (M.n - 1u) * (M.n - 1u);
    uint count = 0;
    for (uint r = 0; r < kMeshCellRounds; ++r)
    {
        uint cell = r * kBuildThreads + tid;
        if (cell < cells)
        {
            MeshCell C = meshCell(K, M, cell);
            count += C.m * C.m;
        }
    }
    return groupSumCount(tid, count);
}

uint meshHeaderAt(uint k)
{
    return tp.meshOffset + k * kMeshHeaderFloats;
}

uint meshPartAt(uint k, uint part)
{
    return tp.meshOffset + tp.count * kMeshHeaderFloats + (k * kMeshParts + part) * kMeshPartFloats;
}

uint tilesAcross(int h)
{
    return (uint(2 * h + 1) + kMeshTile - 1u) / kMeshTile;
}

float positive(float v)
{
    return (v > 0.0) ? v : 0.0;
}

void meshSums(uint k, uint part, uint tid)
{
    if (kernelWanted(k) && (part < kMeshParts))
    {
        TracedKern K = setUpKernel(k);
        if (K.path == kPathMesh)
        {
            MeshKern M = meshSetUp(K, tid);
            uint samples = meshSamples(K, M, tid);
            Compensated s0 = compensated();
            Compensated s1 = compensated();
            Compensated s2 = compensated();
            Compensated s3 = compensated();
            Compensated g0 = compensated();
            Compensated g1 = compensated();
            if ((M.state == kMeshDraw) && (samples <= kMeshSampleBudget))
            {
                uint cells = (M.n - 1u) * (M.n - 1u);
                for (uint i = 0; i < kMeshCellsPerPart; ++i)
                {
                    uint cell = part * kMeshCellsPerPart + i;
                    if (cell < cells)
                    {
                        MeshCell C = meshCell(K, M, cell);
                        uint mm = C.m * C.m;
                        for (uint j = tid; j < mm; j += kBuildThreads)
                        {
                            MeshSample S = meshSample(K, M, C, j % C.m, j / C.m);
                            s0 = added(s0, positive(S.v.x));
                            s1 = added(s1, positive(S.v.y));
                            s2 = added(s2, positive(S.v.z));
                            s3 = added(s3, positive(S.v.w));
                            g0 = added(g0, (S.v.x > 0.0) ? S.g.x : 0.0);
                            g1 = added(g1, (S.v.y > 0.0) ? S.g.y : 0.0);
                        }
                    }
                }
            }
            float3 a = groupSum(tid, float3(s0.sum, s1.sum, s2.sum));
            float3 b = groupSum(tid, float3(s3.sum, g0.sum, g1.sum));
            if (tid == 0)
            {
                uint at = meshPartAt(k, part);
                workBuf[at] = a.x;
                workBuf[at + 1] = a.y;
                workBuf[at + 2] = a.z;
                workBuf[at + 3] = b.x;
                workBuf[at + 4] = b.y;
                workBuf[at + 5] = b.z;
            }
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void zdefocus_traced_mesh_sums(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint end = meshKernelsEnd(group.y);
    uint step = meshKernelsStep();
    for (uint n = group.y; n < end; n += step)
    {
        meshSums(meshKernelAt(n), group.x, local.x);
    }
}

// The header zdefocus_traced_mesh_splat and _finish read: the state, the window, the pass that
// draws, its whole stop's sum and its Gaussian's (0 for no mix), and the mesh's cap. The first
// pass whose stop passes any light draws, as buildTraced() falls back.
[shader("compute")]
[numthreads(256, 1, 1)]
void zdefocus_traced_mesh_pass(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint k = group.y;
    uint tid = local.x;
    if (kernelWanted(k))
    {
        TracedKern K = setUpKernel(k);
        if (K.path == kPathMesh)
        {
            MeshKern M = meshSetUp(K, tid);
            uint samples = meshSamples(K, M, tid);
            if (tid == 0)
            {
                uint state = M.state;
                if ((state == kMeshDraw) && ((M.hx > kMaxHalo) || (M.hy > kMaxHalo) || (samples > kMeshSampleBudget)))
                {
                    state = kMeshHost;
                }
                if ((state == kMeshDraw)
                    && ((kSlotHeader + uint(2 * M.hx + 1) * uint(2 * M.hy + 1) > tp.slotStride) || (tilesAcross(M.hx) * tilesAcross(M.hy) > tp.meshTiles)))
                {
                    state = kMeshHost;
                }
                uint pass = 0;
                float sum = 0.0;
                float gaussSum = 0.0;
                if (state == kMeshDraw)
                {
                    Compensated s0 = compensated();
                    Compensated s1 = compensated();
                    Compensated s2 = compensated();
                    Compensated s3 = compensated();
                    Compensated g0 = compensated();
                    Compensated g1 = compensated();
                    for (uint i = 0; i < kMeshParts; ++i)
                    {
                        uint at = meshPartAt(k, i);
                        s0 = added(s0, workBuf[at]);
                        s1 = added(s1, workBuf[at + 1]);
                        s2 = added(s2, workBuf[at + 2]);
                        s3 = added(s3, workBuf[at + 3]);
                        g0 = added(g0, workBuf[at + 4]);
                        g1 = added(g1, workBuf[at + 5]);
                    }
                    if (s0.sum > 0.0)
                    {
                        sum = s0.sum;
                        gaussSum = g0.sum;
                    }
                    else if (K.rim && (s1.sum > 0.0))
                    {
                        pass = 1;
                        sum = s1.sum;
                        gaussSum = g1.sum;
                    }
                    else if ((slFlag(kSlTexture) || slFlag(kSlGaussian)) && (s2.sum > 0.0))
                    {
                        pass = 2;
                        sum = s2.sum;
                    }
                    else if ((K.map || K.filter) && (s3.sum > 0.0))
                    {
                        pass = 3;
                        sum = s3.sum;
                    }
                    else
                    {
                        state = kMeshIdentity;
                    }
                    gaussSum = (slFlag(kSlGaussian) && (gaussSum > 0.0)) ? gaussSum : 0.0;
                }
                uint at = meshHeaderAt(k);
                workBuf[at] = float(state);
                workBuf[at + 1] = float(M.hx);
                workBuf[at + 2] = float(M.hy);
                workBuf[at + 3] = float(pass);
                workBuf[at + 4] = sum;
                workBuf[at + 5] = gaussSum;
                workBuf[at + 6] = M.cap;
            }
        }
    }
}

groupshared uint gsScan[kBuildThreads];
groupshared uint gsCellEnd[kBuildThreads];
groupshared uint gsUnitEnd[kBuildThreads];
groupshared uint gsUnitCell[kBuildThreads];
groupshared uint gsUnitBlock[kBuildThreads];
// The samples staged for the tile's threads, up to a round's worth past a full one.
groupshared float4 gsSamples[2 * kBuildThreads];

// The workgroup's inclusive prefix sums of v.
uint groupScan(uint tid, uint v)
{
    gsScan[tid] = v;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint d = 1; d < kBuildThreads; d <<= 1)
    {
        uint add = (tid >= d) ? gsScan[tid - d] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gsScan[tid] += add;
        GroupMemoryBarrierWithGroupSync();
    }
    return gsScan[tid];
}

// The entry of gsCellEnd or gsUnitEnd, inclusive prefix sums, whose span holds i.
uint cellHolding(uint i)
{
    uint at = 0;
    [unroll]
    for (uint step = kBuildThreads / 2; step > 0; step >>= 1)
    {
        if (gsCellEnd[at + step - 1u] <= i)
        {
            at += step;
        }
    }
    return at;
}

uint unitHolding(uint i)
{
    uint at = 0;
    [unroll]
    for (uint step = kBuildThreads / 2; step > 0; step >>= 1)
    {
        if (gsUnitEnd[at + step - 1u] <= i)
        {
            at += step;
        }
    }
    return at;
}

// Whether the hull of four points, which holds the bilinear patch between them, meets [lo, hi].
bool hullMeets(float2 a, float2 b, float2 c, float2 d, float2 lo, float2 hi)
{
    float2 low = min(min(a, b), min(c, d));
    float2 high = max(max(a, b), max(c, d));
    return (high.x >= lo.x) && (low.x <= hi.x) && (high.y >= lo.y) && (low.y <= hi.y);
}

// A unit is a kMeshBlockSide square block of a cell's samples, as meshWeights() classifies them.
uint4 unitSpan(MeshCell C, uint block)
{
    uint side = (C.m + kMeshBlockSide - 1u) / kMeshBlockSide;
    uint a0 = (block % side) * kMeshBlockSide;
    uint b0 = (block / side) * kMeshBlockSide;
    return uint4(a0, min(C.m, a0 + kMeshBlockSide), b0, min(C.m, b0 + kMeshBlockSide));
}

float slack(MeshCell C)
{
    return kWindowSlack + 1e-6 * C.scale;
}

// Adds the first `staged` of gsSamples whose tent covers the thread's weight at (dx, dy), in order.
void splatStaged(uint staged, int dx, int dy, inout Compensated acc, inout Compensated gaussAcc)
{
    for (uint i = 0; i < kBuildThreads; ++i)
    {
        if (i < staged)
        {
            float4 s = gsSamples[i];
            float fx = floor(s.x);
            float fy = floor(s.y);
            float ax = s.x - fx;
            float ay = s.y - fy;
            float wx = (float(dx) == fx) ? 1.0 - ax : ((float(dx) == fx + 1.0) ? ax : 0.0);
            float wy = (float(dy) == fy) ? 1.0 - ay : ((float(dy) == fy + 1.0) ? ay : 0.0);
            if ((wx != 0.0) && (wy != 0.0) && (s.z > 0.0))
            {
                acc = added(acc, s.z * wx * wy);
                gaussAcc = added(gaussAcc, s.w * wx * wy);
            }
        }
    }
}

// The tile's weights: per round of cells, the cells whose hull reaches the tile, then their
// blocks that do, then those blocks' samples whose tent reaches a weight of the tile, staged
// through groupshared kBuildThreads at a time, each thread adding the ones whose tent covers its
// weight in the samples' order. A sample left out covers no weight of the tile, so each weight
// adds what it would if every sample were staged, in the same order.
void meshSplat(uint k, uint tile, uint tid)
{
    // The header before the set-up, so that the tiles past a kernel's own end skip it.
    uint head = meshHeaderAt(k);
    int hx = 0;
    int hy = 0;
    uint tilesX = 1;
    bool drawing = kernelWanted(k) && (tile < tp.meshTiles);
    if (drawing)
    {
        hx = int(workBuf[head + 1]);
        hy = int(workBuf[head + 2]);
        tilesX = tilesAcross(hx);
        drawing = (uint(workBuf[head]) == kMeshDraw) && (tile < tilesX * tilesAcross(hy));
    }
    if (drawing)
    {
        TracedKern K = setUpKernel(k);
        if (K.path == kPathMesh)
        {
            uint pass = uint(workBuf[head + 3]);
            float sum = workBuf[head + 4];
            float gaussSum = workBuf[head + 5];
            MeshKern M = meshBase(K);
            M.cap = workBuf[head + 6];
            M.hx = hx;
            M.hy = hy;
            int x0 = -hx + int((tile % tilesX) * kMeshTile);
            int y0 = -hy + int((tile / tilesX) * kMeshTile);
            int dx = x0 + int(tid % kMeshTile);
            int dy = y0 + int(tid / kMeshTile);
            float2 lo = float2(float(x0 - 1), float(y0 - 1));
            float2 hi = float2(float(min(x0 + int(kMeshTile) - 1, hx) + 1), float(min(y0 + int(kMeshTile) - 1, hy) + 1));
            Compensated acc = compensated();
            Compensated gaussAcc = compensated();
            uint staged = 0;
            uint cells = (M.n - 1u) * (M.n - 1u);
            for (uint r = 0; r < kMeshCellRounds; ++r)
            {
                uint units = 0;
                uint cell = r * kBuildThreads + tid;
                if (cell < cells)
                {
                    MeshCell C = meshCell(K, M, cell);
                    float e = slack(C);
                    if ((C.m > 0u) && hullMeets(C.p00, C.p10, C.p01, C.p11, lo - e, hi + e))
                    {
                        uint side = (C.m + kMeshBlockSide - 1u) / kMeshBlockSide;
                        units = side * side;
                    }
                }
                gsCellEnd[tid] = groupScan(tid, units);
                GroupMemoryBarrierWithGroupSync();
                uint roundUnits = gsCellEnd[kBuildThreads - 1u];
                for (uint ub = 0; ub < roundUnits; ub += kBuildThreads)
                {
                    uint unit = ub + tid;
                    uint count = 0;
                    uint unitCell = 0;
                    uint unitBlock = 0;
                    if (unit < roundUnits)
                    {
                        uint j = cellHolding(unit);
                        unitCell = r * kBuildThreads + j;
                        unitBlock = unit - ((j > 0u) ? gsCellEnd[j - 1u] : 0u);
                        MeshCell C = meshCell(K, M, unitCell);
                        uint4 span = unitSpan(C, unitBlock);
                        float m = float(C.m);
                        float a0 = float(span.x) / m;
                        float a1 = float(span.y) / m;
                        float b0 = float(span.z) / m;
                        float b1 = float(span.w) / m;
                        float e = slack(C);
                        if (hullMeets(bilinear(C.p00, C.p10, C.p01, C.p11, a0, b0), bilinear(C.p00, C.p10, C.p01, C.p11, a1, b0),
                                      bilinear(C.p00, C.p10, C.p01, C.p11, a0, b1), bilinear(C.p00, C.p10, C.p01, C.p11, a1, b1), lo - e, hi + e))
                        {
                            count = (span.y - span.x) * (span.w - span.z);
                        }
                    }
                    uint end = groupScan(tid, count);
                    gsUnitEnd[tid] = end;
                    gsUnitCell[tid] = unitCell;
                    gsUnitBlock[tid] = unitBlock;
                    GroupMemoryBarrierWithGroupSync();
                    uint batchSamples = gsUnitEnd[kBuildThreads - 1u];
                    for (uint sb = 0; sb < batchSamples; sb += kBuildThreads)
                    {
                        uint si = sb + tid;
                        float4 e = float4(0.0, 0.0, 0.0, 0.0);
                        bool reaches = false;
                        if (si < batchSamples)
                        {
                            uint j = unitHolding(si);
                            uint at = si - ((j > 0u) ? gsUnitEnd[j - 1u] : 0u);
                            MeshCell C = meshCell(K, M, gsUnitCell[j]);
                            uint4 span = unitSpan(C, gsUnitBlock[j]);
                            uint wide = span.y - span.x;
                            MeshSample S = meshSample(K, M, C, span.x + at % wide, span.z + at / wide);
                            float v = (pass == 0u) ? S.v.x : ((pass == 1u) ? S.v.y : ((pass == 2u) ? S.v.z : S.v.w));
                            float g = (pass == 0u) ? S.g.x : ((pass == 1u) ? S.g.y : 0.0);
                            e = float4(S.p, positive(v), (v > 0.0) ? g : 0.0);
                            // A weight takes the sample only at floor(p) or floor(p) + 1 on both axes.
                            float fx = floor(e.x);
                            float fy = floor(e.y);
                            reaches = (e.z > 0.0) && (fx + 1.0 >= float(x0)) && (fx <= float(x0 + int(kMeshTile) - 1)) && (fy + 1.0 >= float(y0))
                                && (fy <= float(y0 + int(kMeshTile) - 1));
                        }
                        uint place = groupScan(tid, reaches ? 1u : 0u);
                        uint reached = gsScan[kBuildThreads - 1u];
                        if (reaches)
                        {
                            gsSamples[staged + place - 1u] = e;
                        }
                        GroupMemoryBarrierWithGroupSync();
                        staged += reached;
                        if (staged >= kBuildThreads)
                        {
                            splatStaged(kBuildThreads, dx, dy, acc, gaussAcc);
                            staged -= kBuildThreads;
                            GroupMemoryBarrierWithGroupSync();
                            float4 carried = gsSamples[kBuildThreads + tid];
                            GroupMemoryBarrierWithGroupSync();
                            if (tid < staged)
                            {
                                gsSamples[tid] = carried;
                            }
                            GroupMemoryBarrierWithGroupSync();
                        }
                    }
                }
            }
            splatStaged(staged, dx, dy, acc, gaussAcc);
            if ((dx <= hx) && (dy <= hy))
            {
                float d = slF(kSlDiscMix);
                float v = (gaussSum > 0.0) ? d * acc.sum / sum + (1.0 - d) * gaussAcc.sum / gaussSum : acc.sum;
                uint w = uint(2 * hx + 1);
                uint n = w * uint(2 * hy + 1);
                uint i = uint(dy + hy) * w + uint(dx + hx);
                uint at = slFlag(kSlFlip) ? n - 1u - i : i;
                workBuf[tp.slotOffset + k * tp.slotStride + kSlotHeader + at] = v;
            }
        }
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void zdefocus_traced_mesh_splat(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint end = meshKernelsEnd(group.y);
    uint step = meshKernelsStep();
    for (uint n = group.y; n < end; n += step)
    {
        meshSplat(meshKernelAt(n), group.x, local.x);
    }
}

// The splat's weights normalised, with lensCellCentre()'s centre and bounds, or the identity or
// the host's mark the header calls for.
[shader("compute")]
[numthreads(256, 1, 1)]
void zdefocus_traced_mesh_finish(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint k = group.y;
    uint tid = local.x;
    if (kernelWanted(k))
    {
        TracedKern K = setUpKernel(k);
        if (K.path == kPathMesh)
        {
            uint head = meshHeaderAt(k);
            uint state = uint(workBuf[head]);
            int hx = int(workBuf[head + 1]);
            int hy = int(workBuf[head + 2]);
            uint slot = tp.slotOffset + k * tp.slotStride;
            int capX = int(slU(kSlCapX));
            int capY = int(slU(kSlCapY));
            if (state == kMeshDraw)
            {
                Compensated sum = compensated();
                Compensated sumX = compensated();
                Compensated sumY = compensated();
                int4 bounds = int4(0x7FFFFFFF, -0x7FFFFFFF, 0x7FFFFFFF, -0x7FFFFFFF);
                int w = 2 * hx + 1;
                uint n = uint(w) * uint(2 * hy + 1);
                for (uint i = tid; i < n; i += kBuildThreads)
                {
                    int ox = int(i % uint(w)) - hx;
                    int oy = int(i / uint(w)) - hy;
                    float v = workBuf[slot + kSlotHeader + i];
                    sum = added(sum, v);
                    sumX = added(sumX, v * float(ox));
                    sumY = added(sumY, v * float(oy));
                    if (v != 0.0)
                    {
                        bounds = int4(min(bounds.x, ox), max(bounds.y, ox), min(bounds.z, oy), max(bounds.w, oy));
                    }
                }
                float3 total = groupSum(tid, float3(sum.sum, sumX.sum, sumY.sum));
                bounds = groupBounds(tid, bounds);
                if ((total.x > 0.0) && isfinite(total.x))
                {
                    for (uint i = tid; i < n; i += kBuildThreads)
                    {
                        workBuf[slot + kSlotHeader + i] = workBuf[slot + kSlotHeader + i] / total.x;
                    }
                    if (tid == 0)
                    {
                        int4 lohi = int4(min(0, -capX - bounds.x), max(0, capX - bounds.y), min(0, -capY - bounds.z), max(0, capY - bounds.w));
                        writeHeader(slot, hx, hy, total.y / total.x, total.z / total.x, lohi);
                    }
                }
                else
                {
                    state = kMeshIdentity;
                }
            }
            if (tid == 0)
            {
                if (state == kMeshIdentity)
                {
                    writeHeader(slot, 0, 0, 0.0, 0.0, int4(min(0, -capX), max(0, capX), min(0, -capY), max(0, capY)));
                    workBuf[slot + kSlotHeader] = 1.0;
                }
                else if (state == kMeshHost)
                {
                    writeHeader(slot, -1, -1, 0.0, 0.0, int4(0, 0, 0, 0));
                }
            }
        }
    }
}
