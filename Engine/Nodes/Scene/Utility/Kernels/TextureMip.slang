// KernelTextureMipParams in WavefrontGpu.cpp mirrors this. One dispatch averages one level of one image into the
// level below it, both in the texel table, whose offsets count 8-byte units. The sum runs in the order buildMips() in
// UtilityTextures.cpp adds, in float, and a half image's mean rounds to half as the host's does, so that a mip built
// here is the one built on the host.
import UtilityTypes;

struct TextureMipParams
{
    uint2 texels;
    uint sourceOffset;
    uint destinationOffset;
    uint sourceWidth;
    uint sourceHeight;
    uint width;
    uint height;
    uint floatTexels;
};

[[vk::push_constant]] ConstantBuffer<TextureMipParams> params;

uint2* unitPointer(uint index)
{
    uint2* base = spirv_asm {
        OpCapability PhysicalStorageBufferAddresses;
        OpExtension "SPV_KHR_physical_storage_buffer";
        result:$$uint2* = OpBitcast $(params.texels)
    };
    return base + index;
}

float4 loadTexel(uint offset, uint index)
{
    if (params.floatTexels != 0) {
        const uint unit = offset + 2 * index;
        return asfloat(uint4(loadAligned<8>(unitPointer(unit)), loadAligned<8>(unitPointer(unit + 1))));
    }
    return unpackHalfTexel(loadAligned<8>(unitPointer(offset + index)));
}

void storeTexel(uint offset, uint index, float4 value)
{
    if (params.floatTexels != 0) {
        const uint4 words = asuint(value);
        const uint unit = offset + 2 * index;
        storeAligned<8>(unitPointer(unit), words.xy);
        storeAligned<8>(unitPointer(unit + 1), words.zw);
        return;
    }
    storeAligned<8>(unitPointer(offset + index), packHalfTexel(value));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void utilityTextureMip(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.width || id.y >= params.height)
        return;
    const uint x0 = min(2 * id.x, params.sourceWidth - 1);
    const uint x1 = min(2 * id.x + 1, params.sourceWidth - 1);
    const uint y0 = min(2 * id.y, params.sourceHeight - 1) * params.sourceWidth;
    const uint y1 = min(2 * id.y + 1, params.sourceHeight - 1) * params.sourceWidth;
    const uint source = params.sourceOffset;
    const float4 sum = loadTexel(source, y0 + x0) + loadTexel(source, y0 + x1) + loadTexel(source, y1 + x0) + loadTexel(source, y1 + x1);
    storeTexel(params.destinationOffset, id.y * params.width + id.x, 0.25 * sum);
}
