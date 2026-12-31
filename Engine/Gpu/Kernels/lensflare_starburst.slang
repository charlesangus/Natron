// Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later, v1.0.3 at 9ce30b0):
// flare/engine/tasks/starburst.py and flare/engine/tasks/shaders/starburst.frag; this port is GPL-3.0-or-later.

// Held to LensFlareStarburst::rasteriseStarburst by the parity tests; Engine/Gpu/GpuLensFlare.h mirrors the push
// block.
//
// The table holds every entry as a float2 of a high part and the float nearest what it leaves, about 48 bits in
// all: the faint outer pattern is a difference of sums close to the total, which one float cannot resolve. The
// scans sum with error-free transformations, so -fp-mode precise must keep the compiler from reassociating them.

// size x size interleaved complex values in natural order, the zero frequency at index 0.
StructuredBuffer<float2> spectrum;
// (size + 1) x (size + 1) entries, row y at y * (size + 1): entry (x, y) sums the shifted power spectrum's texels
// [0, x) x [0, y) as high + low.
RWStructuredBuffer<float2> integral;
// The colour of each whole nanometre of the band; alpha is unused.
StructuredBuffer<float4> colours;
// width x height RGBA floats, row windowY1 first; the starburst is added to rgb.
RWStructuredBuffer<float4> image;

struct StarburstPass
{
    uint size;
    uint width;
    uint height;
    uint sampleCount;
    int windowX1;
    int windowY1;
    // The window's first pixel minus floor(light), and floor(light) - light + 0.5: a pixel centre's offset from the
    // light is then one rounding of the whole and the fraction.
    int offsetX;
    int offsetY;
    float fractionX;
    float fractionY;
    float mmX;
    float mmY;
    float invTexelMm;
    float pixelTexelsX;
    float pixelTexelsY;
    float reachMm;
    float band;
    float blurPixels;
    float maxAngle;
    float bandStart;
    float bandWidth;
    float strataWidth;
    // 1 / N^2 of the power spectrum, N = size * size.
    float norm;
    uint entries;
};
[[vk::push_constant]] ConstantBuffer<StarburstPass> pass;

static const float kReferenceNm = 560.0;

// a + b as the float nearest it and the exact rounding error.
float2 twoSum(float a, float b)
{
    const float s = a + b;
    const float bb = s - a;
    return float2(s, (a - (s - bb)) + (b - bb));
}

// a + b of two high + low pairs, normalised so that the high part is the float nearest the sum.
float2 pairAdd(float2 a, float2 b)
{
    const float2 s = twoSum(a.x, b.x);
    const float e = s.y + (a.y + b.y);
    const float h = s.x + e;
    return float2(h, e - (h - s.x));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void lensflare_starburst_rows(uint3 tid : SV_DispatchThreadID)
{
    const uint n = pass.size;
    if (tid.x >= n)
    {
        return;
    }
    const uint y = tid.x;
    const uint half = n / 2;
    const uint mask = n - 1;
    const uint src = ((y + half) & mask) * n;
    const uint dst = (y + 1) * (n + 1);
    integral[dst] = float2(0.0, 0.0);
    float2 sum = float2(0.0, 0.0);
    for (uint x = 0; x < n; ++x)
    {
        const float2 z = spectrum[src + ((x + half) & mask)];
        const float power = (z.x * z.x + z.y * z.y) * pass.norm;
        sum = pairAdd(sum, float2(power, 0.0));
        integral[dst + x + 1] = sum;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void lensflare_starburst_columns(uint3 tid : SV_DispatchThreadID)
{
    const uint n = pass.size;
    if (tid.x > n)
    {
        return;
    }
    const uint x = tid.x;
    const uint stride = n + 1;
    integral[x] = float2(0.0, 0.0);
    float2 sum = float2(0.0, 0.0);
    for (uint y = 1; y <= n; ++y)
    {
        const uint i = y * stride + x;
        sum = pairAdd(sum, integral[i]);
        integral[i] = sum;
    }
}

uint pcgHash(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float unitFloat(uint hash)
{
    return float(hash >> 8) * (1.0 / 16777216.0);
}

// (sin x, cos x) to about an ulp: the device's own sin and cos may be off by 2^-11, which turns the pattern by a
// visible fraction of a texel at its rim.
float2 sinCos(float x)
{
    const float k = round(x * 0.636619772);
    const float r = ((x - k * 1.5703125) - k * 4.837512969970703125e-4) - k * 7.54978995489188e-8;
    const float z = r * r;
    const float s = r + r * z * (-1.6666654611e-1 + z * (8.3321608736e-3 + z * -1.9515295891e-4));
    const float c = 1.0 - 0.5 * z + z * z * (4.166664568298827e-2 + z * (-1.388731625493765e-3 + z * 2.443315711809948e-5));
    const int q = int(k) & 3;
    float sn = (q & 1) != 0 ? c : s;
    float cs = (q & 1) != 0 ? s : c;
    if (q >= 2)
    {
        sn = -sn;
    }
    if (q == 1 || q == 2)
    {
        cs = -cs;
    }
    return float2(sn, cs);
}

float vignetteFade(float d, float band)
{
    float fade = 1.0;
    if (d >= 1.0)
    {
        fade = 0.0;
    }
    else if (band > 0.0)
    {
        const float t = clamp((1.0 - d) / band, 0.0, 1.0);
        fade = t * t * (3.0 - 2.0 * t);
    }
    return fade;
}

float3 tableColour(float nm)
{
    const float pos = clamp(nm - pass.bandStart, 0.0, float(pass.entries - 1));
    const uint i0 = min(uint(pos), pass.entries - 2);
    const float t = pos - float(i0);
    return colours[i0].xyz * (1.0 - t) + colours[i0 + 1].xyz * t;
}

// boxTaps: the three table indices around u and their quadratic B-spline weights.
struct Taps
{
    int3 index;
    float3 weight;
};

Taps boxTaps(float u, int n)
{
    const float m = floor(u + 0.5);
    const float d = u - m;
    const float a = 0.5 - d;
    const float b = 0.5 + d;
    const int mi = int(clamp(m, -1.0, float(n) + 1.0));
    Taps t;
    t.index = clamp(int3(mi - 1, mi, mi + 1), int3(0, 0, 0), int3(n, n, n));
    const float w0 = 0.5 * a * a;
    const float w2 = 0.5 * b * b;
    t.weight = float3(w0, 1.0 - w0 - w2, w2);
    return t;
}

// One table entry as a high + low pair.
float2 entry(int x, int y, int stride)
{
    return integral[y * stride + x];
}

// The texels of [i0, x) x [j0, y), given a = entry (x, y), b = entry (i0, y) and the column base c, entry (x, j0)
// minus entry (i0, j0) as an unnormalised pair: a local sum, whatever the size of the entries it is taken from.
float boxSum(float2 a, float2 b, float2 c)
{
    const float2 p = twoSum(a.x, -b.x);
    const float2 r = twoSum(p.x, -c.x);
    return r.x + ((r.y + p.y) + ((a.y - b.y) - c.y));
}

float2 columnBase(int x, int i0, int j0, int stride)
{
    const float2 c = entry(x, j0, stride);
    const float2 d = entry(i0, j0, stride);
    const float2 q = twoSum(c.x, -d.x);
    return float2(q.x, q.y + (c.y - d.y));
}

// One row's weighted box sums over the six column taps.
float rowSum(int y, int i0, int stride, Taps x0, Taps x1, float2 c0, float2 c1, float2 c2, float2 c3, float2 c4,
             float2 c5)
{
    const float2 b = entry(i0, y, stride);
    const float lo = x0.weight.x * boxSum(entry(x0.index.x, y, stride), b, c0)
        + x0.weight.y * boxSum(entry(x0.index.y, y, stride), b, c1)
        + x0.weight.z * boxSum(entry(x0.index.z, y, stride), b, c2);
    const float hi = x1.weight.x * boxSum(entry(x1.index.x, y, stride), b, c3)
        + x1.weight.y * boxSum(entry(x1.index.y, y, stride), b, c4)
        + x1.weight.z * boxSum(entry(x1.index.z, y, stride), b, c5);
    return hi - lo;
}

// footprintIntegral: the table's corner means combine with weights summing to zero along each axis, so every entry
// is taken relative to the corner (i0, j0) of the lowest taps. What is left are box sums of a few texels around the
// footprint, which floats weigh without losing the faint pattern.
float footprintIntegral(float x0, float y0, float x1, float y1, int n)
{
    const int stride = n + 1;
    const Taps tx0 = boxTaps(x0, n);
    const Taps tx1 = boxTaps(x1, n);
    const Taps ty0 = boxTaps(y0, n);
    const Taps ty1 = boxTaps(y1, n);
    const int i0 = tx0.index.x;
    const int j0 = ty0.index.x;
    const float2 c0 = columnBase(tx0.index.x, i0, j0, stride);
    const float2 c1 = columnBase(tx0.index.y, i0, j0, stride);
    const float2 c2 = columnBase(tx0.index.z, i0, j0, stride);
    const float2 c3 = columnBase(tx1.index.x, i0, j0, stride);
    const float2 c4 = columnBase(tx1.index.y, i0, j0, stride);
    const float2 c5 = columnBase(tx1.index.z, i0, j0, stride);
    float lo = 0.0;
    float hi = 0.0;
    for (int k = 0; k < 3; ++k)
    {
        const int r0 = k == 0 ? ty0.index.x : (k == 1 ? ty0.index.y : ty0.index.z);
        const int r1 = k == 0 ? ty1.index.x : (k == 1 ? ty1.index.y : ty1.index.z);
        const float w0 = k == 0 ? ty0.weight.x : (k == 1 ? ty0.weight.y : ty0.weight.z);
        const float w1 = k == 0 ? ty1.weight.x : (k == 1 ? ty1.weight.y : ty1.weight.z);
        lo += w0 * rowSum(r0, i0, stride, tx0, tx1, c0, c1, c2, c3, c4, c5);
        hi += w1 * rowSum(r1, i0, stride, tx0, tx1, c0, c1, c2, c3, c4, c5);
    }
    return hi - lo;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void lensflare_starburst_sample(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= pass.width || tid.y >= pass.height)
    {
        return;
    }
    const int n = int(pass.size);
    const float half = float(n) * 0.5;
    const float dx = float(int(tid.x) + pass.offsetX) + pass.fractionX;
    const float dy = float(int(tid.y) + pass.offsetY) + pass.fractionY;
    const float2 total = integral[n * (n + 1) + n];
    const float sumAll = total.x + total.y;
    const float distX = dx * pass.mmX;
    const float distY = dy * pass.mmY;
    if (!(sumAll > 0.0) || sqrt(distX * distX + distY * distY) > pass.reachMm)
    {
        return;
    }
    const float invTotal = 1.0 / sumAll;
    const uint px = uint(pass.windowX1 + int(tid.x));
    const uint py = uint(pass.windowY1 + int(tid.y));
    const uint pixelHash = pcgHash(pcgHash(py ^ 0x9e3779b9u) ^ px);
    const uint permuteMul = pcgHash(pixelHash) | 1u;
    const uint permuteAdd = pcgHash(permuteMul);
    const uint strataMask = pass.sampleCount - 1;
    float3 sum = float3(0.0, 0.0, 0.0);
    for (uint s = 0; s < pass.sampleCount; ++s)
    {
        uint h = pcgHash(s);
        h = pcgHash(h ^ py);
        h = pcgHash(h ^ px);
        const uint h1 = pcgHash(h);
        const uint h2 = pcgHash(h1);
        const uint h3 = pcgHash(h2);
        const uint h4 = pcgHash(h3);
        const float nmStratum = (float(s) + unitFloat(h1)) * pass.strataWidth;
        const uint angleIndex = (s * permuteMul + permuteAdd) & strataMask;
        const float angleStratum = (float(angleIndex) + unitFloat(h2)) * pass.strataWidth;
        const float nm = pass.bandStart + pass.bandWidth * nmStratum;
        float ox = dx;
        float oy = dy;
        if (pass.blurPixels > 0.0)
        {
            const float radius = pass.blurPixels * sqrt(unitFloat(h3));
            const float2 turn = sinCos(6.28318530717958647692 * unitFloat(h4));
            ox += radius * turn.y;
            oy += radius * turn.x;
        }
        float2 rotation = float2(0.0, 1.0);
        if (pass.maxAngle != 0.0)
        {
            rotation = sinCos((2.0 * angleStratum - 1.0) * pass.maxAngle);
        }
        const float mx = ox * pass.mmX;
        const float my = oy * pass.mmY;
        const float stretch = kReferenceNm / nm;
        const float tx = (rotation.y * mx - rotation.x * my) * pass.invTexelMm * stretch;
        const float ty = (rotation.x * mx + rotation.y * my) * pass.invTexelMm * stretch;
        const float fade = vignetteFade(sqrt(tx * tx + ty * ty) / half, pass.band);
        if (fade > 0.0)
        {
            const float cx = tx + half + 0.5;
            const float cy = ty + half + 0.5;
            const float hx = 0.5 * pass.pixelTexelsX * stretch;
            const float hy = 0.5 * pass.pixelTexelsY * stretch;
            const float value = footprintIntegral(cx - hx, cy - hy, cx + hx, cy + hy, n) * invTotal * fade;
            sum += value * tableColour(nm);
        }
    }
    const uint i = tid.y * pass.width + tid.x;
    const float4 before = image[i];
    image[i] = float4(before.xyz + sum / float(pass.sampleCount), before.w);
}
