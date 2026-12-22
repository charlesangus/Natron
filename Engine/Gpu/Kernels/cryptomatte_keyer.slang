import pixelwrap;

// The colour-plane row of Cryptomatte::renderOp() in Engine/Nodes/Keyer/Cryptomatte.cpp, run
// through the wrap's stages. CryptomatteGpuParams there mirrors the parameter header: flags, the
// output channel, the ID count, a pad word and the four rank-layer views; the sorted IDs follow
// from word kCmIdBase. The rank layers are the inputs bound after the wrap's, an unused one with
// empty bounds.

[[vk::binding(4, 0)]] StructuredBuffer<float> cmRank0;
[[vk::binding(5, 0)]] StructuredBuffer<float> cmRank1;
[[vk::binding(6, 0)]] StructuredBuffer<float> cmRank2;
[[vk::binding(7, 0)]] StructuredBuffer<float> cmRank3;

static const uint kCmPreview = 1;
static const uint kCmMatteOnly = 2;
static const uint kCmPassThrough = 4;
static const uint kCmIdBase = 32;

struct CmView
{
    uint offset;
    uint stride;
    int x1;
    int y1;
    int x2;
    int y2;
    uint comps;
}

struct CmSums
{
    float matte;
    float r;
    float g;
    float b;
}

CmView cmLoadView(StructuredBuffer<uint> params, uint i)
{
    CmView v;
    v.offset = params[i];
    v.stride = params[i + 1];
    v.x1 = asint(params[i + 2]);
    v.y1 = asint(params[i + 3]);
    v.x2 = asint(params[i + 4]);
    v.y2 = asint(params[i + 5]);
    v.comps = params[i + 6];
    return v;
}

// std::binary_search() over the sorted IDs; 32 halvings cover any count.
bool cmSelected(uint id, uint count)
{
    uint lo = 0;
    uint hi = count;
    for (uint i = 0; i < 32; ++i)
    {
        if (lo < hi)
        {
            const uint mid = lo + (hi - lo) / 2;
            if (wrapAux[kCmIdBase + mid] < id)
                lo = mid + 1;
            else
                hi = mid;
        }
    }
    bool found = false;
    if (lo < count)
        found = wrapAux[kCmIdBase + lo] == id;
    return found;
}

// Cryptomatte::previewComponent().
float cmPreview(uint id, float scale)
{
    const uint exponent = (id >> 23) & 0xFF;
    float result = 0.0;
    if (exponent != 0 && exponent != 255)
    {
        const float mantissa = asfloat((id & 0x007FFFFF) | 0x3F000000);
        precise const float x = mantissa * scale;
        precise const float wrapped = x - 0.25 * floor(x * 4.0);
        result = wrapped;
    }
    return result;
}

// Products kept apart from the sums, as the CPU rounds them.
void cmAddPair(inout CmSums s, uint id, float coverage, uint count, bool preview)
{
    if (cmSelected(id, count))
        s.matte = s.matte + coverage;
    if (preview)
    {
        precise const float r = cmPreview(id, 1.0) * coverage;
        precise const float g = cmPreview(id, 16.0) * coverage;
        precise const float b = cmPreview(id, 64.0) * coverage;
        s.r = s.r + r;
        s.g = s.g + g;
        s.b = s.b + b;
    }
}

void cmAddRank(inout CmSums s, StructuredBuffer<float> rank, CmView v, int2 p, uint count, bool preview)
{
    if (wrapInside(p, v.x1, v.y1, v.x2, v.y2))
    {
        const uint base = v.offset + uint(p.y - v.y1) * v.stride + uint(p.x - v.x1) * v.comps;
        if (v.comps >= 2)
            cmAddPair(s, asuint(rank[base]), rank[base + 1], count, preview);
        if (v.comps >= 4)
            cmAddPair(s, asuint(rank[base + 2]), rank[base + 3], count, preview);
    }
}

struct CryptomatteOp : IPixelOp
{
    uint flags;
    uint channel;
    uint count;
    CmView rank0;
    CmView rank1;
    CmView rank2;
    CmView rank3;

    [mutating] void load(StructuredBuffer<uint> params)
    {
        flags = params[0];
        channel = params[1];
        count = params[2];
        rank0 = cmLoadView(params, 4);
        rank1 = cmLoadView(params, 11);
        rank2 = cmLoadView(params, 18);
        rank3 = cmLoadView(params, 25);
    }

    float4 apply(float4 v, int2 xy)
    {
        float4 o = v;
        if ((flags & kCmPassThrough) == 0)
        {
            const bool preview = (flags & kCmPreview) != 0;
            CmSums s;
            s.matte = 0.0;
            s.r = 0.0;
            s.g = 0.0;
            s.b = 0.0;
            cmAddRank(s, cmRank0, rank0, xy, count, preview);
            cmAddRank(s, cmRank1, rank1, xy, count, preview);
            cmAddRank(s, cmRank2, rank2, xy, count, preview);
            cmAddRank(s, cmRank3, rank3, xy, count, preview);
            if (preview)
            {
                o.r = s.matte + s.r;
                o.g = s.matte + s.g;
                o.b = s.b;
            }
            else if ((flags & kCmMatteOnly) != 0)
            {
                o.r = s.matte;
                o.g = s.matte;
                o.b = s.matte;
            }
            if (channel == 0)
                o.r = s.matte;
            else if (channel == 1)
                o.g = s.matte;
            else if (channel == 2)
                o.b = s.matte;
            else
                o.a = s.matte;
        }
        return o;
    }
};

[shader("compute")]
[numthreads(8, 8, 1)]
void cryptomatte_keyer_wrapped(uint3 tid : SV_DispatchThreadID)
{
    CryptomatteOp op;
    runWrapped<CryptomatteOp>(op, tid);
}
