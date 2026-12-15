// A square single-channel LensFlare image shown as grey over a render window, as the CPU's drawCentred shows the ghost
// image and the aperture masks: each window pixel takes the image pixel nearest its centre at render scale 1, and
// pixels the image does not cover are black. Engine/Gpu/GpuLensFlare.h mirrors the push block.

StructuredBuffer<float> source;
RWStructuredBuffer<float4> image;

struct CentredPass
{
    uint width;
    uint height;
    int windowX1;
    int windowY1;
    // The image's bottom-left pixel at render scale 1, and its side.
    int rectX1;
    int rectY1;
    uint size;
    float renderScale;
};
[[vk::push_constant]] ConstantBuffer<CentredPass> pass;

int fullScalePixel(int pixel)
{
    return int(floor((float(pixel) + 0.5) / pass.renderScale));
}

[shader("compute")]
[numthreads(16, 16, 1)]
void lensflare_centred(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= pass.width || tid.y >= pass.height)
    {
        return;
    }
    const int u = fullScalePixel(pass.windowX1 + int(tid.x)) - pass.rectX1;
    const int v = fullScalePixel(pass.windowY1 + int(tid.y)) - pass.rectY1;
    float grey = 0.0;
    if (u >= 0 && v >= 0 && u < int(pass.size) && v < int(pass.size))
    {
        grey = source[uint(v) * pass.size + uint(u)];
    }
    image[tid.y * pass.width + tid.x] = float4(grey, grey, grey, 0.0);
}
