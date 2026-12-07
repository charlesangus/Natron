// Fills a run of words of a ParticleGpuState chunk with base + step * e, its e-th element: an
// origin column numbered from base, or a column of zeros.
//
// The parameters sit in a storage buffer rather than push constants, and the kernel has no loop:
// lavapipe miscompiles loops over push constants.

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
// firstWord, count, base, step, row: the words written are data[firstWord, firstWord + count), one
// per thread, with row threads to a row of the dispatch.
[[vk::binding(1, 0)]] StructuredBuffer<uint> fillParams;

[shader("compute")]
[numthreads(64, 1, 1)]
void particles_fill(uint3 tid : SV_DispatchThreadID)
{
    const uint e = tid.y * fillParams[4] + tid.x;
    if (tid.x < fillParams[4] && e < fillParams[1])
    {
        data[fillParams[0] + e] = fillParams[2] + fillParams[3] * e;
    }
}
