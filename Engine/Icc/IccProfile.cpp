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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "IccProfile.h"

#include <array>
#include <cmath>
#include <cstring>

#include <lcms2.h>

#include <QCryptographicHash>
#include <QFile>

// Defined in the generated IccBuiltinData.cpp.
extern const unsigned char natronIccSRGB[];
extern const unsigned long natronIccSRGBSize;
extern const unsigned char natronIccAdobeRgb[];
extern const unsigned long natronIccAdobeRgbSize;
extern const unsigned char natronIccDisplayP3[];
extern const unsigned long natronIccDisplayP3Size;

NATRON_NAMESPACE_ENTER

namespace {

// Profiles in the wild reach a few tens of MB (large CMYK tables); anything past this is not a
// profile worth reading.
const qint64 kMaxProfileBytes = 256 * 1024 * 1024;
const unsigned kHeaderBytes = 128;
const unsigned kMaxDescriptionBytes = 1024;

struct ErrorLog {
    QString text;
};

void
logHandler(cmsContext context, cmsUInt32Number /*code*/, const char* message)
{
    ErrorLog* log = static_cast<ErrorLog*>(cmsGetContextUserData(context));
    if (log == nullptr || message == nullptr) {
        return;
    }
    if (!log->text.isEmpty()) {
        log->text += QLatin1String("; ");
    }
    log->text += QString::fromUtf8(message).left(200);
}

// Owns one lcms2 context with its own error handler, and the profile opened in it.
class LcmsSession {
public:
    LcmsSession()
        : _context(cmsCreateContext(nullptr, &_log))
        , _profile(nullptr)
    {
        if (_context != nullptr) {
            cmsSetLogErrorHandlerTHR(_context, &logHandler);
        }
    }

    ~LcmsSession()
    {
        if (_profile != nullptr) {
            cmsCloseProfile(_profile);
        }
        if (_context != nullptr) {
            cmsDeleteContext(_context);
        }
    }

    LcmsSession(const LcmsSession&) = delete;
    LcmsSession& operator=(const LcmsSession&) = delete;

    bool open(const IccProfile::Bytes& bytes)
    {
        if (_context == nullptr) {
            return false;
        }
        _profile = cmsOpenProfileFromMemTHR(_context, bytes.data(), static_cast<cmsUInt32Number>(bytes.size()));
        return _profile != nullptr;
    }

    cmsHPROFILE profile() const { return _profile; }
    const QString& message() const { return _log.text; }

private:
    ErrorLog _log;
    cmsContext _context;
    cmsHPROFILE _profile;
};

QString
failure(const QString& name, const QString& what, const QString& detail = QString())
{
    QString text = name + QLatin1String(": ") + what;
    if (!detail.isEmpty()) {
        text += QLatin1String(" (") + detail + QLatin1Char(')');
    }
    return text;
}

IccProfile::DeviceClass
classOf(cmsProfileClassSignature sig)
{
    switch (sig) {
    case cmsSigInputClass:
        return IccProfile::eClassInput;
    case cmsSigDisplayClass:
        return IccProfile::eClassDisplay;
    case cmsSigOutputClass:
        return IccProfile::eClassOutput;
    case cmsSigLinkClass:
        return IccProfile::eClassDeviceLink;
    case cmsSigColorSpaceClass:
        return IccProfile::eClassColorSpace;
    case cmsSigAbstractClass:
        return IccProfile::eClassAbstract;
    case cmsSigNamedColorClass:
        return IccProfile::eClassNamedColor;
    default:
        return IccProfile::eClassOther;
    }
}

IccProfile::ColorSpace
spaceOf(cmsColorSpaceSignature sig)
{
    switch (sig) {
    case cmsSigRgbData:
        return IccProfile::eSpaceRgb;
    case cmsSigCmykData:
        return IccProfile::eSpaceCmyk;
    case cmsSigGrayData:
        return IccProfile::eSpaceGray;
    case cmsSigLabData:
        return IccProfile::eSpaceLab;
    case cmsSigXYZData:
        return IccProfile::eSpaceXyz;
    default:
        return IccProfile::eSpaceOther;
    }
}

QString
fourCC(cmsUInt32Number sig)
{
    char text[5];
    for (int i = 0; i < 4; ++i) {
        const unsigned char c = static_cast<unsigned char>((sig >> (24 - 8 * i)) & 0xff);
        text[i] = (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '?';
    }
    text[4] = 0;
    return QString::fromLatin1(text);
}

QString
sanitized(const QString& in)
{
    QString out;
    out.reserve(in.size());
    for (const QChar c : in) {
        out += c.isPrint() ? c : QLatin1Char(' ');
    }
    return out.trimmed();
}

struct TableTag {
    cmsTagSignature tag;
    // Bits of IccProfile::_tables.
    unsigned bits;
};

// Absolute colorimetric shares the relative integer tables. lcms2 takes a floating-point table of
// the intent before any integer one.
const TableTag kTableTags[] = {
    { cmsSigAToB0Tag, 0x01u },
    { cmsSigBToA0Tag, 0x02u },
    { cmsSigAToB1Tag, 0x44u },
    { cmsSigBToA1Tag, 0x88u },
    { cmsSigAToB2Tag, 0x10u },
    { cmsSigBToA2Tag, 0x20u },
    { cmsSigDToB0Tag, 0x01u },
    { cmsSigBToD0Tag, 0x02u },
    { cmsSigDToB1Tag, 0x04u },
    { cmsSigBToD1Tag, 0x08u },
    { cmsSigDToB2Tag, 0x10u },
    { cmsSigBToD2Tag, 0x20u },
    { cmsSigDToB3Tag, 0x40u },
    { cmsSigBToD3Tag, 0x80u },
};
const unsigned kDeviceToPcsBits = 0x55u;
const unsigned kPcsToDeviceBits = 0xaau;

bool
isUsableXyz(const cmsCIEXYZ* xyz)
{
    return xyz != nullptr && std::isfinite(xyz->X) && std::isfinite(xyz->Y) && std::isfinite(xyz->Z) && xyz->X >= 0. && xyz->Y > 0. && xyz->Z >= 0. && xyz->X < 4. && xyz->Y < 4. && xyz->Z < 4.;
}

} // namespace

IccProfile::IccProfile()
    : _version(0.)
    , _class(eClassOther)
    , _space(eSpaceOther)
    , _pcs(ePcsOther)
    , _kind(eKindUnsupported)
    , _tables(0)
    , _paperWhite { 100., 0., 0. }
    , _black { 0., 0., 0. }
    , _hasBlack(false)
    , _whiteIsD50(true)
{
}

IccProfile::Ptr
IccProfile::fromFile(const QString& path, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error != nullptr) {
            *error = failure(path, QStringLiteral("cannot open the file"), file.errorString());
        }
        return Ptr();
    }
    const qint64 size = file.size();
    if (size > kMaxProfileBytes) {
        if (error != nullptr) {
            *error = failure(path, QStringLiteral("the file is too large for an ICC profile"));
        }
        return Ptr();
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        if (error != nullptr) {
            *error = failure(path, QStringLiteral("cannot read the file"), file.errorString());
        }
        return Ptr();
    }
    const unsigned char* begin = reinterpret_cast<const unsigned char*>(data.constData());
    return create(Bytes(begin, begin + data.size()), path, error);
}

IccProfile::Ptr
IccProfile::fromBytes(const Bytes& bytes, const QString& name, QString* error)
{
    return create(bytes, name, error);
}

IccProfile::Ptr
IccProfile::create(const Bytes& bytes, const QString& name, QString* error)
{
    QString dummy;
    QString& err = error != nullptr ? *error : dummy;

    if (bytes.empty()) {
        err = failure(name, QStringLiteral("the profile is empty"));
        return Ptr();
    }
    if (bytes.size() < kHeaderBytes) {
        err = failure(name, QStringLiteral("too short for an ICC profile"), QStringLiteral("%1 bytes").arg(bytes.size()));
        return Ptr();
    }
    if (static_cast<qint64>(bytes.size()) > kMaxProfileBytes) {
        err = failure(name, QStringLiteral("too large for an ICC profile"));
        return Ptr();
    }
    if (std::memcmp(bytes.data() + 36, "acsp", 4) != 0) {
        err = failure(name, QStringLiteral("not an ICC profile"), QStringLiteral("missing the 'acsp' signature"));
        return Ptr();
    }
    const quint64 declared = (static_cast<quint64>(bytes[0]) << 24) | (static_cast<quint64>(bytes[1]) << 16) | (static_cast<quint64>(bytes[2]) << 8) | static_cast<quint64>(bytes[3]);
    if (declared > bytes.size()) {
        err = failure(name, QStringLiteral("the profile is truncated"), QStringLiteral("its header declares %1 bytes, %2 present").arg(declared).arg(bytes.size()));
        return Ptr();
    }

    LcmsSession session;
    if (!session.open(bytes)) {
        err = failure(name, QStringLiteral("the profile is damaged"), session.message());
        return Ptr();
    }
    const cmsHPROFILE h = session.profile();

    Ptr result;
    {
        std::shared_ptr<IccProfile> p(new IccProfile);
        p->_bytes = bytes;
        p->_name = name;
        p->_sha256 = QCryptographicHash::hash(QByteArray::fromRawData(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())), QCryptographicHash::Sha256);
        p->_version = cmsGetProfileVersion(h);
        p->_class = classOf(cmsGetDeviceClass(h));
        const cmsColorSpaceSignature spaceSig = cmsGetColorSpace(h);
        p->_space = spaceOf(spaceSig);
        const cmsColorSpaceSignature pcsSig = cmsGetPCS(h);
        p->_pcs = pcsSig == cmsSigLabData ? ePcsLab : (pcsSig == cmsSigXYZData ? ePcsXyz : ePcsOther);

        char buffer[kMaxDescriptionBytes];
        const cmsUInt32Number needed = cmsGetProfileInfoUTF8(h, cmsInfoDescription, "en", "US", nullptr, 0);
        if (needed > 0 && needed <= sizeof(buffer)) {
            std::memset(buffer, 0, sizeof(buffer));
            cmsGetProfileInfoUTF8(h, cmsInfoDescription, "en", "US", buffer, sizeof(buffer));
            buffer[sizeof(buffer) - 1] = 0;
            p->_description = sanitized(QString::fromUtf8(buffer));
        }

        // Every tag that classification or a later transform depends on is parsed here, so a
        // damaged table fails the load instead of a later transform.
        for (const TableTag& table : kTableTags) {
            if (!cmsIsTag(h, table.tag)) {
                continue;
            }
            if (cmsReadTag(h, table.tag) == nullptr) {
                err = failure(name, QStringLiteral("the profile is damaged"), QStringLiteral("unreadable colour table %1").arg(fourCC(table.tag)));
                return Ptr();
            }
            p->_tables |= table.bits;
        }

        const cmsTagSignature matrixTags[6] = { cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag, cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag };
        int matrixPresent = 0;
        for (int i = 0; i < 6; ++i) {
            if (!cmsIsTag(h, matrixTags[i])) {
                continue;
            }
            if (cmsReadTag(h, matrixTags[i]) == nullptr) {
                err = failure(name, QStringLiteral("the profile is damaged"), QStringLiteral("unreadable tag %1").arg(fourCC(matrixTags[i])));
                return Ptr();
            }
            ++matrixPresent;
        }
        const bool hasMatrix = matrixPresent == 6;
        const bool hasDeviceToPcs = (p->_tables & kDeviceToPcsBits) != 0;
        const bool hasPcsToDevice = (p->_tables & kPcsToDeviceBits) != 0;

        if (p->_class == eClassDeviceLink) {
            p->_unsupportedReason = QStringLiteral("device link profile");
        } else if (p->_class == eClassNamedColor) {
            p->_unsupportedReason = QStringLiteral("named colour profile");
        } else if (p->_class == eClassAbstract) {
            p->_unsupportedReason = QStringLiteral("abstract profile");
        } else if (p->_space == eSpaceGray) {
            p->_unsupportedReason = QStringLiteral("grey profile");
        } else if (p->_space == eSpaceLab) {
            p->_unsupportedReason = QStringLiteral("Lab profile");
        } else if (p->_space != eSpaceRgb && p->_space != eSpaceCmyk) {
            p->_unsupportedReason = QStringLiteral("unsupported colour space %1").arg(fourCC(spaceSig));
        } else if (p->_pcs == ePcsOther) {
            p->_unsupportedReason = QStringLiteral("unsupported connection space %1").arg(fourCC(pcsSig));
        } else if (p->_space == eSpaceCmyk) {
            if (hasDeviceToPcs && hasPcsToDevice) {
                p->_kind = eKindLut;
            } else {
                p->_unsupportedReason = QStringLiteral("CMYK profile without colour tables in both directions");
            }
        } else if (hasMatrix && p->_tables != 0) {
            p->_kind = eKindHybrid;
        } else if (hasDeviceToPcs) {
            p->_kind = eKindLut;
        } else if (hasMatrix) {
            p->_kind = eKindMatrix;
        } else {
            p->_unsupportedReason = QStringLiteral("RGB profile with neither device-to-PCS colour tables nor matrix and tone curves");
        }

        // lcms2 ignores the media white of a version 2 display profile, which is often the
        // display's own (D65) and not that of a paper.
        const bool ignoresWhite = p->_class == eClassDisplay && cmsGetEncodedICCversion(h) < 0x4000000;
        cmsCIEXYZ white = *cmsD50_XYZ();
        if (!ignoresWhite && cmsIsTag(h, cmsSigMediaWhitePointTag)) {
            const cmsCIEXYZ* tag = static_cast<const cmsCIEXYZ*>(cmsReadTag(h, cmsSigMediaWhitePointTag));
            if (!isUsableXyz(tag)) {
                err = failure(name, QStringLiteral("the profile is damaged"), QStringLiteral("invalid media white point"));
                return Ptr();
            }
            white = *tag;
        }
        cmsCIELab lab;
        cmsXYZ2Lab(cmsD50_XYZ(), &lab, &white);
        p->_paperWhite = Lab { lab.L, lab.a, lab.b };
        p->_whiteIsD50 = std::hypot(lab.L - 100., std::hypot(lab.a, lab.b)) < 0.5;

        if (p->_kind != eKindUnsupported) {
            cmsCIEXYZ blackRel = { 0., 0., 0. };
            bool detected = cmsDetectBlackPoint(&blackRel, h, INTENT_RELATIVE_COLORIMETRIC, 0) != 0;
            // Without a relative table lcms2 converts through the perceptual one, but detects
            // no black.
            if (!detected && !p->hasTable(INTENT_RELATIVE_COLORIMETRIC, true)) {
                detected = cmsDetectBlackPoint(&blackRel, h, INTENT_PERCEPTUAL, 0) != 0;
            }
            if (detected && std::isfinite(blackRel.X) && std::isfinite(blackRel.Y) && std::isfinite(blackRel.Z) && blackRel.Y > 0.) {
                const cmsCIEXYZ* d50 = cmsD50_XYZ();
                const cmsCIEXYZ blackAbs = { blackRel.X * white.X / d50->X, blackRel.Y * white.Y / d50->Y, blackRel.Z * white.Z / d50->Z };
                cmsXYZ2Lab(cmsD50_XYZ(), &lab, &blackAbs);
                p->_black = Lab { lab.L, lab.a, lab.b };
                p->_hasBlack = lab.L > 0.5;
            }
        }
        result = p;
    }
    return result;
}

bool
IccProfile::hasTable(int intent, bool deviceToPcs) const
{
    if (intent < 0 || intent >= kIntentCount) {
        return false;
    }
    return (_tables >> (intent * 2 + (deviceToPcs ? 0 : 1))) & 1u;
}

IccProfile::Ptr
IccProfile::builtin(Builtin which)
{
    struct Source {
        const unsigned char* data;
        unsigned long size;
        const char* name;
    };
    static const std::array<Ptr, 3> profiles = [] {
        const Source sources[3] = {
            { natronIccSRGB, natronIccSRGBSize, "sRGB" },
            { natronIccAdobeRgb, natronIccAdobeRgbSize, "Adobe RGB (1998) compatible" },
            { natronIccDisplayP3, natronIccDisplayP3Size, "Display P3" },
        };
        std::array<Ptr, 3> out;
        for (int i = 0; i < 3; ++i) {
            QString ignored;
            out[i] = create(Bytes(sources[i].data, sources[i].data + sources[i].size), QString::fromLatin1(sources[i].name), &ignored);
        }
        return out;
    }();
    const int index = static_cast<int>(which);
    return (index >= 0 && index < 3) ? profiles[index] : Ptr();
}

NATRON_NAMESPACE_EXIT
