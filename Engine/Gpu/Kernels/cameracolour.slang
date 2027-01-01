// The camera colour library on the GPU: the log curves, the 3x3 apply and the display encodings of
// Engine/Nodes/Color/CameraColour.{h,cpp}, which ports utilities/LogConvert.dctl from
// open-display-transform by Jed Smith (https://github.com/jedypod/open-display-transform), pinned at
// d6e81ea69be2bea68ad93fc08bf4b711d1460395, GPL-3.0. Keep the two in step: same constants, same
// operation order. Curve ids are CameraColour::Curve's values.
//
// Compile with -fp-mode precise: the C++ is built with -ffp-contract=off. Float constants the C++
// derives by arithmetic are spelled as their bit patterns, so that the branch cuts are the same
// floats on both sides.
//
// Vulkan's log2, exp2 and pow are within a few ulp, not correctly rounded, and leave a negative
// or zero argument undefined. The wrappers below return what the C library returns there (NaN
// below zero, -inf at zero), so a curve's out-of-domain inputs give NaN on both sides.
//
// A module: the node kernels (odtconvertnodes.slang, opendrt.slang) and the test entry
// (cameracolour_test.slang) import it, and it declares no bindings of its own.

static const uint kCurveACEScc = 0u;
static const uint kCurveACEScct = 1u;
static const uint kCurveArriLogC3 = 2u;
static const uint kCurveArriLogC4 = 3u;
static const uint kCurveBlackmagicFilmGen5 = 4u;
static const uint kCurveCanonCLog2 = 5u;
static const uint kCurveCanonCLog3 = 6u;
static const uint kCurveDjiDLog = 7u;
static const uint kCurveFujifilmFLog = 8u;
static const uint kCurveFujifilmFLog2 = 9u;
static const uint kCurveGoProProtune = 10u;
static const uint kCurveLeicaLLog = 11u;
static const uint kCurveNikonNLog = 12u;
static const uint kCurvePanasonicVLog = 13u;
static const uint kCurveRedLog3G10 = 14u;
static const uint kCurveSonySLog2 = 15u;
static const uint kCurveSonySLog3 = 16u;
static const uint kCurveDaVinciIntermediate = 17u;
static const uint kCurveFilmlightTLog = 18u;
static const uint kCurveKodakCineon = 19u;
static const uint kCurveCount = 20u;

static const float ccNaN = asfloat(0x7FC00000u);
static const float ccInfinity = asfloat(0x7F800000u);
static const float ccLog2Of10 = asfloat(0x40549A78u); // 3.32192802
static const float ccLog10Of2 = asfloat(0x3E9A209Bu); // 0.30103001

bool ccIsNaN(float x)
{
    return (asuint(x) & 0x7FFFFFFFu) > 0x7F800000u;
}

float ccLog2(float x)
{
    if (ccIsNaN(x) || x < 0.0f)
        return ccNaN;
    if (x == 0.0f)
        return -ccInfinity;
    return log2(x);
}

float ccLog(float x)
{
    if (ccIsNaN(x) || x < 0.0f)
        return ccNaN;
    if (x == 0.0f)
        return -ccInfinity;
    return log(x);
}

// SPIR-V has no base-10 logarithm or exponential: log2 scaled by log10(2), and exp2 of the
// argument scaled by log2(10), are the closest forms. The scaling adds one rounding, well inside
// the curves' transcendental tolerance.
float ccLog10(float x)
{
    precise float l = ccLog2(x);
    precise float r = l * ccLog10Of2;
    return r;
}

float ccExp10(float x)
{
    precise float t = x * ccLog2Of10;
    return exp2(t);
}

// pow() with a positive base, as every curve but NLog's cube root calls it.
float ccPowPositiveBase(float base, float x)
{
    return pow(base, x);
}

static const float ccThird = asfloat(0x3EAAAAABu); // 1.0f / 3.0f

// powf(x, 1/3): NaN for a negative x, as the C library gives; Vulkan leaves it undefined.
float ccCubeRoot(float x)
{
    if (ccIsNaN(x) || x < 0.0f)
        return ccNaN;
    if (x == 0.0f)
        return 0.0f;
    return pow(x, ccThird);
}

// powf(x, 3) is defined for a negative x in C and undefined in Vulkan's pow, so it is two
// products: within two ulp of powf, against its one.
float ccCube(float x)
{
    precise float s = x * x;
    precise float c = s * x;
    return c;
}

// ---- ACEScc (S-2014-003) ----

static const float kAcesccA = 9.72f;
static const float kAcesccB = 17.52f;
static const float kAcesccLow = asfloat(0xBEB7866Du); // (-16 + A) / B
static const float kAcesccDecodeCut = asfloat(0xBE9A4D26u); // (A - 15) / B
static const float kAcesccDecodeCap = asfloat(0x3FBBE74Du); // (log2f(65504) + A) / B
static const float kTwoPowMinus15 = asfloat(0x38000000u);
static const float kTwoPowMinus16 = asfloat(0x37800000u);

float ccEncodeAcescc(float x)
{
    if (x <= 0.0f)
        return kAcesccLow;
    if (x < kTwoPowMinus15)
    {
        precise float h = x / 2.0f;
        precise float s = kTwoPowMinus16 + h;
        precise float l = ccLog2(s) + kAcesccA;
        precise float r = l / kAcesccB;
        return r;
    }
    precise float l = ccLog2(x) + kAcesccA;
    precise float r = l / kAcesccB;
    return r;
}

float ccDecodeAcescc(float x)
{
    if (x <= kAcesccDecodeCut)
    {
        precise float t = x * kAcesccB;
        t = t - kAcesccA;
        precise float p = exp2(t) - kTwoPowMinus16;
        precise float r = p * 2.0f;
        return r;
    }
    if (x < kAcesccDecodeCap)
    {
        precise float t = x * kAcesccB;
        t = t - kAcesccA;
        return exp2(t);
    }
    return ccIsNaN(x) ? x : 65504.0f;
}

// ---- ACEScct ----

static const float kAcescctCut1 = 0.0078125f;
static const float kAcescctCut2 = 0.155251141552511f;
static const float kAcescctA = 10.5402377416545f;
static const float kAcescctB = 0.0729055341958355f;
static const float kAcescctC = 9.72f;
static const float kAcescctD = 17.52f;

float ccEncodeAcescct(float x)
{
    if (x <= kAcescctCut1)
    {
        precise float m = kAcescctA * x;
        precise float r = m + kAcescctB;
        return r;
    }
    precise float l = ccLog2(x) + kAcescctC;
    precise float r = l / kAcescctD;
    return r;
}

float ccDecodeAcescct(float x)
{
    if (x <= kAcescctCut2)
    {
        precise float d = x - kAcescctB;
        precise float r = d / kAcescctA;
        return r;
    }
    precise float t = x * kAcescctD;
    t = t - kAcescctC;
    return exp2(t);
}

// ---- Arri LogC3 (EI 800) ----

static const float kLogC3Cut = 0.010591f;
static const float kLogC3A = 5.555556f;
static const float kLogC3B = 0.052272f;
static const float kLogC3C = 0.247190f;
static const float kLogC3D = 0.385537f;
static const float kLogC3E = 5.367655f;
static const float kLogC3F = 0.092809f;
static const float kLogC3LogCut = asfloat(0x3E193FE7u); // e * cut + f

float ccEncodeLogC3(float x)
{
    if (x < kLogC3Cut)
    {
        precise float m = kLogC3E * x;
        precise float r = m + kLogC3F;
        return r;
    }
    precise float a = kLogC3A * x;
    a = a + kLogC3B;
    precise float l = kLogC3C * ccLog10(a);
    precise float r = l + kLogC3D;
    return r;
}

float ccDecodeLogC3(float x)
{
    if (x < kLogC3LogCut)
    {
        precise float d = x - kLogC3F;
        precise float r = d / kLogC3E;
        return r;
    }
    precise float t = x - kLogC3D;
    t = t / kLogC3C;
    precise float p = ccExp10(t) - kLogC3B;
    precise float r = p / kLogC3A;
    return r;
}

// ---- Arri LogC4 ----

static const float kLogC4A = asfloat(0x450B7D39u); // (exp2f(18) - 16) / 117.45
static const float kLogC4B = asfloat(0x3F683A0Fu); // (1023 - 95) / 1023
static const float kLogC4C = asfloat(0x3DBE2F8Cu); // 95 / 1023
static const float kLogC4S = asfloat(0x3DE8A5A9u); // 7 ln 2 exp2f(7 - 14 c / b) / (a b)
static const float kLogC4T = asfloat(0xBC93EC43u); // (exp2f(14 (-c / b) + 6) - 64) / a

float ccEncodeLogC4(float x)
{
    if (x < kLogC4T)
    {
        precise float d = x - kLogC4T;
        precise float r = d / kLogC4S;
        return r;
    }
    precise float a = kLogC4A * x;
    a = a + 64.0f;
    precise float l = ccLog2(a) - 6.0f;
    l = l / 14.0f;
    l = l * kLogC4B;
    precise float r = l + kLogC4C;
    return r;
}

float ccDecodeLogC4(float x)
{
    if (x < kLogC4T)
    {
        precise float m = x * kLogC4S;
        precise float r = m + kLogC4T;
        return r;
    }
    precise float d = x - kLogC4C;
    precise float t = 14.0f * d;
    t = t / kLogC4B;
    t = t + 6.0f;
    precise float p = exp2(t) - 64.0f;
    precise float r = p / kLogC4A;
    return r;
}

// ---- Blackmagic Film Gen5 ----

static const float kGen5A = 0.08692876065491224f;
static const float kGen5B = 0.005494072432257808f;
static const float kGen5C = 0.5300133392291939f;
static const float kGen5D = 8.283605932402494f;
static const float kGen5E = 0.09246575342465753f;
static const float kGen5LinCut = 0.005f;
static const float kGen5LogCut = asfloat(0x3E0918D4u); // D * LIN_CUT + E

float ccEncodeGen5(float x)
{
    if (x < kGen5LinCut)
    {
        precise float m = kGen5D * x;
        precise float r = m + kGen5E;
        return r;
    }
    precise float a = x + kGen5B;
    precise float l = kGen5A * ccLog(a);
    precise float r = l + kGen5C;
    return r;
}

float ccDecodeGen5(float x)
{
    if (x < kGen5LogCut)
    {
        precise float d = x - kGen5E;
        precise float r = d / kGen5D;
        return r;
    }
    precise float t = x - kGen5C;
    t = t / kGen5A;
    precise float r = exp(t) - kGen5B;
    return r;
}

// ---- Canon CLog2 ----

static const float kCLog2C0 = 0.092864125f;
static const float kCLog2C1 = 0.24136077f;
static const float kCLog2C2 = 87.099375f;

float ccEncodeCLog2(float x)
{
    precise float v = x / 0.9f;
    if (v < 0.0f)
    {
        precise float a = kCLog2C2 * v;
        a = 1.0f - a;
        precise float l = -kCLog2C1 * ccLog10(a);
        precise float r = l + kCLog2C0;
        return r;
    }
    precise float a = kCLog2C2 * v;
    a = a + 1.0f;
    precise float l = kCLog2C1 * ccLog10(a);
    precise float r = l + kCLog2C0;
    return r;
}

float ccDecodeCLog2(float x)
{
    precise float v;
    if (x < kCLog2C0)
    {
        precise float t = kCLog2C0 - x;
        t = t / kCLog2C1;
        precise float p = ccExp10(t) - 1.0f;
        p = -p;
        v = p / kCLog2C2;
    }
    else
    {
        precise float t = x - kCLog2C0;
        t = t / kCLog2C1;
        precise float p = ccExp10(t) - 1.0f;
        v = p / kCLog2C2;
    }
    precise float r = v * 0.9f;
    return r;
}

// ---- Canon CLog3 ----

static const float kCLog3Sp0 = 0.014f;
static const float kCLog3Sp1 = 0.09746547f;
static const float kCLog3Sp2 = 0.15277891f;
static const float kCLog3C0 = 0.36726845f;
static const float kCLog3C1 = 14.98325f;
static const float kCLog3C2 = 0.12783901f;
static const float kCLog3C3 = 1.9754798f;
static const float kCLog3C4 = 0.12512219f;
static const float kCLog3C5 = 0.12240537f;

float ccEncodeCLog3(float x)
{
    precise float v = x / 0.9f;
    if (v < -kCLog3Sp0)
    {
        precise float a = kCLog3C1 * v;
        a = 1.0f - a;
        precise float l = -kCLog3C0 * ccLog10(a);
        precise float r = l + kCLog3C2;
        return r;
    }
    if (v <= kCLog3Sp0)
    {
        precise float m = kCLog3C3 * v;
        precise float r = m + kCLog3C4;
        return r;
    }
    precise float a = kCLog3C1 * v;
    a = a + 1.0f;
    precise float l = kCLog3C0 * ccLog10(a);
    precise float r = l + kCLog3C5;
    return r;
}

float ccDecodeCLog3(float x)
{
    precise float v;
    if (x < kCLog3Sp1)
    {
        precise float t = kCLog3C2 - x;
        t = t / kCLog3C0;
        precise float p = ccExp10(t) - 1.0f;
        p = -p;
        v = p / kCLog3C1;
    }
    else if (x <= kCLog3Sp2)
    {
        precise float d = x - kCLog3C4;
        v = d / kCLog3C3;
    }
    else
    {
        precise float t = x - kCLog3C5;
        t = t / kCLog3C0;
        precise float p = ccExp10(t) - 1.0f;
        v = p / kCLog3C1;
    }
    precise float r = v * 0.9f;
    return r;
}

// ---- DJI DLog ----

float ccEncodeDLog(float x)
{
    if (x <= 0.0078f)
    {
        precise float m = 6.025f * x;
        precise float r = m + 0.0929f;
        return r;
    }
    precise float a = x * 0.9892f;
    a = a + 0.0108f;
    precise float l = ccLog10(a) * 0.256663f;
    precise float r = l + 0.584555f;
    return r;
}

float ccDecodeDLog(float x)
{
    if (x <= 0.14f)
    {
        precise float d = x - 0.0929f;
        precise float r = d / 6.025f;
        return r;
    }
    precise float t = 3.89616f * x;
    t = t - 2.27752f;
    precise float p = ccExp10(t) - 0.0108f;
    precise float r = p / 0.9892f;
    return r;
}

// ---- Fujifilm FLog and FLog2: the same form, different constants ----

struct CCFLogConstants
{
    float a;
    float b;
    float c;
    float d;
    float e;
    float f;
    float cut1;
    float cut2;
    float bOverA;
};

CCFLogConstants ccFLogConstants(bool second)
{
    CCFLogConstants k;
    if (second)
    {
        k.a = 5.555556f;
        k.b = 0.064829f;
        k.c = 0.245281f;
        k.d = 0.384316f;
        k.e = 8.799461f;
        k.f = 0.092864f;
        k.cut1 = 0.000889f;
        k.cut2 = 0.100686685370811f;
        k.bOverA = asfloat(0x3C3F3041u);
    }
    else
    {
        k.a = 0.555556f;
        k.b = 0.009468f;
        k.c = 0.344676f;
        k.d = 0.790453f;
        k.e = 8.735631f;
        k.f = 0.092864f;
        k.cut1 = 0.00089f;
        k.cut2 = 0.1005377752f;
        k.bOverA = asfloat(0x3C8B9C7Au);
    }
    return k;
}

float ccEncodeFLog(CCFLogConstants k, float x)
{
    if (x < k.cut1)
    {
        precise float m = k.e * x;
        precise float r = m + k.f;
        return r;
    }
    precise float a = k.a * x;
    a = a + k.b;
    precise float l = k.c * ccLog10(a);
    precise float r = l + k.d;
    return r;
}

float ccDecodeFLog(CCFLogConstants k, float x)
{
    if (x < k.cut2)
    {
        precise float d = x - k.f;
        precise float r = d / k.e;
        return r;
    }
    precise float t = x - k.d;
    t = t / k.c;
    precise float p = ccExp10(t) / k.a;
    precise float r = p - k.bOverA;
    return r;
}

// ---- GoPro Protune ----

static const float kLog113 = asfloat(0x409746C3u); // logf(113)

float ccEncodeProtune(float x)
{
    precise float a = x * 112.0f;
    a = a + 1.0f;
    precise float r = ccLog(a) / kLog113;
    return r;
}

float ccDecodeProtune(float x)
{
    precise float p = ccPowPositiveBase(113.0f, x) - 1.0f;
    precise float r = p / 112.0f;
    return r;
}

// ---- Leica LLog ----

float ccEncodeLLog(float x)
{
    if (x < 0.006f)
    {
        precise float m = 8.0f * x;
        precise float r = m + 0.09f;
        return r;
    }
    precise float a = 1.3f * x;
    a = a + 0.0115f;
    precise float l = 0.27f * ccLog10(a);
    precise float r = l + 0.6f;
    return r;
}

float ccDecodeLLog(float x)
{
    if (x < 0.138f)
    {
        precise float d = x - 0.09f;
        precise float r = d / 8.0f;
        return r;
    }
    precise float t = x - 0.6f;
    t = t / 0.27f;
    precise float p = ccExp10(t) - 0.0115f;
    precise float r = p / 1.3f;
    return r;
}

// ---- Nikon NLog ----

static const float kNLogA = asfloat(0x3F1AE6BAu); // 619 / 1023
static const float kNLogB = asfloat(0x3E162589u); // 150 / 1023
static const float kNLogC = asfloat(0x3F22A8AAu); // 650 / 1023
static const float kNLogD = 0.0075f;
static const float kNLogC0 = asfloat(0x3EE2388Eu); // 452 / 1023
static const float kNLogC1 = 0.328f;

float ccEncodeNLog(float x)
{
    if (x > kNLogC1)
    {
        precise float l = kNLogB * ccLog(x);
        precise float r = l + kNLogA;
        return r;
    }
    precise float a = x + kNLogD;
    precise float r = kNLogC * ccCubeRoot(a);
    return r;
}

float ccDecodeNLog(float x)
{
    if (x > kNLogC0)
    {
        precise float t = x - kNLogA;
        t = t / kNLogB;
        return exp(t);
    }
    precise float t = x / kNLogC;
    precise float r = ccCube(t) - kNLogD;
    return r;
}

// ---- Panasonic VLog ----

float ccEncodeVLog(float x)
{
    if (x < 0.01f)
    {
        precise float m = 5.6f * x;
        precise float r = m + 0.125f;
        return r;
    }
    precise float a = x + 0.00873f;
    precise float l = 0.241514f * ccLog10(a);
    precise float r = l + 0.598206f;
    return r;
}

float ccDecodeVLog(float x)
{
    if (x < 0.181f)
    {
        precise float d = x - 0.125f;
        precise float r = d / 5.6f;
        return r;
    }
    precise float t = x - 0.598206f;
    t = t / 0.241514f;
    precise float r = ccExp10(t) - 0.00873f;
    return r;
}

// ---- Red Log3G10 ----

static const float kLog3G10A = 0.224282f;
static const float kLog3G10B = 155.975327f;
static const float kLog3G10C = 0.01f;
static const float kLog3G10G = 15.1927f;

float ccEncodeLog3G10(float x)
{
    if (x < -kLog3G10C)
    {
        precise float s = x + kLog3G10C;
        precise float r = s * kLog3G10G;
        return r;
    }
    precise float s = x + kLog3G10C;
    s = s * kLog3G10B;
    s = s + 1.0f;
    precise float r = kLog3G10A * ccLog10(s);
    return r;
}

float ccDecodeLog3G10(float x)
{
    if (x < 0.0f)
    {
        precise float d = x / kLog3G10G;
        precise float r = d - kLog3G10C;
        return r;
    }
    precise float t = x / kLog3G10A;
    precise float p = ccExp10(t) - 1.0f;
    p = p / kLog3G10B;
    precise float r = p - kLog3G10C;
    return r;
}

// ---- Sony SLog2 ----

static const float kSLog2C0 = 0.432699f;
static const float kSLog2C1 = 155.0f;
static const float kSLog2C2 = 219.0f;
static const float kSLog2C3 = 0.037584f;
static const float kSLog2C4 = 0.616596f;
static const float kSLog2C5 = 0.03f;
static const float kSLog2C6 = 3.53881278538813f;
static const float kSLog2C7 = 0.030001222851889303f;
static const float kSLog2Scale = asfloat(0x3F5B36CEu); // 876 / 1023
static const float kSLog2Offset = asfloat(0x3D802008u); // 64 / 1023

float ccEncodeSLog2(float x)
{
    precise float v = x / 0.9f;
    if (v < 0.0f)
    {
        precise float m = v * kSLog2C6;
        v = m + kSLog2C7;
    }
    else
    {
        precise float a = kSLog2C1 * v;
        a = a / kSLog2C2;
        a = a + kSLog2C3;
        precise float l = kSLog2C0 * ccLog10(a);
        l = l + kSLog2C4;
        v = l + kSLog2C5;
    }
    precise float m = v * kSLog2Scale;
    precise float r = m + kSLog2Offset;
    return r;
}

float ccDecodeSLog2(float x)
{
    precise float d = x - kSLog2Offset;
    precise float v = d / kSLog2Scale;
    if (v < kSLog2C7)
    {
        precise float s = v - kSLog2C7;
        v = s / kSLog2C6;
    }
    else
    {
        precise float t = v - kSLog2C4;
        t = t - kSLog2C5;
        t = t / kSLog2C0;
        precise float p = ccExp10(t) - kSLog2C3;
        p = kSLog2C2 * p;
        v = p / kSLog2C1;
    }
    precise float r = v * 0.9f;
    return r;
}

// ---- Sony SLog3 ----

static const float kSLog3A = 0.01125f;
static const float kSLog3B = 420.0f;
static const float kSLog3C = 261.5f;
static const float kSLog3E = 95.0f;
static const float kSLog3O = 0.01f;
static const float kSLog3DMinusE = asfloat(0x42986BACu); // d - e
static const float kSLog3FPlusO = asfloat(0x3E428F5Du); // f + o
static const float kSLog3LogCut = asfloat(0x3E2B60AEu); // d / 1023

float ccEncodeSLog3(float x)
{
    if (x < kSLog3A)
    {
        precise float m = x * kSLog3DMinusE;
        m = m / kSLog3A;
        m = m + kSLog3E;
        precise float r = m / 1023.0f;
        return r;
    }
    precise float s = x + kSLog3O;
    s = s / kSLog3FPlusO;
    precise float l = ccLog10(s) * kSLog3C;
    l = kSLog3B + l;
    precise float r = l / 1023.0f;
    return r;
}

float ccDecodeSLog3(float x)
{
    if (x < kSLog3LogCut)
    {
        precise float m = x * 1023.0f;
        m = m - kSLog3E;
        m = m * kSLog3A;
        precise float r = m / kSLog3DMinusE;
        return r;
    }
    precise float t = x * 1023.0f;
    t = t - kSLog3B;
    t = t / kSLog3C;
    precise float p = ccExp10(t) * kSLog3FPlusO;
    precise float r = p - kSLog3O;
    return r;
}

// ---- DaVinci Intermediate ----

static const float kDaVinciA = 0.0075f;
static const float kDaVinciB = 7.0f;
static const float kDaVinciC = 0.07329248f;
static const float kDaVinciM = 10.44426855f;
static const float kDaVinciLinCut = 0.00262409f;
static const float kDaVinciLogCut = 0.02740668f;

float ccEncodeDaVinciIntermediate(float x)
{
    if (x <= kDaVinciLinCut)
    {
        precise float r = x * kDaVinciM;
        return r;
    }
    precise float a = x + kDaVinciA;
    precise float l = ccLog2(a) + kDaVinciB;
    precise float r = l * kDaVinciC;
    return r;
}

float ccDecodeDaVinciIntermediate(float x)
{
    if (x <= kDaVinciLogCut)
    {
        precise float r = x / kDaVinciM;
        return r;
    }
    precise float t = x / kDaVinciC;
    t = t - kDaVinciB;
    precise float r = exp2(t) - kDaVinciA;
    return r;
}

// ---- Filmlight TLog ----

static const float kTLogO = 0.075f;
static const float kTLogA = 0.5520126568606655f;
static const float kTLogB = 0.09232902596577353f;
static const float kTLogC = 0.0057048244042473785f;
static const float kTLogG = 16.184376489665897f;

float ccEncodeTLog(float x)
{
    if (x < 0.0f)
    {
        precise float m = kTLogG * x;
        precise float r = m + kTLogO;
        return r;
    }
    precise float a = x + kTLogC;
    precise float l = ccLog(a) * kTLogB;
    precise float r = l + kTLogA;
    return r;
}

float ccDecodeTLog(float x)
{
    if (x < kTLogO)
    {
        precise float d = x - kTLogO;
        precise float r = d / kTLogG;
        return r;
    }
    precise float t = x - kTLogA;
    t = t / kTLogB;
    precise float r = exp(t) - kTLogC;
    return r;
}

// ---- Kodak Cineon ----

static const float kCineonA = 685.0f;
static const float kCineonB = 300.0f;
static const float kCineonOffset = asfloat(0x3C30E90Du); // exp10f((95 - 685) / 300)
static const float kCineonOneMinusOffset = asfloat(0x3F7D3C5Cu); // 1 - offset

float ccEncodeCineon(float x)
{
    precise float a = x * kCineonOneMinusOffset;
    a = a + kCineonOffset;
    precise float l = kCineonB * ccLog10(a);
    l = kCineonA + l;
    precise float r = l / 1023.0f;
    return r;
}

float ccDecodeCineon(float x)
{
    precise float t = 1023.0f * x;
    t = t - kCineonA;
    t = t / kCineonB;
    precise float p = ccExp10(t) - kCineonOffset;
    precise float r = p / kCineonOneMinusOffset;
    return r;
}

// ---- Dispatch ----

// Linear to log. An unknown curve id passes x through.
float ccEncode(uint curve, float x)
{
    switch (curve)
    {
    case kCurveACEScc: return ccEncodeAcescc(x);
    case kCurveACEScct: return ccEncodeAcescct(x);
    case kCurveArriLogC3: return ccEncodeLogC3(x);
    case kCurveArriLogC4: return ccEncodeLogC4(x);
    case kCurveBlackmagicFilmGen5: return ccEncodeGen5(x);
    case kCurveCanonCLog2: return ccEncodeCLog2(x);
    case kCurveCanonCLog3: return ccEncodeCLog3(x);
    case kCurveDjiDLog: return ccEncodeDLog(x);
    case kCurveFujifilmFLog: return ccEncodeFLog(ccFLogConstants(false), x);
    case kCurveFujifilmFLog2: return ccEncodeFLog(ccFLogConstants(true), x);
    case kCurveGoProProtune: return ccEncodeProtune(x);
    case kCurveLeicaLLog: return ccEncodeLLog(x);
    case kCurveNikonNLog: return ccEncodeNLog(x);
    case kCurvePanasonicVLog: return ccEncodeVLog(x);
    case kCurveRedLog3G10: return ccEncodeLog3G10(x);
    case kCurveSonySLog2: return ccEncodeSLog2(x);
    case kCurveSonySLog3: return ccEncodeSLog3(x);
    case kCurveDaVinciIntermediate: return ccEncodeDaVinciIntermediate(x);
    case kCurveFilmlightTLog: return ccEncodeTLog(x);
    case kCurveKodakCineon: return ccEncodeCineon(x);
    default: return x;
    }
}

// Log to linear. An unknown curve id passes x through.
float ccDecode(uint curve, float x)
{
    switch (curve)
    {
    case kCurveACEScc: return ccDecodeAcescc(x);
    case kCurveACEScct: return ccDecodeAcescct(x);
    case kCurveArriLogC3: return ccDecodeLogC3(x);
    case kCurveArriLogC4: return ccDecodeLogC4(x);
    case kCurveBlackmagicFilmGen5: return ccDecodeGen5(x);
    case kCurveCanonCLog2: return ccDecodeCLog2(x);
    case kCurveCanonCLog3: return ccDecodeCLog3(x);
    case kCurveDjiDLog: return ccDecodeDLog(x);
    case kCurveFujifilmFLog: return ccDecodeFLog(ccFLogConstants(false), x);
    case kCurveFujifilmFLog2: return ccDecodeFLog(ccFLogConstants(true), x);
    case kCurveGoProProtune: return ccDecodeProtune(x);
    case kCurveLeicaLLog: return ccDecodeLLog(x);
    case kCurveNikonNLog: return ccDecodeNLog(x);
    case kCurvePanasonicVLog: return ccDecodeVLog(x);
    case kCurveRedLog3G10: return ccDecodeLog3G10(x);
    case kCurveSonySLog2: return ccDecodeSLog2(x);
    case kCurveSonySLog3: return ccDecodeSLog3(x);
    case kCurveDaVinciIntermediate: return ccDecodeDaVinciIntermediate(x);
    case kCurveFilmlightTLog: return ccDecodeTLog(x);
    case kCurveKodakCineon: return ccDecodeCineon(x);
    default: return x;
    }
}

float3 ccEncode3(uint curve, float3 v)
{
    return float3(ccEncode(curve, v.x), ccEncode(curve, v.y), ccEncode(curve, v.z));
}

float3 ccDecode3(uint curve, float3 v)
{
    return float3(ccDecode(curve, v.x), ccDecode(curve, v.y), ccDecode(curve, v.z));
}

// ---- 3x3 matrix ----

// Row-major, out = m · in, as CameraColour::Mat3f.
struct CCMat3
{
    float3 r0;
    float3 r1;
    float3 r2;
}

float ccRowDot(float3 row, float3 v)
{
    precise float s = row.x * v.x;
    precise float g = row.y * v.y;
    s = s + g;
    precise float b = row.z * v.z;
    s = s + b;
    return s;
}

// The sums of CameraColour::applyMatrix(), in its order and without fused multiply-adds.
float3 ccApplyMatrix(CCMat3 m, float3 v)
{
    return float3(ccRowDot(m.r0, v), ccRowDot(m.r1, v), ccRowDot(m.r2, v));
}

// ---- Display encodings ----

// CameraColour::DisplayEncoding's values.
static const uint kDisplayPower = 0u;
static const uint kDisplayPQ = 1u;
static const uint kDisplayHLG = 2u;

static const float kHlgCut = asfloat(0x3DAAAAABu); // 1.0f / 12.0f
static const float kHlgSystemGammaExponent = asfloat(0xBE2AAAADu); // (1.0f - 1.2f) / 1.2f

// Values at or below zero pass through, and so does NaN, which Vulkan's pow leaves undefined.
float ccSpowDisplay(float a, float b)
{
    if (ccIsNaN(a) || a <= 0.0f)
        return a;
    return pow(a, b);
}

// sqrtf(): NaN below zero, as the C library gives; Vulkan leaves it undefined.
float ccSqrt(float x)
{
    if (ccIsNaN(x) || x < 0.0f)
        return ccNaN;
    return sqrt(x);
}

float3 ccEncodeDisplayPower(float3 rgb, float inversePower)
{
    return float3(ccSpowDisplay(rgb.x, inversePower), ccSpowDisplay(rgb.y, inversePower), ccSpowDisplay(rgb.z, inversePower));
}

// ln(q) for q in [0.8, 1.25] from the atanh series, |z| <= 1/9, to within an ulp or two. PQ raises
// a ratio in this range to the 78.84th power, which multiplies the absolute error of the GPU's
// log2 by 79 and would put the result outside the curves' transcendental tolerance.
float ccLogNearOne(float q)
{
    precise float z = (q - 1.0f) / (q + 1.0f);
    precise float z2 = z * z;
    precise float s = z2 * (1.0f / 9.0f) + (1.0f / 7.0f);
    s = s * z2 + (1.0f / 5.0f);
    s = s * z2 + (1.0f / 3.0f);
    s = s * z2 + 1.0f;
    precise float r = 2.0f * z * s;
    return r;
}

float ccEncodePQ(float x)
{
    const float m1 = 2610.0f / 16384.0f;
    const float m2 = 2523.0f / 32.0f;
    const float c1 = 107.0f / 128.0f;
    const float c2 = 2413.0f / 128.0f;
    const float c3 = 2392.0f / 128.0f;
    precise float v = ccSpowDisplay(x, m1);
    precise float n = c1 + c2 * v;
    precise float d = 1.0f + c3 * v;
    precise float q = n / d;
    if (q >= 0.8f && q <= 1.25f)
    {
        precise float t = m2 * ccLogNearOne(q);
        return exp(t);
    }
    return ccSpowDisplay(q, m2);
}

float ccHlgOetf(float x)
{
    if (x <= kHlgCut)
    {
        precise float t = 3.0f * x;
        return ccSqrt(t);
    }
    precise float t = 12.0f * x - 0.28466892f;
    precise float r = 0.17883277f * ccLog(t) + 0.55991073f;
    return r;
}

float3 ccEncodeDisplayHLG(float3 rgb)
{
    precise float yd = 0.2627f * rgb.x + 0.6780f * rgb.y + 0.0593f * rgb.z;
    const float g = ccSpowDisplay(yd, kHlgSystemGammaExponent);
    precise float3 s = rgb * g;
    return float3(ccHlgOetf(s.x), ccHlgOetf(s.y), ccHlgOetf(s.z));
}

// CameraColour::encodeDisplay(): display light to code values. Callers with a fixed power should
// pass its reciprocal to ccEncodeDisplayPower() instead, since the GPU's division is not
// correctly rounded.
float3 ccEncodeDisplay(uint encoding, float3 rgb, float power)
{
    switch (encoding)
    {
    case kDisplayPower: return ccEncodeDisplayPower(rgb, 1.0f / power);
    case kDisplayPQ: return float3(ccEncodePQ(rgb.x), ccEncodePQ(rgb.y), ccEncodePQ(rgb.z));
    case kDisplayHLG: return ccEncodeDisplayHLG(rgb);
    default: return rgb;
    }
}
