// IEEE 754 binary64 arithmetic on 32-bit integers, for kernels that must reproduce the CPU's double
// maths bit for bit: devices need not support 64-bit floats or integers, and those
// that do may flush subnormals. Every operation rounds to nearest even, with subnormals and
// overflow, as x86-64 does by default. A NaN result is the default quiet NaN, whatever its
// operands' payloads.
//
// A module: kernels import it, and it declares no bindings of its own. The operations a kernel
// calls many times are [noinline]: inlined at every call, they would make kernels many times larger.

// A double as its bits, the low word first.
struct Dbl
{
    uint lo;
    uint hi;
};

///////////////////////////////////////////////////////////////////////////////
// 64-bit unsigned integers as uint2, the low word in x.

bool u64IsZero(uint2 a)
{
    return (a.x | a.y) == 0u;
}

bool u64Less(uint2 a, uint2 b)
{
    return a.y < b.y || (a.y == b.y && a.x < b.x);
}

uint2 u64Add(uint2 a, uint2 b)
{
    const uint lo = a.x + b.x;
    return uint2(lo, a.y + b.y + (lo < a.x ? 1u : 0u));
}

uint2 u64Sub(uint2 a, uint2 b)
{
    return uint2(a.x - b.x, a.y - b.y - (a.x < b.x ? 1u : 0u));
}

// n below 64; a shift by 32 or more is undefined on the device, so each word's is kept below.
uint2 u64Shl(uint2 a, uint n)
{
    if (n == 0u)
        return a;
    if (n >= 32u)
        return uint2(0u, a.x << (n - 32u));
    return uint2(a.x << n, (a.y << n) | (a.x >> (32u - n)));
}

uint2 u64Shr(uint2 a, uint n)
{
    if (n == 0u)
        return a;
    if (n >= 32u)
        return uint2(a.y >> (n - 32u), 0u);
    return uint2((a.x >> n) | (a.y << (32u - n)), a.y >> n);
}

// a >> n with every bit shifted out ORed into bit 0, so rounding still sees them.
uint2 u64ShrJam(uint2 a, uint n)
{
    if (n == 0u)
        return a;
    if (n >= 64u)
        return uint2(u64IsZero(a) ? 0u : 1u, 0u);
    const uint2 r = u64Shr(a, n);
    const bool lost = !u64IsZero(u64Sub(a, u64Shl(r, n)));
    return uint2(r.x | (lost ? 1u : 0u), r.y);
}

uint clz32(uint x)
{
    if (x == 0u)
        return 32u;
    uint n = 0u;
    if ((x & 0xFFFF0000u) == 0u)
    {
        n += 16u;
        x <<= 16u;
    }
    if ((x & 0xFF000000u) == 0u)
    {
        n += 8u;
        x <<= 8u;
    }
    if ((x & 0xF0000000u) == 0u)
    {
        n += 4u;
        x <<= 4u;
    }
    if ((x & 0xC0000000u) == 0u)
    {
        n += 2u;
        x <<= 2u;
    }
    if ((x & 0x80000000u) == 0u)
        n += 1u;
    return n;
}

uint clz64(uint2 a)
{
    return a.y != 0u ? clz32(a.y) : 32u + clz32(a.x);
}

// The 64-bit product of two words, from 16-bit halves.
uint2 mul32(uint a, uint b)
{
    const uint a0 = a & 0xFFFFu;
    const uint a1 = a >> 16u;
    const uint b0 = b & 0xFFFFu;
    const uint b1 = b >> 16u;
    const uint p00 = a0 * b0;
    const uint p01 = a0 * b1;
    const uint p10 = a1 * b0;
    const uint p11 = a1 * b1;
    const uint mid = (p00 >> 16u) + (p01 & 0xFFFFu) + (p10 & 0xFFFFu);
    return uint2((p00 & 0xFFFFu) | (mid << 16u), p11 + (p01 >> 16u) + (p10 >> 16u) + (mid >> 16u));
}

// The 128-bit product: the low 64 bits in xy, the high in zw.
uint4 u64Mul(uint2 a, uint2 b)
{
    const uint2 ll = mul32(a.x, b.x);
    const uint2 lh = mul32(a.x, b.y);
    const uint2 hl = mul32(a.y, b.x);
    const uint2 hh = mul32(a.y, b.y);
    const uint2 mid = u64Add(lh, hl);
    const uint midCarry = u64Less(mid, lh) ? 1u : 0u;
    const uint w1 = ll.y + mid.x;
    const uint carry1 = w1 < ll.y ? 1u : 0u;
    const uint2 upper = u64Add(u64Add(hh, uint2(mid.y, midCarry)), uint2(carry1, 0u));
    return uint4(ll.x, w1, upper.x, upper.y);
}

///////////////////////////////////////////////////////////////////////////////
// Doubles.

static const uint kDblExpMax = 0x7FFu;
static const uint kDblHiddenHi = 0x00100000u; // bit 52

Dbl dblFromBits(uint2 bits)
{
    Dbl d;
    d.lo = bits.x;
    d.hi = bits.y;
    return d;
}

Dbl dblMake(uint lo, uint hi)
{
    Dbl d;
    d.lo = lo;
    d.hi = hi;
    return d;
}

uint2 dblBits(Dbl a)
{
    return uint2(a.lo, a.hi);
}

uint dblSignOf(Dbl a)
{
    return a.hi >> 31u;
}

int dblExpOf(Dbl a)
{
    return int((a.hi >> 20u) & kDblExpMax);
}

uint2 dblFracOf(Dbl a)
{
    return uint2(a.lo, a.hi & 0xFFFFFu);
}

// The sign, exponent and significand added rather than ORed, so a significand carrying into bit 52
// raises the exponent.
Dbl dblPack(uint sign, uint exp, uint2 sig)
{
    return dblFromBits(u64Add(uint2(0u, (sign << 31u) | (exp << 20u)), sig));
}

Dbl dblNaN()
{
    return dblMake(0u, 0x7FF80000u);
}

Dbl dblInfinity(uint sign)
{
    return dblPack(sign, kDblExpMax, uint2(0u, 0u));
}

Dbl dblZero(uint sign)
{
    return dblPack(sign, 0u, uint2(0u, 0u));
}

Dbl dblOne()
{
    return dblMake(0u, 0x3FF00000u);
}

bool dblIsNaN(Dbl a)
{
    return dblExpOf(a) == int(kDblExpMax) && !u64IsZero(dblFracOf(a));
}

Dbl dblNeg(Dbl a)
{
    return dblMake(a.lo, a.hi ^ 0x80000000u);
}

// sig holds the significand with its leading bit at 62 and ten rounding bits below the 53 kept;
// exp is the biased exponent less one.
Dbl dblRoundPack(uint sign, int exp, uint2 sig)
{
    uint roundBits = sig.x & 0x3FFu;
    if (uint(exp) >= 0x7FDu)
    {
        if (exp < 0)
        {
            sig = u64ShrJam(sig, uint(-exp));
            exp = 0;
            roundBits = sig.x & 0x3FFu;
        }
        else if (exp > 0x7FD || !u64Less(u64Add(sig, uint2(0x200u, 0u)), uint2(0u, 0x80000000u)))
        {
            return dblInfinity(sign);
        }
    }
    sig = u64Shr(u64Add(sig, uint2(0x200u, 0u)), 10u);
    if (roundBits == 0x200u)
        sig.x &= ~1u;
    if (u64IsZero(sig))
        exp = 0;
    return dblPack(sign, uint(exp), sig);
}

Dbl dblNormRoundPack(uint sign, int exp, uint2 sig)
{
    const uint shift = clz64(sig) - 1u;
    exp -= int(shift);
    if (shift >= 10u && uint(exp) < 0x7FDu)
        return dblPack(sign, u64IsZero(sig) ? 0u : uint(exp), u64Shl(sig, shift - 10u));
    return dblRoundPack(sign, exp, u64Shl(sig, shift));
}

// A subnormal's significand moved up to bit 52, with the exponent that keeps its value.
void dblNormSubnormal(inout int exp, inout uint2 sig)
{
    const uint shift = clz64(sig) - 11u;
    exp = 1 - int(shift);
    sig = u64Shl(sig, shift);
}

Dbl dblAddMags(Dbl a, Dbl b, uint sign)
{
    const int expA = dblExpOf(a);
    const int expB = dblExpOf(b);
    uint2 sigA = dblFracOf(a);
    uint2 sigB = dblFracOf(b);
    const int expDiff = expA - expB;
    if (expDiff == 0)
    {
        if (expA == 0)
            return dblFromBits(u64Add(dblBits(a), sigB));
        if (expA == int(kDblExpMax))
            return (!u64IsZero(sigA) || !u64IsZero(sigB)) ? dblNaN() : a;
        const uint2 sum = u64Add(u64Add(uint2(0u, 0x00200000u), sigA), sigB);
        return dblRoundPack(sign, expA, u64Shl(sum, 9u));
    }
    sigA = u64Shl(sigA, 9u);
    sigB = u64Shl(sigB, 9u);
    int expZ;
    if (expDiff < 0)
    {
        if (expB == int(kDblExpMax))
            return !u64IsZero(sigB) ? dblNaN() : dblInfinity(sign);
        expZ = expB;
        sigA = expA != 0 ? u64Add(sigA, uint2(0u, 0x20000000u)) : u64Add(sigA, sigA);
        sigA = u64ShrJam(sigA, uint(-expDiff));
    }
    else
    {
        if (expA == int(kDblExpMax))
            return !u64IsZero(sigA) ? dblNaN() : a;
        expZ = expA;
        sigB = expB != 0 ? u64Add(sigB, uint2(0u, 0x20000000u)) : u64Add(sigB, sigB);
        sigB = u64ShrJam(sigB, uint(expDiff));
    }
    uint2 sigZ = u64Add(uint2(0u, 0x20000000u), u64Add(sigA, sigB));
    if (u64Less(sigZ, uint2(0u, 0x40000000u)))
    {
        --expZ;
        sigZ = u64Shl(sigZ, 1u);
    }
    return dblRoundPack(sign, expZ, sigZ);
}

Dbl dblSubMags(Dbl a, Dbl b, uint sign)
{
    int expA = dblExpOf(a);
    const int expB = dblExpOf(b);
    uint2 sigA = dblFracOf(a);
    uint2 sigB = dblFracOf(b);
    const int expDiff = expA - expB;
    if (expDiff == 0)
    {
        if (expA == int(kDblExpMax))
            return dblNaN();
        if (sigA.x == sigB.x && sigA.y == sigB.y)
            return dblZero(0u);
        if (expA != 0)
            --expA;
        uint signZ = sign;
        uint2 sigDiff;
        if (u64Less(sigA, sigB))
        {
            signZ ^= 1u;
            sigDiff = u64Sub(sigB, sigA);
        }
        else
        {
            sigDiff = u64Sub(sigA, sigB);
        }
        int shift = int(clz64(sigDiff)) - 11;
        int expZ = expA - shift;
        if (expZ < 0)
        {
            shift = expA;
            expZ = 0;
        }
        return dblPack(signZ, uint(expZ), u64Shl(sigDiff, uint(shift)));
    }
    sigA = u64Shl(sigA, 10u);
    sigB = u64Shl(sigB, 10u);
    uint signZ = sign;
    int expZ;
    uint2 sigZ;
    if (expDiff < 0)
    {
        signZ ^= 1u;
        if (expB == int(kDblExpMax))
            return !u64IsZero(sigB) ? dblNaN() : dblInfinity(signZ);
        sigA = expA != 0 ? u64Add(sigA, uint2(0u, 0x40000000u)) : u64Add(sigA, sigA);
        sigA = u64ShrJam(sigA, uint(-expDiff));
        sigB.y |= 0x40000000u;
        expZ = expB;
        sigZ = u64Sub(sigB, sigA);
    }
    else
    {
        if (expA == int(kDblExpMax))
            return !u64IsZero(sigA) ? dblNaN() : a;
        sigB = expB != 0 ? u64Add(sigB, uint2(0u, 0x40000000u)) : u64Add(sigB, sigB);
        sigB = u64ShrJam(sigB, uint(expDiff));
        sigA.y |= 0x40000000u;
        expZ = expA;
        sigZ = u64Sub(sigA, sigB);
    }
    return dblNormRoundPack(signZ, expZ - 1, sigZ);
}

[noinline]
Dbl dblAdd(Dbl a, Dbl b)
{
    const uint signA = dblSignOf(a);
    return signA == dblSignOf(b) ? dblAddMags(a, b, signA) : dblSubMags(a, b, signA);
}

Dbl dblSub(Dbl a, Dbl b)
{
    return dblAdd(a, dblNeg(b));
}

[noinline]
Dbl dblMul(Dbl a, Dbl b)
{
    const uint signZ = dblSignOf(a) ^ dblSignOf(b);
    int expA = dblExpOf(a);
    int expB = dblExpOf(b);
    uint2 sigA = dblFracOf(a);
    uint2 sigB = dblFracOf(b);
    if (expA == int(kDblExpMax))
    {
        if (!u64IsZero(sigA) || (expB == int(kDblExpMax) && !u64IsZero(sigB)))
            return dblNaN();
        return (expB == 0 && u64IsZero(sigB)) ? dblNaN() : dblInfinity(signZ);
    }
    if (expB == int(kDblExpMax))
    {
        if (!u64IsZero(sigB))
            return dblNaN();
        return (expA == 0 && u64IsZero(sigA)) ? dblNaN() : dblInfinity(signZ);
    }
    if (expA == 0)
    {
        if (u64IsZero(sigA))
            return dblZero(signZ);
        dblNormSubnormal(expA, sigA);
    }
    if (expB == 0)
    {
        if (u64IsZero(sigB))
            return dblZero(signZ);
        dblNormSubnormal(expB, sigB);
    }
    int expZ = expA + expB - 0x3FF;
    sigA = u64Shl(uint2(sigA.x, sigA.y | kDblHiddenHi), 10u);
    sigB = u64Shl(uint2(sigB.x, sigB.y | kDblHiddenHi), 11u);
    const uint4 product = u64Mul(sigA, sigB);
    uint2 sigZ = product.zw;
    if ((product.x | product.y) != 0u)
        sigZ.x |= 1u;
    if (u64Less(sigZ, uint2(0u, 0x40000000u)))
    {
        --expZ;
        sigZ = u64Shl(sigZ, 1u);
    }
    return dblRoundPack(signZ, expZ, sigZ);
}

// Long division, one quotient bit a step, with the remainder as the sticky bit.
[noinline]
Dbl dblDiv(Dbl a, Dbl b)
{
    const uint signZ = dblSignOf(a) ^ dblSignOf(b);
    int expA = dblExpOf(a);
    int expB = dblExpOf(b);
    uint2 sigA = dblFracOf(a);
    uint2 sigB = dblFracOf(b);
    if (expA == int(kDblExpMax))
    {
        if (!u64IsZero(sigA) || expB == int(kDblExpMax))
            return dblNaN();
        return dblInfinity(signZ);
    }
    if (expB == int(kDblExpMax))
        return !u64IsZero(sigB) ? dblNaN() : dblZero(signZ);
    if (expB == 0)
    {
        if (u64IsZero(sigB))
            return (expA == 0 && u64IsZero(sigA)) ? dblNaN() : dblInfinity(signZ);
        dblNormSubnormal(expB, sigB);
    }
    if (expA == 0)
    {
        if (u64IsZero(sigA))
            return dblZero(signZ);
        dblNormSubnormal(expA, sigA);
    }
    int expZ = expA - expB + 0x3FE;
    sigA.y |= kDblHiddenHi;
    sigB.y |= kDblHiddenHi;
    uint steps = 63u;
    if (u64Less(sigA, sigB))
    {
        --expZ;
        steps = 64u;
    }
    uint2 rem = sigA;
    uint2 q = uint2(0u, 0u);
    for (uint i = 0u; i < steps; ++i)
    {
        q = u64Shl(q, 1u);
        if (!u64Less(rem, sigB))
        {
            rem = u64Sub(rem, sigB);
            q.x |= 1u;
        }
        rem = u64Shl(rem, 1u);
    }
    if (!u64IsZero(rem))
        q.x |= 1u;
    return dblRoundPack(signZ, expZ, q);
}

// a < b as the CPU compares doubles: false with a NaN, and -0 equal to +0.
bool dblLess(Dbl a, Dbl b)
{
    if (dblIsNaN(a) || dblIsNaN(b))
        return false;
    const uint signA = dblSignOf(a);
    const uint signB = dblSignOf(b);
    const uint2 magA = uint2(a.lo, a.hi & 0x7FFFFFFFu);
    const uint2 magB = uint2(b.lo, b.hi & 0x7FFFFFFFu);
    if (signA != signB)
        return signA != 0u && !(u64IsZero(magA) && u64IsZero(magB));
    return signA != 0u ? u64Less(magB, magA) : u64Less(magA, magB);
}

// std::clamp(a, lo, hi): a NaN stays NaN.
Dbl dblClamp(Dbl a, Dbl lo, Dbl hi)
{
    return dblLess(a, lo) ? lo : (dblLess(hi, a) ? hi : a);
}

[noinline]
Dbl dblFromFloat(float v)
{
    const uint bits = asuint(v);
    const uint sign = bits >> 31u;
    int exp = int((bits >> 23u) & 0xFFu);
    uint frac = bits & 0x7FFFFFu;
    if (exp == 0xFF)
        return frac != 0u ? dblNaN() : dblInfinity(sign);
    if (exp == 0)
    {
        if (frac == 0u)
            return dblZero(sign);
        const uint shift = clz32(frac) - 8u;
        frac = (frac << shift) & 0x7FFFFFu;
        exp = 1 - int(shift);
    }
    return dblPack(sign, uint(exp + 0x380), u64Shl(uint2(frac, 0u), 29u));
}

Dbl dblFromInt(int v)
{
    if (v == 0)
        return dblZero(0u);
    const uint sign = v < 0 ? 1u : 0u;
    const uint m = sign != 0u ? 0u - uint(v) : uint(v);
    const uint top = 31u - clz32(m);
    return dblPack(sign, 1022u + top, u64Shl(uint2(m, 0u), 52u - top));
}

// sig holds the significand with its leading bit at 30 and seven rounding bits below the 24 kept;
// exp is the biased exponent less one.
float floatRoundPack(uint sign, int exp, uint sig)
{
    uint roundBits = sig & 0x7Fu;
    if (uint(exp) >= 0xFDu)
    {
        if (exp < 0)
        {
            const uint n = uint(-exp);
            if (n >= 32u)
                sig = sig != 0u ? 1u : 0u;
            else
                sig = (sig >> n) | ((sig << (32u - n)) != 0u ? 1u : 0u);
            exp = 0;
            roundBits = sig & 0x7Fu;
        }
        else if (exp > 0xFD || sig + 0x40u >= 0x80000000u)
        {
            return asfloat((sign << 31u) | 0x7F800000u);
        }
    }
    sig = (sig + 0x40u) >> 7u;
    if (roundBits == 0x40u)
        sig &= ~1u;
    if (sig == 0u)
        exp = 0;
    return asfloat((sign << 31u) + (uint(exp) << 23u) + sig);
}

// (float)a.
[noinline]
float dblToFloat(Dbl a)
{
    const uint sign = dblSignOf(a);
    const int exp = dblExpOf(a);
    const uint2 frac = dblFracOf(a);
    if (exp == int(kDblExpMax))
        return asfloat(u64IsZero(frac) ? ((sign << 31u) | 0x7F800000u) : 0x7FC00000u);
    const uint frac30 = u64ShrJam(frac, 22u).x;
    if (exp == 0 && frac30 == 0u)
        return asfloat(sign << 31u);
    return floatRoundPack(sign, exp - 0x381, frac30 | 0x40000000u);
}
