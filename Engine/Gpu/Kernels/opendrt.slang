import cameracolour;

// OpenDRT's per-pixel render, OpenDRT::render() on the GPU, for the OpenDRT node's kernel and the
// CPU/GPU parity test (opendrt_test.slang). The render follows the CPU's operation order without
// fused multiply-adds, and every constant comes from the baked block OpenDRT::packForGpu() writes.
// Where C and Vulkan disagree (pow, atan2, fmod, fmax and fmin at zero, negative or NaN operands)
// the helpers below give the C result.

// OpenDRT::kGpuBakedWords.
static const uint kODBakedWords = 152u;

static const float kODPi = asfloat(0x40490FDBu);
static const float kODTwoPi = asfloat(0x40C90FDBu);
static const float kODSqrt3 = asfloat(0x3FDDB3D7u);
static const float kODHueRotation = asfloat(0x3F8DB712u); // 1.10714931
static const float kODSoftclipMinimum = asfloat(0x38D1B717u); // 1e-4
static const float kODOverlayWidth = asfloat(0x3EB33333u); // 0.35

static const float kODLogC4Cut = asfloat(0xBF470A23u); // -0.7774983977293537
static const float kODLogC4Slope = asfloat(0x3E9B4DA2u); // 0.3033266726886969
static const float kODLogC4A = asfloat(0x3DBE2F8Cu); // 0.09286412512218964
static const float kODLogC4B = asfloat(0x3F683A0Fu); // 0.9071358748778103
static const float kODLogC4C = asfloat(0x450B7D39u); // 2231.8263090676883

// OpenDRT::GpuBaked, field for field.
struct ODBaked
{
    bool inLinear;
    bool inLogC4;
    uint inCurve;
    CCMat3 inToP3;
    float renderSpaceStrength;
    float renderSpaceComplement;
    float renderSpaceStrengthMinusOne;
    float3 rsW;
    float offset;
    bool brilliance;
    float brl;
    float brlR;
    float brlG;
    float brlB;
    float brlRangeExponent;
    float brlStrengthExponent;
    bool contrastLow;
    float lconM;
    float lconW;
    float lconMW;
    float lconCnstSc;
    bool contrastHigh;
    float hconP;
    float hconX0;
    float hconO;
    float hconS0;
    float hconX1;
    float hconK1;
    float hconY1;
    float tsS;
    float tsS1;
    float sLp100;
    float tsP;
    float tsM2;
    float toe;
    float tsDsc;
    bool hueContrast;
    float hcR;
    float hcRangeExponent;
    bool hueshiftRgb;
    float hsR;
    float hsG;
    float hsB;
    float hsRExponent;
    float hsGExponent;
    float hsBExponent;
    bool hueshiftCmy;
    float hsC;
    float hsM;
    float hsY;
    float hsCExponent;
    float hsMExponent;
    float hsYExponent;
    bool purityCompressHigh;
    float ptLml;
    float ptLmlR;
    float ptLmlG;
    float ptLmlB;
    float ptLmh;
    float ptLmhR;
    float ptLmhB;
    bool midPurity;
    bool midPurityLow;
    float ptmLow;
    float ptmLowStrength;
    float ptmLowExponent;
    bool midPurityHigh;
    float ptmHigh;
    float ptmHighStrength;
    float ptmHighExponent;
    CCMat3 p3ToXyz;
    bool neutralCat;
    CCMat3 neutralToD65;
    bool whiteCat;
    CCMat3 whiteCatMatrix;
    CCMat3 xyzToDisplay;
    float cwpExponent;
    float cwpNorm;
    bool postBrilliance;
    float brlp;
    float brlpR;
    float brlpG;
    float brlpB;
    bool puritySoftclip;
    float ptlC;
    float ptlM;
    float ptlY;
    float ptlCLimit;
    float ptlMLimit;
    float ptlYLimit;
    bool p3Limited;
    CCMat3 p3ToRec2020;
    bool clamp;
    bool encode;
    uint encoding;
    float inversePower;
    bool overlay;
    bool overlayPq;
    float overlayInverseScale;
    float overlayWidth;
    float overlayHeight;
    float overlayTopRow;
};

CCMat3 odLoadMatrix(StructuredBuffer<uint> w, inout uint i)
{
    CCMat3 m;
    m.r0 = float3(asfloat(w[i]), asfloat(w[i + 1]), asfloat(w[i + 2]));
    m.r1 = float3(asfloat(w[i + 3]), asfloat(w[i + 4]), asfloat(w[i + 5]));
    m.r2 = float3(asfloat(w[i + 6]), asfloat(w[i + 7]), asfloat(w[i + 8]));
    i += 9;
    return m;
}

ODBaked odLoadBaked(StructuredBuffer<uint> w, uint base)
{
    ODBaked b;
    uint i = base;
    b.inLinear = w[i++] != 0u;
    b.inLogC4 = w[i++] != 0u;
    b.inCurve = w[i++];
    b.inToP3 = odLoadMatrix(w, i);
    b.renderSpaceStrength = asfloat(w[i++]);
    b.renderSpaceComplement = asfloat(w[i++]);
    b.renderSpaceStrengthMinusOne = asfloat(w[i++]);
    b.rsW = float3(asfloat(w[i]), asfloat(w[i + 1]), asfloat(w[i + 2]));
    i += 3;
    b.offset = asfloat(w[i++]);
    b.brilliance = w[i++] != 0u;
    b.brl = asfloat(w[i++]);
    b.brlR = asfloat(w[i++]);
    b.brlG = asfloat(w[i++]);
    b.brlB = asfloat(w[i++]);
    b.brlRangeExponent = asfloat(w[i++]);
    b.brlStrengthExponent = asfloat(w[i++]);
    b.contrastLow = w[i++] != 0u;
    b.lconM = asfloat(w[i++]);
    b.lconW = asfloat(w[i++]);
    b.lconMW = asfloat(w[i++]);
    b.lconCnstSc = asfloat(w[i++]);
    b.contrastHigh = w[i++] != 0u;
    b.hconP = asfloat(w[i++]);
    b.hconX0 = asfloat(w[i++]);
    b.hconO = asfloat(w[i++]);
    b.hconS0 = asfloat(w[i++]);
    b.hconX1 = asfloat(w[i++]);
    b.hconK1 = asfloat(w[i++]);
    b.hconY1 = asfloat(w[i++]);
    b.tsS = asfloat(w[i++]);
    b.tsS1 = asfloat(w[i++]);
    b.sLp100 = asfloat(w[i++]);
    b.tsP = asfloat(w[i++]);
    b.tsM2 = asfloat(w[i++]);
    b.toe = asfloat(w[i++]);
    b.tsDsc = asfloat(w[i++]);
    b.hueContrast = w[i++] != 0u;
    b.hcR = asfloat(w[i++]);
    b.hcRangeExponent = asfloat(w[i++]);
    b.hueshiftRgb = w[i++] != 0u;
    b.hsR = asfloat(w[i++]);
    b.hsG = asfloat(w[i++]);
    b.hsB = asfloat(w[i++]);
    b.hsRExponent = asfloat(w[i++]);
    b.hsGExponent = asfloat(w[i++]);
    b.hsBExponent = asfloat(w[i++]);
    b.hueshiftCmy = w[i++] != 0u;
    b.hsC = asfloat(w[i++]);
    b.hsM = asfloat(w[i++]);
    b.hsY = asfloat(w[i++]);
    b.hsCExponent = asfloat(w[i++]);
    b.hsMExponent = asfloat(w[i++]);
    b.hsYExponent = asfloat(w[i++]);
    b.purityCompressHigh = w[i++] != 0u;
    b.ptLml = asfloat(w[i++]);
    b.ptLmlR = asfloat(w[i++]);
    b.ptLmlG = asfloat(w[i++]);
    b.ptLmlB = asfloat(w[i++]);
    b.ptLmh = asfloat(w[i++]);
    b.ptLmhR = asfloat(w[i++]);
    b.ptLmhB = asfloat(w[i++]);
    b.midPurity = w[i++] != 0u;
    b.midPurityLow = w[i++] != 0u;
    b.ptmLow = asfloat(w[i++]);
    b.ptmLowStrength = asfloat(w[i++]);
    b.ptmLowExponent = asfloat(w[i++]);
    b.midPurityHigh = w[i++] != 0u;
    b.ptmHigh = asfloat(w[i++]);
    b.ptmHighStrength = asfloat(w[i++]);
    b.ptmHighExponent = asfloat(w[i++]);
    b.p3ToXyz = odLoadMatrix(w, i);
    b.neutralCat = w[i++] != 0u;
    b.neutralToD65 = odLoadMatrix(w, i);
    b.whiteCat = w[i++] != 0u;
    b.whiteCatMatrix = odLoadMatrix(w, i);
    b.xyzToDisplay = odLoadMatrix(w, i);
    b.cwpExponent = asfloat(w[i++]);
    b.cwpNorm = asfloat(w[i++]);
    b.postBrilliance = w[i++] != 0u;
    b.brlp = asfloat(w[i++]);
    b.brlpR = asfloat(w[i++]);
    b.brlpG = asfloat(w[i++]);
    b.brlpB = asfloat(w[i++]);
    b.puritySoftclip = w[i++] != 0u;
    b.ptlC = asfloat(w[i++]);
    b.ptlM = asfloat(w[i++]);
    b.ptlY = asfloat(w[i++]);
    b.ptlCLimit = asfloat(w[i++]);
    b.ptlMLimit = asfloat(w[i++]);
    b.ptlYLimit = asfloat(w[i++]);
    b.p3Limited = w[i++] != 0u;
    b.p3ToRec2020 = odLoadMatrix(w, i);
    b.clamp = w[i++] != 0u;
    b.encode = w[i++] != 0u;
    b.encoding = w[i++];
    b.inversePower = asfloat(w[i++]);
    b.overlay = w[i++] != 0u;
    b.overlayPq = w[i++] != 0u;
    b.overlayInverseScale = asfloat(w[i++]);
    b.overlayWidth = asfloat(w[i++]);
    b.overlayHeight = asfloat(w[i++]);
    b.overlayTopRow = asfloat(w[i++]);
    return b;
}

// fmaxf(a, b) and fminf(a, b): the other operand when one is NaN.
float odFmax(float a, float b)
{
    if (ccIsNaN(a))
        return b;
    if (ccIsNaN(b))
        return a;
    return a > b ? a : b;
}

float odFmin(float a, float b)
{
    if (ccIsNaN(a))
        return b;
    if (ccIsNaN(b))
        return a;
    return a < b ? a : b;
}

bool odIsInteger(float y)
{
    return trunc(y) == y;
}

bool odIsOddInteger(float y)
{
    if (!odIsInteger(y) || abs(y) >= 16777216.0f)
        return false;
    precise float h = y * 0.5f;
    return trunc(h) != h;
}

// powf(x, y) with the C library's special cases.
float odPow(float x, float y)
{
    if (y == 0.0f || x == 1.0f)
        return 1.0f;
    if (ccIsNaN(x) || ccIsNaN(y))
        return ccNaN;
    if (x == 0.0f)
    {
        const bool odd = odIsOddInteger(y);
        if (y < 0.0f)
            return odd && asuint(x) != 0u ? -ccInfinity : ccInfinity;
        return odd ? x : 0.0f;
    }
    float sign = 1.0f;
    if (x < 0.0f)
    {
        if (!odIsInteger(y))
            return ccNaN;
        if (odIsOddInteger(y))
            sign = -1.0f;
        x = -x;
    }
    if (x == ccInfinity)
        return sign * (y > 0.0f ? ccInfinity : 0.0f);
    return sign * pow(x, y);
}

// powf(2, y).
float odExp2(float y)
{
    if (ccIsNaN(y))
        return ccNaN;
    return exp2(y);
}

float odExp(float x)
{
    if (ccIsNaN(x))
        return ccNaN;
    return exp(x);
}

float odSqrt(float x)
{
    return ccSqrt(x);
}

float odSdiv(float a, float b)
{
    if (b == 0.0f)
        return 0.0f;
    precise float q = a / b;
    return q;
}

float odSpow(float a, float b)
{
    if (a <= 0.0f)
        return a;
    return odPow(a, b);
}

// spowf(x, 2): a correctly rounded square, as powf gives.
float odSquarePositive(float a)
{
    if (a <= 0.0f)
        return a;
    precise float s = a * a;
    return s;
}

// atanf() from a minimax polynomial after reducing |x| by pi/8 and 3pi/8, to within a few ulp.
// Vulkan's atan2 is only specified to 4096 ulp and lavapipe's is 2e-5 out, which the hue windows
// carry into brilliance and the hue shifts at about 1e-3 in display light.
float odAtan(float x)
{
    const float ax = abs(x);
    precise float t = ax;
    precise float base = 0.0f;
    if (ax > asfloat(0x401A827Au)) // tan(3 pi / 8)
    {
        base = asfloat(0x3FC90FDBu); // pi / 2
        t = -1.0f / ax;
    }
    else if (ax > asfloat(0x3ED413CDu)) // tan(pi / 8)
    {
        base = asfloat(0x3F490FDBu); // pi / 4
        t = (ax - 1.0f) / (ax + 1.0f);
    }
    precise float z = t * t;
    precise float p = 8.05374449538e-2f * z - 1.38776856032e-1f;
    p = p * z + 1.99777106478e-1f;
    p = p * z - 3.33329491539e-1f;
    p = p * z;
    p = p * t;
    p = p + t;
    precise float r = base + p;
    return x < 0.0f ? -r : r;
}

// atan2f(), with C's signed-zero results; Vulkan leaves atan2(0, 0) undefined.
float odAtan2(float y, float x)
{
    if (ccIsNaN(x) || ccIsNaN(y))
        return ccNaN;
    const bool xNegative = (asuint(x) & 0x80000000u) != 0u;
    if (y == 0.0f)
    {
        if (xNegative)
            return (asuint(y) & 0x80000000u) != 0u ? -kODPi : kODPi;
        return y;
    }
    if (x == 0.0f)
        return y > 0.0f ? asfloat(0x3FC90FDBu) : asfloat(0xBFC90FDBu);
    precise float q = y / x;
    precise float a = odAtan(q);
    if (x < 0.0f)
        a = y < 0.0f ? a - kODPi : a + kODPi;
    return a;
}

// fmodf(a, 2 pi) for |a| < 4 pi, where one subtraction of 2 pi is exact (Sterbenz); Vulkan's
// fmod is not. Every hue the render wraps is in that range.
float odWrapTwoPi(float a)
{
    if (ccIsNaN(a))
        return a;
    precise float r = a;
    if (r >= kODTwoPi)
        r = r - kODTwoPi;
    else if (r <= -kODTwoPi)
        r = r + kODTwoPi;
    return r;
}

float odHypot2(float x, float y)
{
    precise float xx = x * x;
    precise float yy = y * y;
    precise float s = xx + yy;
    return odSqrt(odFmax(0.0f, s));
}

float odClampUnit(float x)
{
    return odFmin(odFmax(x, 0.0f), 1.0f);
}

float odHueOffset(float h, float o)
{
    precise float t = h - o;
    t = t + kODPi;
    precise float r = odWrapTwoPi(t) - kODPi;
    return r;
}

float odGaussWindow(float x, float w)
{
    precise float t = -x * x;
    t = t / w;
    return odExp(t);
}

float odCompressHyperbolicPower(float x, float s, float p)
{
    precise float d = x + s;
    precise float q = x / d;
    return odSpow(q, p);
}

float odCompressToeQuadratic(float x, float toe)
{
    if (toe == 0.0f)
        return x;
    precise float d = x + toe;
    precise float r = odSquarePositive(x) / d;
    return r;
}

float odCompressToeCubic(float x, float m, float w, float mw)
{
    if (m == 1.0f)
        return x;
    precise float x2 = x * x;
    precise float n = x2 + mw;
    n = x * n;
    precise float d = x2 + w;
    precise float r = n / d;
    return r;
}

float odContrastHigh(ODBaked b, float x)
{
    if (x < b.hconX0 || b.hconP == 1.0f)
        return x;
    if (x > b.hconX1)
    {
        precise float t = x - b.hconX1;
        t = b.hconK1 * t;
        t = t + b.hconY1;
        return t;
    }
    precise float t = b.hconS0 * odPow(x, b.hconP);
    t = t + b.hconO;
    return t;
}

float odSoftplus(float x, float s, float limit)
{
    if (x > limit || s < kODSoftclipMinimum)
        return x;
    precise float q = x / s;
    precise float t = 1.0f + odExp(q);
    precise float r = s * ccLog(odFmax(0.0f, t));
    return r;
}

float odLinearize(ODBaked b, float x)
{
    if (b.inLogC4)
    {
        if (x < kODLogC4Cut)
        {
            precise float r = x * kODLogC4Slope;
            r = r + kODLogC4Cut;
            return r;
        }
        precise float t = x - kODLogC4A;
        t = 14.0f * t;
        t = t / kODLogC4B;
        t = t + 6.0f;
        precise float r = odExp2(t) - 64.0f;
        r = r / kODLogC4C;
        return r;
    }
    return ccDecode(b.inCurve, x);
}

float3 odDisplayGamutWhitepoint(ODBaked b, float3 rgb, float tsn)
{
    const float3 xyz = ccApplyMatrix(b.p3ToXyz, rgb);
    const float cwpF = odPow(tsn, b.cwpExponent);
    const float3 neutral = b.neutralCat ? ccApplyMatrix(b.neutralToD65, xyz) : xyz;
    const float3 white = b.whiteCat ? ccApplyMatrix(b.whiteCatMatrix, xyz) : xyz;
    precise float complement = 1.0f - cwpF;
    precise float3 mixed = white * cwpF;
    precise float3 neutralPart = neutral * complement;
    mixed = mixed + neutralPart;
    const float3 display = ccApplyMatrix(b.xyzToDisplay, mixed);
    precise float norm = b.cwpNorm * cwpF;
    norm = norm + 1.0f;
    norm = norm - cwpF;
    precise float3 r = display * norm;
    return r;
}

float3 odEncode(ODBaked b, float3 rgb)
{
    if (!b.encode)
        return rgb;
    if (b.encoding == kDisplayPower)
        return ccEncodeDisplayPower(rgb, b.inversePower);
    return ccEncodeDisplay(b.encoding, rgb, 1.0f);
}

// OpenDRT::render(): xy is the pixel at the baked render scale, y counted upwards from the bottom
// row; only the tonescale overlay reads it.
float3 odRender(ODBaked b, float3 input, int2 xy)
{
    const bool crv = b.overlay;
    precise float3 rgb = input;

    precise float crvTsn = 0.0f;
    precise float posY = 0.0f;
    if (crv)
    {
        precise float posX = float(xy.x) * b.overlayInverseScale;
        precise float sy = float(xy.y) * b.overlayInverseScale;
        posY = b.overlayTopRow - sy;
        precise float u = posX / b.overlayWidth;
        crvTsn = ccDecode(kCurveFilmlightTLog, u);
    }

    if (!b.inLinear)
        rgb = float3(odLinearize(b, rgb.x), odLinearize(b, rgb.y), odLinearize(b, rgb.z));
    rgb = ccApplyMatrix(b.inToP3, rgb);

    precise float satL = ccRowDot(b.rsW, rgb);
    precise float3 satPart = float3(satL * b.renderSpaceStrength);
    precise float3 keepPart = rgb * b.renderSpaceComplement;
    rgb = satPart + keepPart;

    rgb = rgb + b.offset;
    if (crv)
        crvTsn = crvTsn + b.offset;

    precise float sumSq = rgb.x * rgb.x;
    sumSq = sumSq + rgb.y * rgb.y;
    sumSq = sumSq + rgb.z * rgb.z;
    precise float tsn = odSqrt(odFmax(0.0f, sumSq)) / kODSqrt3;

    rgb = float3(odSdiv(rgb.x, tsn), odSdiv(rgb.y, tsn), odSdiv(rgb.z, tsn));

    precise float oppX = rgb.x - rgb.z;
    precise float oppY = rgb.x + rgb.z;
    oppY = oppY * 0.5f;
    oppY = rgb.y - oppY;
    precise float achD = odHypot2(oppX, oppY) * 0.5f;
    achD = 1.25f * odCompressToeQuadratic(achD, 0.25f);

    precise float hueSum = odAtan2(oppX, oppY) + kODPi;
    hueSum = hueSum + kODHueRotation;
    const float hue = odWrapTwoPi(hueSum);

    const float3 haRgb = float3(
        odGaussWindow(odHueOffset(hue, asfloat(0x3DCCCCCDu)), asfloat(0x3F28F5C3u)),
        odGaussWindow(odHueOffset(hue, asfloat(0x4089999Au)), asfloat(0x3F28F5C3u)),
        odGaussWindow(odHueOffset(hue, asfloat(0x40133333u)), asfloat(0x3F28F5C3u)));
    const float3 haRgbHs = float3(
        odGaussWindow(odHueOffset(hue, asfloat(0xBECCCCCDu)), asfloat(0x3F28F5C3u)),
        haRgb.y,
        odGaussWindow(odHueOffset(hue, asfloat(0x40200000u)), asfloat(0x3F28F5C3u)));
    const float3 haCmy = float3(
        odGaussWindow(odHueOffset(hue, asfloat(0x40533333u)), 0.5f),
        odGaussWindow(odHueOffset(hue, asfloat(0x3FA66666u)), 0.5f),
        odGaussWindow(odHueOffset(hue, asfloat(0xBF933333u)), 0.5f));

    if (b.brilliance)
    {
        precise float q = tsn / (tsn + 1.0f);
        const float brlTsf = odPow(q, b.brlRangeExponent);
        precise float m = b.brl + b.brlR * haRgb.x;
        m = m + b.brlG * haRgb.y;
        m = m + b.brlB * haRgb.z;
        precise float brlExf = m * odPow(achD, b.brlStrengthExponent);
        precise float f = brlExf < 0.0f ? brlTsf : 1.0f - brlTsf;
        f = brlExf * f;
        tsn = tsn * odExp2(f);
    }

    if (b.contrastLow)
    {
        tsn = tsn * b.lconCnstSc;
        tsn = odCompressToeCubic(tsn, b.lconM, b.lconW, b.lconMW);
        if (crv)
        {
            precise float c = crvTsn * b.lconCnstSc;
            crvTsn = odCompressToeCubic(c, b.lconM, b.lconW, b.lconMW);
        }
    }

    if (b.contrastHigh)
    {
        tsn = odContrastHigh(b, tsn);
        if (crv)
            crvTsn = odContrastHigh(b, crvTsn);
    }

    const float tsnPt = odCompressHyperbolicPower(tsn, b.tsS1, b.tsP);
    const float tsnConst = odCompressHyperbolicPower(tsn, b.sLp100, b.tsP);
    tsn = odCompressHyperbolicPower(tsn, b.tsS, b.tsP);

    float crvTsnConst = 0.0f;
    if (crv)
    {
        crvTsnConst = odCompressHyperbolicPower(crvTsn, b.sLp100, b.tsP);
        crvTsn = odCompressHyperbolicPower(crvTsn, b.tsS, b.tsP);
    }

    if (b.hueContrast)
    {
        precise float hcTs = 1.0f - tsnConst;
        precise float hcC = hcTs * (1.0f - achD);
        hcC = hcC + achD * (1.0f - hcTs);
        hcC = hcC * (achD * haRgb.x);
        hcTs = odPow(hcTs, b.hcRangeExponent);
        precise float t = 2.0f * hcC;
        t = t * hcTs;
        t = hcC - t;
        precise float hcF = b.hcR * t + 1.0f;
        rgb.y = rgb.y * hcF;
        rgb.z = rgb.z * hcF;
    }

    if (b.hueshiftRgb)
    {
        precise float3 hs = float3(
            (haRgbHs.x * achD) * odPow(tsnPt, b.hsRExponent),
            (haRgbHs.y * achD) * odPow(tsnPt, b.hsGExponent),
            (haRgbHs.z * achD) * odPow(tsnPt, b.hsBExponent));
        precise float3 f = float3(hs.x * b.hsR, hs.y * -b.hsG, hs.z * -b.hsB);
        rgb.x = rgb.x + (f.z - f.y);
        rgb.y = rgb.y + (f.x - f.z);
        rgb.z = rgb.z + (f.y - f.x);
    }

    if (b.hueshiftCmy)
    {
        precise float tsnPtComplement = 1.0f - tsnPt;
        precise float3 hs = float3(
            (haCmy.x * achD) * odPow(tsnPtComplement, b.hsCExponent),
            (haCmy.y * achD) * odPow(tsnPtComplement, b.hsMExponent),
            (haCmy.z * achD) * odPow(tsnPtComplement, b.hsYExponent));
        precise float3 f = float3(hs.x * -b.hsC, hs.y * b.hsM, hs.z * b.hsY);
        rgb.x = rgb.x + (f.z - f.y);
        rgb.y = rgb.y + (f.x - f.z);
        rgb.z = rgb.z + (f.y - f.x);
    }

    precise float ptf = 1.0f;
    if (b.purityCompressHigh)
    {
        precise float l = b.ptLml + b.ptLmlR * haRgbHs.x;
        l = l + b.ptLmlG * haRgbHs.y;
        l = l + b.ptLmlB * haRgbHs.z;
        precise float ptLmlP = 4.0f * (1.0f - tsnPt);
        ptLmlP = ptLmlP * l;
        ptLmlP = 1.0f + ptLmlP;
        ptf = 1.0f - odPow(tsnPt, ptLmlP);

        precise float h = b.ptLmhR * haRgbHs.x;
        h = h + b.ptLmhB * haRgbHs.z;
        h = 1.0f - achD * h;
        precise float ptLmhP = h * (1.0f - b.ptLmh * achD);
        ptf = odPow(ptf, ptLmhP);
    }

    if (b.midPurity)
    {
        precise float ptmLowF = 1.0f;
        if (b.midPurityLow)
        {
            precise float e = -2.0f * achD;
            e = e * achD;
            e = e / b.ptmLowStrength;
            precise float t = b.ptmLow * odExp(e);
            t = t * odPow(1.0f - tsnConst, b.ptmLowExponent);
            ptmLowF = 1.0f + t;
        }
        precise float ptmHighF = 1.0f;
        if (b.midPurityHigh)
        {
            precise float e = -2.0f * achD;
            e = e * achD;
            e = e / b.ptmHighStrength;
            precise float t = b.ptmHigh * odExp(e);
            t = t * odPow(tsnPt, b.ptmHighExponent);
            ptmHighF = 1.0f + t;
        }
        ptf = ptf * (ptmLowF * ptmHighF);
    }

    rgb = rgb * ptf;
    rgb = rgb + 1.0f;
    rgb = rgb - ptf;

    satL = ccRowDot(b.rsW, rgb);
    precise float3 inv = float3(satL * b.renderSpaceStrength) - rgb;
    rgb = inv / b.renderSpaceStrengthMinusOne;

    rgb = odDisplayGamutWhitepoint(b, rgb, tsnConst);

    if (b.postBrilliance)
    {
        precise float py = rgb.x + rgb.z;
        py = py * 0.5f;
        py = rgb.y - py;
        precise float brlpAchD = odHypot2(rgb.x - rgb.z, py) * 0.25f;
        precise float sq = brlpAchD * brlpAchD;
        brlpAchD = sq / (brlpAchD + asfloat(0x3DCCCCCDu));
        brlpAchD = asfloat(0x3F8CCCCDu) * brlpAchD;
        precise float3 ha = achD * haRgb;
        precise float m = b.brlp + b.brlpR * ha.x;
        m = m + b.brlpG * ha.y;
        m = m + b.brlpB * ha.z;
        precise float e = m * brlpAchD;
        e = e * tsn;
        rgb = rgb * odExp2(e);
    }

    if (b.puritySoftclip)
        rgb = float3(odSoftplus(rgb.x, b.ptlC, b.ptlCLimit), odSoftplus(rgb.y, b.ptlM, b.ptlMLimit), odSoftplus(rgb.z, b.ptlY, b.ptlYLimit));

    tsn = tsn * b.tsM2;
    tsn = odCompressToeQuadratic(tsn, b.toe);
    tsn = tsn * b.tsDsc;

    float3 crvRgb = float3(crvTsn);
    if (crv)
    {
        crvTsn = crvTsn * b.tsM2;
        crvTsn = odCompressToeQuadratic(crvTsn, b.toe);
        crvTsn = crvTsn * b.tsDsc;
        // PQ's display scale puts 1.0 at 10000 nits; the overlay plots 1.0 at 1000.
        if (b.overlayPq)
            crvTsn = crvTsn * 10.0f;
        crvRgb = odDisplayGamutWhitepoint(b, float3(crvTsn), crvTsnConst);
    }

    rgb = rgb * tsn;

    if (b.p3Limited)
    {
        rgb = float3(odFmax(rgb.x, 0.0f), odFmax(rgb.y, 0.0f), odFmax(rgb.z, 0.0f));
        rgb = ccApplyMatrix(b.p3ToRec2020, rgb);
    }

    if (b.clamp)
        rgb = float3(odClampUnit(rgb.x), odClampUnit(rgb.y), odClampUnit(rgb.z));

    rgb = odEncode(b, rgb);

    if (crv)
    {
        crvRgb = odEncode(b, crvRgb);
        precise float base = b.overlayHeight - posY;
        [ForceUnroll]
        for (int c = 0; c < 3; ++c)
        {
            precise float dst = crvRgb[c] * b.overlayHeight;
            dst = base - dst;
            precise float e = -dst * dst;
            e = e * kODOverlayWidth;
            dst = odClampUnit(odExp(e));
            precise float keep = rgb[c] * (1.0f - dst);
            rgb[c] = keep + dst;
        }
    }
    return rgb;
}
