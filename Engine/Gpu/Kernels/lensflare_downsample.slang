// The LensFlare raster's supersampling: each pixel the mean of a 2x2 block of the double-size attachment, summed in
// LensFlareRaster::rasteriseGhosts's order so a block of equal fragments gives the CPU's value.

StructuredBuffer<float4> supersampled;
RWStructuredBuffer<float4> downsampled;

struct DownsamplePass
{
    uint width;
    uint height;
};
[[vk::push_constant]] ConstantBuffer<DownsamplePass> pass;

[shader("compute")]
[numthreads(16, 16, 1)]
void lensflare_downsample(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= pass.width || tid.y >= pass.height)
    {
        return;
    }
    const uint row = 2 * pass.width;
    const uint low = 2 * tid.y * row + 2 * tid.x;
    const uint high = low + row;
    downsampled[tid.y * pass.width + tid.x]
        = 0.25 * ((supersampled[low] + supersampled[low + 1]) + (supersampled[high] + supersampled[high + 1]));
}
