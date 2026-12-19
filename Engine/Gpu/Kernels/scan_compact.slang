// Stream compaction of a flag array: the indices of its non-zero words, in ascending order, and
// their number. sparseTileCompact() in Engine/Geo/Sparse/SparseTileFieldGpu.cpp records the passes:
//
// 1. scan_compact_blocks over the flags: per block of kScanBlock elements, the exclusive prefix sum
//    of the 0/1 flags within the block, and the block's total one level up;
// 2. scan_compact_blocks again over each level of totals, until a level fits one block;
// 3. scan_compact_add top-down: each level's block-local prefixes plus the scanned totals above;
// 4. scan_compact_scatter: every flagged index to its prefix, and the count.
//
// Every level lives in the one `scanWork` buffer, at the offsets the push constants give. Groups
// beyond what one dimension of a dispatch may hold continue along y; groupsX is the x extent.

static const uint kScanThreads = 256u;
static const uint kScanBlock = 512u;
static const uint kScanBlockLog2 = 9u;

struct ScanParams {
    // Elements of the level the pass works on.
    uint count;
    // scan_compact_blocks: read the 0/1 flags rather than the level at srcOffset.
    uint fromFlags;
    uint srcOffset;
    uint dstOffset;
    // scan_compact_blocks writes each block's total there; scan_compact_add reads the scanned totals there.
    uint sumsOffset;
    uint groupsX;
};

[[vk::binding(0, 0)]] StructuredBuffer<uint> scanFlags;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> scanWork;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> scanIndices;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> scanCount;
[[vk::push_constant]] ConstantBuffer<ScanParams> scanParams;

groupshared uint scanShared[kScanBlock];

uint scanGroup(uint3 gid)
{
    return gid.y * scanParams.groupsX + gid.x;
}

uint scanLoad(uint i)
{
    if (i >= scanParams.count)
        return 0u;
    if (scanParams.fromFlags != 0u)
        return scanFlags[i] != 0u ? 1u : 0u;
    return scanWork[scanParams.srcOffset + i];
}

// Blelloch's work-efficient scan of one block in shared memory: an up-sweep that builds partial sums
// in place, then a down-sweep that turns them into exclusive prefixes.
[shader("compute")]
[numthreads(256, 1, 1)]
void scan_compact_blocks(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint block = scanGroup(gid);
    if (block * kScanBlock >= scanParams.count)
        return;
    const uint t = gtid.x;
    const uint a = block * kScanBlock + 2u * t;
    const uint b = a + 1u;
    scanShared[2u * t] = scanLoad(a);
    scanShared[2u * t + 1u] = scanLoad(b);

    uint offset = 1u;
    for (uint d = kScanBlock >> 1; d > 0u; d >>= 1) {
        GroupMemoryBarrierWithGroupSync();
        if (t < d) {
            const uint ai = offset * (2u * t + 1u) - 1u;
            const uint bi = offset * (2u * t + 2u) - 1u;
            scanShared[bi] += scanShared[ai];
        }
        offset <<= 1;
    }
    GroupMemoryBarrierWithGroupSync();
    if (t == 0u) {
        scanWork[scanParams.sumsOffset + block] = scanShared[kScanBlock - 1u];
        scanShared[kScanBlock - 1u] = 0u;
    }
    for (uint d = 1u; d < kScanBlock; d <<= 1) {
        offset >>= 1;
        GroupMemoryBarrierWithGroupSync();
        if (t < d) {
            const uint ai = offset * (2u * t + 1u) - 1u;
            const uint bi = offset * (2u * t + 2u) - 1u;
            const uint left = scanShared[ai];
            scanShared[ai] = scanShared[bi];
            scanShared[bi] += left;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (a < scanParams.count)
        scanWork[scanParams.dstOffset + a] = scanShared[2u * t];
    if (b < scanParams.count)
        scanWork[scanParams.dstOffset + b] = scanShared[2u * t + 1u];
}

[shader("compute")]
[numthreads(256, 1, 1)]
void scan_compact_add(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint i = scanGroup(gid) * kScanThreads + gtid.x;
    if (i >= scanParams.count)
        return;
    scanWork[scanParams.dstOffset + i] += scanWork[scanParams.sumsOffset + (i >> kScanBlockLog2)];
}

[shader("compute")]
[numthreads(256, 1, 1)]
void scan_compact_scatter(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint i = scanGroup(gid) * kScanThreads + gtid.x;
    if (i >= scanParams.count)
        return;
    const bool flagged = scanFlags[i] != 0u;
    const uint at = scanWork[scanParams.dstOffset + i];
    if (flagged)
        scanIndices[at] = i;
    if (i == scanParams.count - 1u)
        scanCount[0] = at + (flagged ? 1u : 0u);
}
