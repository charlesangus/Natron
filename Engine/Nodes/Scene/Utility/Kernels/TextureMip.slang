// KernelTextureMipParams in WavefrontGpu.cpp mirrors this. One dispatch averages one level of one image into the
// level below it, both in the texel table. The sum runs in the order buildMips() in UtilityTextures.cpp adds, so
// that a mip built here rounds as the one built on the host does.
struct TextureMipParams
{
    uint2 texels;
    uint sourceOffset;
    uint destinationOffset;
    uint sourceWidth;
    uint sourceHeight;
    uint width;
    uint height;
};

[[vk::push_constant]] ConstantBuffer<TextureMipParams> params;

float4* texelPointer(uint index)
{
    float4* base = spirv_asm {
        OpCapability PhysicalStorageBufferAddresses;
        OpExtension "SPV_KHR_physical_storage_buffer";
        result:$$float4* = OpBitcast $(params.texels)
    };
    return base + index;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void utilityTextureMip(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.width || id.y >= params.height)
        return;
    const uint x0 = min(2 * id.x, params.sourceWidth - 1);
    const uint x1 = min(2 * id.x + 1, params.sourceWidth - 1);
    const uint y0 = params.sourceOffset + min(2 * id.y, params.sourceHeight - 1) * params.sourceWidth;
    const uint y1 = params.sourceOffset + min(2 * id.y + 1, params.sourceHeight - 1) * params.sourceWidth;
    const float4 sum = loadAligned<16>(texelPointer(y0 + x0)) + loadAligned<16>(texelPointer(y0 + x1)) + loadAligned<16>(texelPointer(y1 + x0)) + loadAligned<16>(texelPointer(y1 + x1));
    storeAligned<16>(texelPointer(params.destinationOffset + id.y * params.width + id.x), 0.25 * sum);
}
