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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QDir>
#include <QTemporaryDir>

#include "Engine/Nodes/IO/LayeredDocs/LayeredImageInput.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/RectI.h"
#include "Serialization/Bundle/ZipStore.h"

NATRON_NAMESPACE_USING

namespace {
const std::vector<std::string> kRgba = { "R", "G", "B", "A" };

std::string
fixture(const char* name)
{
    return std::string(NATRON_TESTS_FIXTURES_DIR "/layered/") + name;
}

std::optional<std::string>
subimageNameOf(const OIIO::ImageSpec& spec)
{
    const OIIO::ParamValue* value = spec.find_attribute("oiio:subimagename", OIIO::TypeDesc::STRING);

    return value ? std::optional<std::string>(value->get_string()) : std::nullopt;
}

// Every pixel of `subimage` over its data window, top row first.
std::vector<float>
pixelsOf(const std::string& path,
         const OiioReadSupport::Header& header,
         int subimage)
{
    const OIIO::ImageSpec& spec = header.subimages[(std::size_t)subimage];
    const RectI window = OiioReadSupport::dataWindowOf(spec);
    const std::size_t rowValues = (std::size_t)window.width() * (std::size_t)spec.nchannels;
    std::vector<float> bottomUp(rowValues * (std::size_t)window.height());
    std::string error;
    EXPECT_TRUE(OiioReadSupport::decode(path, subimage, 0, spec.nchannels, window, bottomUp.data(), rowValues, &error)) << error;

    std::vector<float> topDown(bottomUp.size());
    for (int row = 0; row < window.height(); ++row) {
        std::copy(bottomUp.begin() + (std::ptrdiff_t)(rowValues * (std::size_t)row), bottomUp.begin() + (std::ptrdiff_t)(rowValues * (std::size_t)(row + 1)), topDown.begin() + (std::ptrdiff_t)(rowValues * (std::size_t)(window.height() - 1 - row)));
    }

    return topDown;
}

void
expectConstant(const std::vector<float>& pixels,
               const std::vector<float>& value,
               float tolerance = 0.f)
{
    ASSERT_FALSE(value.empty());
    ASSERT_EQ(0u, pixels.size() % value.size());
    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        const float want = value[i % value.size()];
        if (std::abs(pixels[i] - want) > tolerance && ++mismatches <= 5) {
            ADD_FAILURE() << "value " << i << ": got " << pixels[i] << ", want " << want;
        }
    }
    EXPECT_EQ(0u, mismatches);
}

std::uint32_t
crcOf(const std::string& bytes)
{
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const char c : bytes) {
        crc ^= (std::uint32_t)(unsigned char)c;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }

    return crc ^ 0xFFFFFFFFu;
}

std::string
pngBe32(std::uint32_t value)
{
    return std::string { (char)(value >> 24), (char)((value >> 16) & 0xFF), (char)((value >> 8) & 0xFF), (char)(value & 0xFF) };
}

std::string
pngChunk(const std::string& type,
         const std::string& data)
{
    return pngBe32((std::uint32_t)data.size()) + type + data + pngBe32(crcOf(type + data));
}

// A PNG that claims to be `width` by `height` 8-bit RGBA pixels but holds only a few bytes.
std::string
claimingPng(std::uint32_t width,
            std::uint32_t height)
{
    const std::string signature = std::string { (char)0x89, 'P', 'N', 'G', '\r', '\n', (char)0x1A, '\n' };
    const std::string header = pngBe32(width) + pngBe32(height) + std::string { 8, 6, 0, 0, 0 };

    return signature + pngChunk("IHDR", header) + pngChunk("IDAT", std::string { 0x78, 0x01, 0x03, 0x00 }) + pngChunk("IEND", std::string());
}

// An OpenRaster archive whose stack.xml is `stack` inside a 2 by 2 image, with `members` besides.
std::string
writeOra(const QTemporaryDir& dir,
         const std::string& name,
         const std::string& stack,
         const std::vector<std::pair<std::string, std::string>>& members)
{
    const std::string path = (dir.path() + QString::fromUtf8("/")).toStdString() + name;
    Serialization::ZipWriter writer(path, "image/openraster");
    const std::string stackXml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<image w=\"2\" h=\"2\"><stack>" + stack + "</stack></image>\n";

    writer.addMember("stack.xml", std::as_bytes(std::span<const char>(stackXml.data(), stackXml.size())));
    for (const std::pair<std::string, std::string>& member : members) {
        writer.addMember(member.first, std::as_bytes(std::span<const char>(member.second.data(), member.second.size())));
    }
    writer.finish();

    return path;
}

class NativeReadOraTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        OiioReadSupport::clearHeaderCache();
        LayeredDocs::clearDocumentCache();
    }

    std::shared_ptr<const OiioReadSupport::Header> headerOf(const std::string& path)
    {
        std::string error;
        std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error);
        EXPECT_TRUE(bool(header)) << path << ": " << error;

        return header;
    }

    ImageMetadata metadataOf(const std::string& path)
    {
        const std::shared_ptr<const OiioReadSupport::Header> header = headerOf(path);

        return header && !header->subimages.empty() ? OiioReadSupport::attributeMetadata(path, header->subimages[0]) : ImageMetadata();
    }
};
} // namespace

TEST_F(NativeReadOraTest, OraIsReadByTheInTreeFormat)
{
    EXPECT_EQ("natron_ora", OiioReadSupport::formatNameForExtension("ora"));
    EXPECT_TRUE(OiioReadSupport::isReadablePath(fixture("nested.ora")));

    std::string error;
    OIIO::ImageInput::unique_ptr input = LayeredDocs::open(fixture("nested.ora"), "natron_ora", &error);
    ASSERT_TRUE(bool(input)) << error;
    EXPECT_EQ(std::string("natron_ora"), input->format_name());
    EXPECT_TRUE(input->supports("multiimage"));
}

TEST_F(NativeReadOraTest, NestedStacksBecomeGroupedLayersBottomToTop)
{
    const std::shared_ptr<const OiioReadSupport::Header> header = headerOf(fixture("nested.ora"));
    ASSERT_TRUE(bool(header));
    ASSERT_EQ(6u, header->subimages.size());

    const char* const ids[] = { "Background", "Color_2", "Group_A_Deep_Leaf", "Group_A_Inner", "Top_Layer" };
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(std::optional<std::string>(ids[i]), subimageNameOf(header->subimages[(std::size_t)i + 1])) << i;
    }
    for (const OIIO::ImageSpec& spec : header->subimages) {
        EXPECT_EQ(8, spec.full_width);
        EXPECT_EQ(6, spec.full_height);
        EXPECT_EQ(OIIO::TypeDesc::UINT8, spec.format);
        EXPECT_EQ(kRgba, spec.channelnames);
    }
    EXPECT_FALSE(subimageNameOf(header->subimages[0]));

    struct Window {
        int x, y, width, height;
    };
    const Window windows[] = { { 0, 0, 8, 6 }, { 6, 4, 2, 2 }, { 1, 1, 1, 1 }, { 2, 1, 2, 2 }, { 2, 1, 4, 3 } };
    for (int i = 0; i < 5; ++i) {
        const OIIO::ImageSpec& spec = header->subimages[(std::size_t)i + 1];
        SCOPED_TRACE(ids[i]);
        EXPECT_EQ(windows[i].x, spec.x);
        EXPECT_EQ(windows[i].y, spec.y);
        EXPECT_EQ(windows[i].width, spec.width);
        EXPECT_EQ(windows[i].height, spec.height);
    }

    std::vector<OiioReadSupport::FileLayer> layers;
    OiioReadSupport::fileLayers(*header, &layers);
    ASSERT_EQ(5u, layers.size());
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(ids[i], layers[(std::size_t)i].desc.getLayerID());
        EXPECT_EQ(i + 1, layers[(std::size_t)i].subimage);
    }
}

TEST_F(NativeReadOraTest, LayerPixelsComeFromTheirPngs)
{
    const std::string path = fixture("nested.ora");
    const std::shared_ptr<const OiioReadSupport::Header> header = headerOf(path);
    ASSERT_TRUE(bool(header));
    ASSERT_EQ(6u, header->subimages.size());

    expectConstant(pixelsOf(path, *header, 1), { 64.f / 255.f, 64.f / 255.f, 64.f / 255.f, 1.f }, 1e-6f);
    expectConstant(pixelsOf(path, *header, 2), { 1.f, 1.f, 0.f, 1.f });
    expectConstant(pixelsOf(path, *header, 3), { 0.f, 0.f, 1.f, 1.f });
    expectConstant(pixelsOf(path, *header, 4), { 0.f, 1.f, 0.f, 1.f });
    expectConstant(pixelsOf(path, *header, 5), { 1.f, 0.f, 0.f, 1.f });
}

TEST_F(NativeReadOraTest, TheStoredMergedImageIsTheComposite)
{
    const std::string path = fixture("nested.ora");
    const std::shared_ptr<const OiioReadSupport::Header> header = headerOf(path);
    ASSERT_TRUE(bool(header));
    ASSERT_FALSE(header->subimages.empty());

    const OIIO::ImageSpec& composite = header->subimages[0];
    EXPECT_EQ(0, composite.x);
    EXPECT_EQ(0, composite.y);
    EXPECT_EQ(8, composite.width);
    EXPECT_EQ(6, composite.height);
    expectConstant(pixelsOf(path, *header, 0), { 10.f / 255.f, 20.f / 255.f, 30.f / 255.f, 1.f }, 1e-6f);
    EXPECT_EQ(std::optional<std::string>("stored"), metadataOf(path).getString("layered/composite"));
}

TEST_F(NativeReadOraTest, StackAttributesBecomeLayerMetadata)
{
    const ImageMetadata metadata = metadataOf(fixture("nested.ora"));

    EXPECT_EQ(std::optional<std::string>("Top Layer"), metadata.getString("layered/Top_Layer/name"));
    EXPECT_EQ(std::optional<std::string>("svg:multiply"), metadata.getString("layered/Top_Layer/blendMode"));
    EXPECT_EQ(std::optional<double>(0.5), metadata.getDouble("layered/Top_Layer/opacity"));
    EXPECT_EQ(std::optional<int>(1), metadata.getInt("layered/Top_Layer/visible"));
    EXPECT_EQ(std::optional<std::string>("svg:src-over"), metadata.getString("layered/Background/blendMode"));
    EXPECT_EQ(std::optional<double>(1.), metadata.getDouble("layered/Background/opacity"));
    EXPECT_EQ(std::optional<std::string>("Color"), metadata.getString("layered/Color_2/name"));
    EXPECT_EQ(std::optional<std::string>("Group A"), metadata.getString("layered/Group_A_Inner/group"));
    EXPECT_EQ(std::optional<std::string>("Group A/Deep"), metadata.getString("layered/Group_A_Deep_Leaf/group"));
    EXPECT_EQ(std::optional<int>(0), metadata.getInt("layered/Group_A_Inner/clipping"));
    EXPECT_EQ(std::optional<std::string>("Background, Color_2, Group_A_Deep_Leaf, Group_A_Inner, Top_Layer"), metadata.getString("layered/layers"));
}

TEST_F(NativeReadOraTest, EmptyLayersAndOtherElementsAreListedAsSkipped)
{
    const std::optional<std::string> skipped = metadataOf(fixture("nested.ora")).getString("layered/skipped");

    ASSERT_TRUE(skipped.has_value());
    EXPECT_NE(std::string::npos, skipped->find("Empty (empty)")) << *skipped;
    EXPECT_NE(std::string::npos, skipped->find("Caption (text element)")) << *skipped;
}

TEST_F(NativeReadOraTest, WithNoMergedImageTheVisibleLayersAreFlattened)
{
    const std::string path = fixture("flatten.ora");
    const std::shared_ptr<const OiioReadSupport::Header> header = headerOf(path);
    ASSERT_TRUE(bool(header));
    ASSERT_EQ(4u, header->subimages.size());

    const OIIO::ImageSpec& composite = header->subimages[0];
    EXPECT_EQ(4, composite.width);
    EXPECT_EQ(4, composite.height);
    EXPECT_EQ(kRgba, composite.channelnames);
    EXPECT_EQ(OIIO::TypeDesc::UINT8, composite.format);

    const std::vector<float> pixels = pixelsOf(path, *header, 0);
    ASSERT_EQ(4u * 4u * 4u, pixels.size());
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const float* pixel = &pixels[(std::size_t)(y * 4 + x) * 4];
            const bool covered = x >= 1 && x <= 2 && y >= 1 && y <= 2;
            SCOPED_TRACE(std::to_string(x) + "," + std::to_string(y));
            EXPECT_NEAR(covered ? 128.f / 255.f : 0.f, pixel[0], 0.5f / 255.f);
            EXPECT_NEAR(0.f, pixel[1], 0.5f / 255.f);
            EXPECT_NEAR(covered ? 127.f / 255.f : 1.f, pixel[2], 0.5f / 255.f);
            EXPECT_NEAR(1.f, pixel[3], 0.5f / 255.f);
        }
    }

    const ImageMetadata metadata = metadataOf(path);
    EXPECT_EQ(std::optional<std::string>("flattened"), metadata.getString("layered/composite"));
    EXPECT_EQ(std::optional<int>(0), metadata.getInt("layered/Hidden/visible"));
}

TEST_F(NativeReadOraTest, SixteenBitGrayKeepsItsDepthAndFillsRgbInLayers)
{
    const std::string path = fixture("gray16.ora");
    const std::shared_ptr<const OiioReadSupport::Header> header = headerOf(path);
    ASSERT_TRUE(bool(header));
    ASSERT_EQ(2u, header->subimages.size());

    const OIIO::ImageSpec& composite = header->subimages[0];
    EXPECT_EQ(OIIO::TypeDesc::UINT16, composite.format);
    EXPECT_EQ(std::vector<std::string>({ "Y" }), composite.channelnames);
    expectConstant(pixelsOf(path, *header, 0), { (float)0x8000 / 65535.f });

    const OIIO::ImageSpec& shade = header->subimages[1];
    EXPECT_EQ(std::optional<std::string>("Shade"), subimageNameOf(shade));
    EXPECT_EQ(OIIO::TypeDesc::UINT16, shade.format);
    EXPECT_EQ(kRgba, shade.channelnames);
    const float value = (float)0x4000 / 65535.f;
    expectConstant(pixelsOf(path, *header, 1), { value, value, value, 1.f });
}

TEST_F(NativeReadOraTest, AnArchiveOfAnotherMimeTypeIsRefused)
{
    std::string error;

    EXPECT_FALSE(OiioReadSupport::readHeader(fixture("wrongmime.ora"), &error));
    EXPECT_NE(std::string::npos, error.find("mime type")) << error;
}

TEST_F(NativeReadOraTest, AFileThatIsNoArchiveIsRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = (dir.path() + QString::fromUtf8("/junk.ora")).toStdString();
    {
        std::ofstream file(path);
        file << "not an archive";
    }

    std::string error;
    EXPECT_FALSE(OiioReadSupport::readHeader(path, &error));
    EXPECT_NE(std::string::npos, error.find("not an OpenRaster file")) << error;
}

TEST_F(NativeReadOraTest, AMissingFileIsAnError)
{
    std::string error;

    EXPECT_FALSE(OiioReadSupport::readHeader(fixture("missing.ora"), &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(NativeReadOraTest, AttributesThatAreNotFiniteNumbersAreRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const char* const stacks[] = {
        "<layer name=\"L\" src=\"data/l.png\" x=\"nan\" y=\"0\"/>",
        "<layer name=\"L\" src=\"data/l.png\" x=\"0\" y=\"inf\"/>",
        "<layer name=\"L\" src=\"data/l.png\" x=\"0\" y=\"0\" opacity=\"nan\"/>",
        "<stack name=\"G\" opacity=\"-inf\"><layer name=\"L\" src=\"data/l.png\"/></stack>",
    };
    for (std::size_t i = 0; i < sizeof(stacks) / sizeof(stacks[0]); ++i) {
        SCOPED_TRACE(stacks[i]);
        std::string error;
        EXPECT_FALSE(OiioReadSupport::readHeader(writeOra(dir, "nan" + std::to_string(i) + ".ora", stacks[i], { { "data/l.png", claimingPng(2, 2) } }), &error));
        EXPECT_NE(std::string::npos, error.find("not a finite number")) << error;
    }
}

TEST_F(NativeReadOraTest, APngClaimingMorePixelsThanItCanHoldIsRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string stack = "<layer name=\"L\" src=\"data/l.png\" x=\"0\" y=\"0\"/>";
    std::string error;
    EXPECT_FALSE(OiioReadSupport::readHeader(writeOra(dir, "wide.ora", stack, { { "data/l.png", claimingPng(400000, 1) } }), &error));
    EXPECT_NE(std::string::npos, error.find("on a side")) << error;

    error.clear();
    EXPECT_FALSE(OiioReadSupport::readHeader(writeOra(dir, "big.ora", stack, { { "data/l.png", claimingPng(100000, 100000) } }), &error));
    EXPECT_NE(std::string::npos, error.find("too small to hold")) << error;
}

namespace {
std::string
le16Bytes(std::uint32_t value)
{
    return std::string { (char)(value & 0xFF), (char)((value >> 8) & 0xFF) };
}

std::string
le32Bytes(std::uint32_t value)
{
    return le16Bytes(value & 0xFFFF) + le16Bytes(value >> 16);
}

struct RawMember {
    std::string name;
    std::string data;
    std::uint32_t declaredSize;
};

// A zip of stored members whose headers declare `declaredSize` whatever their data holds.
std::string
rawZip(const std::vector<RawMember>& members)
{
    std::string local;
    std::string central;
    for (const RawMember& member : members) {
        const std::uint32_t offset = (std::uint32_t)local.size();
        const std::string sizes = le32Bytes(crcOf(member.data)) + le32Bytes(member.declaredSize) + le32Bytes(member.declaredSize);
        local += le32Bytes(0x04034b50) + le16Bytes(20) + le16Bytes(0) + le16Bytes(0) + le32Bytes(0) + sizes + le16Bytes((std::uint32_t)member.name.size()) + le16Bytes(0) + member.name + member.data;
        central += le32Bytes(0x02014b50) + le16Bytes(20) + le16Bytes(20) + le16Bytes(0) + le16Bytes(0) + le32Bytes(0) + sizes + le16Bytes((std::uint32_t)member.name.size()) + le16Bytes(0) + le16Bytes(0) + le16Bytes(0) + le16Bytes(0) + le32Bytes(0) + le32Bytes(offset) + member.name;
    }
    const std::string end = le32Bytes(0x06054b50) + le16Bytes(0) + le16Bytes(0) + le16Bytes((std::uint32_t)members.size()) + le16Bytes((std::uint32_t)members.size()) + le32Bytes((std::uint32_t)central.size()) + le32Bytes((std::uint32_t)local.size()) + le16Bytes(0);

    return local + central + end;
}

std::string
writeBytes(const QTemporaryDir& dir,
           const std::string& name,
           const std::string& bytes)
{
    const std::string path = (dir.path() + QString::fromUtf8("/")).toStdString() + name;
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), (std::streamsize)bytes.size());

    return path;
}

std::string
readBytes(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);

    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// Fails the test if `path` throws or is opened by an in-tree layered format, through Natron's
// reader and through OIIO picking a reader for it.
void
expectRefusedCleanly(const std::string& path)
{
    SCOPED_TRACE(path);
    std::string error;
    std::shared_ptr<const OiioReadSupport::Header> header;
    EXPECT_NO_THROW(header = OiioReadSupport::readHeader(path, &error));
    EXPECT_FALSE(header);
    EXPECT_FALSE(error.empty());

    OIIO::ImageInput::unique_ptr input;
    EXPECT_NO_THROW(input = OIIO::ImageInput::open(path));
    if (input) {
        EXPECT_NE(0, std::string(input->format_name()).compare(0, 7, "natron_")) << input->format_name();
    }
    (void)OIIO::geterror();
}
} // namespace

TEST_F(NativeReadOraTest, AMemberClaimingMoreBytesThanTheFileHoldsIsRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string bytes = rawZip({ { "mimetype", "image/openraster", 16 }, { "stack.xml", "<image/>", 0xFFFFFFF0u } });
    const std::string path = writeBytes(dir, "huge.ora", bytes);

    std::string error;
    EXPECT_TRUE(LayeredDocs::probeZipMimeType(path, "image/openraster", "an OpenRaster file", &error)) << error;
    expectRefusedCleanly(path);
    std::shared_ptr<LayeredDocs::LayeredDocument> document;
    EXPECT_NO_THROW(document = LayeredDocs::readOra(path, &error));
    EXPECT_FALSE(document);
    EXPECT_NE(std::string::npos, error.find("not an OpenRaster file")) << error;
}

TEST_F(NativeReadOraTest, ATruncatedArchiveIsRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string whole = readBytes(fixture("nested.ora"));
    ASSERT_GT(whole.size(), 128u);
    for (const std::size_t keep : { (std::size_t)40, (std::size_t)64, whole.size() / 2, whole.size() - 1 }) {
        expectRefusedCleanly(writeBytes(dir, "cut" + std::to_string(keep) + ".ora", whole.substr(0, keep)));
    }
}

TEST_F(NativeReadOraTest, FilesThatAreNotOpenRasterAreRefusedUnparsed)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    expectRefusedCleanly(writeBytes(dir, "text.ora", "not an archive"));
    expectRefusedCleanly(writeBytes(dir, "magic.ora", std::string("PK\x03\x04", 4) + std::string(200, '\xFF')));
    expectRefusedCleanly(writeBytes(dir, "nomime.ora", rawZip({ { "stack.xml", "<image/>", 8 } })));

    std::string error;
    EXPECT_FALSE(LayeredDocs::probeZipMimeType(writeBytes(dir, "secondmime.ora", rawZip({ { "other", "x", 1 }, { "mimetype", "image/openraster", 16 } })), "image/openraster", "an OpenRaster file", &error));
    EXPECT_NE(std::string::npos, error.find("first member")) << error;
}

TEST_F(NativeReadOraTest, DirectoriesAreRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(QDir(dir.path()).mkdir(QString::fromUtf8("plates")));
    ASSERT_TRUE(QDir(dir.path()).mkdir(QString::fromUtf8("plates.ora")));
    const std::string root = (dir.path() + QString::fromUtf8("/")).toStdString();

    expectRefusedCleanly(root + "plates/");
    expectRefusedCleanly(root + "plates");
    expectRefusedCleanly(root + "plates.ora");

    std::string error;
    std::shared_ptr<LayeredDocs::LayeredDocument> document;
    EXPECT_NO_THROW(document = LayeredDocs::readOra(root + "plates.ora", &error));
    EXPECT_FALSE(document);
    EXPECT_FALSE(error.empty());
}

TEST_F(NativeReadOraTest, AnyFileIsProbedWithoutThrowing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string noise(65536, '\0');
    std::uint32_t state = 12345;
    for (char& c : noise) {
        state = state * 1664525u + 1013904223u;
        c = (char)(state >> 24);
    }
    expectRefusedCleanly(writeBytes(dir, "noise", noise));
    expectRefusedCleanly(writeBytes(dir, "noise.bin", noise));
    expectRefusedCleanly(writeBytes(dir, "empty", std::string()));

    LayeredDocs::registerBuiltinFormats();
    for (const char* format : { "natron_ora", "natron_kra", "natron_psd", "natron_xcf" }) {
        SCOPED_TRACE(format);
        OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::create(format);
        ASSERT_TRUE(bool(input));
        bool valid = true;
        EXPECT_NO_THROW(valid = input->valid_file(dir.path().toStdString()));
        EXPECT_FALSE(valid);
        EXPECT_NO_THROW(valid = input->valid_file(writeBytes(dir, "noise2", noise)));
        EXPECT_FALSE(valid);
    }
    OIIO::ImageInput::unique_ptr ora = OIIO::ImageInput::create("natron_ora");
    ASSERT_TRUE(bool(ora));
    EXPECT_TRUE(ora->valid_file(fixture("nested.ora")));
    EXPECT_FALSE(ora->valid_file(fixture("wrongmime.ora")));
}
