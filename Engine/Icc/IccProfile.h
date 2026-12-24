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

#ifndef Engine_Icc_IccProfile_h
#define Engine_Icc_IccProfile_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <vector>

#include <QByteArray>
#include <QString>

NATRON_NAMESPACE_ENTER

/**
 * @brief An ICC profile read once with lcms2 and then never changed, so a shared pointer to it can
 * go to any thread. It keeps the profile bytes, not an lcms2 handle: a transform opens its own
 * handle from bytes() inside its own lcms2 context.
 **/
class IccProfile {
public:
    typedef std::shared_ptr<const IccProfile> Ptr;
    typedef std::vector<unsigned char> Bytes;

    enum Kind {
        eKindMatrix, ///< matrix and tone curves only
        eKindLut, ///< tables and no matrix
        eKindHybrid, ///< tables and matrix/tone curves: lcms2 only, OpenColorIO would use the matrix
        eKindUnsupported, ///< see unsupportedReason()
    };

    enum DeviceClass {
        eClassInput,
        eClassDisplay,
        eClassOutput,
        eClassDeviceLink,
        eClassColorSpace,
        eClassAbstract,
        eClassNamedColor,
        eClassOther,
    };

    enum ColorSpace {
        eSpaceRgb,
        eSpaceCmyk,
        eSpaceGray,
        eSpaceLab,
        eSpaceXyz,
        eSpaceOther,
    };

    enum ConnectionSpace {
        ePcsXyz,
        ePcsLab,
        ePcsOther,
    };

    enum Builtin {
        eBuiltinSRGB,
        eBuiltinAdobeRgb,
        eBuiltinDisplayP3,
    };

    // Rendering intents as in ICC: 0 perceptual, 1 relative colorimetric, 2 saturation,
    // 3 absolute colorimetric. Absolute colorimetric reads the relative A2B and B2A tables, but has
    // floating-point ones of its own.
    enum {
        kIntentCount = 4
    };

    struct Lab {
        double L;
        double a;
        double b;
    };

    /**
     * @brief Reads a profile file. On failure returns a null pointer and sets *error to a message
     * that names the file. Nothing is substituted for a profile that cannot be read.
     **/
    static Ptr fromFile(const QString& path, QString* error);

    /**
     * @brief Reads a profile from memory. @p name only labels error messages (a path or a title).
     **/
    static Ptr fromBytes(const Bytes& bytes, const QString& name, QString* error);

    /**
     * @brief The embedded CC0 profile. Cached, needs no resource path.
     **/
    static Ptr builtin(Builtin which);

    const Bytes& bytes() const { return _bytes; }

    // SHA-256 of the bytes: equal content gives an equal hash whatever the path.
    const QByteArray& sha256() const { return _sha256; }
    QString sha256Hex() const { return QString::fromLatin1(_sha256.toHex()); }

    // The name the profile was read under: a path, a title or the built-in's name.
    const QString& name() const { return _name; }
    const QString& description() const { return _description; }

    double version() const { return _version; }
    DeviceClass deviceClass() const { return _class; }
    ColorSpace colorSpace() const { return _space; }
    ConnectionSpace connectionSpace() const { return _pcs; }

    Kind kind() const { return _kind; }
    // Empty unless kind() is eKindUnsupported.
    const QString& unsupportedReason() const { return _unsupportedReason; }

    // Matrix, LUT and hybrid RGB profiles: usable as a file, monitor or proof profile.
    bool isRgb() const { return _kind != eKindUnsupported && _space == eSpaceRgb; }
    // A CMYK profile with tables in both directions: usable only as a proof profile.
    bool isProofOnly() const { return _kind == eKindLut && _space == eSpaceCmyk; }
    // The profile can stand as the destination of a proof chain: any usable RGB or CMYK profile.
    bool canProof() const { return _kind != eKindUnsupported && (_space == eSpaceRgb || _space == eSpaceCmyk); }

    /**
     * @brief Whether the profile carries a table for @p intent (0 to 3), as integers or in floating
     * point. @p deviceToPcs selects the A2B and D2B tags over the B2A and B2D tags.
     **/
    bool hasTable(int intent, bool deviceToPcs) const;

    // Paper white and the darkest ink, in absolute colorimetric Lab (D50). The white is the one
    // lcms2 scales absolute colorimetric by, so a version 2 display profile's is always D50. A
    // profile without a black reports hasBlack() false and L 0.
    const Lab& paperWhite() const { return _paperWhite; }
    const Lab& black() const { return _black; }
    bool hasBlack() const { return _hasBlack; }
    bool whiteIsD50() const { return _whiteIsD50; }

    /**
     * @brief False when simulating the paper could not change what the profile shows, because its
     * white is D50. The tint of any other white shows with or without a black.
     **/
    bool paperSimulationVisible() const { return !_whiteIsD50; }

private:
    IccProfile();

    static Ptr create(const Bytes& bytes, const QString& name, QString* error);

    Bytes _bytes;
    QByteArray _sha256;
    QString _name;
    QString _description;
    QString _unsupportedReason;
    double _version;
    DeviceClass _class;
    ColorSpace _space;
    ConnectionSpace _pcs;
    Kind _kind;
    // Bit (intent * 2) for device-to-PCS, bit (intent * 2 + 1) for PCS-to-device.
    unsigned _tables;
    Lab _paperWhite;
    Lab _black;
    bool _hasBlack;
    bool _whiteIsD50;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Icc_IccProfile_h
