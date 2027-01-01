import pixelwrap;
import cameracolour;

// The GPU kernel of ODT LogConvert (Engine/Nodes/Color/ODTLogConvert.cpp). ODT GamutConvert runs
// on colormatrix_wrapped at three by three and has no kernel here.

struct LogConvertOp : IPixelOp
{
    uint curve;
    uint decode;

    // Parameter block, in words: the CameraColour::Curve id, then 1 to decode, 0 to encode.
    [mutating] void load(StructuredBuffer<uint> params)
    {
        curve = params[0];
        decode = params[1];
    }

    // R, G and B through the curve; alpha untouched. The wrapper writes only the processed
    // channels back.
    float4 apply(float4 v, int2 xy)
    {
        const float3 o = decode != 0u ? ccDecode3(curve, v.rgb) : ccEncode3(curve, v.rgb);
        return float4(o, v.a);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void odtlogconvert_wrapped(uint3 tid : SV_DispatchThreadID)
{
    LogConvertOp op;
    runWrapped<LogConvertOp>(op, tid);
}
