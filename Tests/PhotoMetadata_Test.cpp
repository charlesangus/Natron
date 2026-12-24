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

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QBuffer>
#include <QByteArray>
#include <QImage>
#include <QString>

#include <exiv2/exiv2.hpp>

#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Photo/PhotoMetadata.h"

#include "Native/RawFixtures.h"

NATRON_NAMESPACE_USING

namespace {

class PhotoMetadataTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        std::string tmpl = (std::filesystem::temp_directory_path() / "natron_photometa_XXXXXX").string();
        ASSERT_TRUE(mkdtemp(&tmpl[0]) != nullptr);
        _dir = tmpl;
        PhotoMetadata::initializeXmp();
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(_dir, ec);
    }

    std::string makeJpeg(const std::string& name)
    {
        const std::string path = (std::filesystem::path(_dir) / name).string();
        QImage img(8, 6, QImage::Format_RGB32);
        img.fill(Qt::gray);
        EXPECT_TRUE(img.save(QString::fromStdString(path), "JPEG"));
        return path;
    }

    // XmpData::add refuses a key that is already present, so every item must go into one bag.
    static void addBag(Exiv2::XmpData& xmp, const char* key, std::initializer_list<const char*> values)
    {
        Exiv2::Value::UniquePtr v = Exiv2::Value::create(Exiv2::xmpBag);
        for (const char* value : values) {
            v->read(value);
        }
        xmp.add(Exiv2::XmpKey(key), v.get());
    }

    static void writeSidecarPacket(const std::string& imagePath, const Exiv2::XmpData& xmp)
    {
        std::string packet;
        ASSERT_EQ(0, Exiv2::XmpParser::encode(packet, xmp));
        std::ofstream out(PhotoMetadata::sidecarPath(imagePath), std::ios::binary);
        out << packet;
    }

    std::string _dir;
};

} // namespace

TEST_F(PhotoMetadataTest, MissingFileIsAnErrorNotAThrow)
{
    const PhotoMetadata m = PhotoMetadata::read((std::filesystem::path(_dir) / "nope.jpg").string());
    EXPECT_FALSE(m.ok());
    EXPECT_FALSE(m.error.empty());
}

TEST_F(PhotoMetadataTest, SidecarIsStillReadWhenTheImageCannotBe)
{
    const std::string image = (std::filesystem::path(_dir) / "odd.exr").string();
    {
        std::ofstream out(image, std::ios::binary);
        out << "not an image exiv2 knows";
    }
    PhotoUserFields fields;
    fields.rating = 4;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(image, fields));

    const PhotoMetadata m = PhotoMetadata::read(image);
    EXPECT_FALSE(m.ok());
    EXPECT_TRUE(m.hasSidecar);
    ASSERT_TRUE(m.user.rating.has_value());
    EXPECT_EQ(4, *m.user.rating);
}

TEST_F(PhotoMetadataTest, SidecarPathAppendsToFullName)
{
    EXPECT_EQ("/a/IMG_0001.CR3.xmp", PhotoMetadata::sidecarPath("/a/IMG_0001.CR3"));
}

TEST_F(PhotoMetadataTest, ReadsExifAndXmpFromImage)
{
    const std::string path = makeJpeg("a.jpg");
    {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        Exiv2::ExifData& exif = image->exifData();
        exif["Exif.Image.Make"] = "ACME";
        exif["Exif.Image.Model"] = "Cam 9";
        exif["Exif.Photo.LensModel"] = "50mm Prime";
        exif["Exif.Photo.DateTimeOriginal"] = "2021:05:06 07:08:09";
        exif["Exif.Photo.ISOSpeedRatings"] = "400";
        exif["Exif.Photo.FNumber"] = "28/10";
        exif["Exif.Photo.ExposureTime"] = "1/250";
        exif["Exif.Photo.FocalLength"] = "50/1";
        exif["Exif.Image.Orientation"] = "6";
        exif["Exif.GPSInfo.GPSLatitudeRef"] = "S";
        exif["Exif.GPSInfo.GPSLatitude"] = "10/1 30/1 0/1";
        exif["Exif.GPSInfo.GPSLongitudeRef"] = "E";
        exif["Exif.GPSInfo.GPSLongitude"] = "20/1 0/1 0/1";
        Exiv2::XmpData& xmp = image->xmpData();
        addBag(xmp, "Xmp.dc.subject", { "landscape", "mountain" });
        xmp["Xmp.xmp.Rating"] = "4";
        xmp["Xmp.xmp.Label"] = "Green";
        image->writeMetadata();
    }

    const PhotoMetadata m = PhotoMetadata::read(path);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_FALSE(m.hasSidecar);
    EXPECT_EQ("ACME", m.make);
    EXPECT_EQ("Cam 9", m.model);
    EXPECT_EQ("50mm Prime", m.lens);
    EXPECT_EQ("2021-05-06T07:08:09", m.captureTime);
    ASSERT_TRUE(m.iso.has_value());
    EXPECT_EQ(400, *m.iso);
    ASSERT_TRUE(m.aperture.has_value());
    EXPECT_NEAR(2.8, *m.aperture, 1e-4);
    ASSERT_TRUE(m.shutterSeconds.has_value());
    EXPECT_NEAR(1. / 250., *m.shutterSeconds, 1e-6);
    ASSERT_TRUE(m.focalLengthMm.has_value());
    EXPECT_NEAR(50., *m.focalLengthMm, 1e-4);
    ASSERT_TRUE(m.orientation.has_value());
    EXPECT_EQ(6, *m.orientation);
    ASSERT_TRUE(m.gps.has_value());
    EXPECT_NEAR(-10.5, m.gps->latitude, 1e-6);
    EXPECT_NEAR(20., m.gps->longitude, 1e-6);
    EXPECT_EQ(8, m.pixelWidth);
    EXPECT_EQ(6, m.pixelHeight);
    ASSERT_EQ(2u, m.user.keywords.size());
    EXPECT_EQ("landscape", m.user.keywords[0]);
    EXPECT_EQ("mountain", m.user.keywords[1]);
    ASSERT_TRUE(m.user.rating.has_value());
    EXPECT_EQ(4, *m.user.rating);
    EXPECT_EQ(PhotoColorLabel::eGreen, m.user.colorLabel);
}

TEST_F(PhotoMetadataTest, SidecarOverridesImage)
{
    const std::string path = makeJpeg("b.jpg");
    {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        image->exifData()["Exif.Image.Make"] = "ACME";
        addBag(image->xmpData(), "Xmp.dc.subject", { "fromImage" });
        image->xmpData()["Xmp.xmp.Rating"] = "2";
        image->writeMetadata();
    }
    {
        Exiv2::XmpData xmp;
        addBag(xmp, "Xmp.dc.subject", { "fromSidecar" });
        xmp["Xmp.xmp.Rating"] = "-1";
        xmp["Xmp.nucleon.Pick"] = "1";
        writeSidecarPacket(path, xmp);
    }

    const PhotoMetadata m = PhotoMetadata::read(path);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_TRUE(m.hasSidecar);
    EXPECT_TRUE(m.warning.empty()) << m.warning;
    EXPECT_EQ("ACME", m.make);
    ASSERT_EQ(1u, m.user.keywords.size());
    EXPECT_EQ("fromSidecar", m.user.keywords[0]);
    EXPECT_TRUE(m.user.rejected);
    EXPECT_FALSE(m.user.rating.has_value());
    EXPECT_TRUE(m.user.picked);
}

TEST_F(PhotoMetadataTest, UnparseableSidecarWarnsAndKeepsImageData)
{
    const std::string path = makeJpeg("c.jpg");
    {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        image->exifData()["Exif.Image.Make"] = "ACME";
        image->writeMetadata();
    }
    {
        std::ofstream out(PhotoMetadata::sidecarPath(path), std::ios::binary);
        out << "this is <not xmp";
    }

    const PhotoMetadata m = PhotoMetadata::read(path);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_FALSE(m.warning.empty());
    EXPECT_EQ("ACME", m.make);
}

namespace {

// 160x90 thumbnail, top-left pixel red, everything else blue.
QByteArray
makeThumbJpeg()
{
    QImage thumb(160, 90, QImage::Format_RGB32);
    thumb.fill(Qt::blue);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            thumb.setPixel(x, y, qRgb(255, 0, 0));
        }
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    thumb.save(&buffer, "JPEG", 100);
    return bytes;
}

bool
isMostlyRed(QRgb c)
{
    return qRed(c) > 150 && qBlue(c) < 100;
}

} // namespace

TEST_F(PhotoMetadataTest, EmbeddedPreviewIsRotatedByOrientation)
{
    const std::string path = makeJpeg("p.jpg");
    const QByteArray thumb = makeThumbJpeg();
    {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        Exiv2::ExifThumb exifThumb(image->exifData());
        exifThumb.setJpegThumbnail((const Exiv2::byte*)thumb.constData(), (size_t)thumb.size());
        image->exifData()["Exif.Image.Orientation"] = (uint16_t)6;
        image->writeMetadata();
    }

    // Orientation 6 rotates 90 degrees clockwise: the top-left corner ends up top-right.
    const QImage preview = PhotoMetadata::embeddedPreview(path, 1);
    ASSERT_FALSE(preview.isNull());
    EXPECT_EQ(90, preview.width());
    EXPECT_EQ(160, preview.height());
    EXPECT_TRUE(isMostlyRed(preview.pixel(preview.width() - 2, 1)));
    EXPECT_FALSE(isMostlyRed(preview.pixel(1, 1)));
}

TEST_F(PhotoMetadataTest, EmbeddedPreviewWithoutOrientationKeepsSize)
{
    const std::string path = makeJpeg("q.jpg");
    const QByteArray thumb = makeThumbJpeg();
    {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        Exiv2::ExifThumb exifThumb(image->exifData());
        exifThumb.setJpegThumbnail((const Exiv2::byte*)thumb.constData(), (size_t)thumb.size());
        image->writeMetadata();
    }

    const QImage preview = PhotoMetadata::embeddedPreview(path, 100000);
    ASSERT_FALSE(preview.isNull());
    EXPECT_EQ(160, preview.width());
    EXPECT_EQ(90, preview.height());
    EXPECT_TRUE(isMostlyRed(preview.pixel(1, 1)));
}

TEST_F(PhotoMetadataTest, EmbeddedPreviewIsNullWithoutThumbnail)
{
    const std::string path = makeJpeg("r.jpg");
    EXPECT_TRUE(PhotoMetadata::embeddedPreview(path, 1).isNull());
    EXPECT_TRUE(PhotoMetadata::embeddedPreview((std::filesystem::path(_dir) / "missing.jpg").string(), 1).isNull());
}

// The CR2's smallest preview over 512 pixels is a 592x395 bitmap of linear raw values at 16 bits per
// channel, nearly black on screen; the tile must come from the camera's JPEG instead.
TEST_F(PhotoMetadataTest, RawPreviewIsTheCamerasJpegNotItsLinearBitmap)
{
    const QImage preview = PhotoMetadata::previewImage(bayerFixture().path(), 512);
    ASSERT_FALSE(preview.isNull());
    EXPECT_EQ(512, std::max(preview.width(), preview.height()));
    EXPECT_GT(preview.width(), preview.height()) << "orientation 1 keeps the landscape frame";
    double sum = 0.;
    for (int y = 0; y < preview.height(); ++y) {
        for (int x = 0; x < preview.width(); ++x) {
            sum += qGray(preview.pixel(x, y));
        }
    }
    const double mean = sum / (double)(preview.width() * preview.height());
    EXPECT_GT(mean, 40.) << "the linear bitmap averages about 12 of 255";
}

namespace {

std::string
slurp(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

Exiv2::XmpData
decodeSidecar(const std::string& path)
{
    Exiv2::XmpData xmp;
    EXPECT_EQ(0, Exiv2::XmpParser::decode(xmp, slurp(path)));
    return xmp;
}

std::vector<std::string>
historyDatums(const Exiv2::XmpData& xmp)
{
    std::vector<std::string> out;
    for (Exiv2::XmpData::const_iterator it = xmp.begin(); it != xmp.end(); ++it) {
        if (it->key().compare(0, 21, "Xmp.darktable.history") == 0) {
            out.push_back(it->key() + "=" + it->toString());
        }
    }
    return out;
}

std::string
xmpValue(const Exiv2::XmpData& xmp, const char* key)
{
    Exiv2::XmpData::const_iterator it = xmp.findKey(Exiv2::XmpKey(key));
    return it == xmp.end() ? std::string("<absent>") : it->toString();
}

} // namespace

TEST_F(PhotoMetadataTest, WriteSidecarKeepsDarktableHistory)
{
    const std::string image = makeJpeg("w.jpg");
    const std::string sidecar = PhotoMetadata::sidecarPath(image);
    std::filesystem::copy_file(std::string(NATRON_TESTS_FIXTURES_DIR "/photo/darktable-sidecar.xmp"), sidecar);

    const Exiv2::XmpData before = decodeSidecar(sidecar);
    const std::vector<std::string> historyBefore = historyDatums(before);
    ASSERT_FALSE(historyBefore.empty());
    EXPECT_EQ("1", xmpValue(before, "Xmp.xmp.Rating"));

    PhotoUserFields fields;
    fields.rating = 4;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(image, fields));

    const Exiv2::XmpData after = decodeSidecar(sidecar);
    EXPECT_EQ("4", xmpValue(after, "Xmp.xmp.Rating"));
    EXPECT_EQ(historyBefore, historyDatums(after));
    EXPECT_EQ(xmpValue(before, "Xmp.darktable.history_end"), xmpValue(after, "Xmp.darktable.history_end"));
    EXPECT_EQ(xmpValue(before, "Xmp.darktable.xmp_version"), xmpValue(after, "Xmp.darktable.xmp_version"));
}

TEST_F(PhotoMetadataTest, WriteSidecarRoundTripsOwnedFields)
{
    const std::string image = makeJpeg("rt.jpg");

    PhotoUserFields fields;
    fields.keywords = { "harbour", "dusk" };
    fields.hierarchicalKeywords = { "place|harbour", "time|dusk" };
    fields.title = "Evening";
    fields.caption = "Boats at dusk";
    fields.rating = 3;
    fields.picked = true;
    fields.colorLabel = PhotoColorLabel::ePurple;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(image, fields));

    PhotoMetadata m = PhotoMetadata::read(image);
    ASSERT_TRUE(m.ok());
    EXPECT_TRUE(m.hasSidecar);
    EXPECT_EQ(fields.keywords, m.user.keywords);
    EXPECT_EQ(fields.hierarchicalKeywords, m.user.hierarchicalKeywords);
    EXPECT_EQ("Evening", m.user.title);
    EXPECT_EQ("Boats at dusk", m.user.caption);
    ASSERT_TRUE(m.user.rating.has_value());
    EXPECT_EQ(3, *m.user.rating);
    EXPECT_TRUE(m.user.picked);
    EXPECT_FALSE(m.user.rejected);
    EXPECT_EQ(PhotoColorLabel::ePurple, m.user.colorLabel);

    PhotoUserFields rejected;
    rejected.rejected = true;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(image, rejected));
    m = PhotoMetadata::read(image);
    EXPECT_TRUE(m.user.rejected);
    EXPECT_FALSE(m.user.rating.has_value());
    EXPECT_FALSE(m.user.picked);
    EXPECT_EQ(PhotoColorLabel::eNone, m.user.colorLabel);
    EXPECT_TRUE(m.user.keywords.empty());
    EXPECT_EQ("", m.user.title);

    const Exiv2::XmpData xmp = decodeSidecar(PhotoMetadata::sidecarPath(image));
    EXPECT_EQ("<absent>", xmpValue(xmp, "Xmp.xmp.Label"));
    EXPECT_EQ("<absent>", xmpValue(xmp, "Xmp.darktable.colorlabels"));
}

TEST_F(PhotoMetadataTest, WriteSidecarBacksUpAnUnparseableSidecar)
{
    const std::string image = makeJpeg("bad.jpg");
    const std::string sidecar = PhotoMetadata::sidecarPath(image);
    const std::string garbage = "<x:xmpmeta this is not <<< xml";
    {
        std::ofstream out(sidecar, std::ios::binary);
        out << garbage;
    }

    PhotoUserFields fields;
    fields.rating = 2;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(image, fields));

    EXPECT_EQ(garbage, slurp(sidecar + ".bak"));
    const PhotoMetadata m = PhotoMetadata::read(image);
    ASSERT_TRUE(m.user.rating.has_value());
    EXPECT_EQ(2, *m.user.rating);
}

TEST_F(PhotoMetadataTest, DanglingSidecarSymlinkIsAnErrorNotMissing)
{
    const std::string image = makeJpeg("dl.jpg");
    const std::string sidecar = PhotoMetadata::sidecarPath(image);
    std::error_code ec;
    std::filesystem::create_symlink((std::filesystem::path(_dir) / "nowhere.xmp"), sidecar, ec);
    ASSERT_FALSE(ec);

    const PhotoMetadata m = PhotoMetadata::read(image);
    EXPECT_TRUE(m.hasSidecar);
    EXPECT_FALSE(m.warning.empty());
    EXPECT_FALSE(PhotoMetadata::writeSidecar(image, PhotoUserFields()).empty());
    EXPECT_TRUE(std::filesystem::is_symlink(std::filesystem::symlink_status(sidecar)));
}

TEST_F(PhotoMetadataTest, StandardLabelWinsOverDarktableColorLabels)
{
    const std::string path = makeJpeg("lbl.jpg");
    Exiv2::XmpData xmp;
    xmp["Xmp.xmp.Label"] = "Blue";
    xmp["Xmp.darktable.colorlabels"] = "0";
    writeSidecarPacket(path, xmp);
    EXPECT_EQ(PhotoColorLabel::eBlue, PhotoMetadata::read(path).user.colorLabel);
}

TEST_F(PhotoMetadataTest, WriteSidecarReportsAnUnwritableLocation)
{
    PhotoUserFields fields;
    EXPECT_FALSE(PhotoMetadata::writeSidecar((std::filesystem::path(_dir) / "no" / "such" / "a.jpg").string(), fields).empty());
}

TEST_F(PhotoMetadataTest, SidecarOverridesEveryCatalogField)
{
    const std::string path = makeJpeg("ov.jpg");
    {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        Exiv2::ExifData& exif = image->exifData();
        exif["Exif.Image.Make"] = "ACME";
        exif["Exif.Image.Model"] = "Cam 9";
        exif["Exif.Photo.LensModel"] = "50mm Prime";
        exif["Exif.Photo.DateTimeOriginal"] = "2021:05:06 07:08:09";
        exif["Exif.Photo.ISOSpeedRatings"] = "400";
        exif["Exif.Photo.FNumber"] = "28/10";
        exif["Exif.Photo.ExposureTime"] = "1/250";
        exif["Exif.Photo.FocalLength"] = "50/1";
        exif["Exif.Image.Orientation"] = "6";
        exif["Exif.GPSInfo.GPSLatitudeRef"] = "S";
        exif["Exif.GPSInfo.GPSLatitude"] = "10/1 30/1 0/1";
        exif["Exif.GPSInfo.GPSLongitudeRef"] = "E";
        exif["Exif.GPSInfo.GPSLongitude"] = "20/1 0/1 0/1";
        image->writeMetadata();
    }
    {
        Exiv2::XmpData xmp;
        xmp["Xmp.tiff.Make"] = "Other";
        xmp["Xmp.tiff.Model"] = "Body 2";
        xmp["Xmp.exifEX.LensModel"] = "85mm Portrait";
        xmp["Xmp.exif.DateTimeOriginal"] = "2022-01-02T03:04:05.25+01:00";
        xmp["Xmp.exif.ISOSpeedRatings"] = "1600";
        xmp["Xmp.exif.FNumber"] = "4/1";
        xmp["Xmp.exif.ExposureTime"] = "1/60";
        xmp["Xmp.exif.FocalLength"] = "85/1";
        xmp["Xmp.tiff.Orientation"] = "8";
        xmp["Xmp.exif.GPSLatitude"] = "48,51.5N";
        xmp["Xmp.exif.GPSLongitude"] = "2,17,45W";
        xmp["Xmp.exif.GPSAltitude"] = "35/1";
        xmp["Xmp.exif.PixelXDimension"] = "4000";
        xmp["Xmp.exif.PixelYDimension"] = "3000";
        writeSidecarPacket(path, xmp);
    }

    const PhotoMetadata m = PhotoMetadata::read(path);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_TRUE(m.warning.empty()) << m.warning;
    EXPECT_EQ("Other", m.make);
    EXPECT_EQ("Body 2", m.model);
    EXPECT_EQ("85mm Portrait", m.lens);
    EXPECT_EQ("2022-01-02T03:04:05", m.captureTime);
    ASSERT_TRUE(m.iso.has_value());
    EXPECT_EQ(1600, *m.iso);
    ASSERT_TRUE(m.aperture.has_value());
    EXPECT_NEAR(4., *m.aperture, 1e-6);
    ASSERT_TRUE(m.shutterSeconds.has_value());
    EXPECT_NEAR(1. / 60., *m.shutterSeconds, 1e-9);
    ASSERT_TRUE(m.focalLengthMm.has_value());
    EXPECT_NEAR(85., *m.focalLengthMm, 1e-6);
    ASSERT_TRUE(m.orientation.has_value());
    EXPECT_EQ(8, *m.orientation);
    ASSERT_TRUE(m.gps.has_value());
    EXPECT_NEAR(48. + 51.5 / 60., m.gps->latitude, 1e-9);
    EXPECT_NEAR(-(2. + 17. / 60. + 45. / 3600.), m.gps->longitude, 1e-9);
    ASSERT_TRUE(m.gps->altitude.has_value());
    EXPECT_NEAR(35., *m.gps->altitude, 1e-9);
    // The decoded image size wins over XMP dimensions.
    EXPECT_EQ(8, m.pixelWidth);
    EXPECT_EQ(6, m.pixelHeight);
}

TEST_F(PhotoMetadataTest, ClearedFieldsStayClearedOverImageMetadata)
{
    const std::string image = makeJpeg("clr.jpg");
    {
        Exiv2::Image::UniquePtr img = Exiv2::ImageFactory::open(image);
        ASSERT_TRUE(img != nullptr);
        img->readMetadata();
        Exiv2::XmpData& xmp = img->xmpData();
        addBag(xmp, "Xmp.dc.subject", { "embedded" });
        addBag(xmp, "Xmp.lr.hierarchicalSubject", { "a|embedded" });
        xmp["Xmp.dc.title"] = "lang=\"x-default\" Embedded title";
        xmp["Xmp.dc.description"] = "lang=\"x-default\" Embedded caption";
        xmp["Xmp.xmp.Rating"] = "4";
        xmp["Xmp.xmp.Label"] = "Green";
        img->writeMetadata();
    }

    PhotoMetadata m = PhotoMetadata::read(image);
    ASSERT_TRUE(m.ok()) << m.error;
    ASSERT_EQ(1u, m.user.keywords.size());
    EXPECT_EQ("Embedded title", m.user.title);
    ASSERT_TRUE(m.user.rating.has_value());

    ASSERT_EQ("", PhotoMetadata::writeSidecar(image, PhotoUserFields()));
    m = PhotoMetadata::read(image);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_TRUE(m.warning.empty()) << m.warning;
    EXPECT_TRUE(m.user.keywords.empty());
    EXPECT_TRUE(m.user.hierarchicalKeywords.empty());
    EXPECT_EQ("", m.user.title);
    EXPECT_EQ("", m.user.caption);
    EXPECT_FALSE(m.user.rating.has_value());
    EXPECT_FALSE(m.user.rejected);
    EXPECT_FALSE(m.user.picked);
    EXPECT_EQ(PhotoColorLabel::eNone, m.user.colorLabel);
}

TEST_F(PhotoMetadataTest, AlternativeExifTagsFillCatalogFields)
{
    const std::string path = makeJpeg("alt.jpg");
    {
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        Exiv2::ExifData& exif = image->exifData();
        exif["Exif.Image.Make"] = "ACME";
        exif["Exif.Photo.LensSpecification"] = "24/1 70/1 28/10 28/10";
        exif["Exif.Photo.SensitivityType"] = (uint16_t)2;
        exif["Exif.Photo.RecommendedExposureIndex"] = (uint32_t)800;
        exif["Exif.Image.FNumber"] = "56/10";
        exif["Exif.Image.ExposureTime"] = "1/30";
        exif["Exif.Image.FocalLength"] = "35/1";
        image->writeMetadata();
    }

    const PhotoMetadata m = PhotoMetadata::read(path);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_EQ(0u, m.lens.find("24-70mm")) << m.lens;
    ASSERT_TRUE(m.iso.has_value());
    EXPECT_EQ(800, *m.iso);
    ASSERT_TRUE(m.aperture.has_value());
    EXPECT_NEAR(5.6, *m.aperture, 1e-4);
    ASSERT_TRUE(m.shutterSeconds.has_value());
    EXPECT_NEAR(1. / 30., *m.shutterSeconds, 1e-6);
    ASSERT_TRUE(m.focalLengthMm.has_value());
    EXPECT_NEAR(35., *m.focalLengthMm, 1e-4);
}

TEST_F(PhotoMetadataTest, EmptySidecarWarnsAndIsBackedUpOnWrite)
{
    const std::string image = makeJpeg("empty.jpg");
    const std::string sidecar = PhotoMetadata::sidecarPath(image);
    {
        std::ofstream out(sidecar, std::ios::binary);
    }

    PhotoMetadata m = PhotoMetadata::read(image);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_TRUE(m.hasSidecar);
    EXPECT_FALSE(m.warning.empty());

    PhotoUserFields fields;
    fields.rating = 3;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(image, fields));
    EXPECT_TRUE(std::filesystem::exists(sidecar + ".bak"));
    EXPECT_EQ("", slurp(sidecar + ".bak"));

    m = PhotoMetadata::read(image);
    EXPECT_TRUE(m.warning.empty()) << m.warning;
    ASSERT_TRUE(m.user.rating.has_value());
    EXPECT_EQ(3, *m.user.rating);
}

TEST_F(PhotoMetadataTest, UnreadableSidecarWarnsAndKeepsImageData)
{
    const std::string image = makeJpeg("unreadable.jpg");
    {
        Exiv2::Image::UniquePtr img = Exiv2::ImageFactory::open(image);
        ASSERT_TRUE(img != nullptr);
        img->readMetadata();
        img->exifData()["Exif.Image.Make"] = "ACME";
        img->writeMetadata();
    }
    // A directory exists but cannot be read as a file, even by root.
    ASSERT_TRUE(std::filesystem::create_directory(PhotoMetadata::sidecarPath(image)));

    const PhotoMetadata m = PhotoMetadata::read(image);
    ASSERT_TRUE(m.ok()) << m.error;
    EXPECT_TRUE(m.hasSidecar);
    EXPECT_FALSE(m.warning.empty());
    EXPECT_EQ("ACME", m.make);

    EXPECT_FALSE(PhotoMetadata::writeSidecar(image, PhotoUserFields()).empty());
}

namespace {

// Each packet declares a namespace exiv2 has not seen, so decoding it registers that namespace
// while other threads encode.
std::string
packetWithNamespace(const std::string& prefix)
{
    return "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
           "<rdf:Description rdf:about=\"\" xmlns:"
        + prefix + "=\"http://example.com/" + prefix + "/\" " + prefix + ":Note=\"kept\"/></rdf:RDF></x:xmpmeta>";
}

} // namespace

TEST_F(PhotoMetadataTest, ConcurrentReadWriteAndPreview)
{
    const int threadCount = 6;
    const int iterations = 8;
    const QByteArray thumb = makeThumbJpeg();
    std::vector<std::string> images;
    for (int t = 0; t < threadCount; ++t) {
        const std::string path = makeJpeg("mt" + std::to_string(t) + ".jpg");
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        ASSERT_TRUE(image != nullptr);
        image->readMetadata();
        Exiv2::ExifThumb exifThumb(image->exifData());
        exifThumb.setJpegThumbnail((const Exiv2::byte*)thumb.constData(), (size_t)thumb.size());
        image->writeMetadata();
        images.push_back(path);
    }

    std::atomic<int> failures(0);
    std::vector<std::thread> threads;
    for (int t = 0; t < threadCount; ++t) {
        threads.emplace_back([&, t] {
            const std::string& image = images[(size_t)t];
            for (int i = 0; i < iterations; ++i) {
                const std::string prefix = "mt" + std::to_string(t) + "x" + std::to_string(i);
                {
                    std::ofstream out(PhotoMetadata::sidecarPath(image), std::ios::binary | std::ios::trunc);
                    out << packetWithNamespace(prefix);
                }
                PhotoUserFields fields;
                fields.rating = i % 6;
                fields.keywords = { prefix };
                if (!PhotoMetadata::writeSidecar(image, fields).empty()) {
                    ++failures;
                }
                const PhotoMetadata m = PhotoMetadata::read(image);
                if (!m.ok() || !m.warning.empty() || !m.user.rating || *m.user.rating != i % 6
                    || m.user.keywords != fields.keywords) {
                    ++failures;
                }
                if (PhotoMetadata::embeddedPreview(image, 1).isNull()) {
                    ++failures;
                }
            }
        });
    }
    for (std::thread& th : threads) {
        th.join();
    }
    EXPECT_EQ(0, failures.load());

    for (int t = 0; t < threadCount; ++t) {
        const std::string key = "Xmp.mt" + std::to_string(t) + "x" + std::to_string(iterations - 1) + ".Note";
        EXPECT_EQ("kept", xmpValue(decodeSidecar(PhotoMetadata::sidecarPath(images[(size_t)t])), key.c_str()));
    }
}

TEST_F(PhotoMetadataTest, ExifMetadataOfAMissingFileIsEmptyWithAnError)
{
    std::string error;
    const ImageMetadata exif = PhotoMetadata::exifMetadata((std::filesystem::path(_dir) / "nope.cr2").string(), &error);
    EXPECT_TRUE(exif.empty());
    EXPECT_FALSE(error.empty());
}

// The Library's EXIF list and its catalog summary read the same tags a Read node shows.
TEST_F(PhotoMetadataTest, ExifMetadataOfARawFromPathAndMemoryAgreeWithTheSummary)
{
    const std::string path = bayerFixture().path();
    std::string error;
    const ImageMetadata fromPath = PhotoMetadata::exifMetadata(path, &error);
    ASSERT_FALSE(fromPath.empty()) << error;
    const std::string bytes = slurp(path);
    ASSERT_FALSE(bytes.empty());
    const ImageMetadata fromMemory = PhotoMetadata::exifMetadata(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), &error);
    EXPECT_TRUE(fromPath == fromMemory);

    const PhotoMetadata summary = PhotoMetadata::read(path);
    ASSERT_TRUE(summary.ok()) << summary.error;
    ASSERT_TRUE(summary.shutterSeconds.has_value());
    ASSERT_TRUE(fromPath.getDouble("exif/ExposureTime").has_value());
    EXPECT_NEAR(*summary.shutterSeconds, *fromPath.getDouble("exif/ExposureTime"), 1e-9);
    ASSERT_TRUE(summary.aperture.has_value());
    ASSERT_TRUE(fromPath.getDouble("exif/FNumber").has_value());
    EXPECT_NEAR(*summary.aperture, *fromPath.getDouble("exif/FNumber"), 1e-9);
    ASSERT_TRUE(summary.iso.has_value());
    EXPECT_EQ(summary.iso, fromPath.getInt("exif/PhotographicSensitivity"));
    EXPECT_EQ(std::optional<std::string>(summary.model), fromPath.getString("exif/Model"));
}
