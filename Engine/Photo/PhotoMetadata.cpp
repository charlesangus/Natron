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

#include "PhotoMetadata.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>

#include <QTransform>

#include <QByteArray>
#include <QSaveFile>
#include <QString>

#include <exiv2/exiv2.hpp>

NATRON_NAMESPACE_ENTER

const char* const kPhotoXmpNamespaceUri = "http://ns.nucleon.app/1.0/";
const char* const kPhotoXmpNamespacePrefix = "nucleon";

namespace {

const char* const kDarktableNamespaceUri = "http://darktable.sf.net/";

void
initExiv2Xmp()
{
    static std::once_flag flag;
    std::call_once(flag, [] {
        Exiv2::XmpParser::initialize();
        Exiv2::XmpProperties::registerNs(kPhotoXmpNamespaceUri, kPhotoXmpNamespacePrefix);
        Exiv2::XmpProperties::registerNs(kDarktableNamespaceUri, "darktable");
    });
}

std::string
lowered(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

std::string
trimmed(const std::string& s)
{
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace((unsigned char)s[b])) {
        ++b;
    }
    while (e > b && std::isspace((unsigned char)s[e - 1])) {
        --e;
    }
    return s.substr(b, e - b);
}

// A lang-alt value stringifies as: lang="x-default" text
std::string
langAltText(std::string s)
{
    if (s.compare(0, 6, "lang=\"") == 0) {
        const size_t close = s.find('"', 6);
        if (close != std::string::npos) {
            s = s.substr(close + 1);
        }
    }
    return trimmed(s);
}

std::string
exifTimeToIso(const std::string& s)
{
    // EXIF uses "YYYY:MM:DD HH:MM:SS".
    std::string out = trimmed(s);
    if (out.size() >= 19 && out[4] == ':' && out[7] == ':') {
        out[4] = '-';
        out[7] = '-';
        if (out[10] == ' ') {
            out[10] = 'T';
        }
        out.resize(19);
    }
    return out;
}

const Exiv2::Exifdatum*
findExif(const Exiv2::ExifData& data, const char* key)
{
    const auto it = data.findKey(Exiv2::ExifKey(key));
    return it == data.end() ? nullptr : &*it;
}

const Exiv2::Xmpdatum*
findXmp(const Exiv2::XmpData& data, const char* key)
{
    const auto it = data.findKey(Exiv2::XmpKey(key));
    return it == data.end() ? nullptr : &*it;
}

std::vector<std::string>
xmpArray(const Exiv2::XmpData& data, const char* key)
{
    std::vector<std::string> out;
    if (const Exiv2::Xmpdatum* d = findXmp(data, key)) {
        const size_t n = (size_t)d->count();
        for (size_t i = 0; i < n; ++i) {
            const std::string v = trimmed(d->toString(i));
            if (!v.empty()) {
                out.push_back(v);
            }
        }
    }
    return out;
}

std::optional<double>
exifGpsCoordinate(const Exiv2::ExifData& exif, const char* valueKey, const char* refKey, char negativeRef)
{
    const Exiv2::Exifdatum* v = findExif(exif, valueKey);
    if (!v || v->count() < 3) {
        return std::nullopt;
    }
    const double deg = v->toFloat(0);
    const double min = v->toFloat(1);
    const double sec = v->toFloat(2);
    double result = deg + min / 60. + sec / 3600.;
    if (const Exiv2::Exifdatum* r = findExif(exif, refKey)) {
        const std::string ref = r->toString();
        if (!ref.empty() && std::toupper((unsigned char)ref[0]) == negativeRef) {
            result = -result;
        }
    }
    return result;
}

void
applyExif(const Exiv2::ExifData& exif, PhotoMetadata& m)
{
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Photo.DateTimeOriginal")) {
        m.captureTime = exifTimeToIso(d->toString());
    } else if (const Exiv2::Exifdatum* d2 = findExif(exif, "Exif.Image.DateTime")) {
        m.captureTime = exifTimeToIso(d2->toString());
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Image.Make")) {
        m.make = trimmed(d->toString());
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Image.Model")) {
        m.model = trimmed(d->toString());
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Photo.LensModel")) {
        m.lens = trimmed(d->toString());
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Photo.ISOSpeedRatings")) {
        if (d->count() > 0) {
            m.iso = (int)d->toInt64(0);
        }
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Photo.FNumber")) {
        if (d->count() > 0) {
            m.aperture = (double)d->toFloat(0);
        }
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Photo.ExposureTime")) {
        if (d->count() > 0) {
            m.shutterSeconds = (double)d->toFloat(0);
        }
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Photo.FocalLength")) {
        if (d->count() > 0) {
            m.focalLengthMm = (double)d->toFloat(0);
        }
    }
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Image.Orientation")) {
        if (d->count() > 0) {
            const int o = (int)d->toInt64(0);
            if (o >= 1 && o <= 8) {
                m.orientation = o;
            }
        }
    }
    const std::optional<double> lat = exifGpsCoordinate(exif, "Exif.GPSInfo.GPSLatitude", "Exif.GPSInfo.GPSLatitudeRef", 'S');
    const std::optional<double> lon = exifGpsCoordinate(exif, "Exif.GPSInfo.GPSLongitude", "Exif.GPSInfo.GPSLongitudeRef", 'W');
    if (lat && lon) {
        PhotoGps g;
        g.latitude = *lat;
        g.longitude = *lon;
        if (const Exiv2::Exifdatum* a = findExif(exif, "Exif.GPSInfo.GPSAltitude")) {
            if (a->count() > 0) {
                double alt = (double)a->toFloat(0);
                const Exiv2::Exifdatum* ref = findExif(exif, "Exif.GPSInfo.GPSAltitudeRef");
                if (ref && ref->count() > 0 && ref->toInt64(0) == 1) {
                    alt = -alt;
                }
                g.altitude = alt;
            }
        }
        m.gps = g;
    }
}

void
applyIptc(const Exiv2::IptcData& iptc, PhotoMetadata& m)
{
    std::vector<std::string> keywords;
    for (auto it = iptc.begin(); it != iptc.end(); ++it) {
        const std::string key = it->key();
        if (key == "Iptc.Application2.Keywords") {
            const std::string v = trimmed(it->toString());
            if (!v.empty()) {
                keywords.push_back(v);
            }
        } else if (key == "Iptc.Application2.ObjectName" && m.user.title.empty()) {
            m.user.title = trimmed(it->toString());
        } else if (key == "Iptc.Application2.Caption" && m.user.caption.empty()) {
            m.user.caption = trimmed(it->toString());
        }
    }
    if (!keywords.empty()) {
        m.user.keywords = keywords;
    }
}

PhotoColorLabel
labelFromName(const std::string& name)
{
    const std::string l = lowered(trimmed(name));
    if (l == "red") {
        return PhotoColorLabel::eRed;
    }
    if (l == "yellow") {
        return PhotoColorLabel::eYellow;
    }
    if (l == "green") {
        return PhotoColorLabel::eGreen;
    }
    if (l == "blue") {
        return PhotoColorLabel::eBlue;
    }
    if (l == "purple") {
        return PhotoColorLabel::ePurple;
    }
    return PhotoColorLabel::eNone;
}

// Only fields the packet actually carries are touched, so a sidecar overrides rather than replaces.
void
applyXmp(const Exiv2::XmpData& xmp, PhotoMetadata& m)
{
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.exif.DateTimeOriginal")) {
        m.captureTime = trimmed(d->toString());
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.tiff.Make")) {
        m.make = trimmed(d->toString());
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.tiff.Model")) {
        m.model = trimmed(d->toString());
    }

    std::vector<std::string> keywords = xmpArray(xmp, "Xmp.dc.subject");
    if (!keywords.empty()) {
        m.user.keywords = std::move(keywords);
    }
    std::vector<std::string> hier = xmpArray(xmp, "Xmp.lr.hierarchicalSubject");
    if (!hier.empty()) {
        m.user.hierarchicalKeywords = std::move(hier);
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.dc.title")) {
        m.user.title = langAltText(d->toString());
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.dc.description")) {
        m.user.caption = langAltText(d->toString());
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.xmp.Rating")) {
        const int r = (int)d->toInt64(0);
        if (r < 0) {
            m.user.rejected = true;
            m.user.rating.reset();
        } else {
            m.user.rejected = false;
            m.user.rating = std::min(r, 5);
        }
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.nucleon.Pick")) {
        m.user.picked = d->toInt64(0) != 0;
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.xmp.Label")) {
        m.user.colorLabel = labelFromName(d->toString());
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.darktable.colorlabels")) {
        if (d->count() > 0) {
            // darktable stores the label indices 0..4 as red, yellow, green, blue, purple.
            switch ((int)d->toInt64(0)) {
            case 0:
                m.user.colorLabel = PhotoColorLabel::eRed;
                break;
            case 1:
                m.user.colorLabel = PhotoColorLabel::eYellow;
                break;
            case 2:
                m.user.colorLabel = PhotoColorLabel::eGreen;
                break;
            case 3:
                m.user.colorLabel = PhotoColorLabel::eBlue;
                break;
            case 4:
                m.user.colorLabel = PhotoColorLabel::ePurple;
                break;
            default:
                break;
            }
        }
    }
}

void
readSidecar(const std::string& path, PhotoMetadata& m)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return;
    }
    m.hasSidecar = true;
    const std::string packet((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    try {
        Exiv2::XmpData xmp;
        if (Exiv2::XmpParser::decode(xmp, packet) != 0) {
            m.warning = "Unparseable XMP sidecar: " + path;
            return;
        }
        applyXmp(xmp, m);
    } catch (const Exiv2::Error& e) {
        m.warning = std::string("Unparseable XMP sidecar: ") + e.what();
    } catch (const std::exception& e) {
        m.warning = std::string("Unparseable XMP sidecar: ") + e.what();
    }
}

void
eraseXmpKey(Exiv2::XmpData& xmp, const char* key)
{
    for (auto it = xmp.findKey(Exiv2::XmpKey(key)); it != xmp.end(); it = xmp.findKey(Exiv2::XmpKey(key))) {
        xmp.erase(it);
    }
}

void
setXmpText(Exiv2::XmpData& xmp, const char* key, const std::string& text)
{
    eraseXmpKey(xmp, key);
    Exiv2::Value::UniquePtr v = Exiv2::Value::create(Exiv2::xmpText);
    v->read(text);
    xmp.add(Exiv2::XmpKey(key), v.get());
}

void
setXmpArray(Exiv2::XmpData& xmp, const char* key, Exiv2::TypeId type, const std::vector<std::string>& items)
{
    eraseXmpKey(xmp, key);
    if (items.empty()) {
        return;
    }
    Exiv2::Value::UniquePtr v = Exiv2::Value::create(type);
    for (const std::string& item : items) {
        v->read(item);
    }
    xmp.add(Exiv2::XmpKey(key), v.get());
}

void
setXmpLangAlt(Exiv2::XmpData& xmp, const char* key, const std::string& text)
{
    eraseXmpKey(xmp, key);
    if (text.empty()) {
        return;
    }
    Exiv2::Value::UniquePtr v = Exiv2::Value::create(Exiv2::langAlt);
    v->read("lang=\"x-default\" " + text);
    xmp.add(Exiv2::XmpKey(key), v.get());
}

bool
writeFileAtomically(const std::string& path, const std::string& bytes, std::string& error)
{
    QSaveFile file(QString::fromUtf8(path.c_str()));
    if (!file.open(QIODevice::WriteOnly)) {
        error = "Cannot write " + path + ": " + file.errorString().toStdString();
        return false;
    }
    if (file.write(bytes.data(), (qint64)bytes.size()) != (qint64)bytes.size() || !file.commit()) {
        error = "Cannot write " + path + ": " + file.errorString().toStdString();
        return false;
    }
    return true;
}

const char* const kLabelNames[] = { "Red", "Yellow", "Green", "Blue", "Purple" };

} // namespace

std::string
PhotoMetadata::sidecarPath(const std::string& imagePath)
{
    return imagePath + ".xmp";
}

PhotoMetadata
PhotoMetadata::read(const std::string& imagePath)
{
    PhotoMetadata m;
    try {
        initExiv2Xmp();
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(imagePath);
        if (!image) {
            m.error = "Cannot open image: " + imagePath;
            return m;
        }
        image->readMetadata();
        m.pixelWidth = (int)image->pixelWidth();
        m.pixelHeight = (int)image->pixelHeight();
        applyExif(image->exifData(), m);
        applyIptc(image->iptcData(), m);
        applyXmp(image->xmpData(), m);
    } catch (const Exiv2::Error& e) {
        m.error = std::string("Cannot read metadata of ") + imagePath + ": " + e.what();
        return m;
    } catch (const std::exception& e) {
        m.error = std::string("Cannot read metadata of ") + imagePath + ": " + e.what();
        return m;
    }

    readSidecar(sidecarPath(imagePath), m);
    return m;
}

std::string
PhotoMetadata::writeSidecar(const std::string& imagePath, const PhotoUserFields& fields)
{
    try {
        initExiv2Xmp();
        const std::string path = sidecarPath(imagePath);

        Exiv2::XmpData xmp;
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                return "Cannot read existing sidecar: " + path;
            }
            const std::string packet((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            bool parsed = false;
            try {
                parsed = Exiv2::XmpParser::decode(xmp, packet) == 0;
            } catch (...) {
                parsed = false;
            }
            if (!parsed) {
                xmp.clear();
                std::string error;
                if (!writeFileAtomically(path + ".bak", packet, error)) {
                    return "Cannot back up unparseable sidecar: " + error;
                }
            }
        }

        if (fields.rejected) {
            setXmpText(xmp, "Xmp.xmp.Rating", "-1");
        } else if (fields.rating) {
            setXmpText(xmp, "Xmp.xmp.Rating", std::to_string(std::clamp(*fields.rating, 0, 5)));
        } else {
            eraseXmpKey(xmp, "Xmp.xmp.Rating");
        }
        setXmpText(xmp, "Xmp.nucleon.Pick", fields.picked ? "1" : "0");

        const int labelIndex = (int)fields.colorLabel - 1;
        if (labelIndex >= 0 && labelIndex < 5) {
            setXmpText(xmp, "Xmp.xmp.Label", kLabelNames[labelIndex]);
            setXmpArray(xmp, "Xmp.darktable.colorlabels", Exiv2::xmpSeq, { std::to_string(labelIndex) });
        } else {
            eraseXmpKey(xmp, "Xmp.xmp.Label");
            eraseXmpKey(xmp, "Xmp.darktable.colorlabels");
        }

        setXmpArray(xmp, "Xmp.dc.subject", Exiv2::xmpBag, fields.keywords);
        setXmpArray(xmp, "Xmp.lr.hierarchicalSubject", Exiv2::xmpBag, fields.hierarchicalKeywords);
        setXmpLangAlt(xmp, "Xmp.dc.title", fields.title);
        setXmpLangAlt(xmp, "Xmp.dc.description", fields.caption);

        std::string packet;
        if (Exiv2::XmpParser::encode(packet, xmp) != 0) {
            return "Cannot encode XMP for " + path;
        }
        std::string error;
        if (!writeFileAtomically(path, packet, error)) {
            return error;
        }
        return std::string();
    } catch (const Exiv2::Error& e) {
        return std::string("Cannot write sidecar: ") + e.what();
    } catch (const std::exception& e) {
        return std::string("Cannot write sidecar: ") + e.what();
    } catch (...) {
        return "Cannot write sidecar";
    }
}

QImage
PhotoMetadata::embeddedPreview(const std::string& imagePath, int minLongEdge)
{
    try {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(imagePath);
        if (!image) {
            return QImage();
        }
        image->readMetadata();

        Exiv2::PreviewManager manager(*image);
        const Exiv2::PreviewPropertiesList list = manager.getPreviewProperties();
        const Exiv2::PreviewProperties* best = nullptr;
        const Exiv2::PreviewProperties* largest = nullptr;
        uint32_t bestEdge = 0;
        uint32_t largestEdge = 0;
        for (const Exiv2::PreviewProperties& p : list) {
            const uint32_t edge = std::max(p.width_, p.height_);
            if (!largest || edge > largestEdge) {
                largest = &p;
                largestEdge = edge;
            }
            if (minLongEdge <= 0 || edge >= (uint32_t)minLongEdge) {
                if (!best || edge < bestEdge) {
                    best = &p;
                    bestEdge = edge;
                }
            }
        }
        const Exiv2::PreviewProperties* chosen = best ? best : largest;
        if (!chosen) {
            return QImage();
        }

        const Exiv2::PreviewImage preview = manager.getPreviewImage(*chosen);
        QImage decoded;
        if (!decoded.loadFromData(preview.pData(), (uint)preview.size())) {
            return QImage();
        }

        int orientation = 1;
        const Exiv2::ExifData& exif = image->exifData();
        Exiv2::ExifData::const_iterator it = exif.findKey(Exiv2::ExifKey("Exif.Image.Orientation"));
        if (it != exif.end() && it->count() > 0) {
            orientation = (int)it->toInt64();
        }

        // Orientation values are the transform that, applied to the stored pixels, shows the
        // image upright. Mirrors are horizontal flips taken before the rotation.
        bool mirror = false;
        int rotation = 0;
        switch (orientation) {
        case 2:
            mirror = true;
            break;
        case 3:
            rotation = 180;
            break;
        case 4:
            rotation = 180;
            mirror = true;
            break;
        case 5:
            rotation = 270;
            mirror = true;
            break;
        case 6:
            rotation = 90;
            break;
        case 7:
            rotation = 90;
            mirror = true;
            break;
        case 8:
            rotation = 270;
            break;
        default:
            break;
        }
        if (mirror) {
            decoded = decoded.mirrored(true, false);
        }
        if (rotation != 0) {
            QTransform t;
            t.rotate(rotation);
            decoded = decoded.transformed(t);
        }
        return decoded;
    } catch (...) {
        return QImage();
    }
}

NATRON_NAMESPACE_EXIT
