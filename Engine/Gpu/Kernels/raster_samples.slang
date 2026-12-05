// Reads every sample of a multisampled uint attachment into a buffer, since such an attachment cannot be copied
// to one: channels words per sample, the samples of a texel one after another, the texels row by row.

struct RasterSamplesParams {
    uint width;
    uint height;
    uint samples;
    uint channels;
};

[[vk::push_constant]] RasterSamplesParams params;

[[vk::binding(0, 0)]] Texture2DMS<uint4> image;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> texels;

[shader("compute")]
[numthreads(64, 1, 1)]
void rasterSamples(uint3 id: SV_DispatchThreadID)
{
    const uint texel = id.x;

    if (texel >= params.width * params.height) {
        return;
    }

    const int2 coord = int2(texel % params.width, texel / params.width);

    for (uint s = 0; s < params.samples; ++s) {
        const uint4 value = image.Load(coord, s);
        const uint base = (texel * params.samples + s) * params.channels;

        for (uint c = 0; c < params.channels; ++c) {
            texels[base + c] = value[c];
        }
    }
}
