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

#ifndef Engine_Photo_PhotoMetadata_h
#define Engine_Photo_PhotoMetadata_h

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <QImage>

NATRON_NAMESPACE_ENTER

class ImageMetadata;

/// Namespace URI of the XMP properties this application owns (nucleon:Pick).
extern const char* const kPhotoXmpNamespaceUri;
extern const char* const kPhotoXmpNamespacePrefix;

enum class PhotoColorLabel {
    eNone = 0,
    eRed,
    eYellow,
    eGreen,
    eBlue,
    ePurple,
};

struct PhotoGps {
    double latitude = 0.; ///< degrees, south negative
    double longitude = 0.; ///< degrees, west negative
    std::optional<double> altitude; ///< metres above sea level
};

/// What the user has decided about a photo; the part a sidecar can carry and a later write
/// pass can replace without touching the image file.
struct PhotoUserFields {
    std::vector<std::string> keywords; ///< dc:subject
    std::vector<std::string> hierarchicalKeywords; ///< lr:hierarchicalSubject, "a|b|c"
    std::string title;
    std::string caption;
    std::optional<int> rating; ///< 0..5; a reject is rejected, not a rating
    bool picked = false;
    bool rejected = false;
    PhotoColorLabel colorLabel = PhotoColorLabel::eNone;
};

/// Everything the application knows about a photo from its own metadata and its XMP sidecar.
/// read() never throws: failures land in error (nothing usable) or warning (partial).
struct PhotoMetadata {
    std::string captureTime; ///< ISO 8601 local time, "YYYY-MM-DDTHH:MM:SS"
    std::string make;
    std::string model;
    std::string lens;
    std::optional<int> iso;
    std::optional<double> aperture; ///< f-number
    std::optional<double> shutterSeconds;
    std::optional<double> focalLengthMm;
    int pixelWidth = 0;
    int pixelHeight = 0;
    std::optional<int> orientation; ///< EXIF 1..8
    std::optional<PhotoGps> gps;

    PhotoUserFields user;

    bool hasSidecar = false; ///< a sidecar file exists, readable or not
    bool sidecarParsed = false; ///< the sidecar was read and applied; false when it is absent, unreadable or unparseable
    std::string error;
    std::string warning;

    bool ok() const { return error.empty(); }

    /// Initializes exiv2's XMP toolkit with a namespace-registration lock and registers the
    /// nucleon and darktable namespaces. Every entry point below calls it; code using exiv2's
    /// XMP API directly must call it first so the toolkit gets that lock.
    static void initializeXmp();

    /// Reads the image's own EXIF, IPTC and XMP, then lets the sidecar override it field by field.
    /// A sidecar is read and applied even when the image's own metadata cannot be, so error and a
    /// sidecar's user fields can both be set.
    /// The user fields of a sidecar written by writeSidecar() replace the image's as a whole, so
    /// a field cleared there stays cleared.
    static PhotoMetadata read(const std::string& imagePath);

    /// "<imagePath>.xmp": the full file name plus the extension, so IMG_0001.CR3 and IMG_0001.JPG
    /// keep separate sidecars.
    static std::string sidecarPath(const std::string& imagePath);

    /// "<imagePath>.<takeName>.xmp": the sidecar of a named take of the image.
    static std::string takeSidecarPath(const std::string& imagePath, const std::string& takeName);

    /// Writes the user fields into "<imagePath>.xmp" and leaves every other property of an existing
    /// sidecar (darktable's history stack included) as it was; the image itself is never modified.
    /// An existing sidecar that cannot be parsed is first copied to "<sidecar>.bak". Returns an
    /// error message, empty on success. Never throws.
    static std::string writeSidecar(const std::string& imagePath, const PhotoUserFields& fields);

    /// The smallest embedded preview whose long edge is at least minLongEdge (the largest when
    /// none is), decoded and rotated upright by the EXIF orientation. Never throws; null when
    /// the file has no preview or anything fails.
    static QImage embeddedPreview(const std::string& imagePath, int minLongEdge);

    /// An upright image for imagePath whose long edge is at most longEdge: the embedded preview
    /// when it is at least longEdge long, otherwise the larger of the embedded preview and the
    /// image itself decoded at reduced size through Qt (formats Qt cannot read, such as raws, keep
    /// their preview). *fromEmbedded tells which one was returned. Never throws; null when
    /// neither exists.
    static QImage previewImage(const std::string& imagePath, int longEdge, bool* fromEmbedded = nullptr);

    /// Every EXIF tag of the image as image metadata, under the keys OiioReadSupport gives the
    /// same tags of a JPEG or TIFF: exif/<Tag> for IFD0 and the Exif IFD (exif/ExposureTime,
    /// exif/PhotographicSensitivity, exif/DateTimeOriginal), exif/GPS:<Tag> for the GPS IFD and
    /// exif/<Group>:<Tag> for each maker-note tag exiv2 decodes (exif/CanonCs:LensType).
    /// Numbers stay numbers, rationals become doubles; a maker-note tag is exiv2's printed text,
    /// since its raw value is in camera-specific units. Tags that only lay out the file (strip
    /// offsets, IFD pointers, the embedded preview's geometry) and binary tables are left out.
    /// Never throws: empty, with the reason in error when given, when the file cannot be read.
    static ImageMetadata exifMetadata(const std::string& imagePath, std::string* error = nullptr);

    /// exifMetadata() of a whole image file already in memory; data is not copied and only needs
    /// to outlive the call.
    static ImageMetadata exifMetadata(const std::uint8_t* data, std::size_t size, std::string* error = nullptr);
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoMetadata_h
