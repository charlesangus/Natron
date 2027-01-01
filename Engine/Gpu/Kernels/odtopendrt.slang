import pixelwrap;
import cameracolour;
import opendrt;

// The GPU kernel of ODT OpenDRT (Engine/Nodes/Color/ODTOpenDRT.cpp).

struct OpenDRTOp : IPixelOp
{
    ODBaked baked;
    int2 origin;

    // Parameter block, in words: OpenDRT::GpuBaked, then the output format's origin in pixels at
    // the render scale.
    [mutating] void load(StructuredBuffer<uint> params)
    {
        baked = odLoadBaked(params, 0u);
        origin = int2(asint(params[kODBakedWords]), asint(params[kODBakedWords + 1u]));
    }

    // xy is the pixel in the image, so the overlay is drawn at the same place in every tile.
    float4 apply(float4 v, int2 xy)
    {
        const float3 o = odRender(baked, v.rgb, xy - origin);
        return float4(o, v.a);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void odtopendrt_wrapped(uint3 tid : SV_DispatchThreadID)
{
    OpenDRTOp op;
    runWrapped<OpenDRTOp>(op, tid);
}
