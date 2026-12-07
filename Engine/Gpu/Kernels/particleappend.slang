// Appends staged rows after the live elements of a ParticleGpuState chunk, where meta[0] says they
// end; particles_append_count then moves that count past them. Both entries bind the same buffers.
//
// The parameters sit in a storage buffer rather than push constants, and the kernels have no loop:
// lavapipe miscompiles loops over push constants.

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
// take rows of every column, column after column: word c * take + i is row i of column c.
[[vk::binding(2, 0)]] StructuredBuffer<uint> staged;
// take, stride, row, words: word w of staged goes to column w / take of data, whose columns are
// stride words apart, one word per thread, with row threads to a row of the dispatch.
[[vk::binding(3, 0)]] StructuredBuffer<uint> appendParams;

[shader("compute")]
[numthreads(64, 1, 1)]
void particles_append(uint3 tid : SV_DispatchThreadID)
{
    const uint w = tid.y * appendParams[2] + tid.x;
    if (tid.x < appendParams[2] && w < appendParams[3])
    {
        const uint take = appendParams[0];
        const uint c = w / take;
        data[c * appendParams[1] + meta[0] + (w - c * take)] = staged[w];
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void particles_append_count(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x == 0)
    {
        meta[0] = meta[0] + appendParams[0];
    }
}
