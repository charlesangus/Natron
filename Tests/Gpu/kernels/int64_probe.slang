RWStructuredBuffer<uint> int64Src;
RWStructuredBuffer<uint> int64Dst;

// Each thread reads one 64-bit value as two words (low first) and writes the same value through
// the splitmix64 finaliser, as two words. The value count is a multiple of the group size.
[shader("compute")]
[numthreads(64, 1, 1)]
void int64_probe(uint3 tid : SV_DispatchThreadID)
{
    uint64_t z = (uint64_t(int64Src[2 * tid.x + 1]) << 32) | uint64_t(int64Src[2 * tid.x]);
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z = z ^ (z >> 31);
    int64Dst[2 * tid.x] = uint(z & 0xFFFFFFFFull);
    int64Dst[2 * tid.x + 1] = uint(z >> 32);
}
