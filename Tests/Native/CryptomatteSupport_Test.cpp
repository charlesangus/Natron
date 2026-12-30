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

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <ofxImageEffect.h>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/Keyer/CryptomatteSupport.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char kManifest[] = "{\"/world/cube1\":\"248bfa47\",\"/world/cube2\":\"13851a2c\",\"/world/sphere\":\"00800001\",\"cubeless\":\"7f000001\"}";

void
setLayerSet(ImageMetadata* metadata,
            const std::string& key,
            const std::string& name,
            const std::string& manifest)
{
    const std::string base = "exr/cryptomatte/" + key + "/";

    metadata->setString(base + "name", name);
    metadata->setString(base + "hash", "MurmurHash3_32");
    metadata->setString(base + "conversion", "uint32_to_float32");
    if (!manifest.empty()) {
        metadata->setString(base + "manifest", manifest);
    }
}

void
setSpecLayerSet(OIIO::ImageSpec* spec,
                const std::string& key,
                const std::string& name,
                const std::string& manifest)
{
    const std::string base = "cryptomatte/" + key + "/";

    spec->attribute(base + "name", name);
    spec->attribute(base + "hash", "MurmurHash3_32");
    spec->attribute(base + "conversion", "uint32_to_float32");
    spec->attribute(base + "manifest", manifest);
}

bool
writeParts(const std::string& path,
           std::vector<OIIO::ImageSpec>& specs)
{
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    std::vector<float> pixels(4 * 4 * 3, 0.5f);

    if (!out || !out->open(path, (int)specs.size(), specs.data())) {
        return false;
    }
    for (std::size_t i = 0; i < specs.size(); ++i) {
        if (i > 0 && !out->open(path, specs[i], OIIO::ImageOutput::AppendSubimage)) {
            return false;
        }
        if (!out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) {
            return false;
        }
    }

    return out->close();
}

ImageMetadata
metadataOfPart(const std::string& path,
               int part)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path);

    EXPECT_TRUE(bool(in));
    if (!in) {
        return ImageMetadata();
    }

    return OiioReadSupport::attributeMetadata(path, in->spec(part, 0));
}
} // namespace

TEST(CryptomatteSupport, HashesMatchTheRenderers)
{
    struct Expected {
        const char* name;
        std::uint32_t hash;
    };
    // The spec's sample manifest ("bunny", "default"), MurmurHash3_x86_32 reference values, and
    // names whose raw hash has an exponent of 0 ("", "obj45": 00734d5c) or 255 ("obj520":
    // 7fbb01ed), so bit 23 is flipped.
    const Expected expected[] = {
        { "bunny", 0x13851a76u },
        { "default", 0x42c9679fu },
        { "hello", 0x248bfa47u },
        { "abc", 0xb3dd93fau },
        { "/World/Box", 0xcdfab1f1u },
        { "", 0x00800000u },
        { "obj45", 0x00f34d5cu },
        { "obj520", 0x7f3b01edu },
    };
    EXPECT_EQ(0u, CryptomatteSupport::murmurHash3("", 0));
    EXPECT_EQ(0xb3dd93fau, CryptomatteSupport::murmurHash3("abc", 0));
    EXPECT_EQ(0x00734d5cu, CryptomatteSupport::murmurHash3("obj45", 0));
    EXPECT_EQ(0x7fbb01edu, CryptomatteSupport::murmurHash3("obj520", 0));
    for (const Expected& entry : expected) {
        EXPECT_EQ(entry.hash, CryptomatteSupport::hashName(entry.name)) << entry.name;
        EXPECT_EQ(entry.hash, HydraRender::primPathHash(entry.name)) << entry.name;
        const std::uint32_t exponent = (entry.hash >> 23) & 255;
        EXPECT_NE(0u, exponent) << entry.name;
        EXPECT_NE(255u, exponent) << entry.name;
        EXPECT_EQ(entry.hash, CryptomatteSupport::floatToHash(CryptomatteSupport::hashToFloat(entry.hash))) << entry.name;
        EXPECT_EQ(entry.hash, CryptomatteSupport::floatToHash(HydraRender::hashToFloat(entry.hash))) << entry.name;
    }
}

TEST(CryptomatteSupport, HashEntries)
{
    EXPECT_EQ("248bfa47", CryptomatteSupport::formatHash(0x248bfa47u));
    EXPECT_EQ("00800000", CryptomatteSupport::formatHash(0x00800000u));
    EXPECT_EQ("<0x248bfa47>", CryptomatteSupport::formatHashEntry(0x248bfa47u));

    std::uint32_t hash = 0;
    EXPECT_TRUE(CryptomatteSupport::parseHashEntry("<0x248bfa47>", &hash));
    EXPECT_EQ(0x248bfa47u, hash);
    EXPECT_TRUE(CryptomatteSupport::parseHashEntry("  <0X248BFA47> ", &hash));
    EXPECT_EQ(0x248bfa47u, hash);
    EXPECT_TRUE(CryptomatteSupport::parseHashEntry("<0xff>", &hash));
    EXPECT_EQ(0xffu, hash);

    hash = 7;
    EXPECT_FALSE(CryptomatteSupport::parseHashEntry("248bfa47", &hash));
    EXPECT_FALSE(CryptomatteSupport::parseHashEntry("<0x>", &hash));
    EXPECT_FALSE(CryptomatteSupport::parseHashEntry("<0x248bfa470>", &hash));
    EXPECT_FALSE(CryptomatteSupport::parseHashEntry("<0xzz>", &hash));
    EXPECT_FALSE(CryptomatteSupport::parseHashEntry("<0x12", &hash));
    EXPECT_FALSE(CryptomatteSupport::parseHashEntry("", &hash));
    EXPECT_EQ(7u, hash);
}

TEST(CryptomatteSupport, Wildcards)
{
    EXPECT_TRUE(CryptomatteSupport::wildcardMatch("*/cube*", "/world/cube1"));
    EXPECT_FALSE(CryptomatteSupport::wildcardMatch("*/cube*", "cubeless"));
    EXPECT_TRUE(CryptomatteSupport::wildcardMatch("*", ""));
    EXPECT_TRUE(CryptomatteSupport::wildcardMatch("a?c", "abc"));
    EXPECT_FALSE(CryptomatteSupport::wildcardMatch("a?c", "ac"));
    EXPECT_TRUE(CryptomatteSupport::wildcardMatch("a*b*c", "aXbYbZc"));
    EXPECT_FALSE(CryptomatteSupport::wildcardMatch("a*b", "aXbY"));
    EXPECT_TRUE(CryptomatteSupport::wildcardMatch("exact", "exact"));
    EXPECT_FALSE(CryptomatteSupport::wildcardMatch("exact", "Exact"));
    EXPECT_FALSE(CryptomatteSupport::wildcardMatch("", "x"));
}

TEST(CryptomatteSupport, ManifestParsing)
{
    std::map<std::string, std::uint32_t> names;
    std::string error;

    ASSERT_TRUE(CryptomatteSupport::parseManifest(kManifest, &names, &error)) << error;
    ASSERT_EQ(4u, names.size());
    EXPECT_EQ(0x13851a2cu, names["/world/cube2"]);

    EXPECT_FALSE(CryptomatteSupport::parseManifest("[1]", &names, &error));
    EXPECT_FALSE(CryptomatteSupport::parseManifest("{\"a\":", &names, &error));
    EXPECT_FALSE(CryptomatteSupport::parseManifest("{\"a\":\"nothex\"}", &names, &error));
    EXPECT_FALSE(CryptomatteSupport::parseManifest("{\"a\":5}", &names, &error));
    EXPECT_EQ(4u, names.size());
}

TEST(CryptomatteSupport, LayerSetLookups)
{
    ImageMetadata metadata;
    setLayerSet(&metadata, "abcdef1", "CryptoObject", kManifest);

    const std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(metadata);
    ASSERT_EQ(1u, sets.size());
    const CryptomatteSupport::LayerSet& set = sets[0];
    EXPECT_EQ("abcdef1", set.key);
    EXPECT_EQ("CryptoObject", set.name);
    EXPECT_TRUE(set.isSupported());
    EXPECT_TRUE(set.manifestError.empty()) << set.manifestError;

    std::uint32_t hash = 0;
    ASSERT_TRUE(set.hashOf("/world/cube1", &hash));
    EXPECT_EQ(0x248bfa47u, hash);
    EXPECT_FALSE(set.hashOf("/world/none", &hash));

    std::string name;
    ASSERT_TRUE(set.nameOf(0x00800001u, &name));
    EXPECT_EQ("/world/sphere", name);
    EXPECT_FALSE(set.nameOf(1u, &name));

    const std::vector<std::string> cubes = set.match("*/cube*");
    ASSERT_EQ(2u, cubes.size());
    EXPECT_EQ("/world/cube1", cubes[0]);
    EXPECT_EQ("/world/cube2", cubes[1]);
    EXPECT_EQ(1u, set.match("cube*").size());
}

TEST(CryptomatteSupport, TwoLayerSetsAndNoise)
{
    ImageMetadata metadata;
    setLayerSet(&metadata, "1111111", "CryptoMaterial", "{\"mat\":\"01000000\"}");
    setLayerSet(&metadata, "0000000", "CryptoObject", kManifest);
    metadata.setString("exr/cryptomatte/2222222/hash", "MurmurHash3_32");
    metadata.setString("exr/other/3333333/name", "NotOurs");
    metadata.setString("exr/cryptomatte/4444444/name/extra", "NotOurs");

    const std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(metadata);
    ASSERT_EQ(2u, sets.size());
    EXPECT_EQ("0000000", sets[0].key);
    EXPECT_EQ("CryptoObject", sets[0].name);
    EXPECT_EQ(4u, sets[0].manifest.size());
    EXPECT_EQ("1111111", sets[1].key);
    EXPECT_EQ("CryptoMaterial", sets[1].name);
    EXPECT_EQ(1u, sets[1].manifest.size());
}

TEST(CryptomatteSupport, SidecarManifestResolvesAgainstTheImageDirectory)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QFile file(dir.filePath(QString::fromUtf8("sidecar.json")));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(kManifest);
    file.close();

    ImageMetadata metadata;
    setLayerSet(&metadata, "abcdef1", "CryptoObject", std::string());
    metadata.setString("exr/cryptomatte/abcdef1/manif_file", "sidecar.json");
    metadata.setString("natron/filepath", dir.filePath(QString::fromUtf8("plate.exr")).toStdString());

    std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(metadata);
    ASSERT_EQ(1u, sets.size());
    EXPECT_TRUE(sets[0].manifestError.empty()) << sets[0].manifestError;
    EXPECT_EQ("sidecar.json", sets[0].manifFile);
    EXPECT_EQ(4u, sets[0].manifest.size());

    metadata.setString("natron/filepath", dir.filePath(QString::fromUtf8("elsewhere/plate.exr")).toStdString());
    sets = CryptomatteSupport::layerSetsOf(metadata);
    ASSERT_EQ(1u, sets.size());
    EXPECT_FALSE(sets[0].manifestError.empty());
    EXPECT_TRUE(sets[0].manifest.empty());

    metadata.setString("exr/cryptomatte/abcdef1/manifest", "{\"inline\":\"01000000\"}");
    sets = CryptomatteSupport::layerSetsOf(metadata);
    ASSERT_EQ(1u, sets.size());
    EXPECT_EQ(1u, sets[0].manifest.size());
}

TEST(CryptomatteSupport, SidecarEditsAreNoticed)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QString::fromUtf8("sidecar.json"));

    ImageMetadata metadata;
    setLayerSet(&metadata, "abcdef1", "CryptoObject", std::string());
    metadata.setString("exr/cryptomatte/abcdef1/manif_file", "sidecar.json");
    metadata.setString("natron/filepath", dir.filePath(QString::fromUtf8("plate.exr")).toStdString());

    std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(metadata);
    ASSERT_EQ(1u, sets.size());
    EXPECT_FALSE(sets[0].manifestError.empty());
    EXPECT_TRUE(CryptomatteSupport::sidecarsCurrent(sets));

    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(kManifest);
    file.close();
    EXPECT_FALSE(CryptomatteSupport::sidecarsCurrent(sets));

    sets = CryptomatteSupport::layerSetsOf(metadata);
    ASSERT_EQ(1u, sets.size());
    EXPECT_EQ(4u, sets[0].manifest.size());
    EXPECT_TRUE(CryptomatteSupport::sidecarsCurrent(sets));

    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("{\"inline\":\"01000000\"}");
    file.close();
    EXPECT_FALSE(CryptomatteSupport::sidecarsCurrent(sets));
}

TEST(CryptomatteSupport, ReadsAttributesOfAnExr)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    const std::string single = dir.filePath(QString::fromUtf8("single.exr")).toStdString();
    OIIO::ImageSpec spec(4, 4, 3, OIIO::TypeDesc::FLOAT);
    setSpecLayerSet(&spec, "abcdef1", "CryptoObject", kManifest);
    setSpecLayerSet(&spec, "1234567", "CryptoMaterial", "{\"mat\":\"01000000\"}");
    std::vector<OIIO::ImageSpec> specs(1, spec);
    ASSERT_TRUE(writeParts(single, specs));

    std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(metadataOfPart(single, 0));
    ASSERT_EQ(2u, sets.size());
    EXPECT_EQ("1234567", sets[0].key);
    EXPECT_EQ("CryptoMaterial", sets[0].name);
    EXPECT_EQ("abcdef1", sets[1].key);
    EXPECT_TRUE(sets[1].isSupported());
    EXPECT_EQ(4u, sets[1].manifest.size());

    const std::string multi = dir.filePath(QString::fromUtf8("multi.exr")).toStdString();
    OIIO::ImageSpec first(4, 4, 3, OIIO::TypeDesc::FLOAT);
    first.attribute("name", "beauty");
    setSpecLayerSet(&first, "abcdef1", "CryptoObject", kManifest);
    OIIO::ImageSpec second(4, 4, 3, OIIO::TypeDesc::FLOAT);
    second.attribute("name", "ids");
    specs.assign(1, first);
    specs.push_back(second);
    ASSERT_TRUE(writeParts(multi, specs));

    sets = CryptomatteSupport::layerSetsOf(metadataOfPart(multi, 0));
    ASSERT_EQ(1u, sets.size());
    EXPECT_EQ("CryptoObject", sets[0].name);
    EXPECT_EQ(4u, sets[0].manifest.size());
    EXPECT_TRUE(CryptomatteSupport::layerSetsOf(metadataOfPart(multi, 1)).empty());
}

class CryptomatteNativeReadTest
    : public BaseTest {
protected:
    ImageMetadata readMetadata(const std::string& path)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_READ), PLUGIN_MAJOR_NATRON_READ);
        EXPECT_TRUE(bool(read));
        if (!read) {
            return ImageMetadata();
        }
        KnobFile* knob = dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get());
        EXPECT_TRUE(knob != NULL);
        if (!knob) {
            return ImageMetadata();
        }
        knob->setValue(path);
        read->getEffectInstance()->dropCachedMetadata();
        NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(read->getEffectInstance().get());
        EXPECT_TRUE(effect != NULL);

        return effect ? effect->getOutputMetadata(1., ViewIdx(0)) : ImageMetadata();
    }
};

TEST_F(CryptomatteNativeReadTest, LayerSetsOnlyOnAnIdPartAreSeen)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    const std::string path = dir.filePath(QString::fromUtf8("idpart.exr")).toStdString();
    OIIO::ImageSpec beauty(4, 4, 3, OIIO::TypeDesc::FLOAT);
    beauty.attribute("name", "beauty");
    OIIO::ImageSpec ids(4, 4, 3, OIIO::TypeDesc::FLOAT);
    ids.attribute("name", "CryptoObject00");
    setSpecLayerSet(&ids, "abcdef1", "CryptoObject", kManifest);
    std::vector<OIIO::ImageSpec> specs(1, beauty);
    specs.push_back(ids);
    ASSERT_TRUE(writeParts(path, specs));

    const std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(readMetadata(path));
    ASSERT_EQ(1u, sets.size());
    EXPECT_EQ("abcdef1", sets[0].key);
    EXPECT_EQ("CryptoObject", sets[0].name);
    EXPECT_EQ(4u, sets[0].manifest.size());
}

TEST_F(CryptomatteNativeReadTest, TheColourPartWinsAClash)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    const std::string path = dir.filePath(QString::fromUtf8("clash.exr")).toStdString();
    OIIO::ImageSpec beauty(4, 4, 3, OIIO::TypeDesc::FLOAT);
    beauty.attribute("name", "beauty");
    setSpecLayerSet(&beauty, "abcdef1", "FromColour", kManifest);
    OIIO::ImageSpec ids(4, 4, 3, OIIO::TypeDesc::FLOAT);
    ids.attribute("name", "CryptoObject00");
    setSpecLayerSet(&ids, "abcdef1", "FromIds", kManifest);
    setSpecLayerSet(&ids, "1234567", "CryptoMaterial", "{\"mat\":\"01000000\"}");
    std::vector<OIIO::ImageSpec> specs(1, beauty);
    specs.push_back(ids);
    ASSERT_TRUE(writeParts(path, specs));

    const std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(readMetadata(path));
    ASSERT_EQ(2u, sets.size());
    EXPECT_EQ("1234567", sets[0].key);
    EXPECT_EQ("abcdef1", sets[1].key);
    EXPECT_EQ("FromColour", sets[1].name);
}
