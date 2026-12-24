// Appends staged rows after the live elements of a ParticleGpuState chunk, where meta[0] says they
// end; particles_append_count then moves that count past them. Both entries bind the same buffers.
//
// The parameters sit in a storage buffer rather than push constants, and the kernels have no loop:
// lavapipe miscompiles loops over push constants.

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
// Rows of every column, column after column: word base + c * column + i is row i of column c.
[[vk::binding(2, 0)]] StructuredBuffer<uint> staged;
// take, stride, row, words, base, column: take rows of each column of staged, words in all, go to
// data, whose columns are stride words apart, one word per thread, with row threads to a row of the
// dispatch. A frame's births share one staged buffer, each append reading its own rows.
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
        const uint i = w - c * take;
        data[c * appendParams[1] + meta[0] + i] = staged[appendParams[4] + c * appendParams[5] + i];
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
