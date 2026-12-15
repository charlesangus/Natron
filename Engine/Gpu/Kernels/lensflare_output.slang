// The LensFlare image written into a region's output of 3 or 4 floats a pixel: each colour channels selects kept only
// when finite and positive, as the CPU's finitePositive keeps it, every other colour and any alpha 0, as a generator
// leaves the channels it does not write.

StructuredBuffer<float4> image;
RWStructuredBuffer<float> output;

struct OutputPass
{
    uint width;
    uint height;
    uint offset;
    uint rowStride;
    // Bit c set writes colour channel c.
    uint channels;
    // 3 for an RGB output, 4 for an RGBA one.
    uint nComps;
};
[[vk::push_constant]] ConstantBuffer<OutputPass> pass;

float finitePositive(float v)
{
    return (v > 0.0 && v <= 3.402823466e38) ? v : 0.0;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void lensflare_output(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= pass.width || tid.y >= pass.height)
    {
        return;
    }
    const float4 v = image[tid.y * pass.width + tid.x];
    const uint at = pass.offset + tid.y * pass.rowStride + pass.nComps * tid.x;
    output[at] = (pass.channels & 1u) != 0u ? finitePositive(v.x) : 0.0;
    output[at + 1] = (pass.channels & 2u) != 0u ? finitePositive(v.y) : 0.0;
    output[at + 2] = (pass.channels & 4u) != 0u ? finitePositive(v.z) : 0.0;
    if (pass.nComps == 4u)
    {
        output[at + 3] = 0.0;
    }
}
