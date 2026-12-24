/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#include "IccTestProfiles.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include <lcms2.h>

namespace IccTestProfiles {

namespace {

    const double kGamma = 2.2;
    // How far the printer's primaries are pulled toward grey; 1 would reach sRGB-sized saturation.
    const double kPrimaryKeep = 0.8;
    // Share of the common ink that moves to the black channel in the CMYK model.
    const double kBlackGeneration = 0.8;
    const int kRgbGridA2B = 33;
    const int kRgbGridB2A = 65;
    const int kCmykGridA2B = 17;

    struct Vec3 {
        double v[3];
    };

    struct Mat3 {
        double m[3][3];
    };

    Vec3 mul(const Mat3& a, const Vec3& x)
    {
        Vec3 r;
        for (int i = 0; i < 3; ++i) {
            r.v[i] = a.m[i][0] * x.v[0] + a.m[i][1] * x.v[1] + a.m[i][2] * x.v[2];
        }
        return r;
    }

    Mat3 invert(const Mat3& a)
    {
        const double (*m)[3] = a.m;
        const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
        const double c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2];
        const double c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
        const double det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
        Mat3 r;
        r.m[0][0] = c00 / det;
        r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
        r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
        r.m[1][0] = c01 / det;
        r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
        r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
        r.m[2][0] = c02 / det;
        r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
        r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
        return r;
    }

    double clamp01(double x)
    {
        return std::min(1.0, std::max(0.0, x));
    }

    Vec3 labToXyz(double L, double a, double b)
    {
        cmsCIELab lab = { L, a, b };
        cmsCIEXYZ xyz;
        cmsLab2XYZ(cmsD50_XYZ(), &xyz, &lab);
        Vec3 r = { { xyz.X, xyz.Y, xyz.Z } };
        return r;
    }

    Lab xyzToLab(const Vec3& x)
    {
        cmsCIEXYZ xyz = { x.v[0], x.v[1], x.v[2] };
        cmsCIELab lab;
        cmsXYZ2Lab(cmsD50_XYZ(), &lab, &xyz);
        Lab r = { lab.L, lab.a, lab.b };
        return r;
    }

    // The device model: ink density follows a power law and the primaries add in XYZ on top of
    // the darkest ink, so the forward and inverse maps are closed forms.
    struct PrinterModel {
        Vec3 white;
        Vec3 black;
        Vec3 d50;
        Mat3 primaries;
        Mat3 primariesInverse;
        Vec3 perceptualBlack;

        PrinterModel()
        {
            white = labToXyz(95., 0., 4.);
            black = labToXyz(17., 0., 1.);
            const cmsCIEXYZ* wp = cmsD50_XYZ();
            d50.v[0] = wp->X;
            d50.v[1] = wp->Y;
            d50.v[2] = wp->Z;
            perceptualBlack = labToXyz(3.1, 0., 0.);

            const double srgbD50[3][3] = {
                { 0.4360747, 0.3850649, 0.1430804 },
                { 0.2225045, 0.7168786, 0.0606169 },
                { 0.0139322, 0.0971045, 0.7141733 },
            };
            for (int i = 0; i < 3; ++i) {
                const double range = white.v[i] - black.v[i];
                const double rowSum = srgbD50[i][0] + srgbD50[i][1] + srgbD50[i][2];
                for (int j = 0; j < 3; ++j) {
                    const double scaled = srgbD50[i][j] / rowSum * range;
                    primaries.m[i][j] = kPrimaryKeep * scaled + (1. - kPrimaryKeep) * range / 3.;
                }
            }
            primariesInverse = invert(primaries);
        }

        Vec3 rgbToAbsXyz(const Vec3& rgb) const
        {
            Vec3 lin;
            for (int i = 0; i < 3; ++i) {
                lin.v[i] = std::pow(clamp01(rgb.v[i]), kGamma);
            }
            Vec3 x = mul(primaries, lin);
            for (int i = 0; i < 3; ++i) {
                x.v[i] += black.v[i];
            }
            return x;
        }

        // Out-of-gamut colours land on the nearest reachable value per ink channel.
        Vec3 absXyzToRgb(const Vec3& xyz) const
        {
            Vec3 d;
            for (int i = 0; i < 3; ++i) {
                d.v[i] = xyz.v[i] - black.v[i];
            }
            const Vec3 lin = mul(primariesInverse, d);
            Vec3 rgb;
            for (int i = 0; i < 3; ++i) {
                rgb.v[i] = std::pow(clamp01(lin.v[i]), 1. / kGamma);
            }
            return rgb;
        }

        Vec3 absToRelative(const Vec3& x) const
        {
            Vec3 r;
            for (int i = 0; i < 3; ++i) {
                r.v[i] = x.v[i] * d50.v[i] / white.v[i];
            }
            return r;
        }

        Vec3 relativeToAbs(const Vec3& x) const
        {
            Vec3 r;
            for (int i = 0; i < 3; ++i) {
                r.v[i] = x.v[i] * white.v[i] / d50.v[i];
            }
            return r;
        }

        // Perceptual maps the relative black onto the reference medium's black, linearly in XYZ.
        double bpcScale(int i) const
        {
            const double blackRel = black.v[i] * d50.v[i] / white.v[i];
            return (d50.v[i] - perceptualBlack.v[i]) / (d50.v[i] - blackRel);
        }

        Vec3 relativeToPerceptual(const Vec3& x) const
        {
            Vec3 r;
            for (int i = 0; i < 3; ++i) {
                const double blackRel = black.v[i] * d50.v[i] / white.v[i];
                r.v[i] = (x.v[i] - blackRel) * bpcScale(i) + perceptualBlack.v[i];
            }
            return r;
        }

        Vec3 perceptualToRelative(const Vec3& x) const
        {
            Vec3 r;
            for (int i = 0; i < 3; ++i) {
                const double blackRel = black.v[i] * d50.v[i] / white.v[i];
                r.v[i] = (x.v[i] - perceptualBlack.v[i]) / bpcScale(i) + blackRel;
            }
            return r;
        }

        // What the PCS of table 0 (perceptual) or 1 (relative colorimetric) holds for an absolute XYZ.
        Vec3 absToPcs(const Vec3& x, int intent) const
        {
            const Vec3 rel = absToRelative(x);
            return intent == 0 ? relativeToPerceptual(rel) : rel;
        }

        Vec3 pcsToAbs(const Vec3& x, int intent) const
        {
            return relativeToAbs(intent == 0 ? perceptualToRelative(x) : x);
        }
    };

    const PrinterModel& model()
    {
        static const PrinterModel m;
        return m;
    }

    // Lab as an ICC v4 table stores it, scaled to 0-1.
    void encodeLab(const Vec3& xyz, cmsFloat32Number out[])
    {
        const Lab lab = xyzToLab(xyz);
        out[0] = static_cast<cmsFloat32Number>(clamp01(lab.L / 100.));
        out[1] = static_cast<cmsFloat32Number>(clamp01((lab.a + 128.) / 255.));
        out[2] = static_cast<cmsFloat32Number>(clamp01((lab.b + 128.) / 255.));
    }

    Vec3 decodeLab(const cmsFloat32Number in[])
    {
        return labToXyz(in[0] * 100., in[1] * 255. - 128., in[2] * 255. - 128.);
    }

    struct TableCargo {
        int intent;
    };

    int rgbToPcsSampler(const cmsFloat32Number in[], cmsFloat32Number out[], void* cargo)
    {
        const PrinterModel& m = model();
        const int intent = static_cast<TableCargo*>(cargo)->intent;
        const Vec3 rgb = { { in[0], in[1], in[2] } };
        encodeLab(m.absToPcs(m.rgbToAbsXyz(rgb), intent), out);
        return 1;
    }

    int pcsToRgbSampler(const cmsFloat32Number in[], cmsFloat32Number out[], void* cargo)
    {
        const PrinterModel& m = model();
        const int intent = static_cast<TableCargo*>(cargo)->intent;
        const Vec3 rgb = m.absXyzToRgb(m.pcsToAbs(decodeLab(in), intent));
        for (int i = 0; i < 3; ++i) {
            out[i] = static_cast<cmsFloat32Number>(rgb.v[i]);
        }
        return 1;
    }

    int cmykToPcsSampler(const cmsFloat32Number in[], cmsFloat32Number out[], void* cargo)
    {
        const PrinterModel& m = model();
        const int intent = static_cast<TableCargo*>(cargo)->intent;
        const double k = in[3];
        const Vec3 rgb = { { (1. - in[0]) * (1. - k), (1. - in[1]) * (1. - k), (1. - in[2]) * (1. - k) } };
        encodeLab(m.absToPcs(m.rgbToAbsXyz(rgb), intent), out);
        return 1;
    }

    int pcsToCmykSampler(const cmsFloat32Number in[], cmsFloat32Number out[], void* cargo)
    {
        const PrinterModel& m = model();
        const int intent = static_cast<TableCargo*>(cargo)->intent;
        const Vec3 rgb = m.absXyzToRgb(m.pcsToAbs(decodeLab(in), intent));
        const double c = 1. - rgb.v[0];
        const double mg = 1. - rgb.v[1];
        const double y = 1. - rgb.v[2];
        const double k = kBlackGeneration * std::min(c, std::min(mg, y));
        const double keep = 1. - k;
        out[0] = static_cast<cmsFloat32Number>(clamp01((c - k) / keep));
        out[1] = static_cast<cmsFloat32Number>(clamp01((mg - k) / keep));
        out[2] = static_cast<cmsFloat32Number>(clamp01((y - k) / keep));
        out[3] = static_cast<cmsFloat32Number>(k);
        return 1;
    }

    void check(bool ok, const char* what)
    {
        if (!ok) {
            throw std::runtime_error(std::string("IccTestProfiles: ") + what);
        }
    }

    struct SampleCargo {
        cmsSAMPLERFLOAT sampler;
        TableCargo table;
        cmsUInt32Number inputs;
        cmsUInt32Number outputs;
    };

    // lcms2 refuses to save a float CLUT, so the analytic model is sampled onto a 16-bit one.
    int sample16(const cmsUInt16Number in[], cmsUInt16Number out[], void* cargo)
    {
        SampleCargo* c = static_cast<SampleCargo*>(cargo);
        cmsFloat32Number fin[4];
        cmsFloat32Number fout[4];
        for (cmsUInt32Number i = 0; i < c->inputs; ++i) {
            fin[i] = static_cast<cmsFloat32Number>(in[i]) / 65535.f;
        }
        if (c->sampler(fin, fout, &c->table) == 0) {
            return 0;
        }
        for (cmsUInt32Number i = 0; i < c->outputs; ++i) {
            out[i] = static_cast<cmsUInt16Number>(std::lround(clamp01(fout[i]) * 65535.));
        }
        return 1;
    }

    void writeTable(cmsHPROFILE profile, cmsTagSignature tag, cmsUInt32Number inputs, cmsUInt32Number outputs, cmsUInt32Number grid, cmsSAMPLERFLOAT sampler, int intent)
    {
        cmsPipeline* lut = cmsPipelineAlloc(nullptr, inputs, outputs);
        check(lut != nullptr, "pipeline allocation");
        cmsStage* inputCurves = cmsStageAllocToneCurves(nullptr, inputs, nullptr);
        check(inputCurves != nullptr, "input curves allocation");
        check(cmsPipelineInsertStage(lut, cmsAT_END, inputCurves) != 0, "input curves insert");
        cmsStage* clut = cmsStageAllocCLut16bit(nullptr, grid, inputs, outputs, nullptr);
        check(clut != nullptr, "CLUT allocation");
        SampleCargo cargo = { sampler, { intent }, inputs, outputs };
        check(cmsStageSampleCLut16bit(clut, sample16, &cargo, 0) != 0, "CLUT sampling");
        check(cmsPipelineInsertStage(lut, cmsAT_END, clut) != 0, "CLUT insert");
        cmsStage* curves = cmsStageAllocToneCurves(nullptr, outputs, nullptr);
        check(curves != nullptr, "output curves allocation");
        check(cmsPipelineInsertStage(lut, cmsAT_END, curves) != 0, "output curves insert");
        const cmsBool written = cmsWriteTag(profile, tag, lut);
        cmsPipelineFree(lut);
        check(written != 0, "table write");
    }

    void writeDescription(cmsHPROFILE profile, const char* text)
    {
        cmsMLU* mlu = cmsMLUalloc(nullptr, 1);
        check(mlu != nullptr, "description allocation");
        cmsMLUsetASCII(mlu, "en", "US", text);
        const cmsBool written = cmsWriteTag(profile, cmsSigProfileDescriptionTag, mlu);
        cmsMLUfree(mlu);
        check(written != 0, "description write");
    }

    void writePaperWhite(cmsHPROFILE profile)
    {
        const PrinterModel& m = model();
        const cmsCIEXYZ paper = { m.white.v[0], m.white.v[1], m.white.v[2] };
        check(cmsWriteTag(profile, cmsSigMediaWhitePointTag, &paper) != 0, "media white write");
    }

    void writePrinterTables(cmsHPROFILE profile, bool cmyk)
    {
        writePaperWhite(profile);
        for (int intent = 0; intent < 2; ++intent) {
            const cmsTagSignature a2b = intent == 0 ? cmsSigAToB0Tag : cmsSigAToB1Tag;
            const cmsTagSignature b2a = intent == 0 ? cmsSigBToA0Tag : cmsSigBToA1Tag;
            if (cmyk) {
                writeTable(profile, a2b, 4, 3, kCmykGridA2B, cmykToPcsSampler, intent);
                writeTable(profile, b2a, 3, 4, kRgbGridB2A, pcsToCmykSampler, intent);
            } else {
                writeTable(profile, a2b, 3, 3, kRgbGridA2B, rgbToPcsSampler, intent);
                writeTable(profile, b2a, 3, 3, kRgbGridB2A, pcsToRgbSampler, intent);
            }
        }
    }

    // lcms2 stamps the creation time; a fixed date keeps the bytes identical between runs. The
    // profile ID is left zero, which lcms2 does for a profile it was not asked to hash.
    Bytes save(cmsHPROFILE profile)
    {
        cmsUInt32Number size = 0;
        check(cmsSaveProfileToMem(profile, nullptr, &size) != 0, "profile size query");
        Bytes bytes(size);
        check(cmsSaveProfileToMem(profile, bytes.data(), &size) != 0, "profile save");
        cmsCloseProfile(profile);
        check(bytes.size() >= 128, "profile header");
        const unsigned char date[12] = { 0x07, 0xD0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0 };
        std::memcpy(bytes.data() + 24, date, sizeof(date));
        return bytes;
    }

    cmsHPROFILE newPrinterProfile(cmsColorSpaceSignature space, const char* description)
    {
        cmsHPROFILE p = cmsCreateProfilePlaceholder(nullptr);
        check(p != nullptr, "profile allocation");
        cmsSetProfileVersion(p, 4.3);
        cmsSetDeviceClass(p, cmsSigOutputClass);
        cmsSetColorSpace(p, space);
        cmsSetPCS(p, cmsSigLabData);
        cmsSetHeaderRenderingIntent(p, INTENT_PERCEPTUAL);
        writeDescription(p, description);
        return p;
    }

    cmsHPROFILE newMatrixProfile(const cmsCIExyY& white, const cmsCIExyYTRIPLE& primaries, cmsToneCurve* curve)
    {
        cmsToneCurve* curves[3] = { curve, curve, curve };
        cmsHPROFILE p = cmsCreateRGBProfile(&white, &primaries, curves);
        check(p != nullptr, "RGB profile allocation");
        return p;
    }

    cmsHPROFILE newMonitorProfile(const char* description)
    {
        const cmsCIExyY d65 = { 0.3127, 0.3290, 1.0 };
        const cmsCIExyYTRIPLE primaries = { { 0.680, 0.320, 1.0 }, { 0.265, 0.690, 1.0 }, { 0.150, 0.060, 1.0 } };
        const cmsFloat64Number srgbCurve[5] = { 2.4, 1. / 1.055, 0.055 / 1.055, 1. / 12.92, 0.04045 };
        cmsToneCurve* curve = cmsBuildParametricToneCurve(nullptr, 4, srgbCurve);
        check(curve != nullptr, "tone curve");
        cmsHPROFILE p = newMatrixProfile(d65, primaries, curve);
        cmsFreeToneCurve(curve);
        cmsSetDeviceClass(p, cmsSigDisplayClass);
        writeDescription(p, description);
        return p;
    }

} // namespace

Bytes
monitorRgb()
{
    return save(newMonitorProfile("Test monitor RGB"));
}

Bytes
printerRgbLut()
{
    cmsHPROFILE p = newPrinterProfile(cmsSigRgbData, "Test printer RGB");
    writePrinterTables(p, false);
    return save(p);
}

Bytes
hybridRgb()
{
    const cmsCIExyY d50 = { 0.3457, 0.3585, 1.0 };
    const cmsCIExyYTRIPLE primaries = { { 0.7347, 0.2653, 1.0 }, { 0.1596, 0.8404, 1.0 }, { 0.0366, 0.0001, 1.0 } };
    cmsToneCurve* curve = cmsBuildGamma(nullptr, 1.0);
    check(curve != nullptr, "tone curve");
    cmsHPROFILE p = newMatrixProfile(d50, primaries, curve);
    cmsFreeToneCurve(curve);
    cmsSetDeviceClass(p, cmsSigOutputClass);
    cmsSetPCS(p, cmsSigLabData);
    writeDescription(p, "Test hybrid RGB");
    writePrinterTables(p, false);
    return save(p);
}

Bytes
cmykOutput()
{
    cmsHPROFILE p = newPrinterProfile(cmsSigCmykData, "Test printer CMYK");
    writePrinterTables(p, true);
    return save(p);
}

Bytes
monitorWithDescription(std::size_t length)
{
    return save(newMonitorProfile(std::string(length, 'x').c_str()));
}

Bytes
matrixWithPcsToDevice()
{
    cmsHPROFILE p = newMonitorProfile("Test matrix with B2A0");
    cmsSetPCS(p, cmsSigLabData);
    writeTable(p, cmsSigBToA0Tag, 3, 3, kCmykGridA2B, pcsToRgbSampler, 0);
    return save(p);
}

Bytes
matrixWithFloatTable()
{
    cmsHPROFILE p = newMonitorProfile("Test matrix with D2B0");
    const cmsFloat64Number swap[9] = { 0., 1., 0., 1., 0., 0., 0., 0., 1. };
    cmsPipeline* pipeline = cmsPipelineAlloc(nullptr, 3, 3);
    check(pipeline != nullptr, "pipeline allocation");
    cmsStage* matrix = cmsStageAllocMatrix(nullptr, 3, 3, swap, nullptr);
    check(matrix != nullptr, "matrix allocation");
    check(cmsPipelineInsertStage(pipeline, cmsAT_END, matrix) != 0, "matrix insert");
    const cmsBool written = cmsWriteTag(p, cmsSigDToB0Tag, pipeline);
    cmsPipelineFree(pipeline);
    check(written != 0, "floating-point table write");
    return save(p);
}

Bytes
displayLutVersion2()
{
    cmsHPROFILE p = newPrinterProfile(cmsSigRgbData, "Test display LUT");
    cmsSetProfileVersion(p, 2.4);
    cmsSetDeviceClass(p, cmsSigDisplayClass);
    writePrinterTables(p, false);
    const cmsCIEXYZ d65 = { 0.9505, 1., 1.0891 };
    check(cmsWriteTag(p, cmsSigMediaWhitePointTag, &d65) != 0, "media white write");
    return save(p);
}

Bytes
outputMatrixVersion2()
{
    const cmsCIExyY d50 = { 0.3457, 0.3585, 1.0 };
    const cmsCIExyYTRIPLE primaries = { { 0.64, 0.33, 1.0 }, { 0.21, 0.71, 1.0 }, { 0.15, 0.06, 1.0 } };
    cmsToneCurve* curve = cmsBuildGamma(nullptr, kGamma);
    check(curve != nullptr, "tone curve");
    cmsHPROFILE p = newMatrixProfile(d50, primaries, curve);
    cmsFreeToneCurve(curve);
    cmsSetProfileVersion(p, 2.4);
    cmsSetDeviceClass(p, cmsSigOutputClass);
    writeDescription(p, "Test output matrix");
    writePaperWhite(p);
    return save(p);
}

Bytes
printerPerceptualOnly()
{
    cmsHPROFILE p = newPrinterProfile(cmsSigRgbData, "Test printer perceptual");
    writePaperWhite(p);
    writeTable(p, cmsSigAToB0Tag, 3, 3, kRgbGridA2B, rgbToPcsSampler, 0);
    writeTable(p, cmsSigBToA0Tag, 3, 3, kRgbGridB2A, pcsToRgbSampler, 0);
    return save(p);
}

Bytes
cmykWithoutPcsToDevice()
{
    cmsHPROFILE p = newPrinterProfile(cmsSigCmykData, "Test CMYK one way");
    writePaperWhite(p);
    writeTable(p, cmsSigAToB0Tag, 4, 3, kCmykGridA2B, cmykToPcsSampler, 0);
    writeTable(p, cmsSigAToB1Tag, 4, 3, kCmykGridA2B, cmykToPcsSampler, 1);
    return save(p);
}

Bytes
grey()
{
    const cmsCIExyY d50 = { 0.3457, 0.3585, 1.0 };
    cmsToneCurve* curve = cmsBuildGamma(nullptr, 2.2);
    check(curve != nullptr, "tone curve");
    cmsHPROFILE p = cmsCreateGrayProfile(&d50, curve);
    cmsFreeToneCurve(curve);
    check(p != nullptr, "grey profile allocation");
    writeDescription(p, "Test grey");
    return save(p);
}

Lab
printerModelRgbToLab(double r, double g, double b)
{
    const Vec3 rgb = { { r, g, b } };
    return xyzToLab(model().rgbToAbsXyz(rgb));
}

Lab
printerPaperWhite()
{
    return printerModelRgbToLab(1., 1., 1.);
}

Lab
printerBlack()
{
    return printerModelRgbToLab(0., 0., 0.);
}

} // namespace IccTestProfiles
