// Ends a stroke but keeps its pages for the next: each texel starts the next stroke from what the stroke
// left there, rounded to half as TexelPages stores it, exactly as if it had been read back and uploaded
// again. A page the stroke laid on or grew its gutter into is marked carried, so that a read reports it
// laid until the pages take it.

[[vk::binding(0, 0)]] RWStructuredBuffer<float> paintCarryPre;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> paintCarryOut;
[[vk::binding(2, 0)]] StructuredBuffer<float> paintCarryFill;
[[vk::binding(3, 0)]] RWStructuredBuffer<float> paintCarryMask;
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> paintCarryLaid;
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> paintCarryFilled;
// One word per slot.
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> paintCarryCarried;

struct PaintCarryParams
{
    uint slotCount;
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] ConstantBuffer<PaintCarryParams> paintCarry;

float paintCarryHalfToFloat(uint h)
{
    const uint sign = (h & 0x8000u) << 16;
    const uint exponent = (h >> 10) & 0x1fu;
    const uint mantissa = h & 0x3ffu;
    float value = 0.0;
    if (exponent == 0u) {
        // mantissa * 2^-24, exact.
        value = float(mantissa) * 5.9604644775390625e-8;
        if (sign != 0u) {
            value = -value;
        }
    } else if (exponent == 31u) {
        value = asfloat(sign | 0x7f800000u | (mantissa << 13));
    } else {
        value = asfloat(sign | ((exponent + 112u) << 23) | (mantissa << 13));
    }
    return value;
}

// v rounded to the nearest half, ties to even, bit for bit as GpuTexelPaint's roundToHalf().
float paintCarryRoundToHalf(float v)
{
    const uint bits = asuint(v);
    const uint sign = (bits >> 16) & 0x8000u;
    const uint magnitude = bits & 0x7fffffffu;
    uint h = 0u;
    if (magnitude >= 0x7f800000u) {
        h = sign | 0x7c00u | ((magnitude > 0x7f800000u) ? 0x200u : 0u);
    } else if (magnitude >= 0x477ff000u) {
        h = sign | 0x7c00u;
    } else if (magnitude < 0x38800000u) {
        // A half subnormal: the float's significand shifted to units of 2^-24, rounded to even.
        const uint exponent = magnitude >> 23;
        uint q = 0u;
        if (exponent >= 102u) {
            const uint significand = (magnitude & 0x7fffffu) | 0x800000u;
            const uint shift = 126u - exponent;
            q = significand >> shift;
            const uint rest = significand & ((1u << shift) - 1u);
            const uint halfway = 1u << (shift - 1u);
            if ((rest > halfway) || ((rest == halfway) && ((q & 1u) != 0u))) {
                q = q + 1u;
            }
        }
        h = sign | q;
    } else {
        const uint mantissa = magnitude & 0x7fffffu;
        h = (((magnitude >> 23) - 112u) << 10) | (mantissa >> 13);
        const uint rest = mantissa & 0x1fffu;
        if ((rest > 0x1000u) || ((rest == 0x1000u) && ((h & 1u) != 0u))) {
            h = h + 1u;
        }
        h = h | sign;
    }
    return paintCarryHalfToFloat(h);
}

// Rounds one value of a texel and starts the next stroke from it.
void paintCarryTexel(uint at, bool filled)
{
    const float v = paintCarryRoundToHalf(filled ? paintCarryFill[at] : paintCarryOut[at]);
    paintCarryPre[at] = v;
    paintCarryOut[at] = v;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void paint_carry(uint3 tid : SV_DispatchThreadID)
{
    const uint local = tid.x;
    const uint slot = tid.y;
    if ((local >= 4096u) || (slot >= paintCarry.slotCount)) {
        return;
    }
    const uint texel = slot * 4096u + local;
    const bool filled = paintCarryFilled[texel] != 0u;
    const bool laid = paintCarryLaid[texel] != 0u;
    const uint rgba = slot * 20480u + 4u * local;
    const uint touched = slot * 20480u + 16384u + local;
    paintCarryTexel(rgba, filled);
    paintCarryTexel(rgba + 1u, filled);
    paintCarryTexel(rgba + 2u, filled);
    paintCarryTexel(rgba + 3u, filled);
    paintCarryTexel(touched, filled);
    paintCarryMask[texel] = 0.0;
    paintCarryLaid[texel] = 0u;
    paintCarryFilled[texel] = 0u;
    if (laid || filled) {
        paintCarryCarried[slot] = 1u;
    }
}
