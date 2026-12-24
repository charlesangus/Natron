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

#include "PhotoMetadata.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <locale>
#include <mutex>
#include <shared_mutex>
#include <sstream>

#include <QTransform>

#include <QBuffer>
#include <QByteArray>
#include <QImageReader>
#include <QPixelFormat>
#include <QSaveFile>
#include <QString>

#include <exiv2/exiv2.hpp>

#include "Engine/Nodes/Metadata/ImageMetadata.h"

NATRON_NAMESPACE_ENTER

const char* const kPhotoXmpNamespaceUri = "http://ns.nucleon.app/1.0/";
const char* const kPhotoXmpNamespacePrefix = "nucleon";

namespace {

const char* const kDarktableNamespaceUri = "http://darktable.sf.net/";

void
lockXmpToolkit(void* data, bool lock)
{
    std::mutex* m = static_cast<std::mutex*>(data);
    if (lock) {
        m->lock();
    } else {
        m->unlock();
    }
}

// XmpParser::encode walks exiv2's namespace registry without exiv2's own lock while a decode on
// another thread (an image's embedded packet or a sidecar) may add an unknown namespace to it.
// Decodes share this gate, encodes take it exclusively. Leaked so no thread outlives it at exit.
std::shared_mutex&
xmpGate()
{
    static std::shared_mutex* gate = new std::shared_mutex;
    return *gate;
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

// Parses "12", "2.8" or "1/250" at the start of s; rest receives the remainder, trimmed.
std::optional<double>
leadingNumber(const std::string& s, std::string* rest = nullptr)
{
    std::istringstream in(s);
    in.imbue(std::locale::classic());
    double value = 0.;
    if (!(in >> value)) {
        return std::nullopt;
    }
    if (in.peek() == '/') {
        in.get();
        double denominator = 0.;
        if (!(in >> denominator) || denominator == 0.) {
            return std::nullopt;
        }
        value /= denominator;
    }
    if (!std::isfinite(value)) {
        return std::nullopt;
    }
    if (rest) {
        in.clear();
        const std::streamoff pos = in.tellg();
        *rest = pos < 0 ? std::string() : trimmed(s.substr((size_t)pos));
    }
    return value;
}

std::optional<double>
positive(std::optional<double> v)
{
    if (v && *v > 0.) {
        return v;
    }
    return std::nullopt;
}

bool
isStandardExifKey(const Exiv2::Exifdatum& d)
{
    const std::string key = d.key();
    return key.compare(0, 11, "Exif.Photo.") == 0 || key.compare(0, 11, "Exif.Image.") == 0;
}

// exiv2 prints values its maker-note tables cannot name as "(raw value)" or "Unknown ...".
std::string
printedName(const Exiv2::ExifData& exif, Exiv2::ExifData::const_iterator it)
{
    if (it == exif.end()) {
        return std::string();
    }
    const std::string s = trimmed(it->print(&exif));
    const std::string l = lowered(s);
    if (s.empty() || s[0] == '(' || l.compare(0, 7, "unknown") == 0 || l == "n/a") {
        return std::string();
    }
    return s;
}

std::optional<double>
standardFloat(const Exiv2::Exifdatum& d)
{
    if (d.count() == 0) {
        return std::nullopt;
    }
    double v = 0.;
    const Exiv2::TypeId type = d.typeId();
    if (type == Exiv2::unsignedRational || type == Exiv2::signedRational) {
        // toFloat narrows to float, which would make 28/10 differ from the double exifMetadata() reports.
        const Exiv2::Rational r = d.toRational(0);
        if (r.second == 0) {
            return std::nullopt;
        }
        v = (double)r.first / (double)r.second;
    } else {
        v = (double)d.toFloat(0);
    }
    return std::isfinite(v) ? positive(v) : std::nullopt;
}

// Maker-note tags store encoded raw values (tenths, hundredths, lens-relative units), so only
// their printed form is meaningful; it must carry the expected unit to be trusted.
std::optional<double>
exposureSeconds(const Exiv2::ExifData& exif)
{
    const Exiv2::ExifData::const_iterator it = Exiv2::exposureTime(exif);
    if (it == exif.end()) {
        return std::nullopt;
    }
    if (isStandardExifKey(*it)) {
        return standardFloat(*it);
    }
    std::string unit;
    const std::optional<double> v = positive(leadingNumber(trimmed(it->print(&exif)), &unit));
    if (v && unit == "s") {
        return v;
    }
    if (v && unit == "ms") {
        return *v / 1000.;
    }
    return std::nullopt;
}

std::optional<double>
apertureFNumber(const Exiv2::ExifData& exif)
{
    const Exiv2::ExifData::const_iterator it = Exiv2::fNumber(exif);
    if (it == exif.end()) {
        return std::nullopt;
    }
    if (isStandardExifKey(*it)) {
        return standardFloat(*it);
    }
    const std::string s = trimmed(it->print(&exif));
    if (s.size() < 2 || s[0] != 'F') {
        return std::nullopt;
    }
    return positive(leadingNumber(s.substr(1)));
}

std::optional<double>
focalLengthMillimetres(const Exiv2::ExifData& exif)
{
    const Exiv2::ExifData::const_iterator it = Exiv2::focalLength(exif);
    if (it == exif.end()) {
        return std::nullopt;
    }
    if (isStandardExifKey(*it)) {
        return standardFloat(*it);
    }
    std::string unit;
    const std::optional<double> v = positive(leadingNumber(trimmed(it->print(&exif)), &unit));
    return unit == "mm" ? v : std::nullopt;
}

void
applyExif(const Exiv2::ExifData& exif, PhotoMetadata& m)
{
    Exiv2::ExifData::const_iterator time = Exiv2::dateTimeOriginal(exif);
    if (time == exif.end()) {
        time = exif.findKey(Exiv2::ExifKey("Exif.Image.DateTime"));
    }
    if (time != exif.end()) {
        m.captureTime = exifTimeToIso(time->toString());
    }
    const std::string make = printedName(exif, Exiv2::make(exif));
    if (!make.empty()) {
        m.make = make;
    }
    const std::string model = printedName(exif, Exiv2::model(exif));
    if (!model.empty()) {
        m.model = model;
    }

    // lensName() prefers maker-note lens IDs, whose printed names can be a list of candidates
    // sharing one ID; the camera's own LensModel string is exact when present.
    std::string lens;
    if (const Exiv2::Exifdatum* d = findExif(exif, "Exif.Photo.LensModel")) {
        lens = trimmed(d->toString());
    }
    if (lens.empty()) {
        lens = printedName(exif, Exiv2::lensName(exif));
    }
    if (!lens.empty()) {
        m.lens = lens;
    }

    const Exiv2::ExifData::const_iterator iso = Exiv2::isoSpeed(exif);
    if (iso != exif.end()) {
        if (const std::optional<double> v = positive(leadingNumber(trimmed(iso->print(&exif))))) {
            m.iso = (int)std::lround(*v);
        }
    }
    if (const std::optional<double> v = apertureFNumber(exif)) {
        m.aperture = v;
    }
    if (const std::optional<double> v = exposureSeconds(exif)) {
        m.shutterSeconds = v;
    }
    if (const std::optional<double> v = focalLengthMillimetres(exif)) {
        m.focalLengthMm = v;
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

// XMP dates are ISO 8601 with optional fractions and zone; keep the local wall-clock part.
std::string
xmpTimeToIso(const std::string& s)
{
    std::string out = trimmed(s);
    if (out.size() >= 16 && out[4] == '-' && out[7] == '-' && out[10] == 'T') {
        if (out.size() >= 19 && out[16] == ':') {
            out.resize(19);
        } else {
            out = out.substr(0, 16) + ":00";
        }
    }
    return out;
}

std::optional<double>
xmpNumber(const Exiv2::XmpData& xmp, const char* key)
{
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, key)) {
        if (d->count() > 0) {
            return positive(leadingNumber(trimmed(d->toString(0))));
        }
    }
    return std::nullopt;
}

// XMP GPSCoordinate: "DDD,MM,SSk" or "DDD,MM.mmk", k one of N, S, E, W.
std::optional<double>
xmpGpsCoordinate(const Exiv2::XmpData& xmp, const char* key)
{
    const Exiv2::Xmpdatum* d = findXmp(xmp, key);
    if (!d) {
        return std::nullopt;
    }
    std::string s = trimmed(d->toString());
    if (s.size() < 2) {
        return std::nullopt;
    }
    const char dir = (char)std::toupper((unsigned char)s.back());
    if (dir != 'N' && dir != 'S' && dir != 'E' && dir != 'W') {
        return std::nullopt;
    }
    s.pop_back();
    double parts[3] = { 0., 0., 0. };
    size_t count = 0;
    std::istringstream in(s);
    std::string part;
    while (std::getline(in, part, ',')) {
        if (count == 3) {
            return std::nullopt;
        }
        std::string rest;
        const std::optional<double> v = leadingNumber(trimmed(part), &rest);
        if (!v || !rest.empty() || *v < 0.) {
            return std::nullopt;
        }
        parts[count++] = *v;
    }
    if (count < 2) {
        return std::nullopt;
    }
    const double result = parts[0] + parts[1] / 60. + parts[2] / 3600.;
    return (dir == 'S' || dir == 'W') ? -result : result;
}

// Only fields the packet actually carries are touched, so a sidecar overrides rather than replaces.
void
applyXmp(const Exiv2::XmpData& xmp, PhotoMetadata& m)
{
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.exif.DateTimeOriginal")) {
        m.captureTime = xmpTimeToIso(d->toString());
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.tiff.Make")) {
        m.make = trimmed(d->toString());
    }
    if (const Exiv2::Xmpdatum* d = findXmp(xmp, "Xmp.tiff.Model")) {
        m.model = trimmed(d->toString());
    }
    for (const char* key : { "Xmp.exifEX.LensModel", "Xmp.aux.Lens" }) {
        if (const Exiv2::Xmpdatum* d = findXmp(xmp, key)) {
            const std::string lens = trimmed(d->toString());
            if (!lens.empty()) {
                m.lens = lens;
                break;
            }
        }
    }
    std::optional<double> iso = xmpNumber(xmp, "Xmp.exifEX.PhotographicSensitivity");
    if (!iso) {
        iso = xmpNumber(xmp, "Xmp.exif.ISOSpeedRatings");
    }
    if (iso) {
        m.iso = (int)std::lround(*iso);
    }
    if (const std::optional<double> v = xmpNumber(xmp, "Xmp.exif.FNumber")) {
        m.aperture = v;
    }
    if (const std::optional<double> v = xmpNumber(xmp, "Xmp.exif.ExposureTime")) {
        m.shutterSeconds = v;
    }
    if (const std::optional<double> v = xmpNumber(xmp, "Xmp.exif.FocalLength")) {
        m.focalLengthMm = v;
    }
    // The decoded image header is authoritative for pixel size; XMP dimensions are often those of
    // the original a derivative was exported from, so they only fill a size the image lacks.
    if (m.pixelWidth <= 0 || m.pixelHeight <= 0) {
        std::optional<double> w = xmpNumber(xmp, "Xmp.exif.PixelXDimension");
        std::optional<double> h = xmpNumber(xmp, "Xmp.exif.PixelYDimension");
        if (!w || !h) {
            w = xmpNumber(xmp, "Xmp.tiff.ImageWidth");
            h = xmpNumber(xmp, "Xmp.tiff.ImageLength");
        }
        if (w && h) {
            m.pixelWidth = (int)std::lround(*w);
            m.pixelHeight = (int)std::lround(*h);
        }
    }
    if (const std::optional<double> v = xmpNumber(xmp, "Xmp.tiff.Orientation")) {
        const int o = (int)std::lround(*v);
        if (o >= 1 && o <= 8) {
            m.orientation = o;
        }
    }
    const std::optional<double> lat = xmpGpsCoordinate(xmp, "Xmp.exif.GPSLatitude");
    const std::optional<double> lon = xmpGpsCoordinate(xmp, "Xmp.exif.GPSLongitude");
    if (lat && lon) {
        PhotoGps g;
        g.latitude = *lat;
        g.longitude = *lon;
        if (const Exiv2::Xmpdatum* a = findXmp(xmp, "Xmp.exif.GPSAltitude")) {
            if (const std::optional<double> alt = leadingNumber(trimmed(a->toString()))) {
                g.altitude = *alt;
                const Exiv2::Xmpdatum* ref = findXmp(xmp, "Xmp.exif.GPSAltitudeRef");
                if (ref && trimmed(ref->toString()) == "1") {
                    g.altitude = -*alt;
                }
            }
        }
        m.gps = g;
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
    const Exiv2::Xmpdatum* labelDatum = findXmp(xmp, "Xmp.xmp.Label");
    const bool hasLabel = labelDatum && !trimmed(labelDatum->toString()).empty();
    if (hasLabel) {
        m.user.colorLabel = labelFromName(labelDatum->toString());
    }
    // darktable's reader only consults its private sequence when no standard xmp:Label is present.
    if (const Exiv2::Xmpdatum* d = hasLabel ? nullptr : findXmp(xmp, "Xmp.darktable.colorlabels")) {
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

enum class FileRead {
    eMissing,
    eOk,
    eFailed,
};

FileRead
readWholeFile(const std::string& path, std::string& out)
{
    std::error_code ec;
    const std::filesystem::file_status lst = std::filesystem::symlink_status(path, ec);
    if (lst.type() == std::filesystem::file_type::not_found) {
        return FileRead::eMissing;
    }
    if (ec) {
        return FileRead::eFailed;
    }
    // A dangling symlink is an existing, unreadable sidecar, not a missing one.
    const std::filesystem::file_status st = std::filesystem::status(path, ec);
    if (ec || st.type() != std::filesystem::file_type::regular) {
        return FileRead::eFailed;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return FileRead::eFailed;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad() || buffer.bad()) {
        return FileRead::eFailed;
    }
    out = buffer.str();
    return FileRead::eOk;
}

// exiv2 decodes an empty packet as a valid, empty one, but an empty sidecar file holds no XMP.
bool
decodeSidecarPacket(const std::string& packet, Exiv2::XmpData& xmp)
{
    if (trimmed(packet).find_first_not_of('\0') == std::string::npos) {
        return false;
    }
    return Exiv2::XmpParser::decode(xmp, packet) == 0;
}

void
readSidecar(const std::string& path, PhotoMetadata& m)
{
    std::string packet;
    const FileRead r = readWholeFile(path, packet);
    if (r == FileRead::eMissing) {
        return;
    }
    m.hasSidecar = true;
    if (r == FileRead::eFailed) {
        m.warning = "Cannot read XMP sidecar: " + path;
        return;
    }
    try {
        Exiv2::XmpData xmp;
        if (!decodeSidecarPacket(packet, xmp)) {
            m.warning = "Unparseable XMP sidecar: " + path;
            return;
        }
        // writeSidecar always stores nucleon:Pick and drops the property of every owned field it
        // clears, so in a sidecar it wrote an absent owned property is a clear, not a gap.
        if (findXmp(xmp, "Xmp.nucleon.Pick")) {
            m.user = PhotoUserFields();
        }
        applyXmp(xmp, m);
        m.sidecarParsed = true;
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

// Longer arrays are lookup tables (DNG profile maps, maker-note colour data), not values a reader
// of the metadata can use.
constexpr std::size_t kMaxExifValues = 64;

const char* const kExifGroupImage = "Image";
const char* const kExifGroupPhoto = "Photo";
const char* const kExifGroupGps = "GPSInfo";

// IFD0 of a raw file describes its embedded preview or the sensor strips, not the photo; the
// pointer tags only locate other IFDs, and the packets they point at are not EXIF.
bool
isLayoutTag(const std::string& group, std::uint16_t tag)
{
    if (group == kExifGroupPhoto) {
        return tag == 0x927c || tag == 0xa005;
    }
    if (group != kExifGroupImage) {
        return false;
    }
    switch (tag) {
    case 0x00fe:
    case 0x00ff:
    case 0x0100:
    case 0x0101:
    case 0x0102:
    case 0x0103:
    case 0x0106:
    case 0x0111:
    case 0x0115:
    case 0x0116:
    case 0x0117:
    case 0x011c:
    case 0x0142:
    case 0x0143:
    case 0x0144:
    case 0x0145:
    case 0x014a:
    case 0x0153:
    case 0x0201:
    case 0x0202:
    case 0x0211:
    case 0x0212:
    case 0x0213:
    case 0x02bc:
    case 0x83bb:
    case 0x8649:
    case 0x8769:
    case 0x8773:
    case 0x8825:
    case 0xc634:
        return true;
    default:
        return false;
    }
}

// OIIO's names for the tags exiv2 spells differently, so a raw and a JPEG share their keys.
std::string
oiioTagName(const Exiv2::Exifdatum& d, const std::string& group)
{
    if (group == kExifGroupPhoto) {
        switch (d.tag()) {
        case 0x8827:
            return "PhotographicSensitivity";
        case 0x9290:
            return "SubsecTime";
        case 0x9291:
            return "SubsecTimeOriginal";
        case 0x9292:
            return "SubsecTimeDigitized";
        case 0xa000:
            return "FlashPixVersion";
        default:
            break;
        }
    }
    return d.tagName();
}

// Empty for a tag exiv2 cannot name, whose meaning nobody reading the key could know.
std::string
exifMetadataKey(const Exiv2::Exifdatum& d, const std::string& group, bool makerNote)
{
    const std::string name = oiioTagName(d, group);
    if (name.empty() || name.compare(0, 2, "0x") == 0) {
        return std::string();
    }
    const std::string prefix = kNatronMetadataKeyPrefixExif;
    if (group == kExifGroupImage || group == kExifGroupPhoto) {
        return prefix + name;
    }
    if (group == kExifGroupGps) {
        return prefix + "GPS:" + (name.compare(0, 3, "GPS") == 0 ? name.substr(3) : name);
    }
    if (makerNote) {
        return prefix + group + ":" + name;
    }
    return std::string();
}

std::string
trimmedText(const std::string& s)
{
    std::string out = s;
    const std::size_t end = out.find_last_not_of(std::string(" \t\r\n\0", 5));
    out.erase(end == std::string::npos ? 0 : end + 1);
    return trimmed(out);
}

std::optional<ImageMetadata::Value>
textValue(const std::string& s)
{
    const std::string text = trimmedText(s);
    if (text.empty()) {
        return std::nullopt;
    }
    return ImageMetadata::Value(text);
}

std::optional<ImageMetadata::Value>
integerValue(const std::vector<std::int64_t>& numbers)
{
    bool fits = true;
    for (std::int64_t n : numbers) {
        if (n < (std::int64_t)std::numeric_limits<int>::min() || n > (std::int64_t)std::numeric_limits<int>::max()) {
            fits = false;
            break;
        }
    }
    if (fits) {
        if (numbers.size() == 1) {
            return ImageMetadata::Value((int)numbers[0]);
        }
        return ImageMetadata::Value(std::vector<int>(numbers.begin(), numbers.end()));
    }
    std::vector<double> wide(numbers.begin(), numbers.end());
    if (wide.size() == 1) {
        return ImageMetadata::Value(wide[0]);
    }
    return ImageMetadata::Value(wide);
}

// A rational with a zero denominator is EXIF's "unknown": dropped when alone, 0 inside an array
// (LensSpecification's unknown apertures) so the other entries keep their positions.
std::optional<ImageMetadata::Value>
rationalValue(const Exiv2::Exifdatum& d)
{
    const Exiv2::Value& value = d.value();
    const std::size_t count = d.count();
    std::vector<double> numbers;
    numbers.reserve(count);
    bool unknown = false;
    for (std::size_t i = 0; i < count; ++i) {
        double num = 0.;
        double den = 0.;
        if (const Exiv2::URationalValue* u = dynamic_cast<const Exiv2::URationalValue*>(&value)) {
            num = (double)u->value_.at(i).first;
            den = (double)u->value_.at(i).second;
        } else if (const Exiv2::RationalValue* r = dynamic_cast<const Exiv2::RationalValue*>(&value)) {
            num = (double)r->value_.at(i).first;
            den = (double)r->value_.at(i).second;
        } else {
            return std::nullopt;
        }
        unknown = den == 0.;
        numbers.push_back(unknown ? 0. : num / den);
    }
    if (numbers.size() == 1) {
        if (unknown) {
            return std::nullopt;
        }
        return ImageMetadata::Value(numbers[0]);
    }
    return ImageMetadata::Value(numbers);
}

// Undefined bytes that are all printable are a short text such as ExifVersion's "0230".
std::optional<ImageMetadata::Value>
undefinedValue(const Exiv2::Exifdatum& d)
{
    if (const Exiv2::CommentValue* comment = dynamic_cast<const Exiv2::CommentValue*>(&d.value())) {
        return textValue(comment->comment());
    }
    const std::size_t count = d.count();
    if (count > kMaxExifValues) {
        return std::nullopt;
    }
    std::vector<std::int64_t> bytes;
    bytes.reserve(count);
    std::string text;
    bool printable = count >= 2;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t b = d.toInt64(i) & 0xff;
        bytes.push_back(b);
        if (b == 0) {
            continue;
        }
        printable = printable && b >= 0x20 && b <= 0x7e;
        text.push_back((char)b);
    }
    if (printable && !trimmedText(text).empty()) {
        return textValue(text);
    }
    return integerValue(bytes);
}

std::optional<ImageMetadata::Value>
standardExifValue(const Exiv2::Exifdatum& d)
{
    const std::size_t count = d.count();
    if (count == 0) {
        return std::nullopt;
    }
    const Exiv2::TypeId type = d.typeId();
    if (type == Exiv2::asciiString) {
        return textValue(d.toString());
    }
    if (type == Exiv2::undefined) {
        return undefinedValue(d);
    }
    if (count > kMaxExifValues) {
        return std::nullopt;
    }
    switch (type) {
    case Exiv2::unsignedRational:
    case Exiv2::signedRational:
        return rationalValue(d);
    case Exiv2::tiffFloat:
    case Exiv2::tiffDouble: {
        std::vector<double> numbers;
        for (std::size_t i = 0; i < count; ++i) {
            const double v = (double)d.toFloat(i);
            if (!std::isfinite(v)) {
                return std::nullopt;
            }
            numbers.push_back(v);
        }
        if (numbers.size() == 1) {
            return ImageMetadata::Value(numbers[0]);
        }
        return ImageMetadata::Value(numbers);
    }
    case Exiv2::unsignedByte:
    case Exiv2::signedByte:
    case Exiv2::unsignedShort:
    case Exiv2::signedShort:
    case Exiv2::unsignedLong:
    case Exiv2::signedLong:
    case Exiv2::unsignedLongLong:
    case Exiv2::signedLongLong: {
        std::vector<std::int64_t> numbers;
        numbers.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            numbers.push_back(d.toInt64(i));
        }
        return integerValue(numbers);
    }
    default:
        return std::nullopt;
    }
}

std::optional<ImageMetadata::Value>
makerNoteValue(const Exiv2::Exifdatum& d, const Exiv2::ExifData& exif)
{
    if (d.count() == 0) {
        return std::nullopt;
    }
    if (d.typeId() == Exiv2::asciiString) {
        return textValue(d.toString());
    }
    if (d.count() > kMaxExifValues) {
        return std::nullopt;
    }
    return textValue(d.print(&exif));
}

ImageMetadata
exifMetadataOf(Exiv2::Image& image)
{
    image.readMetadata();
    const Exiv2::ExifData& exif = image.exifData();
    ImageMetadata out;
    for (const Exiv2::Exifdatum& d : exif) {
        try {
            const std::string group = d.groupName();
            if (isLayoutTag(group, d.tag())) {
                continue;
            }
            const bool standard = group == kExifGroupImage || group == kExifGroupPhoto || group == kExifGroupGps;
            const bool makerNote = !standard && Exiv2::ExifTags::isMakerGroup(group);
            const std::string key = exifMetadataKey(d, group, makerNote);
            // TIFF/EP lets IFD0 repeat Exif IFD tags (DateTimeOriginal); the Exif IFD's is the
            // one EXIF readers use.
            if (key.empty() || (group != kExifGroupPhoto && out.contains(key))) {
                continue;
            }
            std::optional<ImageMetadata::Value> value = makerNote ? makerNoteValue(d, exif) : standardExifValue(d);
            if (value) {
                out.set(key, std::move(*value));
            }
        } catch (const std::exception&) {
        }
    }
    return out;
}

const char* const kLabelNames[] = { "Red", "Yellow", "Green", "Blue", "Purple" };

} // namespace

void
PhotoMetadata::initializeXmp()
{
    static std::once_flag flag;
    std::call_once(flag, [] {
        static std::mutex* toolkitLock = new std::mutex;
        Exiv2::XmpParser::initialize(&lockXmpToolkit, toolkitLock);
        Exiv2::XmpProperties::registerNs(kPhotoXmpNamespaceUri, kPhotoXmpNamespacePrefix);
        Exiv2::XmpProperties::registerNs(kDarktableNamespaceUri, "darktable");
    });
}

ImageMetadata
PhotoMetadata::exifMetadata(const std::string& imagePath, std::string* error)
{
    try {
        initializeXmp();
        std::shared_lock<std::shared_mutex> gate(xmpGate());
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(imagePath);
        if (image) {
            return exifMetadataOf(*image);
        }
        if (error) {
            *error = "Cannot open image: " + imagePath;
        }
    } catch (const std::exception& e) {
        if (error) {
            *error = std::string("Cannot read metadata of ") + imagePath + ": " + e.what();
        }
    }
    return ImageMetadata();
}

ImageMetadata
PhotoMetadata::exifMetadata(const std::uint8_t* data, std::size_t size, std::string* error)
{
    try {
        initializeXmp();
        std::shared_lock<std::shared_mutex> gate(xmpGate());
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(static_cast<const Exiv2::byte*>(data), size);
        if (image) {
            return exifMetadataOf(*image);
        }
        if (error) {
            *error = "Cannot read the metadata of an image of unknown type";
        }
    } catch (const std::exception& e) {
        if (error) {
            *error = std::string("Cannot read metadata: ") + e.what();
        }
    }
    return ImageMetadata();
}

std::string
PhotoMetadata::sidecarPath(const std::string& imagePath)
{
    return imagePath + ".xmp";
}

std::string
PhotoMetadata::takeSidecarPath(const std::string& imagePath, const std::string& takeName)
{
    return sidecarPath(imagePath + "." + takeName);
}

PhotoMetadata
PhotoMetadata::read(const std::string& imagePath)
{
    PhotoMetadata m;
    try {
        initializeXmp();
    } catch (const std::exception& e) {
        m.error = std::string("Cannot initialize XMP support: ") + e.what();
        return m;
    }
    std::shared_lock<std::shared_mutex> gate(xmpGate());
    try {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(imagePath);
        if (!image) {
            m.error = "Cannot open image: " + imagePath;
        } else {
            image->readMetadata();
            m.pixelWidth = (int)image->pixelWidth();
            m.pixelHeight = (int)image->pixelHeight();
            applyExif(image->exifData(), m);
            applyIptc(image->iptcData(), m);
            applyXmp(image->xmpData(), m);
        }
    } catch (const Exiv2::Error& e) {
        m.error = std::string("Cannot read metadata of ") + imagePath + ": " + e.what();
    } catch (const std::exception& e) {
        m.error = std::string("Cannot read metadata of ") + imagePath + ": " + e.what();
    }

    readSidecar(sidecarPath(imagePath), m);
    return m;
}

std::string
PhotoMetadata::writeSidecar(const std::string& imagePath, const PhotoUserFields& fields)
{
    try {
        initializeXmp();
        std::unique_lock<std::shared_mutex> gate(xmpGate());
        const std::string path = sidecarPath(imagePath);

        Exiv2::XmpData xmp;
        std::string packet;
        const FileRead r = readWholeFile(path, packet);
        if (r == FileRead::eFailed) {
            return "Cannot read existing sidecar: " + path;
        }
        if (r == FileRead::eOk) {
            bool parsed = false;
            try {
                parsed = decodeSidecarPacket(packet, xmp);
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

        std::string encoded;
        if (Exiv2::XmpParser::encode(encoded, xmp) != 0) {
            return "Cannot encode XMP for " + path;
        }
        std::string error;
        if (!writeFileAtomically(path, encoded, error)) {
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

namespace {
// Raws also carry uncompressed bitmaps of the raw data (a CR2's third IFD is 16 bits per channel,
// linear and scaled to the sensor's white level, so it shows almost black); only previews encoded
// for display at 8 bits per channel stand for the picture.
bool
isDisplayEncoded(const QImage& image)
{
    const QPixelFormat format = image.pixelFormat();

    return (format.channelCount() <= 0) || (format.bitsPerPixel() <= 8 * format.channelCount());
}

// Decodes the preview, at reduced size when its long edge exceeds scaleLongEdge > 0.
QImage
decodePreview(const Exiv2::PreviewImage& preview,
              int scaleLongEdge)
{
    QByteArray bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(preview.pData()), (int)preview.size());
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::ReadOnly)) {
        return QImage();
    }
    QImageReader reader(&buffer);
    const QSize size = reader.size();
    if ((scaleLongEdge > 0) && size.isValid() && (std::max(size.width(), size.height()) > scaleLongEdge)) {
        reader.setScaledSize(size.scaled(scaleLongEdge, scaleLongEdge, Qt::KeepAspectRatio));
    }

    return reader.read();
}

QImage
upright(QImage decoded,
        const Exiv2::ExifData& exif)
{
    try {
        int orientation = 1;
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

QImage
embeddedPreviewScaled(const std::string& imagePath,
                      int minLongEdge,
                      int scaleLongEdge)
{
    try {
        PhotoMetadata::initializeXmp();
        std::shared_lock<std::shared_mutex> gate(xmpGate());
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(imagePath);
        if (!image) {
            return QImage();
        }
        image->readMetadata();

        Exiv2::PreviewManager manager(*image);
        const Exiv2::PreviewPropertiesList list = manager.getPreviewProperties();
        std::vector<const Exiv2::PreviewProperties*> candidates;
        candidates.reserve(list.size());
        for (const Exiv2::PreviewProperties& p : list) {
            candidates.push_back(&p);
        }
        const auto longEdge = [](const Exiv2::PreviewProperties* p) { return std::max(p->width_, p->height_); };
        const auto isJpeg = [](const Exiv2::PreviewProperties* p) { return p->mimeType_ == "image/jpeg"; };
        const auto bigEnough = [&](const Exiv2::PreviewProperties* p) { return (minLongEdge <= 0) || (longEdge(p) >= (uint32_t)minLongEdge); };
        // JPEGs first, as a camera writes its developed rendition as one; then the smallest that is
        // big enough, then the largest of the rest.
        std::stable_sort(candidates.begin(), candidates.end(), [&](const Exiv2::PreviewProperties* a, const Exiv2::PreviewProperties* b) {
            if (isJpeg(a) != isJpeg(b)) {
                return isJpeg(a);
            }
            if (bigEnough(a) != bigEnough(b)) {
                return bigEnough(a);
            }
            return bigEnough(a) ? (longEdge(a) < longEdge(b)) : (longEdge(a) > longEdge(b));
        });

        for (const Exiv2::PreviewProperties* chosen : candidates) {
            const Exiv2::PreviewImage preview = manager.getPreviewImage(*chosen);
            QImage decoded = decodePreview(preview, scaleLongEdge);
            if (!decoded.isNull() && isDisplayEncoded(decoded)) {
                return upright(decoded, image->exifData());
            }
        }

        return QImage();
    } catch (...) {
        return QImage();
    }
}

} // namespace

QImage
PhotoMetadata::embeddedPreview(const std::string& imagePath, int minLongEdge)
{
    return embeddedPreviewScaled(imagePath, minLongEdge, 0);
}

QImage
PhotoMetadata::previewImage(const std::string& imagePath, int longEdge, bool* fromEmbedded)
{
    const auto longSide = [](const QImage& image) { return std::max(image.width(), image.height()); };

    QImage embedded = embeddedPreviewScaled(imagePath, longEdge, longEdge);
    if (!embedded.isNull() && longSide(embedded) >= longEdge) {
        if (fromEmbedded) {
            *fromEmbedded = true;
        }
        return embedded;
    }

    QImage direct;
    try {
        QImageReader reader(QString::fromStdString(imagePath));
        reader.setAutoTransform(true);
        const QSize size = reader.size();
        if (size.isValid() && std::max(size.width(), size.height()) > longEdge) {
            reader.setScaledSize(size.scaled(longEdge, longEdge, Qt::KeepAspectRatio));
        }
        direct = reader.read();
        if (!direct.isNull() && longSide(direct) > longEdge) {
            direct = direct.scaled(longEdge, longEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
    } catch (...) {
        direct = QImage();
    }

    const bool useDirect = !direct.isNull() && (embedded.isNull() || longSide(direct) > longSide(embedded));
    if (fromEmbedded) {
        *fromEmbedded = !useDirect;
    }
    return useDirect ? direct : embedded;
}

NATRON_NAMESPACE_EXIT
