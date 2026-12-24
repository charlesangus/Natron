// Grows a stroke's laid paint two texels into the texels no target triangle covers, each taking the
// mean of its laid neighbours, as TexelSplat's gutterOf() does: a free texel next to laid paint takes
// the first pass's mean, and one next only to those takes the second's.

// Per target page, 20 ints: its page coordinates, then the paint slots and the surface slots of the
// pages around it, row by row from (-1, -1), -1 where there is none.
[[vk::binding(0, 0)]] StructuredBuffer<int> paintGutterEntries;
[[vk::binding(1, 0)]] StructuredBuffer<uint> paintGutterSurface;
[[vk::binding(2, 0)]] StructuredBuffer<float> paintGutterOut;
[[vk::binding(3, 0)]] StructuredBuffer<uint> paintGutterLaid;
// Per slot, as paintGutterOut: the value the gutter gives each texel it fills.
[[vk::binding(4, 0)]] RWStructuredBuffer<float> paintGutterFill;
// Per texel of a slot: 1 where the gutter fills it.
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> paintGutterFilled;

struct PaintGutterParams
{
    uint pageCount;
    int size;
    uint pad0;
    uint pad1;
};
[[vk::push_constant]] ConstantBuffer<PaintGutterParams> paintGutter;

struct PaintGutterValue
{
    float4 rgba;
    float touched;
};

bool paintGutterInTile(int x, int y)
{
    return (x >= 0) && (y >= 0) && (x < paintGutter.size) && (y < paintGutter.size);
}

// The slot entry `offset` (2 for paint, 11 for surface) holds for the page of (x, y), which lies in
// the page at (px, py) or one around it.
int paintGutterSlot(uint target, int offset, int x, int y)
{
    const int px = paintGutterEntries[20u * target];
    const int py = paintGutterEntries[20u * target + 1u];
    const int around = ((y >> 6) - py + 1) * 3 + ((x >> 6) - px + 1);
    return paintGutterEntries[uint(20 * int(target) + offset + around)];
}

uint paintGutterLocal(int x, int y)
{
    return uint((x & 63) + (y & 63) * 64);
}

bool paintGutterIsLaid(uint target, int x, int y)
{
    const int slot = paintGutterSlot(target, 2, x, y);
    return (slot >= 0) && (paintGutterLaid[uint(slot) * 4096u + paintGutterLocal(x, y)] != 0u);
}

bool paintGutterIsCovered(uint target, int x, int y)
{
    const int slot = paintGutterSlot(target, 11, x, y);
    return (slot >= 0) && (paintGutterSurface[4u * (uint(slot) * 4096u + paintGutterLocal(x, y))] != 0u);
}

PaintGutterValue paintGutterLaidValue(uint target, int x, int y)
{
    const uint slot = uint(paintGutterSlot(target, 2, x, y));
    const uint local = paintGutterLocal(x, y);
    const uint rgba = slot * 20480u + 4u * local;
    PaintGutterValue v;
    v.rgba = float4(paintGutterOut[rgba], paintGutterOut[rgba + 1u], paintGutterOut[rgba + 2u], paintGutterOut[rgba + 3u]);
    v.touched = paintGutterOut[slot * 20480u + 16384u + local];
    return v;
}

// The first pass's sum over the laid neighbours of (x, y), and their count.
PaintGutterValue paintGutterFirstSum(uint target, int x, int y, out int n)
{
    PaintGutterValue sum;
    sum.rgba = float4(0.0, 0.0, 0.0, 0.0);
    sum.touched = 0.0;
    n = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = x + dx;
            const int ny = y + dy;
            if (paintGutterInTile(nx, ny) && paintGutterIsLaid(target, nx, ny)) {
                const PaintGutterValue v = paintGutterLaidValue(target, nx, ny);
                sum.rgba += v.rgba;
                sum.touched += v.touched;
                ++n;
            }
        }
    }
    return sum;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_gutter(uint3 tid : SV_DispatchThreadID)
{
    const uint local = tid.x;
    const uint target = tid.y;
    if ((local >= 4096u) || (target >= paintGutter.pageCount)) {
        return;
    }
    const int x = paintGutterEntries[20u * target] * 64 + int(local % 64u);
    const int y = paintGutterEntries[20u * target + 1u] * 64 + int(local / 64u);
    const uint slot = uint(paintGutterEntries[20u * target + 6u]);
    bool filled = false;
    PaintGutterValue value;
    value.rgba = float4(0.0, 0.0, 0.0, 0.0);
    value.touched = 0.0;
    if (paintGutterInTile(x, y) && !paintGutterIsLaid(target, x, y) && !paintGutterIsCovered(target, x, y)) {
        int n = 0;
        PaintGutterValue sum = paintGutterFirstSum(target, x, y, n);
        if (n == 0) {
            sum.rgba = float4(0.0, 0.0, 0.0, 0.0);
            sum.touched = 0.0;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx;
                    const int ny = y + dy;
                    if (paintGutterInTile(nx, ny) && paintGutterIsLaid(target, nx, ny)) {
                        const PaintGutterValue v = paintGutterLaidValue(target, nx, ny);
                        sum.rgba += v.rgba;
                        sum.touched += v.touched;
                        ++n;
                    } else if (paintGutterInTile(nx, ny) && !paintGutterIsCovered(target, nx, ny)) {
                        int m = 0;
                        const PaintGutterValue first = paintGutterFirstSum(target, nx, ny, m);
                        if (m > 0) {
                            sum.rgba += first.rgba / float(m);
                            sum.touched += first.touched / float(m);
                            ++n;
                        }
                    }
                }
            }
        }
        if (n > 0) {
            value.rgba = sum.rgba / float(n);
            value.touched = sum.touched / float(n);
            filled = true;
        }
    }
    paintGutterFilled[slot * 4096u + local] = filled ? 1u : 0u;
    if (filled) {
        const uint rgba = slot * 20480u + 4u * local;
        paintGutterFill[rgba] = value.rgba.x;
        paintGutterFill[rgba + 1u] = value.rgba.y;
        paintGutterFill[rgba + 2u] = value.rgba.z;
        paintGutterFill[rgba + 3u] = value.rgba.w;
        paintGutterFill[slot * 20480u + 16384u + local] = value.touched;
    }
}
