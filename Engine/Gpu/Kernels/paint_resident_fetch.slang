// Expands pages of a tile's base held on the device as half RGBA into page slots, as a page of
// TexelPages reads before anything is written to it: each texel's colour as the halves hold it, its
// touched value 0, and the texels past the tile's edge transparent black. With baseSlots it fills
// base slots instead, the colour alone, as a brush's base is read.

// The tile, two halves to a word, R and G then B and A of texel x + y * size.
[[vk::binding(0, 0)]] StructuredBuffer<uint> paintFetchResident;
// Four ints per page: the slot it fills, its column and row in the tile, and one unused.
[[vk::binding(1, 0)]] StructuredBuffer<int> paintFetchEntries;
// Both are written alike; a page with one destination binds it twice.
[[vk::binding(2, 0)]] RWStructuredBuffer<float> paintFetchFirst;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> paintFetchSecond;

struct PaintFetchParams
{
    uint firstEntry;
    uint entryCount;
    uint tileSize;
    uint baseSlots;
};
[[vk::push_constant]] ConstantBuffer<PaintFetchParams> paintFetch;

float paintFetchHalfToFloat(uint h)
{
    const uint sign = (h & 0x8000u) << 16;
    const uint exponent = (h >> 10) & 0x1fu;
    const uint mantissa = h & 0x3ffu;
    float value = 0.0;
    if (exponent == 0u) {
        // mantissa * 2^-24, exact.
        value = float(mantissa) * 5.9604644775390625e-8;
        if (sign != 0u) {
            value = -value;
        }
    } else if (exponent == 31u) {
        value = asfloat(sign | 0x7f800000u | (mantissa << 13));
    } else {
        value = asfloat(sign | ((exponent + 112u) << 23) | (mantissa << 13));
    }
    return value;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_resident_fetch(uint3 tid : SV_DispatchThreadID)
{
    const uint local = tid.x;
    const uint page = tid.y;
    if ((local >= 4096u) || (page >= paintFetch.entryCount)) {
        return;
    }
    const uint entry = (paintFetch.firstEntry + page) * 4u;
    const uint slot = uint(paintFetchEntries[entry]);
    const uint x = uint(paintFetchEntries[entry + 1u]) * 64u + (local & 63u);
    const uint y = uint(paintFetchEntries[entry + 2u]) * 64u + (local >> 6);
    uint rg = 0u;
    uint ba = 0u;
    if ((x < paintFetch.tileSize) && (y < paintFetch.tileSize)) {
        const uint word = (y * paintFetch.tileSize + x) * 2u;
        rg = paintFetchResident[word];
        ba = paintFetchResident[word + 1u];
    }
    const float r = paintFetchHalfToFloat(rg & 0xffffu);
    const float g = paintFetchHalfToFloat(rg >> 16);
    const float b = paintFetchHalfToFloat(ba & 0xffffu);
    const float a = paintFetchHalfToFloat(ba >> 16);
    const bool base = paintFetch.baseSlots != 0u;
    const uint rgba = slot * (base ? 16384u : 20480u) + 4u * local;
    paintFetchFirst[rgba] = r;
    paintFetchFirst[rgba + 1u] = g;
    paintFetchFirst[rgba + 2u] = b;
    paintFetchFirst[rgba + 3u] = a;
    paintFetchSecond[rgba] = r;
    paintFetchSecond[rgba + 1u] = g;
    paintFetchSecond[rgba + 2u] = b;
    paintFetchSecond[rgba + 3u] = a;
    if (!base) {
        const uint touched = slot * 20480u + 16384u + local;
        paintFetchFirst[touched] = 0.0;
        paintFetchSecond[touched] = 0.0;
    }
}
