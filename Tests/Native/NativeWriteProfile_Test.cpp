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

#include <cmath>
#include <fstream>
#include <iterator>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QString>
#include <QTemporaryDir>

#include <ofxImageEffect.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Icc/IccProfile.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kSRGBSpace = "sRGB Encoded Rec.709 (sRGB)";
const char* const kAdobeSpace = "Gamma 2.2 Encoded AdobeRGB";
const char* const kGamma24Space = "Gamma 2.4 Encoded Rec.709";
const char* const kUnmatchedDisplay = "Rec.1886 Rec.709 - Display";
const char* const kSRGBDisplay = "sRGB - Display";

const int kWidth = 8;
const int kHeight = 4;

std::optional<OIIO::ImageSpec>
specOf(const std::string& path)
{
    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(path);

    if (!input) {
        return std::nullopt;
    }
    const OIIO::ImageSpec spec = input->spec();
    input->close();

    return spec;
}

// The bytes of the profile a file read back holds, empty for none.
IccProfile::Bytes
profileOf(const OIIO::ImageSpec& spec)
{
    const OIIO::ParamValue* attribute = spec.find_attribute("ICCProfile");

    if (!attribute) {
        return IccProfile::Bytes();
    }
    const unsigned char* data = static_cast<const unsigned char*>(attribute->data());

    return IccProfile::Bytes(data, data + attribute->datasize());
}

const IccProfile::Bytes&
builtinBytes(IccProfile::Builtin which)
{
    const IccProfile::Ptr profile = IccProfile::builtin(which);
    static const IccProfile::Bytes none;

    EXPECT_TRUE(profile != nullptr);

    return profile ? profile->bytes() : none;
}

// The chunk types of a PNG file, in file order.
std::vector<std::string>
pngChunks(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    const std::vector<unsigned char> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::string> chunks;
    std::size_t pos = 8;

    while (pos + 8 <= file.size()) {
        const std::size_t length = ((std::size_t)file[pos] << 24) | ((std::size_t)file[pos + 1] << 16) | ((std::size_t)file[pos + 2] << 8) | (std::size_t)file[pos + 3];
        chunks.push_back(std::string(file.begin() + (std::ptrdiff_t)pos + 4, file.begin() + (std::ptrdiff_t)pos + 8));
        pos += 12 + length;
    }

    return chunks;
}

bool
contains(const std::vector<std::string>& list,
         const std::string& value)
{
    for (const std::string& entry : list) {
        if (entry == value) {
            return true;
        }
    }

    return false;
}

bool
writeTinyImage(const std::string& path,
               const OIIO::ImageSpec& spec)
{
    std::vector<unsigned char> pixels((std::size_t)spec.width * spec.height * spec.nchannels, 128);
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);

    return out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::UINT8, pixels.data()) && out->close();
}
} // namespace

class NativeWriteProfileTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        project()->reset(false, true);
        OiioReadSupport::clearHeaderCache();
        project()->setAutoSetProjectFormatEnabled(true);
        project()->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeWriteProfile", 1.));
        ASSERT_TRUE(_dir.isValid());

        _source = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD), PLUGIN_MAJOR_NATRON_CHECKERBOARD);
        ASSERT_TRUE(bool(_source));
        _writer = createNode(QString::fromUtf8(PLUGINID_NATRON_WRITE), PLUGIN_MAJOR_NATRON_WRITE);
        ASSERT_TRUE(bool(_writer));
        connectNodes(_source, _writer, 0, true);
    }

    virtual void TearDown() OVERRIDE
    {
        _writer.reset();
        _source.reset();
        project()->reset(false, true);
        BaseTest::TearDown();
    }

    ProjectPtr project() const
    {
        return getApp()->getProject();
    }

    std::string pathOf(const std::string& name) const
    {
        return (_dir.path() + QLatin1Char('/') + QString::fromStdString(name)).toStdString();
    }

    NativeWrite* write() const
    {
        return dynamic_cast<NativeWrite*>(_writer->getEffectInstance().get());
    }

    void setFile(const std::string& path)
    {
        KnobOutputFile* file = dynamic_cast<KnobOutputFile*>(_writer->getKnobByName(kOfxImageEffectFileParamName).get());

        ASSERT_TRUE(file != NULL);
        file->setValue(path);
    }

    void setChoice(const char* name,
                   const std::string& id)
    {
        KnobChoice* choice = dynamic_cast<KnobChoice*>(_writer->getKnobByName(name).get());

        ASSERT_TRUE(choice != NULL) << name;
        const std::vector<ChoiceOption> entries = choice->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == id) {
                choice->setValue((int)i, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);

                return;
            }
        }
        ADD_FAILURE() << "no " << name << " entry " << id;
    }

    void setString(const char* name,
                   const std::string& value)
    {
        KnobStringBasePtr knob = std::dynamic_pointer_cast<KnobStringBase>(_writer->getKnobByName(name));

        ASSERT_TRUE(bool(knob)) << name;
        knob->setValue(value);
    }

    void setEmbedProfile(bool on)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(_writer->getKnobByName(kNatronWriteParamEmbedProfile));

        ASSERT_TRUE(bool(knob));
        knob->setValue(on);
    }

    void setPixelsPerInch(int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(_writer->getKnobByName(kNatronWriteParamPixelsPerInch));

        ASSERT_TRUE(bool(knob));
        knob->setValue(value);
    }

    // The file of `name` through the Write in the colourspace `space`, at `bitDepth`.
    void configure(const std::string& name,
                   const std::string& bitDepth,
                   const char* space)
    {
        setFile(pathOf(name));
        setChoice(kNatronWriteParamBitDepth, bitDepth);
        setFileColorspace(_writer, space);
    }

    void render()
    {
        OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());

        ASSERT_TRUE(effect != NULL);
        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(effect, 1, 1, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
    }

    std::string message(int* type = NULL) const
    {
        QString text;
        int messageType = 0;

        _writer->getPersistentMessage(&text, &messageType, false);
        if (type) {
            *type = messageType;
        }

        return text.toStdString();
    }

    void expectResolution(const OIIO::ImageSpec& spec,
                          float pixelsPerInch,
                          const std::string& label) const
    {
        EXPECT_NEAR(pixelsPerInch, spec.get_float_attribute("XResolution", -1.f), 0.01f) << label;
        EXPECT_NEAR(pixelsPerInch, spec.get_float_attribute("YResolution", -1.f), 0.01f) << label;
        const std::string unit = spec.get_string_attribute("ResolutionUnit");
        EXPECT_TRUE(unit == "in" || unit == "inch") << label << " " << unit;
    }

    NodePtr _source;
    NodePtr _writer;
    QTemporaryDir _dir;
};

TEST_F(NativeWriteProfileTest, JpegPngAndTiffGetTheExactProfileAndResolution)
{
    struct Case {
        const char* name;
        const char* bitDepth;
    };
    const Case cases[] = {
        { "out8.jpg", "8i" },
        { "out8.png", "8i" },
        { "out16.png", "16i" },
        { "out8.tif", "8i" },
        { "out16.tif", "16i" },
    };
    setPixelsPerInch(300);
    for (const Case& c : cases) {
        configure(c.name, c.bitDepth, kSRGBSpace);
        render();

        const std::optional<OIIO::ImageSpec> spec = specOf(pathOf(c.name));
        ASSERT_TRUE(spec.has_value()) << c.name;
        EXPECT_TRUE(profileOf(*spec) == builtinBytes(IccProfile::eBuiltinSRGB)) << c.name;
        expectResolution(*spec, 300.f, c.name);
        EXPECT_FALSE(_writer->hasPersistentMessage()) << c.name << ": " << message();
    }
}

TEST_F(NativeWriteProfileTest, APngGetsAnIccpChunkAndNoSrgbChunk)
{
    configure("chunks.png", "8i", kSRGBSpace);
    render();

    const std::vector<std::string> chunks = pngChunks(pathOf("chunks.png"));
    ASSERT_FALSE(chunks.empty());
    EXPECT_TRUE(contains(chunks, "iCCP"));
    EXPECT_FALSE(contains(chunks, "sRGB"));
}

TEST_F(NativeWriteProfileTest, TheExifColourSpaceAgreesWithTheProfile)
{
    configure("srgb.jpg", "8i", kSRGBSpace);
    render();
    std::optional<OIIO::ImageSpec> spec = specOf(pathOf("srgb.jpg"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_EQ(1, spec->get_int_attribute("Exif:ColorSpace", -1));

    configure("adobe.jpg", "8i", kAdobeSpace);
    render();
    spec = specOf(pathOf("adobe.jpg"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_TRUE(profileOf(*spec) == builtinBytes(IccProfile::eBuiltinAdobeRgb));
    EXPECT_EQ(0xFFFF, spec->get_int_attribute("Exif:ColorSpace", -1));
}

TEST_F(NativeWriteProfileTest, ASourceProfileAndExifColourSpaceNeverReachTheFile)
{
    const std::string sourcePath = pathOf("source.jpg");
    {
        OIIO::ImageSpec spec(kWidth, kHeight, 3, OIIO::TypeDesc::UINT8);
        const IccProfile::Bytes& adobe = builtinBytes(IccProfile::eBuiltinAdobeRgb);
        spec.attribute("ICCProfile", OIIO::TypeDesc(OIIO::TypeDesc::UINT8, (int)adobe.size()), adobe.data());
        spec.attribute("Exif:ColorSpace", 0xFFFF);
        ASSERT_TRUE(writeTinyImage(sourcePath, spec));
    }
    NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_READ), PLUGIN_MAJOR_NATRON_READ);
    ASSERT_TRUE(bool(read));
    KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get());
    ASSERT_TRUE(file != NULL);
    file->setValue(sourcePath);
    read->getEffectInstance()->dropCachedMetadata();
    disconnectNodes(_source, _writer, true);
    connectNodes(read, _writer, 0, true);
    setChoice(kNatronWriteParamMetadata, kNatronWriteMetadataAll);

    configure("embedded.jpg", "8i", kSRGBSpace);
    render();
    std::optional<OIIO::ImageSpec> spec = specOf(pathOf("embedded.jpg"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_TRUE(profileOf(*spec) == builtinBytes(IccProfile::eBuiltinSRGB));
    EXPECT_EQ(1, spec->get_int_attribute("Exif:ColorSpace", -1));

    setEmbedProfile(false);
    configure("plain.jpg", "8i", kSRGBSpace);
    render();
    spec = specOf(pathOf("plain.jpg"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_TRUE(profileOf(*spec).empty());
    EXPECT_NE(0xFFFF, spec->get_int_attribute("Exif:ColorSpace", -1));
}

TEST_F(NativeWriteProfileTest, ColoursMatchingNoProfileWriteNoneAndWarn)
{
    configure("gamma24.png", "8i", kGamma24Space);
    render();

    const std::optional<OIIO::ImageSpec> spec = specOf(pathOf("gamma24.png"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_TRUE(profileOf(*spec).empty());
    int type = 0;
    const std::string text = message(&type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_NE(std::string::npos, text.find(kGamma24Space)) << text;

    const NativeWrite::EmbeddedProfile embedded = write()->embeddedProfile();
    EXPECT_TRUE(embedded.profile == nullptr);
    EXPECT_EQ(text, embedded.warning);
}

TEST_F(NativeWriteProfileTest, DisplayAndViewMatchesTheDisplaysColours)
{
    setFile(pathOf("display.jpg"));
    setChoice(kNatronWriteParamOutputTransform, kNatronWriteOutputTransformDisplayView);
    setString(kNatronWriteParamOutputDisplay, kSRGBDisplay);
    setString(kNatronWriteParamOutputView, std::string());
    render();
    const std::optional<OIIO::ImageSpec> spec = specOf(pathOf("display.jpg"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_TRUE(profileOf(*spec) == builtinBytes(IccProfile::eBuiltinSRGB));

    setString(kNatronWriteParamOutputDisplay, kUnmatchedDisplay);
    const NativeWrite::EmbeddedProfile embedded = write()->embeddedProfile();
    EXPECT_TRUE(embedded.profile == nullptr);
    EXPECT_NE(std::string::npos, embedded.warning.find(kUnmatchedDisplay)) << embedded.warning;
}

TEST_F(NativeWriteProfileTest, ExrAndFloatTiffGetNoProfileAndNoWarning)
{
    configure("float.exr", "32f", kSRGBSpace);
    KnobIPtr embedKnob = _writer->getKnobByName(kNatronWriteParamEmbedProfile);
    KnobIPtr ppiKnob = _writer->getKnobByName(kNatronWriteParamPixelsPerInch);
    ASSERT_TRUE(embedKnob && ppiKnob);
    EXPECT_TRUE(embedKnob->getIsSecret());
    EXPECT_TRUE(ppiKnob->getIsSecret());
    render();
    std::optional<OIIO::ImageSpec> spec = specOf(pathOf("float.exr"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_TRUE(profileOf(*spec).empty());
    EXPECT_FALSE(_writer->hasPersistentMessage()) << message();

    configure("float.tif", "32f", kSRGBSpace);
    EXPECT_FALSE(embedKnob->getIsSecret());
    EXPECT_FALSE(ppiKnob->getIsSecret());
    render();
    spec = specOf(pathOf("float.tif"));
    ASSERT_TRUE(spec.has_value());
    EXPECT_TRUE(profileOf(*spec).empty());
    EXPECT_FALSE(_writer->hasPersistentMessage()) << message();
}

TEST(OiioWriteProfile, AJpegRefusesAProfileLargerThanOneSegment)
{
    const IccProfile::Bytes fits(OiioWriteSupport::kMaxJpegProfileBytes, 7);
    const IccProfile::Bytes tooLarge(OiioWriteSupport::kMaxJpegProfileBytes + 1, 7);
    std::string error;

    OIIO::ImageSpec spec(4, 4, 3, OIIO::TypeDesc::UINT8);
    spec.attribute("oiio:ColorSpace", "sRGB");
    EXPECT_FALSE(OiioWriteSupport::embedProfile(spec, "jpeg", tooLarge, false, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(spec.find_attribute("ICCProfile") == NULL);
    EXPECT_EQ("sRGB", spec.get_string_attribute("oiio:ColorSpace"));

    error.clear();
    EXPECT_TRUE(OiioWriteSupport::embedProfile(spec, "jpeg", fits, false, &error)) << error;
    EXPECT_TRUE(spec.find_attribute("oiio:ColorSpace") == NULL);
}

TEST(OiioWriteProfile, ATiffHoldsALargeProfileExactly)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = (dir.path() + QString::fromUtf8("/large.tif")).toStdString();
    IccProfile::Bytes large(OiioWriteSupport::kMaxJpegProfileBytes + 4096);
    for (std::size_t i = 0; i < large.size(); ++i) {
        large[i] = (unsigned char)(i * 31 + 5);
    }
    std::string error;

    OIIO::ImageSpec spec(4, 4, 3, OIIO::TypeDesc::UINT8);
    ASSERT_TRUE(OiioWriteSupport::embedProfile(spec, "tiff", large, false, &error)) << error;
    ASSERT_TRUE(writeTinyImage(path, spec));

    const std::optional<OIIO::ImageSpec> written = specOf(path);
    ASSERT_TRUE(written.has_value());
    EXPECT_TRUE(profileOf(*written) == large);
}

TEST(OiioWriteProfile, RemovingAProfileClearsEveryPrefixAndCase)
{
    const unsigned char bytes[3] = { 1, 2, 3 };
    OIIO::ImageSpec spec(4, 4, 3, OIIO::TypeDesc::UINT8);

    spec.attribute("ICCProfile", OIIO::TypeDesc(OIIO::TypeDesc::UINT8, 3), bytes);
    spec.attribute("Exif:ICCProfile", OIIO::TypeDesc(OIIO::TypeDesc::UINT8, 3), bytes);
    spec.attribute("exr/iccprofile", "text");
    spec.attribute("Make", "kept");
    OiioWriteSupport::removeProfile(spec);

    EXPECT_TRUE(spec.find_attribute("ICCProfile") == NULL);
    EXPECT_TRUE(spec.find_attribute("Exif:ICCProfile") == NULL);
    EXPECT_TRUE(spec.find_attribute("exr/iccprofile") == NULL);
    EXPECT_EQ("kept", spec.get_string_attribute("Make"));
}

TEST(OiioWriteProfile, OnlyJpegPngAndTiffShowTheProfileKnobs)
{
    for (const char* format : { "jpeg", "png", "tiff" }) {
        const OiioWriteSupport::ParamVisibility visible = OiioWriteSupport::paramVisibility(format, "default");
        EXPECT_TRUE(visible.embedProfile) << format;
        EXPECT_TRUE(visible.pixelsPerInch) << format;
    }
    for (const char* format : { "openexr", "dpx", "webp" }) {
        const OiioWriteSupport::ParamVisibility visible = OiioWriteSupport::paramVisibility(format, "default");
        EXPECT_FALSE(visible.embedProfile) << format;
        EXPECT_FALSE(visible.pixelsPerInch) << format;
    }
}
