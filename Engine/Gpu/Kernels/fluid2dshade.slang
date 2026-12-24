import pixelwrap;

// Fluid2DShade::shadePixel per pixel. The parameter block in wrapAux carries the settings, the
// views of the density, flame and temperature layers, whose pixels are in densityBuf, flameBuf
// and temperatureBuf, and the emission table. Fluid2DShadeGpuParams in Fluid2DShade.cpp mirrors it.

[[vk::binding(4, 0)]] StructuredBuffer<float> densityBuf;
[[vk::binding(5, 0)]] StructuredBuffer<float> flameBuf;
[[vk::binding(6, 0)]] StructuredBuffer<float> temperatureBuf;

static const uint kFluid2DShadeFromTemperature = 1;
static const uint kFluid2DShadeLayers = 8;
static const uint kFluid2DShadeLayerWords = 7;
static const uint kFluid2DShadeEmission = 29;
static const int kFluid2DShadeTableSize = 256;

struct ShadeLayer
{
    uint offset;
    uint stride;
    int4 bounds;
    uint comps;
}

ShadeLayer shadeLayerLoad(StructuredBuffer<uint> params, uint at)
{
    ShadeLayer l;
    l.offset = params[at];
    l.stride = params[at + 1];
    l.bounds = int4(int(params[at + 2]), int(params[at + 3]), int(params[at + 4]), int(params[at + 5]));
    l.comps = params[at + 6];
    return l;
}

bool shadeLayerInside(ShadeLayer l, int2 p)
{
    return l.comps > 0 && p.x >= l.bounds.x && p.y >= l.bounds.y && p.x < l.bounds.z && p.y < l.bounds.w;
}

uint shadeLayerIndex(ShadeLayer l, int2 p)
{
    return l.offset + uint(p.y - l.bounds.y) * l.stride + uint(p.x - l.bounds.x) * l.comps;
}

float shadeClean(float v)
{
    return isfinite(v) ? max(v, 0.0) : 0.0;
}

float shadeEmission(int i, int c)
{
    return asfloat(wrapAux[kFluid2DShadeEmission + uint(i) * 3 + uint(c)]);
}

float shadeChannel(int i0, float w, int c)
{
    const float a = shadeEmission(i0, c);
    const float b = shadeEmission(i0 + 1, c);
    return a + (b - a) * w;
}

struct Fluid2DShadeOp : IPixelOp
{
    uint flags;
    float absorption;
    float3 scatter;
    float intensity;
    float low;
    float high;
    ShadeLayer density;
    ShadeLayer flame;
    ShadeLayer temperature;

    [mutating] void load(StructuredBuffer<uint> params)
    {
        flags = params[0];
        absorption = asfloat(params[1]);
        scatter = float3(asfloat(params[2]), asfloat(params[3]), asfloat(params[4]));
        intensity = asfloat(params[5]);
        low = asfloat(params[6]);
        high = asfloat(params[7]);
        density = shadeLayerLoad(params, kFluid2DShadeLayers);
        flame = shadeLayerLoad(params, kFluid2DShadeLayers + kFluid2DShadeLayerWords);
        temperature = shadeLayerLoad(params, kFluid2DShadeLayers + 2 * kFluid2DShadeLayerWords);
    }

    float4 apply(float4 v, int2 xy)
    {
        float d = 0.0;
        if (shadeLayerInside(density, xy))
            d = densityBuf[shadeLayerIndex(density, xy)];
        float f = 0.0;
        if (shadeLayerInside(flame, xy))
            f = flameBuf[shadeLayerIndex(flame, xy)];
        float t = 0.0;
        if (shadeLayerInside(temperature, xy))
            t = temperatureBuf[shadeLayerIndex(temperature, xy)];
        d = shadeClean(d);
        f = shadeClean(f);
        t = shadeClean(t);
        const float alpha = 1.0 - exp(-d * absorption);

        const float source = ((flags & kFluid2DShadeFromTemperature) != 0) ? t : f;
        const float range = high - low;
        float u = (source >= low) ? 1.0 : 0.0;
        if (range != 0.0)
            u = (source - low) / range;
        u = (u > 0.0) ? min(u, 1.0) : 0.0;

        const float x = u * float(kFluid2DShadeTableSize - 1);
        const int i0 = min(int(floor(x)), kFluid2DShadeTableSize - 2);
        const float w = x - float(i0);
        const float3 e = float3(shadeChannel(i0, w, 0), shadeChannel(i0, w, 1), shadeChannel(i0, w, 2)) * intensity * f;
        return float4(scatter * alpha + e, alpha);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void fluid2dshade_main(uint3 tid : SV_DispatchThreadID)
{
    Fluid2DShadeOp op;
    runWrapped(op, tid);
}
