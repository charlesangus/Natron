// Copies the pages of a drawn surface region into their slots of the surface atlas: per texel the
// covering triangle + 1 (0 for none) and its three weights' bits, row by row within a 64 by 64 page.

// The region as paint_surface drew it, four uints per texel, row 0 first.
[[vk::binding(0, 0)]] StructuredBuffer<uint> paintStoreRegion;
// Per page: its slot, then the region coordinates of its texel (0, 0).
[[vk::binding(1, 0)]] StructuredBuffer<int> paintStoreEntries;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> paintStoreAtlas;

struct PaintStoreParams
{
    int width;
    int height;
    uint pageCount;
    uint pad;
};
[[vk::push_constant]] ConstantBuffer<PaintStoreParams> paintStore;

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_surface_store(uint3 tid : SV_DispatchThreadID)
{
    const uint local = tid.x;
    const uint page = tid.y;
    if ((local >= 4096u) || (page >= paintStore.pageCount)) {
        return;
    }
    const int slot = paintStoreEntries[3 * page];
    const int x = paintStoreEntries[3 * page + 1] + int(local % 64u);
    const int y = paintStoreEntries[3 * page + 2] + int(local / 64u);
    const uint dst = 4u * (uint(slot) * 4096u + local);
    // Texels past the tile's edge lie outside the region and are covered by nothing.
    const bool inside = (x >= 0) && (y >= 0) && (x < paintStore.width) && (y < paintStore.height);
    const uint src = inside ? 4u * uint(x + y * paintStore.width) : 0u;
    for (uint c = 0u; c < 4u; ++c) {
        paintStoreAtlas[dst + c] = inside ? paintStoreRegion[src + c] : 0u;
    }
}
