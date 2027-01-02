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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usdShade/udimUtils.h>

#include "Global/Macros.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QStringList>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFileInfo>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThread>

#include "BaseTest.h"
#include "CountingTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Channel/Shuffle.h"
#include "Engine/Nodes/Color/Invert.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Nodes/Scene/LiveTextureImage.h"
#include "Engine/Nodes/Scene/LiveTextureOiio/LiveTextureFile.h"
#include "Engine/Nodes/Scene/LiveTextureSceneIndex.h"
#include "Engine/Nodes/Scene/LiveTextureSharedMemory.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/RotoContext.h"
#include "Engine/ViewIdx.h"

#include "QtWarningCollector.h"
#include "UdimTilesTestEffect.h"

NATRON_NAMESPACE_USING

namespace {
// x / (width - 1) in red and y / (height - 1) in green, y counted from the bottom as Natron does.
LiveTextureBufferConstPtr
makeGradient(int width,
             int height)
{
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(width, height);

    if (!buffer) {
        return buffer;
    }
    for (int y = 0; y < height; ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < width; ++x) {
            row[4 * x + 0] = (float)x / (float)(width - 1);
            row[4 * x + 1] = (float)y / (float)(height - 1);
            row[4 * x + 2] = 0.25f;
            row[4 * x + 3] = 1.f;
        }
    }

    return buffer;
}

std::string
uriOf(const char* node)
{
    return LiveTextureSource::makeUri(node, "rgba", 0x1234abcdULL);
}

// LiveTextureStore::prepare refuses the main thread, which the tests run on.
int
prepareOffMainThread(const LiveTextureSourceList& sources,
                     double frame)
{
    int numFailed = -1;
    std::thread worker([&]() { numFailed = LiveTextureStore::instance().prepare(sources, frame); });
    worker.join();

    return numFailed;
}

bool
fileExists(const std::string& path)
{
    return ::access(path.c_str(), F_OK) == 0;
}

std::vector<std::string>
namesStartingWith(const std::string& prefix)
{
    std::vector<std::string> names;
    DIR* directory = ::opendir(LiveTextureSharedMemory::directory().c_str());

    if (!directory) {
        return names;
    }
    while (const struct dirent* entry = ::readdir(directory)) {
        const std::string name = entry->d_name;
        if (name.compare(0, prefix.size(), prefix) == 0) {
            names.push_back(name);
        }
    }
    ::closedir(directory);

    return names;
}

// Every texture file of this process's session, .tmp ones included, but not its lock.
std::vector<std::string>
sessionFiles()
{
    const std::string session = LiveTextureSharedMemory::sessionName();

    return session.empty() ? std::vector<std::string>() : namesStartingWith("natron-" + session + "-");
}

std::string
inSharedMemory(const std::string& name)
{
    return LiveTextureSharedMemory::directory() + "/" + name;
}

void
touch(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);

    ASSERT_GE(fd, 0) << path;
    ::close(fd);
}

// The size and the bottom-left texel of the texture file at path.
bool
readFirstTexel(const std::string& path,
               int* width,
               int* height,
               float texel[4])
{
    char bytes[NatronLiveTexture::kHeaderSize + NatronLiveTexture::kTexelBytes];
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return false;
    }
    const ssize_t read = ::pread(fd, bytes, sizeof(bytes), 0);
    ::close(fd);
    if ((read != (ssize_t)sizeof(bytes)) || !NatronLiveTexture::readHeader(bytes, sizeof(bytes), width, height)) {
        return false;
    }
    std::memcpy(texel, bytes + NatronLiveTexture::kHeaderSize, NatronLiveTexture::kTexelBytes);

    return true;
}

std::string
withTile(const std::string& pattern,
         int tile)
{
    const std::string token(kLiveTextureUdimToken);
    std::string path = pattern;
    const std::size_t at = path.find(token);

    if (at != std::string::npos) {
        path.replace(at, token.size(), std::to_string(tile));
    }

    return path;
}

// A buffer claiming to be far larger than any tmpfs, whose export fails before it reads a pixel.
LiveTextureBufferConstPtr
makeOversizedBuffer()
{
    static const char bytes[64] = { 0 };

    return LiveTextureBuffer::fromFile(std::shared_ptr<const char>(bytes, [](const char*) { }), sizeof(bytes), 1 << 20, 1 << 20, std::string());
}

const char* const kTextureNode = "/Material/Texture";
const char* const kSurfaceNode = "/Material/Surface";

PXR_NS::HdMaterialNetwork2
makeTexturedNetwork(const std::string& uri,
                    const std::string& input,
                    const std::string& output)
{
    PXR_NS::HdMaterialNode2 texture;

    texture.nodeTypeId = PXR_NS::TfToken("UsdUVTexture");
    texture.parameters[PXR_NS::TfToken("file")] = PXR_NS::VtValue(PXR_NS::SdfAssetPath(uri));

    PXR_NS::HdMaterialNode2 surface;
    surface.nodeTypeId = PXR_NS::TfToken("UsdPreviewSurface");
    PXR_NS::HdMaterialConnection2 connection;
    connection.upstreamNode = PXR_NS::SdfPath(kTextureNode);
    connection.upstreamOutputName = PXR_NS::TfToken(output);
    surface.inputConnections[PXR_NS::TfToken(input)] = { connection };

    PXR_NS::HdMaterialConnection2 terminal;
    terminal.upstreamNode = PXR_NS::SdfPath(kSurfaceNode);
    terminal.upstreamOutputName = PXR_NS::TfToken("surface");

    PXR_NS::HdMaterialNetwork2 network;
    network.nodes[PXR_NS::SdfPath(kTextureNode)] = texture;
    network.nodes[PXR_NS::SdfPath(kSurfaceNode)] = surface;
    network.terminals[PXR_NS::TfToken("surface")] = terminal;

    return network;
}

void
applyFilter(const std::function<void(PXR_NS::HdMaterialNetworkInterface*)>& filter,
            PXR_NS::HdMaterialNetwork2* network,
            const char* material = "/Material")
{
    PXR_NS::HdMaterialNetwork2Interface interface(PXR_NS::SdfPath(material), network);

    filter(&interface);
}

bool
hasTextureNode(const PXR_NS::HdMaterialNetwork2& network)
{
    return network.nodes.find(PXR_NS::SdfPath(kTextureNode)) != network.nodes.end();
}

PXR_NS::VtValue
surfaceParameter(const PXR_NS::HdMaterialNetwork2& network,
                 const std::string& name)
{
    const PXR_NS::HdMaterialNode2& surface = network.nodes.at(PXR_NS::SdfPath(kSurfaceNode));
    const std::map<PXR_NS::TfToken, PXR_NS::VtValue>::const_iterator found = surface.parameters.find(PXR_NS::TfToken(name));

    return (found == surface.parameters.end()) ? PXR_NS::VtValue() : found->second;
}

std::size_t
surfaceConnections(const PXR_NS::HdMaterialNetwork2& network,
                   const std::string& name)
{
    const PXR_NS::HdMaterialNode2& surface = network.nodes.at(PXR_NS::SdfPath(kSurfaceNode));

    return surface.inputConnections.count(PXR_NS::TfToken(name));
}
} // anonymous namespace

class LiveTextureTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _budget = LiveTextureStore::instance().getByteBudget();
    }

    virtual void TearDown() OVERRIDE
    {
        LiveTextureStore::instance().setByteBudget(_budget);
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }

private:
    std::size_t _budget = 0;
};

TEST_F(LiveTextureTest, TheResolverAndImageReaderAreRegistered)
{
    std::string error;
    EXPECT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;
    EXPECT_TRUE(bool(PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("natronLiveTexture")));
    const std::string uri = uriOf("Constant1");
    EXPECT_EQ(std::string("natron"), PXR_NS::ArGetResolver().GetExtension(uri));
    EXPECT_TRUE(PXR_NS::HioImage::IsSupportedImageFile(uri));
    // Anchoring leaves a URI as it is.
    EXPECT_EQ(uri, PXR_NS::ArGetResolver().CreateIdentifier(uri, PXR_NS::ArResolvedPath("/some/layer.usda")));
}

TEST_F(LiveTextureTest, AStoredBufferOpensThroughTheResolver)
{
    const LiveTextureBufferConstPtr buffer = makeGradient(4, 3);
    ASSERT_TRUE(bool(buffer));
    const std::string uri = uriOf("Constant1");
    LiveTextureStore::instance().insert(uri, buffer);

    const PXR_NS::ArResolvedPath resolved = PXR_NS::ArGetResolver().Resolve(uri);
    EXPECT_EQ(uri, resolved.GetPathString());
    const std::shared_ptr<PXR_NS::ArAsset> asset = PXR_NS::ArGetResolver().OpenAsset(resolved);
    ASSERT_TRUE(bool(asset));
    ASSERT_EQ(buffer->getByteSize(), asset->GetSize());
    const std::shared_ptr<const char> bytes = asset->GetBuffer();
    ASSERT_TRUE(bool(bytes));
    EXPECT_EQ(0, std::memcmp(buffer->getBytes().get(), bytes.get(), buffer->getByteSize()));

    int width = 0;
    int height = 0;
    const float* pixels = nullptr;
    ASSERT_TRUE(LiveTextureBuffer::parse(bytes.get(), asset->GetSize(), &width, &height, &pixels));
    EXPECT_EQ(4, width);
    EXPECT_EQ(3, height);
    // The last pixel is the top right one.
    EXPECT_FLOAT_EQ(1.f, pixels[4 * 11 + 0]);
    EXPECT_FLOAT_EQ(1.f, pixels[4 * 11 + 1]);
    // Truncated bytes are not a texture.
    EXPECT_FALSE(LiveTextureBuffer::parse(bytes.get(), asset->GetSize() - 1, &width, &height, &pixels));
}

TEST_F(LiveTextureTest, AMissingUriFailsCleanly)
{
    const std::string uri = uriOf("Missing1");
    PXR_NS::TfErrorMark mark;

    EXPECT_TRUE(PXR_NS::ArGetResolver().Resolve(uri).IsEmpty());
    EXPECT_FALSE(bool(PXR_NS::ArGetResolver().OpenAsset(PXR_NS::ArResolvedPath(uri))));
    EXPECT_FALSE(bool(PXR_NS::HioImage::OpenForReading(uri, 0, 0, PXR_NS::HioImage::Auto, true)));
    EXPECT_TRUE(mark.IsClean());
    mark.Clear();
}

TEST_F(LiveTextureTest, AnEvictedTextureNoLongerResolves)
{
    const LiveTextureBufferConstPtr first = makeGradient(8, 8);
    const LiveTextureBufferConstPtr second = makeGradient(8, 8);
    ASSERT_TRUE(first && second);
    LiveTextureStore& store = LiveTextureStore::instance();
    store.setByteBudget(first->getByteSize() + first->getByteSize() / 2);

    store.insert(uriOf("First"), first);
    EXPECT_FALSE(PXR_NS::ArGetResolver().Resolve(uriOf("First")).IsEmpty());
    store.insert(uriOf("Second"), second);
    // The least recently used goes first.
    EXPECT_TRUE(PXR_NS::ArGetResolver().Resolve(uriOf("First")).IsEmpty());
    EXPECT_FALSE(bool(PXR_NS::ArGetResolver().OpenAsset(PXR_NS::ArResolvedPath(uriOf("First")))));
    EXPECT_FALSE(PXR_NS::ArGetResolver().Resolve(uriOf("Second")).IsEmpty());
    EXPECT_EQ(second->getByteSize(), store.getByteSize());

    // A cache purge drops them all.
    SceneCaches::releaseLiveTextures();
    EXPECT_TRUE(PXR_NS::ArGetResolver().Resolve(uriOf("Second")).IsEmpty());
    EXPECT_EQ(std::size_t(0), store.getByteSize());
}

TEST_F(LiveTextureTest, HioReadsTheTextureTopRowFirst)
{
    const LiveTextureBufferConstPtr buffer = makeGradient(4, 3);
    ASSERT_TRUE(bool(buffer));
    const std::string uri = uriOf("Gradient1");
    LiveTextureStore::instance().insert(uri, buffer);

    const PXR_NS::HioImageSharedPtr image = PXR_NS::HioImage::OpenForReading(uri);
    ASSERT_TRUE(bool(image));
    EXPECT_EQ(4, image->GetWidth());
    EXPECT_EQ(3, image->GetHeight());
    EXPECT_EQ(PXR_NS::HioFormatFloat32Vec4, image->GetFormat());
    EXPECT_FALSE(image->IsColorSpaceSRGB());

    std::vector<float> pixels(4 * 3 * 4, -1.f);
    PXR_NS::HioImage::StorageSpec storage;
    storage.width = 4;
    storage.height = 3;
    storage.depth = 1;
    storage.format = PXR_NS::HioFormatFloat32Vec4;
    storage.data = pixels.data();
    ASSERT_TRUE(image->Read(storage));
    // Top left, then bottom right.
    EXPECT_FLOAT_EQ(0.f, pixels[0]);
    EXPECT_FLOAT_EQ(1.f, pixels[1]);
    EXPECT_FLOAT_EQ(0.25f, pixels[2]);
    EXPECT_FLOAT_EQ(1.f, pixels[3]);
    EXPECT_FLOAT_EQ(1.f, pixels[4 * 11 + 0]);
    EXPECT_FLOAT_EQ(0.f, pixels[4 * 11 + 1]);

    // Flipped, the bottom row comes first.
    storage.flipped = true;
    ASSERT_TRUE(image->Read(storage));
    EXPECT_FLOAT_EQ(0.f, pixels[0]);
    EXPECT_FLOAT_EQ(0.f, pixels[1]);

    // Cropped by the top row and the two right columns.
    std::vector<float> cropped(2 * 2 * 4, -1.f);
    storage.width = 2;
    storage.height = 2;
    storage.flipped = false;
    storage.data = cropped.data();
    ASSERT_TRUE(image->ReadCropped(1, 0, 0, 2, storage));
    EXPECT_FLOAT_EQ(0.f, cropped[0]);
    EXPECT_FLOAT_EQ(0.5f, cropped[1]);
    EXPECT_FLOAT_EQ(1.f / 3.f, cropped[4 * 3 + 0]);
    EXPECT_FLOAT_EQ(0.f, cropped[4 * 3 + 1]);
}

TEST_F(LiveTextureTest, AVaryingSourceHasOneUriPerHeldFrame)
{
    LiveTextureSource source;
    source.nodeName = "Read1";
    source.layer = "rgba";
    source.contentHash = 42;
    source.firstFrame = 1.;
    source.lastFrame = 10.;

    // Static: one URI at every frame.
    EXPECT_EQ(source.getUri(1.), source.getUri(7.));
    EXPECT_EQ(LiveTextureSource::makeUri("Read1", "rgba", 42), source.getUri(1.));

    source.varying = true;
    EXPECT_NE(source.getUri(1.), source.getUri(2.));
    // USD holds a sample until the next; outside the range, the nearest end.
    EXPECT_EQ(source.getUri(2.), source.getUri(2.5));
    EXPECT_EQ(source.getUri(1.), source.getUri(-3.));
    EXPECT_EQ(source.getUri(10.), source.getUri(25.));
    EXPECT_DOUBLE_EQ(2., source.getSourceFrame(2.5));
    EXPECT_EQ(0u, source.getUri(1.).find("natron://Read1/rgba?v="));
}

TEST_F(LiveTextureTest, ANodesOwnOutputIsASingleStaticTexture)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_INVERT));
    ASSERT_TRUE(constant && consumer);

    LiveTextureSource source;
    std::string udimError;
    ASSERT_TRUE(SceneNodeAuthoring::getOwnLiveTextureSource(*constant->getEffectInstance(), *consumer->getEffectInstance(), "rgba", &source, &udimError));
    EXPECT_TRUE(udimError.empty()) << udimError;
    EXPECT_EQ(constant, source.node.lock());
    EXPECT_EQ(consumer, source.consumer.lock());
    EXPECT_EQ(constant->getFullyQualifiedName(), source.nodeName);
    EXPECT_EQ(constant->getEffectInstance()->getHash(), source.contentHash);
    EXPECT_FALSE(source.varying);
    EXPECT_FALSE(source.isUdim());
    EXPECT_TRUE(source.tiles.empty());
    EXPECT_EQ(source.getUri(1.), source.getUri(5.));
}

namespace {
// Constant -> Roto with one square keyed at frame 1, read as a texture over frames 1 to 5.
struct KeyedRoto {
    NodePtr roto;
    RotoContextPtr context;
    BezierPtr shape;

    bool build(const NodePtr& constant,
               const NodePtr& rotoNode)
    {
        roto = rotoNode;
        if (!constant || !roto || !roto->connectInput(constant, 0)) {
            return false;
        }
        context = roto->getRotoContext();
        if (!context) {
            return false;
        }
        context->setAutoKeyingEnabled(false);
        shape = context->makeSquare(20., 20., 60., 1.);
        if (!shape) {
            return false;
        }
        shape->setKeyframe(1.);
        context->refreshRotoPaintTree();

        return true;
    }

    LiveTextureSource source() const
    {
        LiveTextureSource s;
        s.node = roto;
        s.nodeName = roto->getFullyQualifiedName();
        s.layer = "rgba";
        s.contentHash = roto->getEffectInstance()->getHash();
        s.varying = roto->getEffectInstance()->isFrameVaryingOrAnimated_Recursive();
        s.firstFrame = 1.;
        s.lastFrame = 5.;

        return s;
    }
};
} // anonymous namespace

TEST_F(LiveTextureTest, AOneKeyRotoHasOneUriAndRendersOnce)
{
    KeyedRoto scene;
    ASSERT_TRUE(scene.build(createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT)), createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO))));
    ASSERT_EQ(1, scene.shape->getKeyframesCount());

    const LiveTextureSource source = scene.source();
    EXPECT_FALSE(source.varying);
    const std::string uri = source.getUri(1.);
    for (int f = 2; f <= 5; ++f) {
        EXPECT_EQ(uri, source.getUri(f)) << "frame " << f;
    }

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(uri);
    ASSERT_TRUE(bool(buffer));
    for (int f = 2; f <= 5; ++f) {
        ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), f));
        EXPECT_EQ(buffer, LiveTextureStore::instance().find(uri)) << "frame " << f;
    }
}

TEST_F(LiveTextureTest, ARotoKeyedTwiceWithOneShapeHasOneUri)
{
    KeyedRoto scene;
    ASSERT_TRUE(scene.build(createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT)), createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO))));
    scene.shape->setKeyframe(5.);
    ASSERT_EQ(2, scene.shape->getKeyframesCount());

    const LiveTextureSource source = scene.source();
    EXPECT_FALSE(source.varying);
    EXPECT_EQ(source.getUri(1.), source.getUri(5.));
}

TEST_F(LiveTextureTest, ARotoKeyedTwiceWithDifferentShapesHasAUriPerFrame)
{
    KeyedRoto scene;
    ASSERT_TRUE(scene.build(createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT)), createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO))));
    scene.context->setAutoKeyingEnabled(true);
    scene.shape->movePointByIndex(0, 5., 10., 0.);
    scene.context->setAutoKeyingEnabled(false);
    ASSERT_EQ(2, scene.shape->getKeyframesCount());

    const LiveTextureSource source = scene.source();
    EXPECT_TRUE(source.varying);
    const std::string first = source.getUri(1.);
    const std::string last = source.getUri(5.);
    EXPECT_NE(first, last);

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 5.));
    const LiveTextureBufferConstPtr firstBuffer = LiveTextureStore::instance().find(first);
    const LiveTextureBufferConstPtr lastBuffer = LiveTextureStore::instance().find(last);
    ASSERT_TRUE(bool(firstBuffer));
    ASSERT_TRUE(bool(lastBuffer));
    EXPECT_NE(firstBuffer, lastBuffer);
}

TEST_F(LiveTextureTest, PrepareRendersAMissingTextureOnce)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    color->setValue(0.8, ViewSpec::all(), 0);
    color->setValue(0.2, ViewSpec::all(), 1);
    color->setValue(0.1, ViewSpec::all(), 2);
    color->setValue(1., ViewSpec::all(), 3);

    LiveTextureSource source;
    source.node = constant;
    source.nodeName = constant->getFullyQualifiedName();
    source.layer = "rgba";
    source.contentHash = constant->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;
    const std::string uri = source.getUri(1.);

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(uri);
    ASSERT_TRUE(bool(buffer));
    ASSERT_GT(buffer->getWidth(), 0);
    ASSERT_GT(buffer->getHeight(), 0);
    const float* center = buffer->getRow(buffer->getHeight() / 2) + 4 * (buffer->getWidth() / 2);
    EXPECT_NEAR(0.8, center[0], 1e-5);
    EXPECT_NEAR(0.2, center[1], 1e-5);
    EXPECT_NEAR(0.1, center[2], 1e-5);
    EXPECT_NEAR(1., center[3], 1e-5);

    // Already stored: nothing is rendered again.
    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    EXPECT_EQ(buffer, LiveTextureStore::instance().find(uri));

    // The main thread never renders.
    LiveTextureStore::instance().clear();
    EXPECT_EQ(1, LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), 1.));
    EXPECT_FALSE(LiveTextureStore::instance().contains(uri));
}

// Natron's images are premultiplied and USD's textures are not: the store divides the colour by the
// alpha, which the material's opacity multiplies back.
TEST_F(LiveTextureTest, TheTextureColourIsNotPremultiplied)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    color->setValue(0.4, ViewSpec::all(), 0);
    color->setValue(0.2, ViewSpec::all(), 1);
    color->setValue(0.1, ViewSpec::all(), 2);
    color->setValue(0.5, ViewSpec::all(), 3);

    LiveTextureSource source;
    source.node = constant;
    source.nodeName = constant->getFullyQualifiedName();
    source.layer = "rgba";
    source.contentHash = constant->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(source.getUri(1.));
    ASSERT_TRUE(bool(buffer));
    const float* center = buffer->getRow(buffer->getHeight() / 2) + 4 * (buffer->getWidth() / 2);
    EXPECT_NEAR(0.8, center[0], 1e-5);
    EXPECT_NEAR(0.4, center[1], 1e-5);
    EXPECT_NEAR(0.2, center[2], 1e-5);
    EXPECT_NEAR(0.5, center[3], 1e-5);
}

// Natron's images hold premultiplied colour, so a subnormal alpha comes with a colour no larger.
TEST_F(LiveTextureTest, ASubnormalAlphaLeavesTheColourFinite)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    for (int channel = 0; channel < 4; ++channel) {
        color->setValue(1e-40, ViewSpec::all(), channel);
    }

    LiveTextureSource source;
    source.node = constant;
    source.nodeName = constant->getFullyQualifiedName();
    source.layer = "rgba";
    source.contentHash = constant->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(source.getUri(1.));
    ASSERT_TRUE(bool(buffer));
    const float* center = buffer->getRow(buffer->getHeight() / 2) + 4 * (buffer->getWidth() / 2);
    for (int channel = 0; channel < 4; ++channel) {
        EXPECT_TRUE(std::isfinite(center[channel])) << channel;
        EXPECT_LE(center[channel], 1.f) << channel;
    }
}

// A premultiplied delivery serves the colour as rendered, under its own URI, beside the default one.
TEST_F(LiveTextureTest, APremultipliedDeliveryKeepsTheRenderedColour)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    color->setValue(0.4, ViewSpec::all(), 0);
    color->setValue(0.2, ViewSpec::all(), 1);
    color->setValue(0.1, ViewSpec::all(), 2);
    color->setValue(0.5, ViewSpec::all(), 3);

    LiveTextureSource straight;
    straight.node = constant;
    straight.nodeName = constant->getFullyQualifiedName();
    straight.layer = "rgba";
    straight.contentHash = constant->getEffectInstance()->getHash();
    straight.firstFrame = 1.;
    straight.lastFrame = 1.;
    LiveTextureSource premultiplied = straight;
    premultiplied.premultiplied = true;
    ASSERT_NE(straight.getUri(1.), premultiplied.getUri(1.));

    LiveTextureSourceList sources;
    sources.push_back(straight);
    sources.push_back(premultiplied);
    ASSERT_EQ(0, prepareOffMainThread(sources, 1.)) << LiveTextureStore::instance().getFailure(premultiplied.getUri(1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(premultiplied.getUri(1.));
    ASSERT_TRUE(bool(buffer));
    const float* center = buffer->getRow(buffer->getHeight() / 2) + 4 * (buffer->getWidth() / 2);
    EXPECT_NEAR(0.4, center[0], 1e-5);
    EXPECT_NEAR(0.2, center[1], 1e-5);
    EXPECT_NEAR(0.1, center[2], 1e-5);
    EXPECT_NEAR(0.5, center[3], 1e-5);
    const LiveTextureBufferConstPtr straightBuffer = LiveTextureStore::instance().find(straight.getUri(1.));
    ASSERT_TRUE(bool(straightBuffer));
    const float* straightCenter = straightBuffer->getRow(straightBuffer->getHeight() / 2) + 4 * (straightBuffer->getWidth() / 2);
    EXPECT_NEAR(0.8, straightCenter[0], 1e-5);
}

// A source naming a plane other than rgba is served that plane, not the node's colour.
TEST_F(LiveTextureTest, ANamedPlaneIsRenderedInsteadOfTheColour)
{
    std::string error;
    const std::vector<std::string> channels = { "R", "G", "B", "A" };
    ASSERT_EQ(LayerRegistry::eAddResultAdded, getApp()->getProject()->addLayer(ImageLayerDesc("paint", channels), LayerRegistryEntry::eOriginUser, &error)) << error;

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    color->setValue(0.4, ViewSpec::all(), 0);
    color->setValue(0.2, ViewSpec::all(), 1);
    color->setValue(0.1, ViewSpec::all(), 2);
    color->setValue(1., ViewSpec::all(), 3);
    NodePtr shuffle = createNode(QString::fromUtf8(PLUGINID_NATRON_SHUFFLE));
    ASSERT_TRUE(bool(shuffle));
    connectNodes(constant, shuffle, Shuffle::eInputMain, true);
    KnobLayerSelectPtr out = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(kShuffleParamOut1));
    ASSERT_TRUE(bool(out));
    out->setLayer("paint");
    KnobShuffleMapPtr mapping = std::dynamic_pointer_cast<KnobShuffleMap>(shuffle->getKnobByName(kShuffleParamMapping));
    ASSERT_TRUE(bool(mapping));
    mapping->setSource(1, 0, ShuffleSource::makeZero());
    mapping->setSource(1, 1, ShuffleSource::makeOne());
    mapping->setSource(1, 2, ShuffleSource::makeOne());
    mapping->setSource(1, 3, ShuffleSource::makeOne());

    LiveTextureSource source;
    source.node = shuffle;
    source.nodeName = shuffle->getFullyQualifiedName();
    source.layer = "paint";
    source.contentHash = shuffle->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;
    LiveTextureSource colour = source;
    colour.layer = "rgba";
    ASSERT_NE(source.getUri(1.), colour.getUri(1.));

    LiveTextureSourceList sources;
    sources.push_back(source);
    sources.push_back(colour);
    ASSERT_EQ(0, prepareOffMainThread(sources, 1.)) << LiveTextureStore::instance().getFailure(source.getUri(1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(source.getUri(1.));
    ASSERT_TRUE(bool(buffer));
    const float* center = buffer->getRow(buffer->getHeight() / 2) + 4 * (buffer->getWidth() / 2);
    EXPECT_NEAR(0., center[0], 1e-5);
    EXPECT_NEAR(1., center[1], 1e-5);
    EXPECT_NEAR(1., center[2], 1e-5);
    EXPECT_NEAR(1., center[3], 1e-5);
    const LiveTextureBufferConstPtr colourBuffer = LiveTextureStore::instance().find(colour.getUri(1.));
    ASSERT_TRUE(bool(colourBuffer));
    const float* colourCenter = colourBuffer->getRow(colourBuffer->getHeight() / 2) + 4 * (colourBuffer->getWidth() / 2);
    EXPECT_NEAR(0.4, colourCenter[0], 1e-5);
    EXPECT_NEAR(0.2, colourCenter[1], 1e-5);
    EXPECT_NEAR(0.1, colourCenter[2], 1e-5);
}

// A one-channel plane delivered premultiplied has no alpha, so it covers fully; delivered straight,
// its one channel is also its alpha.
TEST_F(LiveTextureTest, APremultipliedOneChannelPlaneIsOpaque)
{
    std::string error;
    ASSERT_EQ(LayerRegistry::eAddResultAdded,
              getApp()->getProject()->addLayer(ImageLayerDesc("mask", std::vector<std::string>(1, "A")), LayerRegistryEntry::eOriginUser, &error))
        << error;

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    color->setValue(0.4, ViewSpec::all(), 0);
    color->setValue(0.2, ViewSpec::all(), 1);
    color->setValue(0.1, ViewSpec::all(), 2);
    color->setValue(1., ViewSpec::all(), 3);
    NodePtr shuffle = createNode(QString::fromUtf8(PLUGINID_NATRON_SHUFFLE));
    ASSERT_TRUE(bool(shuffle));
    connectNodes(constant, shuffle, Shuffle::eInputMain, true);
    KnobLayerSelectPtr out = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(kShuffleParamOut1));
    ASSERT_TRUE(bool(out));
    out->setLayer("mask");

    LiveTextureSource straight;
    straight.node = shuffle;
    straight.nodeName = shuffle->getFullyQualifiedName();
    straight.layer = "mask";
    straight.contentHash = shuffle->getEffectInstance()->getHash();
    straight.firstFrame = 1.;
    straight.lastFrame = 1.;
    LiveTextureSource premultiplied = straight;
    premultiplied.premultiplied = true;

    LiveTextureSourceList sources;
    sources.push_back(straight);
    sources.push_back(premultiplied);
    ASSERT_EQ(0, prepareOffMainThread(sources, 1.)) << LiveTextureStore::instance().getFailure(premultiplied.getUri(1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(premultiplied.getUri(1.));
    ASSERT_TRUE(bool(buffer));
    const float* center = buffer->getRow(buffer->getHeight() / 2) + 4 * (buffer->getWidth() / 2);
    for (int channel = 0; channel < 3; ++channel) {
        EXPECT_NEAR(0.4, center[channel], 1e-5) << channel;
    }
    EXPECT_NEAR(1., center[3], 1e-5);
    const LiveTextureBufferConstPtr straightBuffer = LiveTextureStore::instance().find(straight.getUri(1.));
    ASSERT_TRUE(bool(straightBuffer));
    const float* straightCenter = straightBuffer->getRow(straightBuffer->getHeight() / 2) + 4 * (straightBuffer->getWidth() / 2);
    for (int channel = 0; channel < 4; ++channel) {
        EXPECT_NEAR(0.4, straightCenter[channel], 1e-5) << channel;
    }
}

// A plane the node does not have fails, naming the plane, rather than serving another.
TEST_F(LiveTextureTest, AMissingPlaneFailsNamingIt)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));

    LiveTextureSource source;
    source.node = constant;
    source.nodeName = constant->getFullyQualifiedName();
    source.layer = "noSuchPlane";
    source.contentHash = constant->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;

    EXPECT_EQ(1, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    EXPECT_FALSE(LiveTextureStore::instance().contains(source.getUri(1.)));
    EXPECT_NE(std::string::npos, LiveTextureStore::instance().getFailure(source.getUri(1.)).find("has no plane noSuchPlane"));
}

// Going over budget costs memory; dropping a texture of the frame shows the fallback.
TEST_F(LiveTextureTest, TheBudgetEvictsNoTextureOfTheLastFramePrepared)
{
    const auto sourceOf = [](const NodePtr& constant) {
        LiveTextureSource source;
        source.node = constant;
        source.nodeName = constant->getFullyQualifiedName();
        source.layer = "rgba";
        source.contentHash = constant->getEffectInstance()->getHash();
        source.firstFrame = 1.;
        source.lastFrame = 1.;

        return source;
    };
    NodePtr constants[3];
    for (NodePtr& constant : constants) {
        constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        ASSERT_TRUE(bool(constant));
    }
    LiveTextureStore& store = LiveTextureStore::instance();
    store.setByteBudget(1);

    LiveTextureSourceList frame;
    frame.push_back(sourceOf(constants[0]));
    frame.push_back(sourceOf(constants[1]));
    ASSERT_EQ(0, prepareOffMainThread(frame, 1.));
    EXPECT_TRUE(store.contains(frame[0].getUri(1.)));
    EXPECT_TRUE(store.contains(frame[1].getUri(1.)));

    // The next frame prepared releases them.
    const LiveTextureSource next = sourceOf(constants[2]);
    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, next), 1.));
    EXPECT_TRUE(store.contains(next.getUri(1.)));
    EXPECT_FALSE(store.contains(frame[0].getUri(1.)));
    EXPECT_FALSE(store.contains(frame[1].getUri(1.)));
}

// A disabled node passes its input through in the 2D graph, and its texture shows that input.
TEST_F(LiveTextureTest, ADisabledSourceShowsItsPassThroughInput)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr invert = createNode(QString::fromUtf8(PLUGINID_NATRON_INVERT));
    ASSERT_TRUE(constant && invert);
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    KnobChannelSetPtr channels = std::dynamic_pointer_cast<KnobChannelSet>(invert->getKnobByName(kNodeParamChannelSet));
    ASSERT_TRUE(color && channels);
    color->setValue(1., ViewSpec::all(), 0);
    color->setValue(0., ViewSpec::all(), 1);
    color->setValue(0., ViewSpec::all(), 2);
    color->setValue(1., ViewSpec::all(), 3);
    std::vector<std::string> rgb;
    rgb.push_back("R");
    rgb.push_back("G");
    rgb.push_back("B");
    channels->setChannels(0, rgb);
    connectNodes(constant, invert, 0, true);
    invert->setNodeDisabled(true);

    LiveTextureSource source;
    source.node = invert;
    source.nodeName = invert->getFullyQualifiedName();
    source.layer = "rgba";
    source.contentHash = invert->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(source.getUri(1.));
    ASSERT_TRUE(bool(buffer)) << "a disabled node's texture is rendered from its input";
    const float* center = buffer->getRow(buffer->getHeight() / 2) + 4 * (buffer->getWidth() / 2);
    EXPECT_NEAR(1., center[0], 1e-5);
    EXPECT_NEAR(0., center[1], 1e-5);
    EXPECT_NEAR(0., center[2], 1e-5);
    EXPECT_NEAR(1., center[3], 1e-5);
}

// A Constant whose rectangle covers the left half of the format and as much again outside it: the
// texture holds the format and that overscan, coloured where the image is and transparent over the
// format it does not cover, and texture coordinates 0 to 1 span the format inside it.
TEST_F(LiveTextureTest, TheTextureHoldsTheOverscanAroundTheFormat)
{
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    ASSERT_GT(format.width(), 8);
    ASSERT_GT(format.height(), 8);

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    KnobChoice* extent = dynamic_cast<KnobChoice*>(constant->getKnobByName(kNativeGeneratorParamExtent).get());
    KnobDouble* bottomLeft = dynamic_cast<KnobDouble*>(constant->getKnobByName(kNativeGeneratorParamBottomLeft).get());
    KnobDouble* size = dynamic_cast<KnobDouble*>(constant->getKnobByName(kNativeGeneratorParamSize).get());
    ASSERT_TRUE(color && extent && bottomLeft && size);
    color->setValue(0.5, ViewSpec::all(), 0);
    color->setValue(0.25, ViewSpec::all(), 1);
    color->setValue(0.75, ViewSpec::all(), 2);
    color->setValue(1., ViewSpec::all(), 3);
    extent->setValueFromID(kNativeGeneratorExtentSize, 0);
    const int half = format.width() / 2;
    bottomLeft->setValue(format.x1 - half, ViewSpec::all(), 0);
    bottomLeft->setValue(format.y1, ViewSpec::all(), 1);
    size->setValue(2 * half, ViewSpec::all(), 0);
    size->setValue(format.height(), ViewSpec::all(), 1);

    LiveTextureWindow window;
    ASSERT_TRUE(getNodeImageWindow(constant, 1., ViewIdx(0), &window.format, &window.window));
    EXPECT_EQ(RectI(format.x1, format.y1, format.x2, format.y2), window.format);
    EXPECT_EQ(RectI(format.x1 - half, format.y1, format.x2, format.y2), window.window);
    double scale[2];
    double translation[2];
    window.getUvTransform(scale, translation);
    const double width = format.width() + half;
    EXPECT_NEAR(format.width() / width, scale[0], 1e-9);
    EXPECT_NEAR(1., scale[1], 1e-9);
    EXPECT_NEAR(half / width, translation[0], 1e-9) << "u = 0 is the format's left edge, past the overscan";
    EXPECT_NEAR(0., translation[1], 1e-9);
    EXPECT_NEAR(1., scale[0] + translation[0], 1e-9) << "u = 1 is the format's right edge, the window's";

    LiveTextureSource source;
    source.node = constant;
    source.nodeName = constant->getFullyQualifiedName();
    source.layer = "rgba";
    source.contentHash = constant->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;
    const std::string uri = source.getUri(1.);

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.)) << LiveTextureStore::instance().getFailure(uri);
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(uri);
    ASSERT_TRUE(bool(buffer));
    EXPECT_EQ(format.width() + half, buffer->getWidth());
    EXPECT_EQ(format.height(), buffer->getHeight());

    const int y = buffer->getHeight() / 2;
    const float* overscan = buffer->getRow(y) + 4 * (half / 2);
    const float* inside = buffer->getRow(y) + 4 * (half + half / 2);
    for (const float* pixel : { buffer->getRow(y), overscan, inside }) {
        EXPECT_NEAR(0.5, pixel[0], 1e-5);
        EXPECT_NEAR(0.25, pixel[1], 1e-5);
        EXPECT_NEAR(0.75, pixel[2], 1e-5);
        EXPECT_NEAR(1., pixel[3], 1e-5);
    }
    const float* outside = buffer->getRow(y) + 4 * (2 * half + (buffer->getWidth() - 2 * half) / 2);
    EXPECT_EQ(0.f, outside[3]) << "the format the image does not cover is transparent";

    // A recorded window is the one rendered, whatever the image's own.
    LiveTextureStore::instance().clear();
    LiveTextureWindow recorded;
    recorded.format = window.format;
    recorded.window = window.format;
    source.windows = std::make_shared<std::vector<LiveTextureWindow>>(1, recorded);
    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.)) << LiveTextureStore::instance().getFailure(uri);
    const LiveTextureBufferConstPtr formatOnly = LiveTextureStore::instance().find(uri);
    ASSERT_TRUE(bool(formatOnly));
    EXPECT_EQ(format.width(), formatOnly->getWidth());
    EXPECT_EQ(format.height(), formatOnly->getHeight());
}

// Storm filters the straight colour, so a black colour where the alpha is 0 would darken the edge
// texels it blends into: a Constant of red over the left half of the format gives the transparent
// texels of the right half within the fill band the red's colour, leaves those beyond it black,
// where a surface drawn without its alpha shows nothing, and its own texels as rendered.
TEST_F(LiveTextureTest, TransparentTexelsTakeTheColourOfTheNearestCoveredOnes)
{
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    const int band = LiveTextureBuffer::kTransparentFillBand;
    ASSERT_GT(format.width(), 4 * band);
    ASSERT_GT(format.height(), 8);

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    KnobChoice* extent = dynamic_cast<KnobChoice*>(constant->getKnobByName(kNativeGeneratorParamExtent).get());
    KnobDouble* bottomLeft = dynamic_cast<KnobDouble*>(constant->getKnobByName(kNativeGeneratorParamBottomLeft).get());
    KnobDouble* size = dynamic_cast<KnobDouble*>(constant->getKnobByName(kNativeGeneratorParamSize).get());
    ASSERT_TRUE(color && extent && bottomLeft && size);
    color->setValue(1., ViewSpec::all(), 0);
    color->setValue(0., ViewSpec::all(), 1);
    color->setValue(0., ViewSpec::all(), 2);
    color->setValue(1., ViewSpec::all(), 3);
    extent->setValueFromID(kNativeGeneratorExtentSize, 0);
    const int half = format.width() / 2;
    bottomLeft->setValue(format.x1, ViewSpec::all(), 0);
    bottomLeft->setValue(format.y1, ViewSpec::all(), 1);
    size->setValue(half, ViewSpec::all(), 0);
    size->setValue(format.height(), ViewSpec::all(), 1);

    LiveTextureSource source;
    source.node = constant;
    source.nodeName = constant->getFullyQualifiedName();
    source.layer = "rgba";
    source.contentHash = constant->getEffectInstance()->getHash();
    source.firstFrame = 1.;
    source.lastFrame = 1.;
    LiveTextureWindow formatOnly;
    formatOnly.format = RectI(format.x1, format.y1, format.x2, format.y2);
    formatOnly.window = formatOnly.format;
    source.windows = std::make_shared<std::vector<LiveTextureWindow>>(1, formatOnly);
    const std::string uri = source.getUri(1.);

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.)) << LiveTextureStore::instance().getFailure(uri);
    const LiveTextureBufferConstPtr buffer = LiveTextureStore::instance().find(uri);
    ASSERT_TRUE(bool(buffer));
    ASSERT_EQ(format.width(), buffer->getWidth());
    ASSERT_EQ(format.height(), buffer->getHeight());

    for (int y : { 0, buffer->getHeight() / 2, buffer->getHeight() - 1 }) {
        const float* row = buffer->getRow(y);
        for (int x : { 0, half - 1 }) {
            const float* opaque = row + 4 * x;
            EXPECT_EQ(1.f, opaque[0]) << "opaque texel " << x << ", " << y;
            EXPECT_EQ(0.f, opaque[1]) << "opaque texel " << x << ", " << y;
            EXPECT_EQ(0.f, opaque[2]) << "opaque texel " << x << ", " << y;
            EXPECT_EQ(1.f, opaque[3]) << "opaque texel " << x << ", " << y;
        }
        for (int x : { half, half + 1, half + band - 1 }) {
            const float* filled = row + 4 * x;
            EXPECT_NEAR(1., filled[0], 1e-5) << "transparent texel in the band " << x << ", " << y;
            EXPECT_NEAR(0., filled[1], 1e-5) << "transparent texel in the band " << x << ", " << y;
            EXPECT_NEAR(0., filled[2], 1e-5) << "transparent texel in the band " << x << ", " << y;
            EXPECT_EQ(0.f, filled[3]) << "transparent texel in the band " << x << ", " << y;
        }
        for (int x : { half + band, half + 2 * band, buffer->getWidth() - 1 }) {
            const float* beyond = row + 4 * x;
            for (int c = 0; c < 4; ++c) {
                EXPECT_EQ(0.f, beyond[c]) << "transparent texel beyond the band " << x << ", " << y << ", channel " << c;
            }
        }
    }
}

// An image far larger than its format is held whole.
TEST_F(LiveTextureTest, TheWholeDataWindowIsHeld)
{
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    KnobChoice* extent = dynamic_cast<KnobChoice*>(constant->getKnobByName(kNativeGeneratorParamExtent).get());
    KnobDouble* bottomLeft = dynamic_cast<KnobDouble*>(constant->getKnobByName(kNativeGeneratorParamBottomLeft).get());
    KnobDouble* size = dynamic_cast<KnobDouble*>(constant->getKnobByName(kNativeGeneratorParamSize).get());
    ASSERT_TRUE(extent && bottomLeft && size);
    extent->setValueFromID(kNativeGeneratorExtentSize, 0);
    bottomLeft->setValue(format.x1 - 10 * format.width(), ViewSpec::all(), 0);
    bottomLeft->setValue(format.y1 + format.height() / 2, ViewSpec::all(), 1);
    size->setValue(20 * format.width(), ViewSpec::all(), 0);
    size->setValue(10 * format.height(), ViewSpec::all(), 1);

    RectI formatRect;
    RectI window;
    ASSERT_TRUE(getNodeImageWindow(constant, 1., ViewIdx(0), &formatRect, &window));
    EXPECT_EQ(RectI(format.x1 - 10 * format.width(), format.y1, format.x1 + 10 * format.width(), format.y1 + format.height() / 2 + 10 * format.height()), window);
}

TEST_F(LiveTextureTest, PrepareOnTheMainThreadWarnsTheConsumer)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(bool(consumer));

    LiveTextureSource source;
    source.node = constant;
    source.consumer = consumer;
    source.nodeName = constant->getFullyQualifiedName();
    source.layer = "rgba";
    source.contentHash = constant->getEffectInstance()->getHash();
    const std::string uri = source.getUri(1.);

    // Already stored: nothing is missing, so no warning.
    LiveTextureStore::instance().insert(uri, makeGradient(4, 4));
    EXPECT_EQ(0, LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), 1.));
    EXPECT_FALSE(consumer->hasPersistentMessage());

    LiveTextureStore::instance().clear();
    EXPECT_EQ(1, LiveTextureStore::instance().prepare(LiveTextureSourceList(1, source), 1.));
    EXPECT_FALSE(LiveTextureStore::instance().contains(uri));
    ASSERT_TRUE(consumer->hasPersistentMessage());
    QString message;
    int type = 0;
    consumer->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromStdString(uri))) << message.toStdString();
    EXPECT_FALSE(constant->hasPersistentMessage());
}

TEST_F(LiveTextureTest, AFailedRenderResolvesToTheMagentaImage)
{
    LiveTextureSource source;
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        ASSERT_TRUE(bool(constant));
        source.node = constant;
        source.nodeName = constant->getFullyQualifiedName();
        source.layer = "rgba";
        source.contentHash = constant->getEffectInstance()->getHash();
        constant->destroyNode(true, false);
    }
    const std::string uri = source.getUri(1.);

    EXPECT_EQ(1, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    EXPECT_FALSE(LiveTextureStore::instance().contains(uri));
    EXPECT_FALSE(LiveTextureStore::instance().getFailure(uri).empty());

    const PXR_NS::ArResolvedPath resolved = PXR_NS::ArGetResolver().Resolve(uri);
    ASSERT_FALSE(resolved.IsEmpty());
    const std::shared_ptr<PXR_NS::ArAsset> asset = PXR_NS::ArGetResolver().OpenAsset(resolved);
    ASSERT_TRUE(bool(asset));
    const std::shared_ptr<const char> bytes = asset->GetBuffer();
    int width = 0;
    int height = 0;
    const float* pixels = nullptr;
    ASSERT_TRUE(LiveTextureBuffer::parse(bytes.get(), asset->GetSize(), &width, &height, &pixels));
    EXPECT_EQ(1, width);
    EXPECT_EQ(1, height);
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(kLiveTextureMissingColour[c], pixels[c]);
    }
}

// Each edit of a source gives its texture a new URI, which may fail once and never be tried again.
TEST_F(LiveTextureTest, TheFailuresKeptAreBounded)
{
    LiveTextureSource source;
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        ASSERT_TRUE(bool(constant));
        source.node = constant;
        source.nodeName = constant->getFullyQualifiedName();
        source.layer = "rgba";
        constant->destroyNode(true, false);
    }
    source.contentHash = 1;
    const std::string first = source.getUri(1.);
    ASSERT_EQ(1, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    EXPECT_FALSE(LiveTextureStore::instance().getFailure(first).empty());
    for (U64 hash = 2; hash <= 300; ++hash) {
        source.contentHash = hash;
        ASSERT_EQ(1, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    }
    EXPECT_TRUE(LiveTextureStore::instance().getFailure(first).empty());
    EXPECT_FALSE(LiveTextureStore::instance().getFailure(source.getUri(1.)).empty());
}

class LiveTextureUdimTest
    : public LiveTextureTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        LiveTextureTest::SetUp();
        registerUdimTilesTestEffectOnce();
    }

    NodePtr createTiles(UdimTilesTestEffect** effect)
    {
        NodePtr node = createNode(QString::fromUtf8(kUdimTilesTestPluginID));
        *effect = node ? dynamic_cast<UdimTilesTestEffect*>(node->getEffectInstance().get()) : NULL;
        EXPECT_TRUE(*effect != NULL);

        return node;
    }

    // The set node declares in its metadata, as it stands now.
    static LiveTextureSource udimSource(const NodePtr& node,
                                        const NodePtr& consumer = NodePtr())
    {
        LiveTextureSource source;
        source.node = node;
        source.consumer = consumer;
        source.nodeName = node->getFullyQualifiedName();
        source.layer = "rgba";
        source.contentHash = node->getEffectInstance()->getHash();
        source.firstFrame = 1.;
        source.lastFrame = 1.;
        std::string error;
        EXPECT_TRUE(parseUdimTiles(ImageMetadata::Value(std::string("1001-1002,1011")), &source.tiles, &error)) << error;

        return source;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }
};

TEST_F(LiveTextureUdimTest, ASetHasAUdimTokenUriAndOneUriPerTile)
{
    LiveTextureSource source;
    source.nodeName = "Paint1";
    source.layer = "rgba";
    source.contentHash = 42;
    EXPECT_EQ(LiveTextureSource::makeUri("Paint1", "rgba", 42), source.getUri(1.));

    source.tiles = { 1001, 1002, 1011 };
    const std::string set = source.getUri(1.);
    EXPECT_EQ(0u, set.find("natron://Paint1/rgba.<UDIM>?v=")) << set;
    // USD finds a tile by putting its number for the token, which keeps the version after it.
    EXPECT_EQ(source.getTileUri(1., 1002), PXR_NS::UsdShadeUdimUtils::ReplaceUdimPattern(set, "1002"));
    EXPECT_EQ(0u, source.getTileUri(1., 1002).find("natron://Paint1/rgba.1002?v="));
    EXPECT_TRUE(source.getTilesBeyondUsd(1.).empty());
    EXPECT_TRUE(source.getTilesBeyondUsdWarning(1.).empty());

    // Another set of tiles is another set to Storm, which keeps the sets it loaded by URI.
    LiveTextureSource fewer = source;
    fewer.tiles = { 1001, 1002 };
    EXPECT_NE(set, fewer.getUri(1.));
}

TEST_F(LiveTextureUdimTest, UsdResolvesExactlyTheDeclaredTilesEachAtItsSize)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    ASSERT_TRUE(effect != NULL);
    const LiveTextureSource source = udimSource(node);
    const std::string set = source.getUri(1.);

    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.)) << LiveTextureStore::instance().getFailure(set);
    EXPECT_EQ(1, effect->renders(1001));
    EXPECT_EQ(1, effect->renders(1002));
    EXPECT_EQ(1, effect->renders(1011));
    // The set URI is no texture of its own.
    EXPECT_FALSE(LiveTextureStore::instance().contains(set));

    const PXR_NS::SdfLayerRefPtr anonymous = PXR_NS::SdfLayer::CreateAnonymous("udim.usda");
    for (const PXR_NS::SdfLayerHandle& layer : { PXR_NS::SdfLayerHandle(), PXR_NS::SdfLayerHandle(anonymous) }) {
        const std::vector<PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile> resolved = PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(set, layer);
        std::vector<int> tiles;
        for (const PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile& tile : resolved) {
            EXPECT_EQ(source.getTileUri(1., std::stoi(tile.second)), tile.first);
            tiles.push_back(std::stoi(tile.second));
        }
        EXPECT_EQ(source.tiles, tiles);
    }

    for (int tile : source.tiles) {
        const PXR_NS::HioImageSharedPtr image = PXR_NS::HioImage::OpenForReading(source.getTileUri(1., tile));
        ASSERT_TRUE(bool(image)) << tile;
        const RectI format = UdimTilesTestEffect::tileFormat(tile);
        EXPECT_EQ(format.width(), image->GetWidth()) << tile;
        EXPECT_EQ(format.height(), image->GetHeight()) << tile;
        std::vector<float> pixels(4 * format.width() * format.height(), -1.f);
        PXR_NS::HioImage::StorageSpec storage;
        storage.width = format.width();
        storage.height = format.height();
        storage.format = PXR_NS::HioFormatFloat32Vec4;
        storage.data = pixels.data();
        ASSERT_TRUE(image->Read(storage)) << tile;
        EXPECT_FLOAT_EQ((float)(tile - 1000), pixels[0]) << tile;
        EXPECT_FLOAT_EQ((float)(tile - 1000), pixels[pixels.size() - 4]) << tile;
        EXPECT_FLOAT_EQ(1.f, pixels[3]) << tile;
    }
}

TEST_F(LiveTextureUdimTest, ManyTilesRenderNoMoreThanTheLimitAtOnce)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    ASSERT_TRUE(effect != NULL);
    LiveTextureSource source = udimSource(node);
    std::string error;
    ASSERT_TRUE(parseUdimTiles(ImageMetadata::Value(std::string("1001-1020")), &source.tiles, &error)) << error;
    ASSERT_EQ(20u, source.tiles.size());

    LiveTextureStore& store = LiveTextureStore::instance();
    store.setMaxConcurrentRenders(3);
    const int numFailed = prepareOffMainThread(LiveTextureSourceList(1, source), 1.);
    const std::size_t peak = store.getPeakConcurrentRenders();
    store.setMaxConcurrentRenders(0);
    ASSERT_EQ(0, numFailed) << store.getFailure(source.getUri(1.));
    EXPECT_LE(peak, 3u);

    for (int tile : source.tiles) {
        EXPECT_EQ(1, effect->renders(tile)) << tile;
        const LiveTextureBufferConstPtr buffer = store.find(source.getTileUri(1., tile));
        ASSERT_TRUE(bool(buffer)) << tile;
        const RectI format = UdimTilesTestEffect::tileFormat(tile);
        EXPECT_EQ((std::size_t)format.width(), (std::size_t)buffer->getWidth()) << tile;
        EXPECT_EQ((std::size_t)format.height(), (std::size_t)buffer->getHeight()) << tile;
    }
}

// The edit of one tile gives the set a new URI, under which only that tile is rendered: the others
// are the buffers already held, which count against the budget once.
TEST_F(LiveTextureUdimTest, AnEditOfOneTileRendersOnlyThatTile)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    ASSERT_TRUE(effect != NULL);
    const LiveTextureSource before = udimSource(node);
    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, before), 1.)) << LiveTextureStore::instance().getFailure(before.getUri(1.));
    const std::size_t bytesBefore = LiveTextureStore::instance().getByteSize();

    effect->paint(1002);
    const LiveTextureSource after = udimSource(node);
    ASSERT_NE(before.getUri(1.), after.getUri(1.));
    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, after), 1.)) << LiveTextureStore::instance().getFailure(after.getUri(1.));
    EXPECT_EQ(1, effect->renders(1001));
    EXPECT_EQ(2, effect->renders(1002));
    EXPECT_EQ(1, effect->renders(1011));

    LiveTextureStore& store = LiveTextureStore::instance();
    EXPECT_EQ(store.find(before.getTileUri(1., 1001)), store.find(after.getTileUri(1., 1001)));
    EXPECT_EQ(store.find(before.getTileUri(1., 1011)), store.find(after.getTileUri(1., 1011)));
    EXPECT_NE(store.find(before.getTileUri(1., 1002)), store.find(after.getTileUri(1., 1002)));
    EXPECT_EQ(bytesBefore + store.find(after.getTileUri(1., 1002))->getByteSize(), store.getByteSize());

    // Unchanged since: nothing is rendered.
    ASSERT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, after), 1.));
    EXPECT_EQ(1, effect->renders(1001));
    EXPECT_EQ(2, effect->renders(1002));
    EXPECT_EQ(1, effect->renders(1011));
}

TEST_F(LiveTextureUdimTest, AFailedTileShowsMagentaAndIsTriedAgain)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    NodePtr consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(bool(consumer));
    const LiveTextureSource source = udimSource(node, consumer);
    const std::string failed = source.getTileUri(1., 1011);

    effect->setFailing(1011, true);
    EXPECT_EQ(1, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    LiveTextureStore& store = LiveTextureStore::instance();
    const LiveTextureBufferConstPtr magenta = store.find(failed);
    ASSERT_TRUE(bool(magenta));
    EXPECT_EQ(4, magenta->getWidth());
    EXPECT_EQ(4, magenta->getHeight());
    EXPECT_FLOAT_EQ(1.f, magenta->getRow(0)[0]);
    EXPECT_FLOAT_EQ(0.f, magenta->getRow(0)[1]);
    EXPECT_FLOAT_EQ(1.f, magenta->getRow(0)[2]);
    EXPECT_FALSE(store.getFailure(failed).empty());
    EXPECT_FALSE(store.getFailure(source.getUri(1.)).empty());
    EXPECT_TRUE(store.getFailure(source.getTileUri(1., 1001)).empty());
    EXPECT_NE(std::string::npos, messageOf(consumer).find("UDIM tile 1011")) << messageOf(consumer);

    effect->setFailing(1011, false);
    EXPECT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    EXPECT_NE(magenta, store.find(failed));
    EXPECT_TRUE(store.getFailure(failed).empty());
    EXPECT_TRUE(store.getFailure(source.getUri(1.)).empty());
    EXPECT_EQ(1, effect->renders(1001));
    EXPECT_EQ(2, effect->renders(1011));
}

// The lowest tile sizes the whole set in Storm, so its stand-in takes the size of a tile that has one.
TEST_F(LiveTextureUdimTest, AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    NodePtr consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(bool(consumer));
    effect->setFormatFailing(1001);
    const LiveTextureSource source = udimSource(node, consumer);

    EXPECT_EQ(1, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    EXPECT_EQ(0, effect->renders(1001));
    LiveTextureStore& store = LiveTextureStore::instance();
    const LiveTextureBufferConstPtr magenta = store.find(source.getTileUri(1., 1001));
    ASSERT_TRUE(bool(magenta));
    const RectI known = UdimTilesTestEffect::tileFormat(1002);
    EXPECT_EQ(known.width(), magenta->getWidth());
    EXPECT_EQ(known.height(), magenta->getHeight());
    EXPECT_FLOAT_EQ(1.f, magenta->getRow(0)[0]);
    EXPECT_FLOAT_EQ(0.f, magenta->getRow(0)[1]);
    EXPECT_FLOAT_EQ(1.f, magenta->getRow(0)[2]);
    EXPECT_FALSE(store.getFailure(source.getTileUri(1., 1001)).empty());
    EXPECT_NE(std::string::npos, messageOf(consumer).find("UDIM tile 1001")) << messageOf(consumer);
}

// Renders finish in any order, and the stand-in still takes the size of the lowest sized tile.
TEST_F(LiveTextureUdimTest, TheStandInTakesTheSizeOfTheLowestSizedTileWhicheverRenderFinishesFirst)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    NodePtr consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(bool(consumer));
    effect->setFormatFailing(1001);
    effect->setRenderAfterHandled(1002, 1011);
    const LiveTextureSource source = udimSource(node, consumer);

    LiveTextureStore& store = LiveTextureStore::instance();
    const std::map<int, std::size_t> before = store.getRenderCounts();
    store.setMaxConcurrentRenders(3);
    const int numFailed = prepareOffMainThread(LiveTextureSourceList(1, source), 1.);
    store.setMaxConcurrentRenders(0);
    EXPECT_EQ(1, numFailed);
    std::map<int, std::size_t> after = store.getRenderCounts();
    for (int tile : { 1002, 1011 }) {
        const std::map<int, std::size_t>::const_iterator was = before.find(tile);
        EXPECT_EQ((std::size_t)1, after[tile] - ((was == before.end()) ? (std::size_t)0 : was->second)) << tile;
    }
    const LiveTextureBufferConstPtr magenta = store.find(source.getTileUri(1., 1001));
    ASSERT_TRUE(bool(magenta));
    const RectI lowest = UdimTilesTestEffect::tileFormat(1002);
    EXPECT_EQ(lowest.width(), magenta->getWidth());
    EXPECT_EQ(lowest.height(), magenta->getHeight());
}

TEST_F(LiveTextureUdimTest, AFailedTileOfASharedSetRendersOnceAndWarnsEveryConsumer)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    NodePtr first = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(first && second);
    effect->setFailing(1011, true);
    LiveTextureSourceList sources;
    sources.push_back(udimSource(node, first));
    sources.push_back(udimSource(node, second));
    ASSERT_EQ(sources[0].getUri(1.), sources[1].getUri(1.));

    EXPECT_EQ(1, prepareOffMainThread(sources, 1.));
    EXPECT_EQ(1, effect->renders(1001));
    EXPECT_EQ(1, effect->renders(1002));
    EXPECT_EQ(1, effect->renders(1011));
    for (const NodePtr& consumer : { first, second }) {
        EXPECT_NE(std::string::npos, messageOf(consumer).find("UDIM tile 1011")) << consumer->getScriptName() << ": " << messageOf(consumer);
    }
}

TEST_F(LiveTextureUdimTest, TilesAboveWhatUsdReadsAreWarned)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    NodePtr consumer = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(bool(consumer));
    LiveTextureSource source = udimSource(node, consumer);
    source.tiles = { 1001, 1101 };

    EXPECT_EQ(std::vector<int>(1, 1101), source.getTilesBeyondUsd(1.));
    EXPECT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));
    EXPECT_TRUE(LiveTextureStore::instance().contains(source.getTileUri(1., 1101)));
    EXPECT_NE(std::string::npos, messageOf(consumer).find("1101")) << messageOf(consumer);
    const std::vector<PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile> resolved = PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(source.getUri(1.), PXR_NS::SdfLayerHandle());
    ASSERT_EQ(1u, resolved.size());
    EXPECT_EQ("1001", resolved[0].second);
}

// The mapping and the file name are the two ways a render delegate's process gets at the pixels.
TEST_F(LiveTextureTest, AnotherProcessReadsAnExportedTexture)
{
    const int width = 16;
    const int height = 10;
    const LiveTextureBufferConstPtr source = makeGradient(width, height);
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string uri = uriOf("Exported");

    store.insert(uri, source);
    const LiveTextureBufferConstPtr exported = store.exportToSharedMemory(uri);
    ASSERT_TRUE(bool(exported)) << store.getFailure(uri);
    ASSERT_FALSE(exported->getFilePath().empty());

    const std::string path = exported->getFilePath();
    const std::size_t size = NatronLiveTexture::fileSize(width, height);
    const NatronLiveTexture::Level second = NatronLiveTexture::levelAt(width, height, 1);
    ASSERT_EQ(8, second.width);
    ASSERT_EQ(5, second.height);
    const char* const expectedPixels = reinterpret_cast<const char*>(source->getRow(0));
    const std::size_t pixelBytes = std::size_t(width) * std::size_t(height) * NatronLiveTexture::kTexelBytes;

    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        // Only async-signal-safe calls from here: the parent's other threads do not exist in this copy.
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            ::_exit(1);
        }
        void* mapped = ::mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
        if (mapped == MAP_FAILED) {
            ::_exit(2);
        }
        const char* const bytes = static_cast<const char*>(mapped);
        if (std::memcmp(bytes, NatronLiveTexture::kMagic, sizeof(NatronLiveTexture::kMagic)) != 0) {
            ::_exit(3);
        }
        if (std::memcmp(bytes + NatronLiveTexture::kHeaderSize, expectedPixels, pixelBytes) != 0) {
            ::_exit(4);
        }
        const float* const level = reinterpret_cast<const float*>(bytes + second.offset);
        for (int y = 0; y < second.height; ++y) {
            for (int x = 0; x < second.width; ++x) {
                const float* const texel = level + 4 * (std::size_t(y) * second.width + x);
                const float red = (2.f * x + 0.5f) / 15.f;
                const float green = (2.f * y + 0.5f) / 9.f;
                if ((std::fabs(texel[0] - red) > 1e-5f) || (std::fabs(texel[1] - green) > 1e-5f)) {
                    ::_exit(5);
                }
            }
        }
        ::_exit(0);
    }
    int status = 0;
    ASSERT_EQ(child, ::waitpid(child, &status, 0));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(0, WEXITSTATUS(status));
}

TEST_F(LiveTextureTest, ExportingTwiceGivesOneFile)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string uri = uriOf("Twice");

    store.insert(uri, makeGradient(8, 8));
    const LiveTextureBufferConstPtr first = store.exportToSharedMemory(uri);
    ASSERT_TRUE(bool(first)) << store.getFailure(uri);
    const LiveTextureBufferConstPtr second = store.exportToSharedMemory(uri);
    EXPECT_EQ(first, second);
    EXPECT_EQ(first, store.find(uri));
    EXPECT_EQ(std::string("Twice"), store.getSourceOfFile(first->getFilePath()));
    EXPECT_EQ(std::string(), store.getSourceOfFile("/somewhere/else.natron"));
}

namespace {
struct SharedMemoryLimit {
    explicit SharedMemoryLimit(long long bytes)
    {
        LiveTextureSharedMemory::limitAvailableBytes(bytes);
    }

    ~SharedMemoryLimit()
    {
        LiveTextureSharedMemory::limitAvailableBytes(-1);
    }
};
} // anonymous namespace

TEST_F(LiveTextureTest, ARenderIsStoppedNotMagentaWhenSharedMemoryHasNoRoom)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string held = uriOf("HeldBeforeFull");
    const std::string next = uriOf("NoRoomFor");
    const std::size_t needed = NatronLiveTexture::fileSize(16, 16);

    store.insert(held, makeGradient(16, 16));
    const LiveTextureBufferConstPtr previous = store.exportToSharedMemory(held);
    ASSERT_TRUE(bool(previous)) << store.getFailure(held);
    const std::string previousPath = previous->getFilePath();

    store.insert(next, makeGradient(16, 16));
    {
        const SharedMemoryLimit full(static_cast<long long>(needed) - 1);
        EXPECT_FALSE(bool(store.exportToSharedMemory(next)));
        EXPECT_EQ(std::size_t(needed - 1), LiveTextureSharedMemory::availableBytes());
        const std::string noRoom = store.getNoRoom(next);
        EXPECT_NE(std::string::npos, noRoom.find("NoRoomFor")) << noRoom;
        EXPECT_NE(std::string::npos, noRoom.find("MB")) << noRoom;
        EXPECT_EQ(noRoom, store.getFailure(next));
        EXPECT_TRUE(store.getNoRoom(held).empty());
        // The image a render under way reads stays where it is.
        EXPECT_TRUE(fileExists(previousPath));
        EXPECT_EQ(previous, store.exportToSharedMemory(held));
    }

    // Space freed: the next render's export tries again.
    const LiveTextureBufferConstPtr retried = store.exportToSharedMemory(next);
    ASSERT_TRUE(bool(retried)) << store.getFailure(next);
    EXPECT_TRUE(store.getNoRoom(next).empty());

    // An edit gives the texture a new image, which clears the note without a retry.
    const std::string edited = uriOf("EditedNoRoom");
    store.insert(edited, makeGradient(16, 16));
    {
        const SharedMemoryLimit full(0);
        EXPECT_FALSE(bool(store.exportToSharedMemory(edited)));
        EXPECT_FALSE(store.getNoRoom(edited).empty());
    }
    store.insert(edited, makeGradient(16, 16));
    EXPECT_TRUE(store.getNoRoom(edited).empty());
}

TEST_F(LiveTextureTest, ATextureStaysInMemoryUntilARendererAsksForIt)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::vector<std::string> before = sessionFiles();

    store.insert(uriOf("Heap"), makeGradient(8, 8));
    const LiveTextureBufferConstPtr stored = store.find(uriOf("Heap"));
    ASSERT_TRUE(bool(stored));
    EXPECT_TRUE(stored->getFilePath().empty());
    EXPECT_EQ(before, sessionFiles());
}

TEST_F(LiveTextureTest, AHeldFileOutlivesItsStoreEntry)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string uri = uriOf("Held");
    const LiveTextureBufferConstPtr source = makeGradient(8, 8);

    store.insert(uri, source);
    LiveTextureBufferConstPtr held = store.exportToSharedMemory(uri);
    ASSERT_TRUE(bool(held)) << store.getFailure(uri);
    const std::string path = held->getFilePath();

    store.clear();
    EXPECT_FALSE(store.contains(uri));
    ASSERT_TRUE(fileExists(path));
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    ASSERT_GE(fd, 0);
    std::vector<char> bytes(NatronLiveTexture::fileSize(8, 8));
    EXPECT_EQ(ssize_t(bytes.size()), ::pread(fd, bytes.data(), bytes.size(), 0));
    ::close(fd);
    const std::size_t pixelBytes = 8 * 8 * NatronLiveTexture::kTexelBytes;
    EXPECT_EQ(0, std::memcmp(bytes.data() + NatronLiveTexture::kHeaderSize, source->getRow(0), pixelBytes));
    EXPECT_EQ(0, std::memcmp(held->getRow(0), source->getRow(0), pixelBytes));

    held.reset();
    EXPECT_FALSE(fileExists(path));
}

TEST_F(LiveTextureTest, EvictionKeepsAHeldFile)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string uri = uriOf("Evicted");

    store.insert(uri, makeGradient(8, 8));
    LiveTextureBufferConstPtr held = store.exportToSharedMemory(uri);
    ASSERT_TRUE(bool(held)) << store.getFailure(uri);
    const std::string path = held->getFilePath();

    // The most recently used entry stays even over budget.
    store.insert(uriOf("Newer"), makeGradient(8, 8));
    store.setByteBudget(1);
    EXPECT_FALSE(store.contains(uri));
    EXPECT_TRUE(fileExists(path));
    held.reset();
    EXPECT_FALSE(fileExists(path));
}

// The chain is the delegates' only source of lower levels, on any image size.
TEST_F(LiveTextureTest, TheMipChainHandlesOddSizes)
{
    const int width = 5;
    const int height = 3;
    std::vector<float> pixels(std::size_t(width) * height * 4);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i + 0] = 0.5f;
        pixels[i + 1] = 0.25f;
        pixels[i + 2] = 0.125f;
        pixels[i + 3] = 1.f;
    }
    LiveTextureSharedMemory::Export result;
    int errorNumber = 0;
    std::string what;
    ASSERT_TRUE(LiveTextureSharedMemory::exportImage(uriOf("Odd"), 0, width, height, pixels.data(), &result, &errorNumber, &what)) << what;

    ASSERT_EQ(3, NatronLiveTexture::levelCount(width, height));
    EXPECT_EQ(NatronLiveTexture::fileSize(width, height), result.byteSize);
    int expectedWidth = width;
    int expectedHeight = height;
    for (int index = 0; index < 3; ++index) {
        const NatronLiveTexture::Level level = NatronLiveTexture::levelAt(width, height, index);
        EXPECT_EQ(expectedWidth, level.width);
        EXPECT_EQ(expectedHeight, level.height);
        const float* const texels = reinterpret_cast<const float*>(result.bytes.get() + level.offset);
        for (int i = 0; i < level.width * level.height * 4; i += 4) {
            EXPECT_NEAR(0.5f, texels[i + 0], 1e-5f) << "level " << index;
            EXPECT_NEAR(0.25f, texels[i + 1], 1e-5f) << "level " << index;
            EXPECT_NEAR(0.125f, texels[i + 2], 1e-5f) << "level " << index;
            EXPECT_NEAR(1.f, texels[i + 3], 1e-5f) << "level " << index;
        }
        expectedWidth = std::max(1, expectedWidth / 2);
        expectedHeight = std::max(1, expectedHeight / 2);
    }
}

// The colour is straight, so a lower level weighs each texel's colour by its alpha: a barely covered
// texel must not tint an edge as much as an opaque one.
TEST_F(LiveTextureTest, TheMipChainWeighsColourByAlpha)
{
    const float pixels[] = {
        1.f,
        0.f,
        0.f,
        1.f,
        0.f,
        1.f,
        0.f,
        0.5f,
        0.f,
        0.f,
        1.f,
        0.f,
        0.f,
        0.f,
        1.f,
        0.f,
    };
    const float transparent[] = {
        0.f,
        0.f,
        1.f,
        0.f,
        0.f,
        0.f,
        1.f,
        0.f,
        0.f,
        0.f,
        1.f,
        0.f,
        0.f,
        0.f,
        1.f,
        0.f,
    };
    LiveTextureSharedMemory::Export covered;
    LiveTextureSharedMemory::Export uncovered;
    int errorNumber = 0;
    std::string what;
    ASSERT_TRUE(LiveTextureSharedMemory::exportImage(uriOf("Weighted"), 0, 2, 2, pixels, &covered, &errorNumber, &what)) << what;
    ASSERT_TRUE(LiveTextureSharedMemory::exportImage(uriOf("Uncovered"), 0, 2, 2, transparent, &uncovered, &errorNumber, &what)) << what;

    ASSERT_EQ(2, NatronLiveTexture::levelCount(2, 2));
    const NatronLiveTexture::Level level = NatronLiveTexture::levelAt(2, 2, 1);
    const float* const texel = reinterpret_cast<const float*>(covered.bytes.get() + level.offset);
    EXPECT_NEAR(2.f / 3.f, texel[0], 1e-5f);
    EXPECT_NEAR(1.f / 3.f, texel[1], 1e-5f);
    EXPECT_NEAR(0.f, texel[2], 1e-5f);
    EXPECT_NEAR(0.375f, texel[3], 1e-5f);

    // Nothing covered keeps the colour spread into the transparent texels.
    const float* const clear = reinterpret_cast<const float*>(uncovered.bytes.get() + level.offset);
    EXPECT_NEAR(0.f, clear[0], 1e-5f);
    EXPECT_NEAR(0.f, clear[1], 1e-5f);
    EXPECT_NEAR(1.f, clear[2], 1e-5f);
    EXPECT_NEAR(0.f, clear[3], 1e-5f);
}

TEST_F(LiveTextureTest, AnAbortedExportLeavesNoFile)
{
    const int width = 64;
    const int height = 64;
    const std::vector<float> pixels(std::size_t(width) * height * 4, 0.5f);
    const std::vector<std::string> before = sessionFiles();

    // Once at the start and once part of the way through, after the first block or level.
    for (int allowed : { 0, 1 }) {
        std::atomic<int> calls(0);
        const std::function<bool()> aborted = [&calls, allowed]() { return calls.fetch_add(1) >= allowed; };
        LiveTextureSharedMemory::Export result;
        int errorNumber = 0;
        std::string what;
        EXPECT_FALSE(LiveTextureSharedMemory::exportImage(uriOf("Aborted"), 0, width, height, pixels.data(), &result, &errorNumber, &what, aborted));
        EXPECT_EQ(ECANCELED, errorNumber) << allowed;
        EXPECT_FALSE(bool(result.bytes));
        EXPECT_EQ(before, sessionFiles()) << allowed;
    }
}

// An abort is the render's, not the texture's: no failure is kept, and the next export writes it.
TEST_F(LiveTextureTest, AnExportAbortedByItsRenderIsTriedAgain)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string uri = uriOf("AbortedByRender");

    store.insert(uri, makeGradient(64, 64));
    {
        const LiveTextureStore::ExportAbortScope scope([]() { return true; });
        EXPECT_FALSE(bool(store.exportToSharedMemory(uri)));
    }
    EXPECT_TRUE(store.getFailure(uri).empty()) << store.getFailure(uri);
    EXPECT_TRUE(store.getNoRoom(uri).empty());
    const LiveTextureBufferConstPtr exported = store.exportToSharedMemory(uri);
    ASSERT_TRUE(bool(exported)) << store.getFailure(uri);
    EXPECT_TRUE(fileExists(exported->getFilePath()));
}

TEST_F(LiveTextureTest, AnImageLargerThanSharedMemoryFailsCleanly)
{
    const std::vector<std::string> before = sessionFiles();
    LiveTextureSharedMemory::Export result;
    int errorNumber = 0;
    std::string what;
    static const float pixel[4] = { 0.f, 0.f, 0.f, 0.f };

    EXPECT_FALSE(LiveTextureSharedMemory::exportImage(uriOf("Huge"), 0, 1 << 20, 1 << 20, pixel, &result, &errorNumber, &what));
    EXPECT_NE(0, errorNumber);
    EXPECT_FALSE(what.empty());
    EXPECT_FALSE(bool(result.bytes));
    EXPECT_EQ(before, sessionFiles());
}

TEST_F(LiveTextureTest, ACrashedSessionsFilesAreReclaimed)
{
    const std::string lock = inSharedMemory("natron-00000000deadbe01.lock");
    const std::string data = inSharedMemory("natron-00000000deadbe01-0000000000000001.natron");
    const std::string partial = inSharedMemory("natron-00000000deadbe01-0000000000000002.natron.tmp");
    const std::string orphan = inSharedMemory("natron-00000000deadbe02-0000000000000001.natron");
    const std::string tile = inSharedMemory("natron-00000000deadbe01-0000000000000003.1001.natron");
    const std::string partialTile = inSharedMemory("natron-00000000deadbe01-0000000000000003.1002.natron.tmp");
    const std::string foreign = inSharedMemory("natron-not-a-session.natron");
    const std::string foreignTile = inSharedMemory("natron-00000000deadbe01-0000000000000003.1001x.natron");
    touch(lock);
    touch(data);
    touch(partial);
    touch(orphan);
    touch(tile);
    touch(partialTile);
    touch(foreign);
    touch(foreignTile);

    EXPECT_GE(LiveTextureSharedMemory::reclaimStaleSessions(), 6);
    EXPECT_FALSE(fileExists(lock));
    EXPECT_FALSE(fileExists(data));
    EXPECT_FALSE(fileExists(partial));
    EXPECT_FALSE(fileExists(orphan));
    EXPECT_FALSE(fileExists(tile));
    EXPECT_FALSE(fileExists(partialTile));
    EXPECT_TRUE(fileExists(foreign));
    EXPECT_TRUE(fileExists(foreignTile));
    ::unlink(foreign.c_str());
    ::unlink(foreignTile.c_str());
}

TEST_F(LiveTextureTest, ARunningSessionsFilesAreKept)
{
    const std::string lock = inSharedMemory("natron-00000000deadbe03.lock");
    const std::string data = inSharedMemory("natron-00000000deadbe03-0000000000000001.natron");
    touch(lock);
    touch(data);
    const int fd = ::open(lock.c_str(), O_RDWR | O_CLOEXEC);
    ASSERT_GE(fd, 0);
    ASSERT_EQ(0, ::flock(fd, LOCK_EX));

    LiveTextureSharedMemory::reclaimStaleSessions();
    EXPECT_TRUE(fileExists(lock));
    EXPECT_TRUE(fileExists(data));

    ::close(fd);
    LiveTextureSharedMemory::reclaimStaleSessions();
    EXPECT_FALSE(fileExists(lock));
    EXPECT_FALSE(fileExists(data));
}

TEST_F(LiveTextureTest, ReclaimingLeavesThisSessionAlone)
{
    LiveTextureStore& store = LiveTextureStore::instance();

    store.insert(uriOf("Mine"), makeGradient(8, 8));
    const LiveTextureBufferConstPtr exported = store.exportToSharedMemory(uriOf("Mine"));
    ASSERT_TRUE(bool(exported)) << store.getFailure(uriOf("Mine"));

    LiveTextureSharedMemory::reclaimStaleSessions();
    EXPECT_TRUE(fileExists(exported->getFilePath()));
}

TEST_F(LiveTextureTest, EndingASessionRemovesItsFiles)
{
    const LiveTextureBufferConstPtr source = makeGradient(8, 8);
    LiveTextureSharedMemory::Export result;
    int errorNumber = 0;
    std::string what;
    ASSERT_TRUE(LiveTextureSharedMemory::exportImage(uriOf("Ending"), 0, 8, 8, source->getRow(0), &result, &errorNumber, &what)) << what;
    const std::string session = LiveTextureSharedMemory::sessionName();
    ASSERT_FALSE(session.empty());
    ASSERT_TRUE(fileExists(result.path));

    LiveTextureSharedMemory::endSession();
    EXPECT_TRUE(namesStartingWith("natron-" + session).empty());
    EXPECT_EQ(0, std::memcmp(result.bytes.get() + NatronLiveTexture::kHeaderSize, source->getRow(0), 8 * 8 * NatronLiveTexture::kTexelBytes));

    LiveTextureSharedMemory::Export next;
    ASSERT_TRUE(LiveTextureSharedMemory::exportImage(uriOf("Ending"), 0, 8, 8, source->getRow(0), &next, &errorNumber, &what)) << what;
    EXPECT_NE(session, LiveTextureSharedMemory::sessionName());
    EXPECT_TRUE(fileExists(next.path));
    EXPECT_NE(result.path, next.path);
}

TEST_F(LiveTextureTest, TheFilterGivesAStoredTextureItsFileAndKeepsTheAsset)
{
    const std::string uri = LiveTextureSource::makeUri("Filtered", "rgba", 0x1234abcdULL);
    LiveTextureStore& store = LiveTextureStore::instance();

    store.insert(uri, makeGradient(8, 8));
    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uri, "diffuseColor", "rgb");
    const auto filter = LiveTextureSceneIndex::makeMaterialFilter();
    applyFilter(filter, &network);

    ASSERT_TRUE(hasTextureNode(network));
    const PXR_NS::VtValue file = network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")];
    ASSERT_TRUE(file.IsHolding<PXR_NS::SdfAssetPath>());
    const PXR_NS::SdfAssetPath asset = file.UncheckedGet<PXR_NS::SdfAssetPath>();
    EXPECT_EQ(uri, asset.GetAssetPath());
    EXPECT_EQ(store.find(uri)->getFilePath(), asset.GetResolvedPath());
    EXPECT_TRUE(fileExists(asset.GetResolvedPath()));
    EXPECT_EQ(1u, surfaceConnections(network, "diffuseColor"));

    store.clear();
    EXPECT_TRUE(fileExists(asset.GetResolvedPath()));
}

// A frame's render can still be reading a file while the next frame's network is filtered.
TEST_F(LiveTextureTest, TheFilterHoldsTheFileBeforeTheCurrentOne)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const auto filter = LiveTextureSceneIndex::makeMaterialFilter();
    std::vector<std::string> paths;

    for (int frame = 0; frame < 3; ++frame) {
        const std::string uri = LiveTextureSource::makeUri("Sequence", "rgba", 0x1000ULL + frame);
        store.insert(uri, makeGradient(8, 8));
        PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uri, "diffuseColor", "rgb");
        applyFilter(filter, &network);
        ASSERT_TRUE(hasTextureNode(network));
        const PXR_NS::VtValue file = network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")];
        paths.push_back(file.Get<PXR_NS::SdfAssetPath>().GetResolvedPath());
    }
    store.clear();
    EXPECT_FALSE(fileExists(paths[0]));
    EXPECT_TRUE(fileExists(paths[1]));
    EXPECT_TRUE(fileExists(paths[2]));
}

// The delegate can read a removed material's files until it syncs the removal, so they go at the
// next one; other materials keep theirs.
TEST_F(LiveTextureTest, TheFilterLetsGoOfARemovedMaterialsFilesAtTheNextRemoval)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const LiveTextureSceneIndex::MaterialFilter filter = LiveTextureSceneIndex::makeMaterialFilter();
    const auto filtered = [&](const char* material, const char* node, U64 hash) {
        const std::string uri = LiveTextureSource::makeUri(node, "rgba", hash);
        store.insert(uri, makeGradient(8, 8));
        PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uri, "diffuseColor", "rgb");
        applyFilter(filter, &network, material);

        return network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")].Get<PXR_NS::SdfAssetPath>().GetResolvedPath();
    };

    const std::string removed = filtered("/Looks/Removed", "Removed", 0x2000ULL);
    const std::string child = filtered("/Looks/Removed/Child", "Child", 0x2001ULL);
    const std::string kept = filtered("/Kept", "Kept", 0x2002ULL);
    store.clear();

    filter.forget({ PXR_NS::SdfPath("/Looks/Removed") });
    EXPECT_TRUE(fileExists(removed));
    EXPECT_TRUE(fileExists(child));
    filter.forget({ PXR_NS::SdfPath("/Elsewhere") });
    EXPECT_FALSE(fileExists(removed));
    EXPECT_FALSE(fileExists(child));
    EXPECT_TRUE(fileExists(kept));
}

// Cycles reads a live texture as it is: no conversion from a colour space, and the colour straight
// whether or not its alpha is connected.
TEST_F(LiveTextureTest, TheCyclesFilterReadsALiveTextureAsItIs)
{
    const std::string uri = LiveTextureSource::makeUri("Raw", "rgba", 0x3000ULL);
    LiveTextureStore::instance().insert(uri, makeGradient(8, 8));
    const PXR_NS::TfToken colorSpace("sourceColorSpace");
    const PXR_NS::TfToken alphaType("alpha_type");

    PXR_NS::HdMaterialNetwork2 cycles = makeTexturedNetwork(uri, "diffuseColor", "rgb");
    cycles.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[colorSpace] = PXR_NS::VtValue(PXR_NS::TfToken("auto"));
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &cycles);
    ASSERT_TRUE(hasTextureNode(cycles));
    std::map<PXR_NS::TfToken, PXR_NS::VtValue>& parameters = cycles.nodes[PXR_NS::SdfPath(kTextureNode)].parameters;
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::TfToken("raw")), parameters[colorSpace]);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::TfToken("channel_packed")), parameters[alphaType]);

    PXR_NS::HdMaterialNetwork2 plain = makeTexturedNetwork("/plates/plain.exr", "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &plain);
    EXPECT_EQ(0u, plain.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(alphaType));
    EXPECT_EQ(0u, plain.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(colorSpace));

    // MoonRay converts by gamma, which "auto" applies only to 8-bit images.
    PXR_NS::HdMaterialNetwork2 moonRay = makeTexturedNetwork(uri, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &moonRay);
    EXPECT_EQ(0u, moonRay.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(alphaType));
}

namespace {
// Tiles 1001 and 1002 of node's set, stored as gradients told apart by their widths.
std::string
insertTwoTileSet(const char* node,
                 U64 hash)
{
    LiveTextureSource source;
    source.nodeName = node;
    source.layer = "rgba";
    source.contentHash = hash;
    source.tiles = { 1001, 1002 };
    for (int tile : source.tiles) {
        LiveTextureStore::instance().insert(source.getTileUri(1., tile), makeGradient(tile - 996, 4));
    }

    return source.getUri(1.);
}

// The file the texture node of a network reading uri reads once filtered, empty if it was removed.
std::string
filteredPath(const std::function<void(PXR_NS::HdMaterialNetworkInterface*)>& filter,
             const std::string& uri,
             const char* material = "/Material")
{
    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uri, "diffuseColor", "rgb");

    applyFilter(filter, &network, material);
    if (!hasTextureNode(network)) {
        return std::string();
    }

    return network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")].Get<PXR_NS::SdfAssetPath>().GetResolvedPath();
}

std::string
fileNameOf(const std::string& path)
{
    const std::size_t slash = path.rfind('/');

    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}
} // anonymous namespace

TEST_F(LiveTextureUdimTest, TheFilterNamesEveryTileOfASetInOnePathWithItsNumber)
{
    UdimTilesTestEffect* effect = NULL;
    NodePtr node = createTiles(&effect);
    ASSERT_TRUE(effect != NULL);
    const LiveTextureSource source = udimSource(node);
    const std::string set = source.getUri(1.);
    effect->setFailing(1011, true);
    ASSERT_EQ(1, prepareOffMainThread(LiveTextureSourceList(1, source), 1.));

    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(set, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network);
    ASSERT_TRUE(hasTextureNode(network));
    const PXR_NS::SdfAssetPath asset = network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")].Get<PXR_NS::SdfAssetPath>();
    EXPECT_EQ(set, asset.GetAssetPath());
    const std::string pattern = asset.GetResolvedPath();
    ASSERT_NE(std::string::npos, pattern.find(kLiveTextureUdimToken)) << pattern;

    for (int tile : source.tiles) {
        int width = 0;
        int height = 0;
        float texel[4] = { -1.f, -1.f, -1.f, -1.f };
        ASSERT_TRUE(readFirstTexel(withTile(pattern, tile), &width, &height, texel)) << withTile(pattern, tile);
        const RectI format = UdimTilesTestEffect::tileFormat(tile);
        EXPECT_EQ(format.width(), width) << tile;
        EXPECT_EQ(format.height(), height) << tile;
        // The failed tile's stand-in is in the set, so it shows the missing colour, not the renderer's.
        const float red = (tile == 1011) ? kLiveTextureMissingColour[0] : float(tile - 1000);
        const float blue = (tile == 1011) ? kLiveTextureMissingColour[2] : 0.f;
        EXPECT_FLOAT_EQ(red, texel[0]) << tile;
        EXPECT_FLOAT_EQ(0.f, texel[1]) << tile;
        EXPECT_FLOAT_EQ(blue, texel[2]) << tile;
        EXPECT_FLOAT_EQ(1.f, texel[3]) << tile;
    }
    EXPECT_FALSE(fileExists(withTile(pattern, 1003)));
}

// MoonRay finds a set's tiles by listing the names that start with the path before the token.
TEST_F(LiveTextureTest, TwoUdimSetsShareNoFilePrefix)
{
    const auto filter = LiveTextureSceneIndex::makeMaterialFilter();
    const std::string first = filteredPath(filter, insertTwoTileSet("FirstSet", 0x4000ULL), "/First");
    const std::string second = filteredPath(filter, insertTwoTileSet("SecondSet", 0x4001ULL), "/Second");
    const std::string token(kLiveTextureUdimToken);
    ASSERT_NE(std::string::npos, first.find(token)) << first;
    ASSERT_NE(std::string::npos, second.find(token)) << second;

    const std::string firstPrefix = fileNameOf(first.substr(0, first.find(token)));
    const std::string secondPrefix = fileNameOf(second.substr(0, second.find(token)));
    EXPECT_NE(0, firstPrefix.compare(0, secondPrefix.size(), secondPrefix)) << firstPrefix << " " << secondPrefix;
    EXPECT_NE(0, secondPrefix.compare(0, firstPrefix.size(), firstPrefix)) << firstPrefix << " " << secondPrefix;
    for (const std::string& prefix : { firstPrefix, secondPrefix }) {
        std::vector<std::string> names = namesStartingWith(prefix);
        std::sort(names.begin(), names.end());
        ASSERT_EQ(2u, names.size()) << prefix;
        EXPECT_EQ(prefix + "1001.natron", names[0]);
        EXPECT_EQ(prefix + "1002.natron", names[1]);
    }
    for (int tile : { 1001, 1002 }) {
        for (const std::string& pattern : { first, second }) {
            int width = 0;
            int height = 0;
            float texel[4];
            ASSERT_TRUE(readFirstTexel(withTile(pattern, tile), &width, &height, texel)) << withTile(pattern, tile);
            EXPECT_EQ(tile - 996, width);
        }
    }
}

TEST_F(LiveTextureTest, ATileANewVersionOfItsSetReusesIsLinkedNotCopied)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const auto filter = LiveTextureSceneIndex::makeMaterialFilter();
    const std::string first = insertTwoTileSet("Linked", 0x5000ULL);
    const std::string firstPath = filteredPath(filter, first);
    ASSERT_FALSE(firstPath.empty());
    LiveTextureBufferConstPtr unchanged = store.find(withTile(first, 1001));
    ASSERT_TRUE(bool(unchanged));
    ASSERT_FALSE(unchanged->getFilePath().empty());

    LiveTextureSource next;
    next.nodeName = "Linked";
    next.layer = "rgba";
    next.contentHash = 0x5001ULL;
    next.tiles = { 1001, 1002 };
    store.insert(next.getTileUri(1., 1001), unchanged);
    store.insert(next.getTileUri(1., 1002), makeGradient(6, 4));
    const std::string nextPath = filteredPath(filter, next.getUri(1.));
    ASSERT_FALSE(nextPath.empty());
    ASSERT_NE(firstPath, nextPath);

    struct stat firstTile;
    struct stat nextTile;
    ASSERT_EQ(0, ::stat(withTile(firstPath, 1001).c_str(), &firstTile));
    ASSERT_EQ(0, ::stat(withTile(nextPath, 1001).c_str(), &nextTile));
    EXPECT_EQ(firstTile.st_ino, nextTile.st_ino);
    ASSERT_EQ(0, ::stat(withTile(firstPath, 1002).c_str(), &firstTile));
    ASSERT_EQ(0, ::stat(withTile(nextPath, 1002).c_str(), &nextTile));
    EXPECT_NE(firstTile.st_ino, nextTile.st_ino);

    // A third version pushes the first out of the filter's holds: its names go, the link stays.
    unchanged.reset();
    store.clear();
    ASSERT_FALSE(filteredPath(filter, insertTwoTileSet("Linked", 0x5002ULL)).empty());
    EXPECT_FALSE(fileExists(withTile(firstPath, 1001)));
    int width = 0;
    int height = 0;
    float texel[4];
    EXPECT_TRUE(readFirstTexel(withTile(nextPath, 1001), &width, &height, texel));
    EXPECT_EQ(5, width);
}

// Cycles loads only the tiles a texture names, whatever files match its path.
TEST_F(LiveTextureTest, TheCyclesFilterGivesAUdimSetItsTiles)
{
    const std::string set = insertTwoTileSet("CyclesTiles", 0x6000ULL);
    const PXR_NS::TfToken tiles("tiles");
    const PXR_NS::VtValue expected(PXR_NS::VtIntArray({ 1001, 1002 }));

    PXR_NS::HdMaterialNetwork2 preview = makeTexturedNetwork(set, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &preview);
    ASSERT_TRUE(hasTextureNode(preview));
    std::map<PXR_NS::TfToken, PXR_NS::VtValue>& parameters = preview.nodes[PXR_NS::SdfPath(kTextureNode)].parameters;
    EXPECT_EQ(expected, parameters[tiles]);
    const std::string pattern = parameters[PXR_NS::TfToken("file")].Get<PXR_NS::SdfAssetPath>().GetResolvedPath();
    EXPECT_NE(std::string::npos, pattern.find(kLiveTextureUdimToken)) << pattern;

    PXR_NS::HdMaterialNetwork2 native = makeTexturedNetwork(set, "diffuseColor", "rgb");
    PXR_NS::HdMaterialNode2& image = native.nodes[PXR_NS::SdfPath(kTextureNode)];
    image.nodeTypeId = PXR_NS::TfToken("cycles_image_texture");
    image.parameters.erase(PXR_NS::TfToken("file"));
    image.parameters[PXR_NS::TfToken("filename")] = PXR_NS::VtValue(set);
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &native);
    ASSERT_TRUE(hasTextureNode(native));
    EXPECT_EQ(expected, native.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[tiles]);
    EXPECT_EQ(PXR_NS::VtValue(pattern), native.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("filename")]);

    PXR_NS::HdMaterialNetwork2 single = makeTexturedNetwork(uriOf("CyclesSingle"), "diffuseColor", "rgb");
    LiveTextureStore::instance().insert(uriOf("CyclesSingle"), makeGradient(8, 8));
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &single);
    EXPECT_EQ(0u, single.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(tiles));

    PXR_NS::HdMaterialNetwork2 moonRay = makeTexturedNetwork(set, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &moonRay, "/MoonRay");
    EXPECT_EQ(0u, moonRay.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(tiles));
}

TEST_F(LiveTextureTest, AUdimSetWithNoTileInTheStoreShowsTheMissingColour)
{
    LiveTextureSource source;
    source.nodeName = "Absent";
    source.layer = "rgba";
    source.contentHash = 0x7000ULL;
    source.tiles = { 1001, 1002 };

    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(source.getUri(1.), "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network);
    EXPECT_FALSE(hasTextureNode(network));
    EXPECT_EQ(0u, surfaceConnections(network, "diffuseColor"));
}

TEST_F(LiveTextureTest, TheFilterLeavesOtherTexturesAlone)
{
    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork("/plates/plain.exr", "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network);

    ASSERT_TRUE(hasTextureNode(network));
    EXPECT_EQ(std::string("/plates/plain.exr"),
              network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")].Get<PXR_NS::SdfAssetPath>().GetAssetPath());
    EXPECT_EQ(1u, surfaceConnections(network, "diffuseColor"));
}

// Cycles is given the tiles of a UDIM file on disk, and no tile with no file.
TEST_F(LiveTextureTest, TheCyclesFilterGivesAUdimFileOnDiskTheTilesOnDisk)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    touch(dir + "/albedo.1001.exr");
    touch(dir + "/albedo.1003.exr");
    const std::string pattern = dir + "/albedo.<UDIM>.exr";
    const PXR_NS::TfToken tiles("tiles");
    const PXR_NS::TfToken file("file");
    const PXR_NS::VtValue expected(PXR_NS::VtIntArray({ 1001, 1003 }));
    QtWarningCollector warnings;

    PXR_NS::HdMaterialNetwork2 preview = makeTexturedNetwork(pattern, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &preview);
    ASSERT_TRUE(hasTextureNode(preview));
    std::map<PXR_NS::TfToken, PXR_NS::VtValue>& parameters = preview.nodes[PXR_NS::SdfPath(kTextureNode)].parameters;
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), preview.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId);
    EXPECT_EQ(expected, parameters[tiles]);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::SdfAssetPath(pattern)), parameters[file]);
    EXPECT_EQ(0u, parameters.count(PXR_NS::TfToken("alpha_type")));
    EXPECT_EQ(1u, surfaceConnections(preview, "diffuseColor"));
    EXPECT_FALSE(warnings.any(pattern, "1002")) << warnings.all();

    // As UsdImaging hands it: the path as authored, resolved with the token kept.
    PXR_NS::HdMaterialNetwork2 resolved = makeTexturedNetwork("albedo.<UDIM>.exr", "diffuseColor", "rgb");
    resolved.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[file] = PXR_NS::VtValue(PXR_NS::SdfAssetPath("albedo.<UDIM>.exr", pattern));
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &resolved);
    ASSERT_TRUE(hasTextureNode(resolved));
    EXPECT_EQ(expected, resolved.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[tiles]);

    PXR_NS::HdMaterialNetwork2 native = makeTexturedNetwork(pattern, "diffuseColor", "rgb");
    PXR_NS::HdMaterialNode2& image = native.nodes[PXR_NS::SdfPath(kTextureNode)];
    image.nodeTypeId = PXR_NS::TfToken("cycles_image_texture");
    image.parameters.erase(file);
    image.parameters[PXR_NS::TfToken("filename")] = PXR_NS::VtValue(pattern);
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &native);
    ASSERT_TRUE(hasTextureNode(native));
    EXPECT_EQ(expected, native.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[tiles]);
    EXPECT_EQ(PXR_NS::VtValue(pattern), native.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("filename")]);

    const PXR_NS::VtValue authored(PXR_NS::VtIntArray({ 1003 }));
    PXR_NS::HdMaterialNetwork2 own = makeTexturedNetwork(pattern, "diffuseColor", "rgb");
    own.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[tiles] = authored;
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &own);
    EXPECT_EQ(authored, own.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[tiles]);

    PXR_NS::HdMaterialNetwork2 moonRay = makeTexturedNetwork(pattern, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &moonRay);
    EXPECT_EQ(0u, moonRay.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(tiles));
}

TEST_F(LiveTextureTest, AUdimFileWithNoTileOnDiskShowsTheMissingColourInCycles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    const std::string pattern = dir + "/absent.<UDIM>.exr";
    QtWarningCollector warnings;

    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(pattern, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &network);
    ASSERT_TRUE(hasTextureNode(network));
    const PXR_NS::HdMaterialNode2& texture = network.nodes.at(PXR_NS::SdfPath(kTextureNode));
    EXPECT_EQ(PXR_NS::TfToken("cycles_value"), texture.nodeTypeId);
    EXPECT_TRUE(texture.parameters.empty());
    EXPECT_EQ(0u, surfaceConnections(network, "diffuseColor"));
    const PXR_NS::VtValue diffuse = surfaceParameter(network, "diffuseColor");
    ASSERT_TRUE(diffuse.IsHolding<PXR_NS::GfVec3f>());
    EXPECT_EQ(PXR_NS::GfVec3f(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2]), diffuse.UncheckedGet<PXR_NS::GfVec3f>());
    EXPECT_TRUE(warnings.any(pattern, "no tile")) << warnings.all();

    touch(dir + "/plain.exr");
    PXR_NS::HdMaterialNetwork2 plain = makeTexturedNetwork(dir + "/plain.exr", "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &plain);
    ASSERT_TRUE(hasTextureNode(plain));
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), plain.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId);
    EXPECT_EQ(0u, plain.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(PXR_NS::TfToken("tiles")));
}

// MoonRay's vectorized MaterialX image shaders cannot read a UDIM file, so the filter expands one
// per tile as for Storm, from MoonRay's texcoord flipped back to MaterialX's v, and ends the chain in
// the node's default, so that a gap reads as no image would, with no warning.
TEST_F(LiveTextureTest, TheMoonRayFilterGivesAMaterialXUdimFileAnImageNodePerTileAndGapsItsDefault)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    touch(dir + "/albedo.1001.exr");
    touch(dir + "/albedo.1002.exr");
    touch(dir + "/gap.1001.exr");
    touch(dir + "/gap.1003.exr");
    const std::string texture(kTextureNode);
    const PXR_NS::TfToken file("file");
    const PXR_NS::TfToken defaultInput("default");
    const PXR_NS::TfToken in2("in2");
    const PXR_NS::GfVec3f authored(0.25f, 0.5f, 0.75f);
    const PXR_NS::GfVec3f magenta(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2]);
    const auto node = [&texture](const PXR_NS::HdMaterialNetwork2& network, const std::string& suffix) -> const PXR_NS::HdMaterialNode2* {
        const std::map<PXR_NS::SdfPath, PXR_NS::HdMaterialNode2>::const_iterator found = network.nodes.find(PXR_NS::SdfPath(texture + suffix));

        return (found == network.nodes.end()) ? nullptr : &found->second;
    };
    const auto upstream = [](const PXR_NS::HdMaterialNode2* of, const char* input) {
        if (!of) {
            return std::string();
        }
        const auto found = of->inputConnections.find(PXR_NS::TfToken(input));
        if ((found == of->inputConnections.end()) || (found->second.size() != 1)) {
            return std::string();
        }

        return found->second[0].upstreamNode.GetString() + "." + found->second[0].upstreamOutputName.GetString();
    };
    QtWarningCollector warnings;

    for (const char* type : { "ND_image_color3", "ND_tiledimage_color3" }) {
        const std::string gapPattern = dir + "/gap.<UDIM>.exr";
        PXR_NS::HdMaterialNetwork2 gap = makeTexturedNetwork(std::string(), "diffuseColor", "out");
        PXR_NS::HdMaterialNode2& image = gap.nodes[PXR_NS::SdfPath(kTextureNode)];
        image.nodeTypeId = PXR_NS::TfToken(type);
        image.parameters[file] = PXR_NS::VtValue(gapPattern);
        image.parameters[defaultInput] = PXR_NS::VtValue(authored);
        applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &gap);
        EXPECT_FALSE(hasTextureNode(gap)) << type;
        const PXR_NS::HdMaterialNode2* reader = node(gap, "_udimTexcoord");
        const PXR_NS::HdMaterialNode2* flip = node(gap, "_udimTexcoordFlip");
        ASSERT_TRUE(reader && flip) << type;
        EXPECT_EQ(PXR_NS::TfToken("ND_texcoord_vector2"), reader->nodeTypeId);
        EXPECT_EQ(PXR_NS::TfToken("ND_multiply_vector2"), flip->nodeTypeId);
        EXPECT_EQ(texture + "_udimTexcoord.out", upstream(flip, "in1")) << type;
        EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec2f(1.f, -1.f)), flip->parameters.at(in2)) << type;
        for (int tile : { 1001, 1003 }) {
            const std::string number = std::to_string(tile);
            const PXR_NS::HdMaterialNode2* moved = node(gap, "_udim" + number + "Uv");
            const PXR_NS::HdMaterialNode2* tileImage = node(gap, "_udim" + number);
            ASSERT_TRUE(moved && tileImage && node(gap, "_udim" + number + "Pick")) << type << " " << tile;
            EXPECT_EQ(texture + "_udimTexcoordFlip.out", upstream(moved, "in1")) << type << " " << tile;
            EXPECT_EQ(PXR_NS::TfToken("ND_image_color3"), tileImage->nodeTypeId) << type;
            EXPECT_EQ(PXR_NS::VtValue(dir + "/gap." + number + ".exr"), tileImage->parameters.at(file)) << type << " " << tile;
            EXPECT_EQ(PXR_NS::VtValue(authored), tileImage->parameters.at(defaultInput)) << type << " " << tile;
        }
        EXPECT_TRUE(node(gap, "_udim1002") == nullptr) << type;
        EXPECT_EQ(PXR_NS::VtValue(authored), node(gap, "_udim1001Pick")->parameters.at(in2)) << type;
        EXPECT_EQ(texture + "_udim1001Pick.out", upstream(node(gap, "_udim1003Pick"), "in2")) << type;
        EXPECT_EQ(texture + "_udim1003Pick.out", upstream(&gap.nodes.at(PXR_NS::SdfPath(kSurfaceNode)), "diffuseColor")) << type;
        EXPECT_FALSE(warnings.any(gapPattern, "1002")) << warnings.all();

        PXR_NS::HdMaterialNetwork2 full = makeTexturedNetwork(std::string(), "diffuseColor", "out");
        full.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken(type);
        full.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[file] = PXR_NS::VtValue(dir + "/albedo.<UDIM>.exr");
        applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &full);
        EXPECT_FALSE(hasTextureNode(full)) << type;
        ASSERT_TRUE(node(full, "_udim1001Pick") && node(full, "_udim1002Pick")) << type;
        EXPECT_EQ(0u, node(full, "_udim1001Pick")->parameters.count(in2)) << type;
        EXPECT_EQ(texture + "_udim1002Pick.out", upstream(&full.nodes.at(PXR_NS::SdfPath(kSurfaceNode)), "diffuseColor")) << type;

        const std::string absent = dir + "/absent.<UDIM>.exr";
        PXR_NS::HdMaterialNetwork2 none = makeTexturedNetwork(std::string(), "diffuseColor", "out");
        none.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken(type);
        none.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[file] = PXR_NS::VtValue(absent);
        applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &none);
        EXPECT_FALSE(hasTextureNode(none)) << type;
        EXPECT_EQ(PXR_NS::VtValue(magenta), surfaceParameter(none, "diffuseColor")) << type;
        EXPECT_TRUE(warnings.any(absent, "no tile")) << warnings.all();
    }

    PXR_NS::HdMaterialNetwork2 alpha = makeTexturedNetwork(std::string(), "opacity", "out");
    alpha.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_image_float");
    alpha.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[file] = PXR_NS::VtValue(PXR_NS::SdfAssetPath(dir + "/gap.<UDIM>.exr"));
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &alpha);
    EXPECT_FALSE(hasTextureNode(alpha));
    ASSERT_TRUE(node(alpha, "_udim1001Pick"));
    EXPECT_EQ(PXR_NS::TfToken("ND_ifequal_float"), node(alpha, "_udim1001Pick")->nodeTypeId);
    EXPECT_EQ(0u, node(alpha, "_udim1001Pick")->parameters.count(in2));
}

// MoonRay's MaterialX image shaders read no UDIM file, so a live set read by one gets an image
// node per tile of the set, each reading that tile's file, as a set on disk does.
TEST_F(LiveTextureTest, TheMoonRayFilterGivesAMaterialXImageOfALiveUdimSetAnImageNodePerTile)
{
    const std::string set = insertTwoTileSet("MoonRayMaterialXTiles", 0x6100ULL);
    const std::string texture(kTextureNode);
    const PXR_NS::TfToken file("file");

    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(set, "diffuseColor", "out");
    network.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_image_color3");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network, "/MoonRayMaterialX");
    EXPECT_FALSE(hasTextureNode(network));
    std::string pattern;
    for (int tile : { 1001, 1002 }) {
        const std::map<PXR_NS::SdfPath, PXR_NS::HdMaterialNode2>::const_iterator image = network.nodes.find(PXR_NS::SdfPath(texture + "_udim" + std::to_string(tile)));
        ASSERT_TRUE(image != network.nodes.end()) << tile;
        EXPECT_EQ(PXR_NS::TfToken("ND_image_color3"), image->second.nodeTypeId) << tile;
        const std::string path = image->second.parameters.at(file).Get<PXR_NS::SdfAssetPath>().GetResolvedPath();
        EXPECT_EQ(std::string::npos, path.find(kLiveTextureUdimToken)) << path;
        EXPECT_TRUE(QFileInfo::exists(QString::fromStdString(path))) << path;
        const std::string tilePattern = LiveTextureSharedMemory::udimPattern(path, tile);
        EXPECT_FALSE(tilePattern.empty()) << path;
        if (pattern.empty()) {
            pattern = tilePattern;
        }
        EXPECT_EQ(pattern, tilePattern) << tile;
    }
    EXPECT_TRUE(network.nodes.find(PXR_NS::SdfPath(texture + "_udim1003")) == network.nodes.end());
}

// MoonRay's image map reads a UDIM file's tiles itself, but its filter still warns of a set with
// no tile on disk, giving it the missing colour. A gap is no error, so it is not warned of.
TEST_F(LiveTextureTest, TheMoonRayFilterWarnsOfAUsdUVTextureUdimFileWithNoTileButNotOfGaps)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    touch(dir + "/gap.1001.exr");
    touch(dir + "/gap.1003.exr");
    const PXR_NS::GfVec3f magenta(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2]);
    QtWarningCollector warnings;

    const std::string gapPattern = dir + "/gap.<UDIM>.exr";
    PXR_NS::HdMaterialNetwork2 gap = makeTexturedNetwork(gapPattern, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &gap, "/MoonRayGap");
    ASSERT_TRUE(hasTextureNode(gap));
    EXPECT_EQ(0u, gap.nodes[PXR_NS::SdfPath(kTextureNode)].parameters.count(PXR_NS::TfToken("tiles")));
    EXPECT_EQ(1u, surfaceConnections(gap, "diffuseColor"));
    EXPECT_FALSE(warnings.any(gapPattern, "1002")) << warnings.all();

    const std::string absent = dir + "/absent.<UDIM>.exr";
    PXR_NS::HdMaterialNetwork2 none = makeTexturedNetwork(absent, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &none, "/MoonRayNone");
    EXPECT_FALSE(hasTextureNode(none));
    EXPECT_EQ(PXR_NS::VtValue(magenta), surfaceParameter(none, "diffuseColor"));
    EXPECT_TRUE(warnings.any(absent, "no tile")) << warnings.all();
}

// Storm finds a UDIM file's tiles itself and samples a gap as zero, so its filter leaves a set
// with gaps be, unwarned, and gives a set with no tile on disk, read by a UsdUVTexture or a
// MaterialX image, the missing colour in place of the texture's fallback. Live textures are
// Storm's resolver's.
TEST_F(LiveTextureTest, TheStormFilterLeavesGapsBeAndGivesAUdimFileWithNoTileTheMissingColour)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    touch(dir + "/albedo.1001.exr");
    touch(dir + "/albedo.1003.exr");
    const std::string pattern = dir + "/albedo.<UDIM>.exr";
    const std::string absent = dir + "/absent.<UDIM>.exr";
    const PXR_NS::TfToken file("file");
    const PXR_NS::GfVec3f magenta(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2]);
    QtWarningCollector warnings;

    PXR_NS::HdMaterialNetwork2 gap = makeTexturedNetwork(pattern, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &gap);
    ASSERT_TRUE(hasTextureNode(gap));
    const PXR_NS::HdMaterialNode2& kept = gap.nodes.at(PXR_NS::SdfPath(kTextureNode));
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), kept.nodeTypeId);
    EXPECT_EQ(0u, kept.parameters.count(PXR_NS::TfToken("tiles")));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::SdfAssetPath(pattern)), kept.parameters.at(file));
    EXPECT_EQ(1u, surfaceConnections(gap, "diffuseColor"));
    EXPECT_FALSE(warnings.any(pattern, "1002")) << warnings.all();

    PXR_NS::HdMaterialNetwork2 preview = makeTexturedNetwork(absent, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &preview);
    EXPECT_FALSE(hasTextureNode(preview));
    EXPECT_EQ(0u, surfaceConnections(preview, "diffuseColor"));
    EXPECT_EQ(PXR_NS::VtValue(magenta), surfaceParameter(preview, "diffuseColor"));
    EXPECT_TRUE(warnings.any(absent, "no tile")) << warnings.all();

    for (const char* type : { "ND_image_color3", "ND_tiledimage_color3" }) {
        PXR_NS::HdMaterialNetwork2 mtlx = makeTexturedNetwork(absent, "diffuseColor", "out");
        mtlx.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken(type);
        applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &mtlx);
        EXPECT_FALSE(hasTextureNode(mtlx)) << type;
        EXPECT_EQ(PXR_NS::VtValue(magenta), surfaceParameter(mtlx, "diffuseColor")) << type;
    }

    const std::string uri = uriOf("StormLive");
    PXR_NS::HdMaterialNetwork2 live = makeTexturedNetwork(uri, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &live);
    ASSERT_TRUE(hasTextureNode(live));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::SdfAssetPath(uri)), live.nodes.at(PXR_NS::SdfPath(kTextureNode)).parameters.at(file));
    EXPECT_EQ(1u, surfaceConnections(live, "diffuseColor"));
}

// Storm's MaterialX shaders cannot sample a UDIM set: each tile on disk gets an image node reading
// its file at coordinates moved into 0 to 1, and a chain of ifequal nodes, the last feeding what the
// set fed, picks the tile under the coordinates. A tiledimage's tiling moves them first. With more
// tiles than the GPU leaves the material texture units for, the set gets the missing colour.
TEST_F(LiveTextureTest, TheStormFilterGivesAMaterialXUdimFileAnImageNodePerTile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    touch(dir + "/albedo.1001.exr");
    touch(dir + "/albedo.1002.exr");
    const std::string pattern = dir + "/albedo.<UDIM>.exr";
    const std::string texture(kTextureNode);
    const PXR_NS::TfToken file("file");
    const PXR_NS::TfToken texcoord("texcoord");
    const PXR_NS::TfToken in1("in1");
    const PXR_NS::TfToken in2("in2");
    const PXR_NS::TfToken out("out");
    const auto node = [&texture](const PXR_NS::HdMaterialNetwork2& network, const std::string& suffix) -> const PXR_NS::HdMaterialNode2* {
        const std::map<PXR_NS::SdfPath, PXR_NS::HdMaterialNode2>::const_iterator found = network.nodes.find(PXR_NS::SdfPath(texture + suffix));

        return (found == network.nodes.end()) ? nullptr : &found->second;
    };
    const auto upstream = [](const PXR_NS::HdMaterialNode2* of, const char* input) {
        if (!of) {
            return std::string();
        }
        const auto found = of->inputConnections.find(PXR_NS::TfToken(input));
        if ((found == of->inputConnections.end()) || (found->second.size() != 1)) {
            return std::string();
        }

        return found->second[0].upstreamNode.GetString() + "." + found->second[0].upstreamOutputName.GetString();
    };
    QtWarningCollector warnings;

    PXR_NS::HdMaterialNetwork2 image = makeTexturedNetwork(pattern, "emission_color", "out");
    image.nodes[PXR_NS::SdfPath(kSurfaceNode)].nodeTypeId = PXR_NS::TfToken("ND_open_pbr_surface_surfaceshader");
    image.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_image_color3");
    image.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("filtertype")] = PXR_NS::VtValue(std::string("closest"));
    image.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("uaddressmode")] = PXR_NS::VtValue(std::string("periodic"));
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &image);
    EXPECT_FALSE(hasTextureNode(image));
    // The surface, a texcoord node, and for each tile its moved coordinates, their floor, its dot
    // product, the image and the ifequal.
    EXPECT_EQ(12u, image.nodes.size());
    const PXR_NS::HdMaterialNode2* reader = node(image, "_udimTexcoord");
    ASSERT_TRUE(reader);
    EXPECT_EQ(PXR_NS::TfToken("ND_texcoord_vector2"), reader->nodeTypeId);
    for (int tile : { 1001, 1002 }) {
        const std::string number = std::to_string(tile);
        const PXR_NS::HdMaterialNode2* moved = node(image, "_udim" + number + "Uv");
        const PXR_NS::HdMaterialNode2* tileImage = node(image, "_udim" + number);
        const PXR_NS::HdMaterialNode2* pick = node(image, "_udim" + number + "Pick");
        ASSERT_TRUE(moved && tileImage && pick && node(image, "_udim" + number + "Cell") && node(image, "_udim" + number + "Inside")) << tile;
        EXPECT_EQ(PXR_NS::TfToken("ND_subtract_vector2"), moved->nodeTypeId);
        EXPECT_EQ(texture + "_udimTexcoord.out", upstream(moved, "in1")) << tile;
        EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec2f(float(tile - 1001), 0.f)), moved->parameters.at(in2)) << tile;
        EXPECT_EQ(PXR_NS::TfToken("ND_image_color3"), tileImage->nodeTypeId);
        const std::string tileFile = dir + "/albedo." + number + ".exr";
        ASSERT_TRUE(tileImage->parameters.at(file).IsHolding<PXR_NS::SdfAssetPath>()) << tile;
        const PXR_NS::SdfAssetPath asset = tileImage->parameters.at(file).UncheckedGet<PXR_NS::SdfAssetPath>();
        EXPECT_EQ(tileFile, asset.GetAssetPath()) << tile;
        EXPECT_EQ(tileFile, asset.GetResolvedPath()) << tile;
        EXPECT_EQ(texture + "_udim" + number + "Uv.out", upstream(tileImage, "texcoord")) << tile;
        EXPECT_EQ(PXR_NS::VtValue(std::string("clamp")), tileImage->parameters.at(PXR_NS::TfToken("uaddressmode"))) << tile;
        EXPECT_EQ(PXR_NS::VtValue(std::string("clamp")), tileImage->parameters.at(PXR_NS::TfToken("vaddressmode"))) << tile;
        EXPECT_EQ(PXR_NS::VtValue(std::string("closest")), tileImage->parameters.at(PXR_NS::TfToken("filtertype"))) << tile;
        EXPECT_EQ(PXR_NS::TfToken("ND_ifequal_color3"), pick->nodeTypeId);
        EXPECT_EQ(texture + "_udim" + number + "Inside.out", upstream(pick, "value1")) << tile;
        EXPECT_EQ(texture + "_udim" + number + ".out", upstream(pick, "in1")) << tile;
    }
    EXPECT_EQ(std::string(), upstream(node(image, "_udim1001Pick"), "in2"));
    EXPECT_EQ(texture + "_udim1001Pick.out", upstream(node(image, "_udim1002Pick"), "in2"));
    EXPECT_EQ(texture + "_udim1002Pick.out", upstream(&image.nodes.at(PXR_NS::SdfPath(kSurfaceNode)), "emission_color"));
    EXPECT_FALSE(warnings.any(pattern, "UDIM")) << warnings.all();

    // A tiledimage reading an explicit texcoord node, with only its tiling authored.
    PXR_NS::HdMaterialNetwork2 tiled = makeTexturedNetwork(pattern, "emission_color", "out");
    tiled.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_tiledimage_color4");
    tiled.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("uvtiling")] = PXR_NS::VtValue(PXR_NS::GfVec2f(2.f, 1.f));
    PXR_NS::HdMaterialNode2 st;
    st.nodeTypeId = PXR_NS::TfToken("ND_texcoord_vector2");
    tiled.nodes[PXR_NS::SdfPath("/Material/St")] = st;
    PXR_NS::HdMaterialConnection2 fromSt;
    fromSt.upstreamNode = PXR_NS::SdfPath("/Material/St");
    fromSt.upstreamOutputName = out;
    tiled.nodes[PXR_NS::SdfPath(kTextureNode)].inputConnections[texcoord] = { fromSt };
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &tiled);
    EXPECT_FALSE(hasTextureNode(tiled));
    // The surface, the texcoord node, the tiling and five nodes a tile.
    EXPECT_EQ(13u, tiled.nodes.size());
    EXPECT_FALSE(node(tiled, "_udimTexcoord"));
    EXPECT_FALSE(node(tiled, "_udimOffset"));
    const PXR_NS::HdMaterialNode2* tiling = node(tiled, "_udimTiling");
    ASSERT_TRUE(tiling);
    EXPECT_EQ(PXR_NS::TfToken("ND_multiply_vector2"), tiling->nodeTypeId);
    EXPECT_EQ("/Material/St.out", upstream(tiling, "in1"));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec2f(2.f, 1.f)), tiling->parameters.at(in2));
    for (const char* tile : { "1001", "1002" }) {
        EXPECT_EQ(texture + "_udimTiling.out", upstream(node(tiled, std::string("_udim") + tile + "Uv"), "in1")) << tile;
        const PXR_NS::HdMaterialNode2* tileImage = node(tiled, std::string("_udim") + tile);
        const PXR_NS::HdMaterialNode2* pick = node(tiled, std::string("_udim") + tile + "Pick");
        ASSERT_TRUE(tileImage && pick) << tile;
        EXPECT_EQ(PXR_NS::TfToken("ND_image_color4"), tileImage->nodeTypeId);
        EXPECT_EQ(0u, tileImage->parameters.count(PXR_NS::TfToken("uvtiling"))) << tile;
        EXPECT_EQ(PXR_NS::TfToken("ND_ifequal_color4"), pick->nodeTypeId);
    }
    EXPECT_EQ(texture + "_udim1002Pick.out", upstream(&tiled.nodes.at(PXR_NS::SdfPath(kSurfaceNode)), "emission_color"));

    const std::string uri = uriOf("StormLive") + ".<UDIM>";
    PXR_NS::HdMaterialNetwork2 live = makeTexturedNetwork(uri, "emission_color", "out");
    live.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_image_color3");
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &live);
    ASSERT_TRUE(hasTextureNode(live));
    EXPECT_EQ(2u, live.nodes.size());
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::SdfAssetPath(uri)), live.nodes.at(PXR_NS::SdfPath(kTextureNode)).parameters.at(file));
    EXPECT_EQ(texture + ".out", upstream(&live.nodes.at(PXR_NS::SdfPath(kSurfaceNode)), "emission_color"));

    for (int tile = 1003; tile <= 1012; ++tile) {
        touch(dir + "/albedo." + std::to_string(tile) + ".exr");
    }
    PXR_NS::HdMaterialNetwork2 many = makeTexturedNetwork(pattern, "emission_color", "out");
    many.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_image_color3");
    LiveTextureSceneIndex::setStormTextureImageUnits(16);
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &many);
    EXPECT_FALSE(hasTextureNode(many));
    EXPECT_EQ(1u, many.nodes.size());
    const PXR_NS::GfVec3f magenta(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2]);
    EXPECT_EQ(PXR_NS::VtValue(magenta), surfaceParameter(many, "emission_color"));
    EXPECT_TRUE(warnings.any(pattern, "too many UDIM tiles for Storm's MaterialX path")) << warnings.all();

    LiveTextureSceneIndex::setStormTextureImageUnits(32);
    PXR_NS::HdMaterialNetwork2 roomy = makeTexturedNetwork(pattern, "emission_color", "out");
    roomy.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_image_color3");
    applyFilter(LiveTextureSceneIndex::makeStormMaterialFilter(), &roomy);
    LiveTextureSceneIndex::setStormTextureImageUnits(0);
    EXPECT_FALSE(hasTextureNode(roomy));
    EXPECT_TRUE(node(roomy, "_udim1012Pick"));
    EXPECT_EQ(texture + "_udim1012Pick.out", upstream(&roomy.nodes.at(PXR_NS::SdfPath(kSurfaceNode)), "emission_color"));
}

// Hydra filters a material again on every read of it: the filter lists a UDIM file's tiles once
// until the directory they are in changes, and warns of them once until what it warns of changes or
// the material goes.
TEST_F(LiveTextureTest, TheFilterListsAUdimFilesTilesAndWarnsOfThemOnceUntilTheyChange)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    touch(dir + "/albedo.1001.exr");
    touch(dir + "/albedo.1003.exr");
    touch(dir + "/albedo.1101.exr");
    const std::filesystem::file_time_type settled = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
    std::filesystem::last_write_time(dir, settled);
    const std::string pattern = dir + "/albedo.<UDIM>.exr";
    const PXR_NS::TfToken tiles("tiles");
    const LiveTextureSceneIndex::MaterialFilter filter = LiveTextureSceneIndex::makeCyclesMaterialFilter();
    QtWarningCollector warnings;
    const auto tilesOf = [&]() {
        PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(pattern, "diffuseColor", "rgb");
        applyFilter(filter, &network);

        return network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[tiles];
    };

    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003 })), tilesOf());
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003 })), tilesOf());
    EXPECT_EQ(1u, warnings.count(pattern, "1101")) << warnings.all();

    // A file the directory's time does not show is not looked for.
    touch(dir + "/albedo.1005.exr");
    std::filesystem::last_write_time(dir, settled);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003 })), tilesOf());

    // The lister never trusts a directory time within a coarse file system's granularity of now,
    // so the changed time is set well in the past rather than left at the moment of the touch.
    touch(dir + "/albedo.1004.exr");
    const std::filesystem::file_time_type changed = settled + std::chrono::minutes(1);
    std::filesystem::last_write_time(dir, changed);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003, 1004, 1005 })), tilesOf());
    EXPECT_EQ(1u, warnings.count(pattern, "1101")) << warnings.all();

    filter.forget(PXR_NS::SdfPathVector(1, PXR_NS::SdfPath("/Material")));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003, 1004, 1005 })), tilesOf());
    EXPECT_EQ(2u, warnings.count(pattern, "1101")) << warnings.all();

    // A reload looks again, whatever the directory's time shows.
    touch(dir + "/albedo.1006.exr");
    std::filesystem::last_write_time(dir, changed);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003, 1004, 1005 })), tilesOf());
    FileStampRegistry::instance().noteReload(pattern);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003, 1004, 1005, 1006 })), tilesOf());
}

// A renderer keeps a texture it loaded by its path, so a reloaded file is named by another
// spelling of its path, one per reload, and the materials reading it are listed to be read again.
TEST_F(LiveTextureTest, AReloadedTextureFileIsNamedAnewAndItsMaterialsListed)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    touch(dir + "/albedo.1001.exr");
    touch(dir + "/albedo.1012.exr");
    const std::string pattern = dir + "/albedo.<UDIM>.exr";
    const PXR_NS::TfToken file("file");
    const PXR_NS::SdfPath material("/Material");
    const auto normal = [](const std::string& path) {
        return std::filesystem::path(path).lexically_normal().string();
    };
    const auto fileOf = [&file](const PXR_NS::HdMaterialNetwork2& network, const std::string& name) {
        const PXR_NS::VtValue& value = network.nodes.at(PXR_NS::SdfPath(name)).parameters.at(file);

        if (!value.IsHolding<PXR_NS::SdfAssetPath>()) {
            return value.Get<std::string>();
        }
        const PXR_NS::SdfAssetPath& asset = value.UncheckedGet<PXR_NS::SdfAssetPath>();

        return asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
    };

    const LiveTextureSceneIndex::MaterialFilter filters[] = { LiveTextureSceneIndex::makeStormMaterialFilter(), LiveTextureSceneIndex::makeCyclesMaterialFilter(), LiveTextureSceneIndex::makeMaterialFilter() };
    for (std::size_t i = 0; i < 3; ++i) {
        const LiveTextureSceneIndex::MaterialFilter& filter = filters[i];
        const std::string plain = dir + "/plain" + std::to_string(i) + ".exr";
        touch(plain);
        PXR_NS::HdMaterialNetwork2 before = makeTexturedNetwork(plain, "diffuseColor", "rgb");
        applyFilter(filter, &before);
        EXPECT_EQ(plain, fileOf(before, kTextureNode)) << i;
        EXPECT_TRUE(filter.reloadedMaterials().empty()) << i;

        FileStampRegistry::instance().noteReload(plain);
        EXPECT_EQ(PXR_NS::SdfPathVector(1, material), filter.reloadedMaterials()) << i;
        PXR_NS::HdMaterialNetwork2 once = makeTexturedNetwork(plain, "diffuseColor", "rgb");
        applyFilter(filter, &once);
        const std::string first = fileOf(once, kTextureNode);
        EXPECT_NE(plain, first) << i;
        EXPECT_EQ(normal(plain), normal(first)) << i;
        EXPECT_TRUE(filter.reloadedMaterials().empty()) << i;

        FileStampRegistry::instance().noteReload(plain);
        PXR_NS::HdMaterialNetwork2 twice = makeTexturedNetwork(plain, "diffuseColor", "rgb");
        applyFilter(filter, &twice);
        const std::string second = fileOf(twice, kTextureNode);
        EXPECT_NE(first, second) << i;
        EXPECT_NE(plain, second) << i;
        EXPECT_EQ(normal(plain), normal(second)) << i;
    }

    // Tiles across rows, expanded per tile for Storm's MaterialX path, are each named anew.
    const LiveTextureSceneIndex::MaterialFilter storm = LiveTextureSceneIndex::makeStormMaterialFilter();
    const auto expand = [&]() {
        PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(pattern, "diffuseColor", "out");
        network.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId = PXR_NS::TfToken("ND_image_color3");
        applyFilter(storm, &network);

        return network;
    };
    const std::string texture(kTextureNode);
    const PXR_NS::HdMaterialNetwork2 still = expand();
    EXPECT_EQ(dir + "/albedo.1012.exr", fileOf(still, texture + "_udim1012"));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec2f(1.f, 1.f)), still.nodes.at(PXR_NS::SdfPath(texture + "_udim1012Uv")).parameters.at(PXR_NS::TfToken("in2")));
    FileStampRegistry::instance().noteReload(pattern);
    EXPECT_EQ(PXR_NS::SdfPathVector(1, material), storm.reloadedMaterials());
    const PXR_NS::HdMaterialNetwork2 reloaded = expand();
    for (const char* tile : { "1001", "1012" }) {
        const std::string tileFile = dir + "/albedo." + tile + ".exr";
        EXPECT_NE(tileFile, fileOf(reloaded, texture + "_udim" + tile)) << tile;
        EXPECT_EQ(normal(tileFile), normal(fileOf(reloaded, texture + "_udim" + tile))) << tile;
    }
}

// A relative UDIM path UsdImaging left unresolved is looked for in the working directory, as the
// asset resolver looks for an unanchored path.
TEST_F(LiveTextureTest, TheCyclesFilterGivesARelativeUdimFileItsTiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    ASSERT_TRUE(QDir(tmp.path()).mkdir(QString::fromUtf8("textures")));
    touch(dir + "/textures/albedo.1001.exr");
    touch(dir + "/textures/albedo.1003.exr");
    touch(dir + "/textures/albedo.1102.exr");
    const std::string relative = "textures/albedo.<UDIM>.exr";
    const PXR_NS::TfToken tiles("tiles");
    const PXR_NS::TfToken file("file");
    struct WorkingDirectory {
        const QString previous = QDir::currentPath();
        ~WorkingDirectory() { QDir::setCurrent(previous); }
    } restore;
    ASSERT_TRUE(QDir::setCurrent(tmp.path()));
    QtWarningCollector warnings;

    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(relative, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &network);
    ASSERT_TRUE(hasTextureNode(network));
    std::map<PXR_NS::TfToken, PXR_NS::VtValue>& parameters = network.nodes[PXR_NS::SdfPath(kTextureNode)].parameters;
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), network.nodes[PXR_NS::SdfPath(kTextureNode)].nodeTypeId);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::VtIntArray({ 1001, 1003 })), parameters[tiles]);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::SdfAssetPath(relative)), parameters[file]);
    EXPECT_EQ(1u, surfaceConnections(network, "diffuseColor"));
    EXPECT_FALSE(warnings.any(relative, "1002")) << warnings.all();
    EXPECT_TRUE(warnings.any(relative, "1102")) << warnings.all();
}

TEST_F(LiveTextureTest, TheFilterFeedsAMissingTexturesMagentaDownstreamWhateverItsFallback)
{
    const std::string uri = uriOf("Gone");
    LiveTextureStore& store = LiveTextureStore::instance();
    const PXR_NS::GfVec4f fallback(0.25f, 0.5f, 0.75f, 0.125f);

    PXR_NS::HdMaterialNetwork2 colour = makeTexturedNetwork(uri, "diffuseColor", "rgb");
    colour.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("fallback")] = PXR_NS::VtValue(fallback);
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &colour);
    EXPECT_FALSE(hasTextureNode(colour));
    EXPECT_EQ(0u, surfaceConnections(colour, "diffuseColor"));
    const PXR_NS::VtValue diffuse = surfaceParameter(colour, "diffuseColor");
    ASSERT_TRUE(diffuse.IsHolding<PXR_NS::GfVec3f>());
    EXPECT_EQ(PXR_NS::GfVec3f(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2]), diffuse.UncheckedGet<PXR_NS::GfVec3f>());
    EXPECT_FALSE(store.getFailure(uri).empty());

    PXR_NS::HdMaterialNetwork2 opacity = makeTexturedNetwork(uri, "opacity", "a");
    opacity.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("fallback")] = PXR_NS::VtValue(fallback);
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &opacity);
    EXPECT_FALSE(hasTextureNode(opacity));
    const PXR_NS::VtValue alpha = surfaceParameter(opacity, "opacity");
    ASSERT_TRUE(alpha.IsHolding<float>());
    EXPECT_EQ(kLiveTextureMissingColour[3], alpha.UncheckedGet<float>());
}

// A MaterialX image node's output has the node's value type, which the missing colour must match.
TEST_F(LiveTextureTest, AMissingMaterialXImageFeedsMagentaOfItsOutputType)
{
    const std::string uri = uriOf("GoneImage");
    const PXR_NS::GfVec4f missing(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2], kLiveTextureMissingColour[3]);
    const std::pair<const char*, PXR_NS::VtValue> cases[] = {
        { "ND_image_float", PXR_NS::VtValue(missing[0]) },
        { "ND_image_vector2", PXR_NS::VtValue(PXR_NS::GfVec2f(missing[0], missing[1])) },
        { "ND_image_color3", PXR_NS::VtValue(PXR_NS::GfVec3f(missing[0], missing[1], missing[2])) },
        { "ND_tiledimage_vector3", PXR_NS::VtValue(PXR_NS::GfVec3f(missing[0], missing[1], missing[2])) },
        { "ND_image_color4", PXR_NS::VtValue(missing) },
        { "ND_tiledimage_vector4", PXR_NS::VtValue(missing) },
    };
    for (const std::pair<const char*, PXR_NS::VtValue>& entry : cases) {
        PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uri, "diffuseColor", "out");
        PXR_NS::HdMaterialNode2& texture = network.nodes[PXR_NS::SdfPath(kTextureNode)];
        texture.nodeTypeId = PXR_NS::TfToken(entry.first);
        texture.parameters[PXR_NS::TfToken("file")] = PXR_NS::VtValue(uri);
        applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network);

        EXPECT_FALSE(hasTextureNode(network)) << entry.first;
        EXPECT_EQ(0u, surfaceConnections(network, "diffuseColor")) << entry.first;
        EXPECT_EQ(entry.second, surfaceParameter(network, "diffuseColor")) << entry.first;
    }
}

// The live buffer holds working-space values, so a colour space authored on the image's file would
// convert them again.
TEST_F(LiveTextureTest, ALiveMaterialXImageDropsItsFilesColourSpace)
{
    const std::string uri = LiveTextureSource::makeUri("LiveImage", "rgba", 0x4000ULL);
    LiveTextureStore& store = LiveTextureStore::instance();
    store.insert(uri, makeGradient(8, 8));
    const PXR_NS::TfToken file("file");

    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uri, "diffuseColor", "out");
    PXR_NS::HdMaterialNetwork2Interface interface(PXR_NS::SdfPath("/Material"), &network);
    interface.SetNodeType(PXR_NS::TfToken(kTextureNode), PXR_NS::TfToken("ND_image_color3"));
    PXR_NS::HdMaterialNetworkInterface::NodeParamData authored;
    authored.value = PXR_NS::VtValue(uri);
    authored.colorSpace = PXR_NS::TfToken("srgb_texture");
    interface.SetNodeParameterData(PXR_NS::TfToken(kTextureNode), file, authored);
    LiveTextureSceneIndex::makeMaterialFilter()(&interface);

    ASSERT_TRUE(hasTextureNode(network));
    const PXR_NS::HdMaterialNetworkInterface::NodeParamData filtered = interface.GetNodeParameterData(PXR_NS::TfToken(kTextureNode), file);
    ASSERT_TRUE(filtered.value.IsHolding<std::string>());
    EXPECT_EQ(store.find(uri)->getFilePath(), filtered.value.UncheckedGet<std::string>());
    EXPECT_TRUE(filtered.colorSpace.IsEmpty()) << filtered.colorSpace.GetString();
    store.clear();
}

TEST_F(LiveTextureTest, AMissingNormalMapLeavesTheGeometrysNormal)
{
    PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uriOf("GoneNormal"), "normal", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network);

    EXPECT_FALSE(hasTextureNode(network));
    EXPECT_EQ(0u, surfaceConnections(network, "normal"));
    EXPECT_TRUE(surfaceParameter(network, "normal").IsEmpty());
}

// The encoded tangent-space colour (0.5, 0.5, 1) decodes to the unperturbed normal.
TEST_F(LiveTextureTest, AMissingTextureFeedingANormalMapGivesTheNeutralNormal)
{
    const std::string uri = uriOf("GoneNormalMapColour");
    const PXR_NS::GfVec3f neutral(0.5f, 0.5f, 1.f);
    const std::pair<const char*, const char*> cases[] = {
        { "ND_normalmap_float", "in" },
        { "ND_normalmap_vector2", "in" },
        { "cycles_normal_map", "color" },
        { "RgbToNormalMap", "input" },
    };
    for (const std::pair<const char*, const char*>& entry : cases) {
        PXR_NS::HdMaterialNetwork2 network = makeTexturedNetwork(uri, entry.second, "rgb");
        network.nodes[PXR_NS::SdfPath(kSurfaceNode)].nodeTypeId = PXR_NS::TfToken(entry.first);
        applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network);

        EXPECT_FALSE(hasTextureNode(network)) << entry.first;
        EXPECT_EQ(0u, surfaceConnections(network, entry.second)) << entry.first;
        EXPECT_EQ(PXR_NS::VtValue(neutral), surfaceParameter(network, entry.second)) << entry.first;
    }

    PXR_NS::HdMaterialNetwork2 cycles = makeTexturedNetwork(uri, "color", "rgb");
    cycles.nodes[PXR_NS::SdfPath(kSurfaceNode)].nodeTypeId = PXR_NS::TfToken("cycles_normal_map");
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &cycles);
    EXPECT_EQ(0u, surfaceConnections(cycles, "color"));
    EXPECT_EQ(PXR_NS::VtValue(neutral), surfaceParameter(cycles, "color"));

    PXR_NS::HdMaterialNetwork2 other = makeTexturedNetwork(uri, "in", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &other);
    const PXR_NS::VtValue magenta = surfaceParameter(other, "in");
    ASSERT_TRUE(magenta.IsHolding<PXR_NS::GfVec3f>());
    EXPECT_EQ(PXR_NS::GfVec3f(kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2]), magenta.UncheckedGet<PXR_NS::GfVec3f>());
}

TEST_F(LiveTextureTest, TheCyclesFilterTurnsATransformIntoAMappingNode)
{
    const PXR_NS::SdfPath readerPath("/Material/Reader");
    const PXR_NS::SdfPath transformPath("/Material/Transform");
    const PXR_NS::SdfPath texturePath("/Material/Texture");

    PXR_NS::HdMaterialNode2 transform;
    transform.nodeTypeId = PXR_NS::TfToken("UsdTransform2d");
    transform.parameters[PXR_NS::TfToken("scale")] = PXR_NS::VtValue(PXR_NS::GfVec2f(2.f, 4.f));
    transform.parameters[PXR_NS::TfToken("rotation")] = PXR_NS::VtValue(90.f);
    transform.parameters[PXR_NS::TfToken("translation")] = PXR_NS::VtValue(PXR_NS::GfVec2f(0.25f, 0.5f));
    PXR_NS::HdMaterialConnection2 fromReader;
    fromReader.upstreamNode = readerPath;
    fromReader.upstreamOutputName = PXR_NS::TfToken("result");
    transform.inputConnections[PXR_NS::TfToken("in")] = { fromReader };

    PXR_NS::HdMaterialNode2 texture;
    texture.nodeTypeId = PXR_NS::TfToken("UsdUVTexture");
    PXR_NS::HdMaterialConnection2 fromTransform;
    fromTransform.upstreamNode = transformPath;
    fromTransform.upstreamOutputName = PXR_NS::TfToken("result");
    texture.inputConnections[PXR_NS::TfToken("st")] = { fromTransform };

    PXR_NS::HdMaterialNode2 reader;
    reader.nodeTypeId = PXR_NS::TfToken("UsdPrimvarReader_float2");

    PXR_NS::HdMaterialNetwork2 network;
    network.nodes[readerPath] = reader;
    network.nodes[transformPath] = transform;
    network.nodes[texturePath] = texture;
    applyFilter(LiveTextureSceneIndex::makeCyclesMaterialFilter(), &network);

    const PXR_NS::HdMaterialNode2& mapping = network.nodes.at(transformPath);
    EXPECT_EQ(PXR_NS::TfToken("cycles_mapping"), mapping.nodeTypeId);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec3f(2.f, 4.f, 1.f)), mapping.parameters.at(PXR_NS::TfToken("scale")));
    const PXR_NS::VtValue rotation = mapping.parameters.at(PXR_NS::TfToken("rotation"));
    ASSERT_TRUE(rotation.IsHolding<PXR_NS::GfVec3f>());
    EXPECT_FLOAT_EQ(float(M_PI / 2.), rotation.UncheckedGet<PXR_NS::GfVec3f>()[2]);
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec3f(0.25f, 0.5f, 0.f)), mapping.parameters.at(PXR_NS::TfToken("Location")));
    EXPECT_TRUE(mapping.parameters.find(PXR_NS::TfToken("translation")) == mapping.parameters.end());
    ASSERT_EQ(1u, mapping.inputConnections.count(PXR_NS::TfToken("Vector")));
    EXPECT_EQ(readerPath, mapping.inputConnections.at(PXR_NS::TfToken("Vector"))[0].upstreamNode);
    EXPECT_EQ(0u, mapping.inputConnections.count(PXR_NS::TfToken("in")));
    const PXR_NS::HdMaterialConnection2& st = network.nodes.at(texturePath).inputConnections.at(PXR_NS::TfToken("st"))[0];
    EXPECT_EQ(transformPath, st.upstreamNode);
    EXPECT_EQ(PXR_NS::TfToken("Vector"), st.upstreamOutputName);
}

TEST_F(LiveTextureTest, TheOtherDelegatesFilterKeepsATransform)
{
    PXR_NS::HdMaterialNode2 transform;
    transform.nodeTypeId = PXR_NS::TfToken("UsdTransform2d");
    PXR_NS::HdMaterialNetwork2 network;
    network.nodes[PXR_NS::SdfPath("/Material/Transform")] = transform;
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &network);

    EXPECT_EQ(PXR_NS::TfToken("UsdTransform2d"), network.nodes.at(PXR_NS::SdfPath("/Material/Transform")).nodeTypeId);
}

// The render stops on the no-room note, so the delegate keeps the image it already has: magenta
// would flash for a frame that is never shown.
TEST_F(LiveTextureTest, AFullSharedMemoryKeepsTheHeldFileInTheNetwork)
{
    LiveTextureStore& store = LiveTextureStore::instance();
    const std::string fits = LiveTextureSource::makeUri("Plate", "rgba", 0x5000ULL);
    const std::string tooBig = LiveTextureSource::makeUri("Plate", "rgba", 0x5001ULL);
    const auto filter = LiveTextureSceneIndex::makeMaterialFilter();

    store.insert(fits, makeGradient(8, 8));
    PXR_NS::HdMaterialNetwork2 first = makeTexturedNetwork(fits, "diffuseColor", "rgb");
    applyFilter(filter, &first);
    ASSERT_TRUE(hasTextureNode(first));
    const std::string heldPath = first.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")].Get<PXR_NS::SdfAssetPath>().GetResolvedPath();
    ASSERT_FALSE(heldPath.empty());

    store.insert(tooBig, makeOversizedBuffer());
    const SharedMemoryLimit full(1024 * 1024);
    PXR_NS::HdMaterialNetwork2 next = makeTexturedNetwork(tooBig, "diffuseColor", "rgb");
    applyFilter(filter, &next);

    ASSERT_TRUE(hasTextureNode(next));
    EXPECT_EQ(heldPath, next.nodes[PXR_NS::SdfPath(kTextureNode)].parameters[PXR_NS::TfToken("file")].Get<PXR_NS::SdfAssetPath>().GetResolvedPath());
    EXPECT_EQ(1u, surfaceConnections(next, "diffuseColor"));
    EXPECT_TRUE(fileExists(heldPath));

    char needed[64];
    std::snprintf(needed, sizeof(needed), "needs %.1f MB", double(NatronLiveTexture::fileSize(1 << 20, 1 << 20)) / (1024. * 1024.));
    const std::string noRoom = store.getNoRoom(tooBig);
    EXPECT_NE(std::string::npos, noRoom.find("Plate")) << noRoom;
    EXPECT_NE(std::string::npos, noRoom.find(needed)) << noRoom;
    EXPECT_NE(std::string::npos, noRoom.find("only 1.0 MB is free")) << noRoom;
    EXPECT_NE(std::string::npos, noRoom.find("the render stops")) << noRoom;

    // A prim that never had a file has nothing to keep.
    PXR_NS::HdMaterialNetwork2 unheld = makeTexturedNetwork(tooBig, "diffuseColor", "rgb");
    applyFilter(LiveTextureSceneIndex::makeMaterialFilter(), &unheld);
    EXPECT_FALSE(hasTextureNode(unheld));
}

namespace {
const qint64 kSlowSourceMs = 20000;
const qint64 kPromptPrepareMs = 2000;

// A source whose render runs until it is aborted, and a consumer to warn.
struct SlowSource {
    NodePtr node;
    NodePtr consumer;
    LiveTextureSource source;
    std::atomic<bool> rendering;

    SlowSource(const NodePtr& counting,
               const NodePtr& consumerNode)
        : node(counting)
        , consumer(consumerNode)
        , rendering(false)
    {
        CountingTestRegistry::reset();
        CountingTestRegistry::setRenderHook([this](const Node* rendered) {
            rendering = true;
            QElapsedTimer timer;
            timer.start();
            while (!rendered->aborted() && (timer.elapsed() < kSlowSourceMs)) {
                QThread::msleep(5);
            }
        });
        if (node) {
            source.node = node;
            source.consumer = consumer;
            source.nodeName = node->getFullyQualifiedName();
            source.layer = "rgba";
            source.contentHash = node->getEffectInstance()->getHash();
        }
    }

    ~SlowSource()
    {
        CountingTestRegistry::reset();
    }

    bool waitForRendering() const
    {
        QElapsedTimer started;
        started.start();
        while (!rendering && (started.elapsed() < kSlowSourceMs)) {
            QThread::msleep(5);
        }

        return rendering.load();
    }
};
} // anonymous namespace

// A render cancelled while a source is rendering for it must not wait for that source.
TEST_F(LiveTextureTest, AnAbortedPrepareStopsTheSourceAndRecordsNoFailure)
{
    SlowSource slow(createNode(QString::fromUtf8(kTestPluginIDCounting)), createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT)));
    ASSERT_TRUE(bool(slow.node));
    ASSERT_TRUE(bool(slow.consumer));
    const std::string uri = slow.source.getUri(1.);

    std::atomic<bool> aborted(false);
    int numFailed = -1;
    std::thread worker([&]() {
        numFailed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, slow.source), 1.,
                                                         [&aborted]() { return aborted.load(); });
    });
    EXPECT_TRUE(slow.waitForRendering()) << "the source never started rendering";

    QElapsedTimer aborting;
    aborting.start();
    aborted = true;
    worker.join();
    EXPECT_LT(aborting.elapsed(), kPromptPrepareMs);
    EXPECT_EQ(0, numFailed);
    EXPECT_FALSE(LiveTextureStore::instance().contains(uri));
    EXPECT_TRUE(LiveTextureStore::instance().getFailure(uri).empty());
    EXPECT_FALSE(slow.consumer->hasPersistentMessage());

    // Not remembered as failed: the next prepare renders it.
    CountingTestRegistry::setRenderHook(CountingTestRegistry::RenderHook());
    EXPECT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, slow.source), 1.));
    EXPECT_TRUE(LiveTextureStore::instance().contains(uri));
}

// A newer scene cuts short the maps, not the images, which the frame on screen would lack.
TEST_F(LiveTextureTest, LensMapsStillToBakeAreCutShortWithoutTheImages)
{
    const NodePtr counting = createNode(QString::fromUtf8(kTestPluginIDCounting));
    ASSERT_TRUE(bool(counting));
    CountingTestRegistry::reset();
    LiveTextureSource image;
    image.node = counting;
    image.nodeName = counting->getFullyQualifiedName();
    image.layer = "rgba";
    image.contentHash = counting->getEffectInstance()->getHash();
    const LensModels::Frame frame = { 0., 0., 16., 8., 1. };
    const LensModels::NukeParams params = { 0.1, 0., 0., 0., 1., 0., 0. };
    SceneLensMapBake::Request bake;
    std::string error;
    ASSERT_TRUE(SceneLensMapBake::makeRequest(LensModels::makeNuke(frame, params), RectI(0, 0, 16, 8), 1., &bake, &error)) << error;
    const LiveTextureSource lensMap = SceneLensMapBake::makeSource(std::vector<double>(), std::vector<SceneLensMapBake::Request>(1, bake));

    LiveTextureStore& store = LiveTextureStore::instance();
    const auto prepare = [&](bool superseded) {
        std::thread worker([&]() {
            store.prepareWithLensMaps(LiveTextureSourceList(1, image), LiveTextureSourceList(1, lensMap), 1., []() { return false; }, [superseded]() { return superseded; });
        });
        worker.join();
    };
    prepare(true);
    EXPECT_TRUE(store.contains(image.getUri(1.))) << store.getFailure(image.getUri(1.));
    EXPECT_FALSE(store.contains(lensMap.getUri(1.)));
    prepare(false);
    EXPECT_TRUE(store.contains(image.getUri(1.)));
    EXPECT_TRUE(store.contains(lensMap.getUri(1.))) << store.getFailure(lensMap.getUri(1.));
    CountingTestRegistry::reset();
}

// Waiting on another render's texture is cancelled as promptly as rendering one.
TEST_F(LiveTextureTest, AnAbortedPrepareStopsWaitingForAnotherRendersTexture)
{
    SlowSource slow(createNode(QString::fromUtf8(kTestPluginIDCounting)), createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT)));
    ASSERT_TRUE(bool(slow.node));
    const std::string uri = slow.source.getUri(1.);

    std::atomic<bool> firstAborted(false);
    std::thread first([&]() {
        LiveTextureStore::instance().prepare(LiveTextureSourceList(1, slow.source), 1.,
                                             [&firstAborted]() { return firstAborted.load(); });
    });
    EXPECT_TRUE(slow.waitForRendering()) << "the source never started rendering";

    std::atomic<bool> secondAborted(false);
    int numFailed = -1;
    std::thread second([&]() {
        numFailed = LiveTextureStore::instance().prepare(LiveTextureSourceList(1, slow.source), 1.,
                                                         [&secondAborted]() { return secondAborted.load(); });
    });
    QThread::msleep(100);

    QElapsedTimer aborting;
    aborting.start();
    secondAborted = true;
    second.join();
    EXPECT_LT(aborting.elapsed(), kPromptPrepareMs);
    EXPECT_EQ(0, numFailed);
    EXPECT_TRUE(LiveTextureStore::instance().getFailure(uri).empty());

    firstAborted = true;
    first.join();
}

TEST_F(LiveTextureTest, RewritingAFrozenTextureWritesOnlyTheDabAndItsFillBand)
{
    const int size = 96;
    const int band = LiveTextureBuffer::kTransparentFillBand;
    // Never dereferenced: the store keys frozen textures by the node's address alone.
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    const U64 hash = 0x5eed;
    const std::string uri = "natron://rewrite-test/rgba";

    const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(size, size);
    ASSERT_TRUE(bool(buffer));
    for (int y = 0; y < size; ++y) {
        std::fill(buffer->getRow(y), buffer->getRow(y) + std::size_t(size) * 4, 0.f);
    }
    LiveTextureOrigin origin;
    origin.node = node;
    origin.contentHash = hash;
    origin.layer = "rgba";
    origin.window = RectI(0, 0, size, size);
    LiveTextureStore& store = LiveTextureStore::instance();
    store.insert(uri, buffer, origin);

    struct Heard {
        LiveTextureTarget target;
        RectI rect;
        std::vector<float> rgba;
    };
    std::vector<Heard> heard;
    const LiveTextureStore::Rewritten rewritten = [&heard](const LiveTextureTarget& target, const RectI& rect, const std::vector<float>& rgba) {
        heard.push_back(Heard { target, rect, rgba });
    };
    // A dab of opaque red over dab, transparent elsewhere, as the node renders it premultiplied.
    const RectI dab(40, 40, 44, 44);
    std::vector<RectI> asked;
    const LiveTextureStore::TexelRender render = [&](int /*tile*/, const std::string& layer, const RectI& rect, std::vector<float>* rgba) {
        EXPECT_EQ(std::string("rgba"), layer);
        asked.push_back(rect);
        rgba->assign(std::size_t(rect.width()) * std::size_t(rect.height()) * 4, 0.f);
        for (int y = rect.y1; y < rect.y2; ++y) {
            for (int x = rect.x1; x < rect.x2; ++x) {
                if ((x >= dab.x1) && (x < dab.x2) && (y >= dab.y1) && (y < dab.y2)) {
                    float* texel = rgba->data() + (std::size_t(y - rect.y1) * std::size_t(rect.width()) + std::size_t(x - rect.x1)) * 4;
                    texel[0] = 1.f;
                    texel[3] = 1.f;
                }
            }
        }

        return true;
    };

    EXPECT_EQ(0u, store.rewriteFrozen(node, 1., 0, true, dab, render, rewritten)) << "nothing is rewritten before the node is frozen";
    EXPECT_TRUE(store.getFrozenTargets(node, 1., 0, true).empty());
    store.freeze(node, hash);
    U64 frozen = 0;
    ASSERT_TRUE(store.getFrozen(node, &frozen));
    EXPECT_EQ(hash, frozen);
    EXPECT_EQ(0u, store.rewriteFrozen(node, 1., 1002, false, dab, render, rewritten)) << "a single texture shows no UDIM tile";
    EXPECT_TRUE(store.getFrozenTargets(node, 1., 1002, false).empty());

    const std::vector<LiveTextureTarget> targets = store.getFrozenTargets(node, 1., 0, true);
    ASSERT_EQ(1u, targets.size());
    EXPECT_EQ(uri, targets.front().uri);
    EXPECT_EQ(-1, targets.front().layer);
    EXPECT_EQ(size, targets.front().width);
    EXPECT_EQ(size, targets.front().height);
    EXPECT_EQ(std::string("rgba"), targets.front().sourceLayer);
    EXPECT_EQ(RectI(0, 0, size, size), targets.front().window);
    EXPECT_FALSE(targets.front().premultiplied);

    EXPECT_EQ(1u, store.rewriteFrozen(node, 1., 0, true, dab, render, rewritten));
    ASSERT_EQ(1u, asked.size());
    EXPECT_EQ(RectI(dab.x1 - 2 * band, dab.y1 - 2 * band, dab.x2 + 2 * band, dab.y2 + 2 * band), asked.front()) << "the fill reads twice the band";
    ASSERT_EQ(1u, heard.size()) << "rewritten hears of each texture written";
    const Heard& one = heard.front();
    EXPECT_EQ(uri, one.target.uri);
    EXPECT_EQ(-1, one.target.layer);
    EXPECT_EQ(size, one.target.width);
    EXPECT_EQ(size, one.target.height);
    const RectI written(dab.x1 - band, dab.y1 - band, dab.x2 + band, dab.y2 + band);
    EXPECT_EQ(written, one.rect);
    EXPECT_EQ(std::size_t(written.width()) * std::size_t(written.height()) * 4, one.rgba.size());

    const LiveTextureBufferConstPtr held = store.find(uri);
    ASSERT_TRUE(bool(held));
    EXPECT_EQ(buffer.get(), held.get()) << "the texture keeps its address and buffer";
    for (int y = 0; y < size; ++y) {
        const float* row = held->getRow(y);
        for (int x = 0; x < size; ++x) {
            const float* texel = row + 4 * x;
            const bool inDab = (x >= dab.x1) && (x < dab.x2) && (y >= dab.y1) && (y < dab.y2);
            const bool inBand = !inDab && (x >= written.x1) && (x < written.x2) && (y >= written.y1) && (y < written.y2);
            if (inDab || inBand) {
                const float* heardTexel = one.rgba.data() + (std::size_t(y - written.y1) * std::size_t(written.width()) + std::size_t(x - written.x1)) * 4;
                for (int c = 0; c < 4; ++c) {
                    EXPECT_EQ(texel[c], heardTexel[c]) << "rewritten hears the texels written " << x << ", " << y << ", channel " << c;
                }
            }
            if (inDab) {
                EXPECT_EQ(1.f, texel[0]) << "dab texel " << x << ", " << y;
                EXPECT_EQ(1.f, texel[3]) << "dab texel " << x << ", " << y;
            } else if (inBand) {
                EXPECT_NEAR(1., texel[0], 1e-5) << "band texel takes the dab's colour " << x << ", " << y;
                EXPECT_EQ(0.f, texel[3]) << "band texel stays transparent " << x << ", " << y;
            } else {
                for (int c = 0; c < 4; ++c) {
                    EXPECT_EQ(0.f, texel[c]) << "texel beyond the band is untouched " << x << ", " << y << ", channel " << c;
                }
            }
            if (HasFailure()) {
                break;
            }
        }
        if (HasFailure()) {
            break;
        }
    }

    store.thaw(node);
    EXPECT_FALSE(store.getFrozen(node, &frozen));
    EXPECT_EQ(0u, store.rewriteFrozen(node, 1., 0, true, dab, render, rewritten)) << "a thawed node is not rewritten";
    EXPECT_EQ(1u, heard.size()) << "nothing written, nothing heard";
    EXPECT_TRUE(store.getFrozenTargets(node, 1., 0, true).empty());
}

TEST_F(LiveTextureTest, TheBudgetKeepsATextureAStrokePaintsInPlace)
{
    const int size = 16;
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    const U64 hash = 0x5eed;
    const std::string painted = "natron://evict-test/rgba";
    const std::string other = "natron://evict-test-other/rgba";

    const auto makeBuffer = [size]() {
        const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(size, size);
        if (buffer) {
            for (int y = 0; y < size; ++y) {
                std::fill(buffer->getRow(y), buffer->getRow(y) + std::size_t(size) * 4, 0.f);
            }
        }

        return buffer;
    };
    const std::shared_ptr<LiveTextureBuffer> paintedBuffer = makeBuffer();
    const std::shared_ptr<LiveTextureBuffer> otherBuffer = makeBuffer();
    ASSERT_TRUE(bool(paintedBuffer));
    ASSERT_TRUE(bool(otherBuffer));
    LiveTextureOrigin origin;
    origin.node = node;
    origin.contentHash = hash;
    origin.layer = "rgba";
    origin.window = RectI(0, 0, size, size);
    LiveTextureStore& store = LiveTextureStore::instance();
    store.insert(painted, paintedBuffer, origin);
    store.freeze(node, hash);

    const RectI dab(4, 4, 6, 6);
    const LiveTextureStore::TexelRender render = [](int /*tile*/, const std::string& /*layer*/, const RectI& rect, std::vector<float>* rgba) {
        rgba->assign(std::size_t(rect.width()) * std::size_t(rect.height()) * 4, 1.f);

        return true;
    };
    EXPECT_EQ(1u, store.rewriteFrozen(node, 1., 0, true, dab, render));

    // Another texture prepared since, as a second viewer would, leaves the painted one the coldest.
    store.insert(other, otherBuffer);
    store.setByteBudget(1);
    EXPECT_TRUE(store.contains(painted)) << "the texture being painted is not evicted";
    EXPECT_EQ(1u, store.rewriteFrozen(node, 1., 0, true, dab, render)) << "later dabs still reach it";
    EXPECT_TRUE(store.thaw(node)) << "every dab reached the texture";

    store.freeze(node, hash);
    EXPECT_EQ(1u, store.rewriteFrozen(node, 1., 0, true, dab, render));
    store.clear();
    EXPECT_EQ(0u, store.rewriteFrozen(node, 1., 0, true, dab, render));
    EXPECT_FALSE(store.thaw(node)) << "a painted texture gone mid-stroke leaves the stroke incomplete";
}

TEST_F(LiveTextureTest, OverlappingStrokesEachCompleteTheTexturesOfTheirOwnFreeze)
{
    const int size = 16;
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    const U64 first = 0x1001;
    const U64 second = 0x1002;
    const std::string firstUri = "natron://generation-test-1/rgba";
    const std::string secondUri = "natron://generation-test-2/rgba";
    LiveTextureStore& store = LiveTextureStore::instance();

    const auto insertVersion = [&](const std::string& uri, U64 version) {
        const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(size, size);
        if (!buffer) {
            return false;
        }
        for (int y = 0; y < size; ++y) {
            std::fill(buffer->getRow(y), buffer->getRow(y) + std::size_t(size) * 4, 0.f);
        }
        LiveTextureOrigin origin;
        origin.node = node;
        origin.contentHash = version;
        origin.layer = "rgba";
        origin.window = RectI(0, 0, size, size);
        store.insert(uri, buffer, origin);

        return true;
    };
    ASSERT_TRUE(insertVersion(firstUri, first));
    ASSERT_TRUE(insertVersion(secondUri, second));
    const auto redAt = [&](const std::string& uri) {
        const LiveTextureBufferConstPtr buffer = store.find(uri);

        return buffer ? buffer->getRow(4)[4 * 4] : -1.f;
    };

    const RectI dab(4, 4, 6, 6);
    const LiveTextureStore::TexelRender render = [](int /*tile*/, const std::string& /*layer*/, const RectI& rect, std::vector<float>* rgba) {
        rgba->assign(std::size_t(rect.width()) * std::size_t(rect.height()) * 4, 1.f);

        return true;
    };
    const LiveTextureStore::TexelRender failing = [](int /*tile*/, const std::string& /*layer*/, const RectI& /*rect*/, std::vector<float>* /*rgba*/) {
        return false;
    };

    // The first stroke, at frame 1, lifts its pen and its sync is still running.
    store.freezeAtFrame(node, first, 1.);
    const U64 firstGeneration = store.getFrozenGeneration(node);
    EXPECT_NE(0u, firstGeneration);
    U64 pinned = 0;
    EXPECT_TRUE(store.thawPinned(node, &pinned));
    EXPECT_EQ(firstGeneration, pinned);

    // The second stroke, at frame 2, freezes another version before that sync lands.
    store.freezeAtFrame(node, second, 2.);
    const U64 secondGeneration = store.getFrozenGeneration(node);
    EXPECT_NE(0u, secondGeneration);
    EXPECT_NE(firstGeneration, secondGeneration);

    EXPECT_EQ(1u, store.rewriteHeld(node, firstGeneration, 1., 0, true, dab, render)) << "the first sync completes the texture its own stroke froze";
    EXPECT_EQ(1.f, redAt(firstUri));
    EXPECT_EQ(0.f, redAt(secondUri)) << "the second stroke's texture is not the first's to write";
    EXPECT_EQ(0u, store.rewriteHeld(node, firstGeneration, 2., 0, true, dab, render)) << "a freeze writes only its own frame";

    EXPECT_EQ(0u, store.rewriteHeld(node, secondGeneration, 2., 0, true, dab, failing));
    EXPECT_FALSE(store.thawPinned(node, &pinned)) << "the second stroke's failed rewrite is its own";
    EXPECT_EQ(secondGeneration, pinned);
    EXPECT_TRUE(store.isPinned(node));

    EXPECT_TRUE(store.unpin(node, firstGeneration)) << "every rewrite of the first stroke was written";
    EXPECT_TRUE(store.isPinned(node)) << "the second stroke's pin outlives the first's";
    EXPECT_EQ(0u, store.rewriteHeld(node, firstGeneration, 1., 0, true, dab, render)) << "an unpinned freeze is not rewritten";
    EXPECT_EQ(1u, store.rewriteHeld(node, secondGeneration, 2., 0, true, dab, render));
    EXPECT_EQ(1.f, redAt(secondUri));
    EXPECT_TRUE(store.unpin(node, secondGeneration));
    EXPECT_FALSE(store.isPinned(node));

    store.freezeAtFrame(node, second, 2.);
    const U64 thirdGeneration = store.getFrozenGeneration(node);
    EXPECT_TRUE(store.thawPinned(node));
    EXPECT_EQ(0u, store.rewriteHeld(node, thirdGeneration, 2., 0, true, dab, failing));
    EXPECT_FALSE(store.unpin(node, thirdGeneration)) << "a failed rewrite of a pin leaves it incomplete";
    EXPECT_TRUE(store.unpin(node, thirdGeneration)) << "an unknown pin has nothing left to complete";
}

// A dab's rewrite that runs while the texture of the frozen hash is still being rendered finds no
// entry to write, and the render may predate the dab.
TEST_F(LiveTextureTest, ARewriteDuringTheRenderOfAHeldTextureLeavesItsFreezeIncomplete)
{
    SlowSource slow(createNode(QString::fromUtf8(kTestPluginIDCounting)), createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT)));
    ASSERT_TRUE(bool(slow.node));
    const Node* node = slow.node.get();
    const std::string uri = slow.source.getUri(1.);
    LiveTextureStore& store = LiveTextureStore::instance();
    const LiveTextureStore::TexelRender render = [](int /*tile*/, const std::string& /*layer*/, const RectI& rect, std::vector<float>* rgba) {
        rgba->assign(std::size_t(rect.width()) * std::size_t(rect.height()) * 4, 1.f);

        return true;
    };
    std::atomic<bool> rewritten(false);
    CountingTestRegistry::setRenderHook([&](const Node* rendered) {
        if ((rendered == node) && !rewritten.exchange(true)) {
            (void)store.rewriteFrozen(node, 1., 0, true, RectI(0, 0, 1, 1), render);
        }
    });

    store.freeze(node, slow.source.contentHash);
    EXPECT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, slow.source), 1.));
    EXPECT_TRUE(rewritten.load());
    EXPECT_TRUE(store.contains(uri)) << "still frozen, the texture is kept for the later rewrites";
    EXPECT_FALSE(store.thaw(node)) << "the texture may lack the dab, so the node leaves its address";
}

// Thawed by the time its render ends, nothing would mend the texture: it is rendered once more.
TEST_F(LiveTextureTest, ARewriteDuringTheRenderOfATextureNoLongerHeldRendersItAgain)
{
    SlowSource slow(createNode(QString::fromUtf8(kTestPluginIDCounting)), createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT)));
    ASSERT_TRUE(bool(slow.node));
    const Node* node = slow.node.get();
    const std::string uri = slow.source.getUri(1.);
    LiveTextureStore& store = LiveTextureStore::instance();
    const LiveTextureStore::TexelRender render = [](int /*tile*/, const std::string& /*layer*/, const RectI& rect, std::vector<float>* rgba) {
        rgba->assign(std::size_t(rect.width()) * std::size_t(rect.height()) * 4, 1.f);

        return true;
    };
    std::atomic<bool> rewritten(false);
    std::atomic<int> rendersAfter(0);
    CountingTestRegistry::setRenderHook([&](const Node* rendered) {
        if (rendered != node) {
            return;
        }
        if (!rewritten.exchange(true)) {
            (void)store.rewriteFrozen(node, 1., 0, true, RectI(0, 0, 1, 1), render);
            (void)store.thaw(node);
        } else {
            ++rendersAfter;
        }
    });

    const std::size_t rendersBefore = store.getRenderCounts()[0];
    store.freeze(node, slow.source.contentHash);
    EXPECT_EQ(0, prepareOffMainThread(LiveTextureSourceList(1, slow.source), 1.));
    EXPECT_TRUE(rewritten.load());
    EXPECT_LT(0, rendersAfter.load()) << "the texture is rendered again after the rewrite";
    EXPECT_EQ(2u, store.getRenderCounts()[0] - rendersBefore) << "once more, not until no rewrite overlaps";
    EXPECT_TRUE(store.contains(uri));
    EXPECT_TRUE(store.getFailure(uri).empty());
}
