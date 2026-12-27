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
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <OpenColorIO/OpenColorIO.h>
#include <OpenImageIO/imageio.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/Scene/ComponentLayout.h"
#include "Engine/Nodes/Scene/ComponentThumbnail.h"
#include "Engine/Nodes/Scene/ComponentThumbnailCamera.h"
#include "Engine/Nodes/Scene/ComponentThumbnailScene.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
#include "Engine/Nodes/Scene/USDComponentMaterial.h"
#include "Engine/Nodes/Scene/USDComponentOutput.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kChairWithMaterial = "#usda 1.0\n"
                                       "def Xform \"chair\"\n{\n"
                                       "    def Mesh \"seat\"\n    {\n    }\n"
                                       "}\n"
                                       "def Scope \"mats\"\n{\n"
                                       "    def Material \"Cloth\"\n    {\n    }\n"
                                       "}\n";

// The chair with a seat that has bounds: x and z in [-1, 1], y in [0, 0.5].
const char* const kChairWithBounds = "#usda 1.0\n"
                                     "def Xform \"chair\"\n{\n"
                                     "    def Mesh \"seat\"\n    {\n"
                                     "        float3[] extent = [(-1, 0, -1), (1, 0.5, 1)]\n"
                                     "        int[] faceVertexCounts = [4]\n"
                                     "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                     "        point3f[] points = [(-1, 0.5, -1), (1, 0.5, -1), (1, 0.5, 1), (-1, 0, 1)]\n"
                                     "    }\n"
                                     "}\n"
                                     "def Scope \"mats\"\n{\n"
                                     "    def Material \"Cloth\"\n    {\n    }\n"
                                     "}\n";

// A backdrop scene: its own default prim and up axis, a light and a camera.
const char* const kStudio = "#usda 1.0\n"
                            "(\n"
                            "    defaultPrim = \"lamp\"\n"
                            "    upAxis = \"Z\"\n"
                            ")\n"
                            "def SphereLight \"lamp\"\n{\n"
                            "}\n"
                            "def Camera \"thumbCam\"\n{\n"
                            "    double3 xformOp:translate = (0, 1, 10)\n"
                            "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                            "}\n";

// The chair as a unit sphere at the origin.
const char* const kSphereChair = "#usda 1.0\n"
                                 "def Xform \"chair\"\n{\n"
                                 "    def Sphere \"seat\"\n    {\n"
                                 "        double radius = 1\n"
                                 "        float3[] extent = [(-1, -1, -1), (1, 1, 1)]\n"
                                 "    }\n"
                                 "}\n"
                                 "def Scope \"mats\"\n{\n"
                                 "    def Material \"Cloth\"\n    {\n    }\n"
                                 "}\n";

// The chair as a small sphere moving along +X from frame 1 to frame 2.
const char* const kMovingSphereChair = "#usda 1.0\n"
                                       "def Xform \"chair\"\n{\n"
                                       "    double3 xformOp:translate.timeSamples = {\n"
                                       "        1: (-1, 0, 0),\n"
                                       "        2: (1, 0, 0),\n"
                                       "    }\n"
                                       "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                       "    def Sphere \"seat\"\n    {\n"
                                       "        double radius = 0.5\n"
                                       "        float3[] extent = [(-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)]\n"
                                       "    }\n"
                                       "}\n"
                                       "def Scope \"mats\"\n{\n"
                                       "    def Material \"Cloth\"\n    {\n    }\n"
                                       "}\n";

// A still camera on +Z looking down -Z at the origin, so a moving object moves in the image.
const char* const kStillCamera = "#usda 1.0\n"
                                 "def Camera \"stillCam\"\n{\n"
                                 "    double3 xformOp:translate = (0, 0, 10)\n"
                                 "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                 "}\n";

const char* const kNoSuchRenderer = "NatronTestNoSuchRendererPlugin";

typedef std::chrono::steady_clock Clock;

// How long a cancelled write may take to return once its render is aborted.
const std::chrono::milliseconds kAbortBound(2000);

const char* const kLayerFiles[] = { "chair.usd", "payload.usdc", "geo.usdc", "mtl.usdc" };

template <typename KNOB>
KNOB*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = getKnob<KnobString>(node, name);

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

QByteArray
readBytes(const QString& path)
{
    QFile file(path);

    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Writes a width x height RGBA image of one colour to path, as type.
bool
writeImage(const QString& path,
           OIIO::TypeDesc type,
           const float colour[4])
{
    const int width = 4;
    const int height = 3;
    const std::string file = path.toStdString();
    std::vector<float> pixels;

    for (int i = 0; i < width * height; ++i) {
        pixels.insert(pixels.end(), colour, colour + 4);
    }
    std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(file);
    if (!out) {
        return false;
    }
    OIIO::ImageSpec spec(width, height, 4, type);
    spec.alpha_channel = 3;

    return out->open(file, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) && out->close();
}

/**
 * @brief The 8-bit RGBA pixel the thumbnail holds for the opaque colour rgb in the colourspace
 * from, converted as the thumbnail is to the 8-bit output space of path.
 **/
std::vector<int>
expectedPixel(const Project& project,
              const std::string& from,
              const QString& path,
              const float rgb[3])
{
    const std::string to = IoColorSpace::defaultOutputSpace(project, path.toStdString(), eFileColorCategory8Bit);
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr processor;
    std::string error;
    float pixel[4] = { rgb[0], rgb[1], rgb[2], 1.f };

    EXPECT_TRUE(IoColorSpace::processor(project, from, to, std::vector<std::pair<std::string, std::string>>(), &processor, &error)) << error;
    if (processor) {
        EXPECT_TRUE(IoColorSpace::convertRow(*processor, pixel, 1, 4, &error)) << error;
    }
    std::vector<int> result;
    for (float value : pixel) {
        const float clamped = std::min(1.f, std::max(0.f, value));
        result.push_back((int)std::floor(clamped * 255.f + 0.5f));
    }

    return result;
}

// The pixel of the 8-bit RGBA image at path at its centre, empty when it cannot be read as one.
std::vector<int>
centrePixel(const QString& path)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path.toStdString());

    if (!in) {
        ADD_FAILURE() << "cannot open " << path.toStdString();

        return std::vector<int>();
    }
    const OIIO::ImageSpec spec = in->spec();
    EXPECT_EQ(4, spec.nchannels);
    EXPECT_TRUE(spec.format == OIIO::TypeDesc::UINT8);
    if (spec.nchannels != 4) {
        return std::vector<int>();
    }
    std::vector<unsigned char> pixels(std::size_t(spec.width) * std::size_t(spec.height) * 4);
    const bool read = in->read_image(0, 0, 0, 4, OIIO::TypeDesc::UINT8, pixels.data());
    in->close();
    EXPECT_TRUE(read);
    if (!read) {
        return std::vector<int>();
    }
    const unsigned char* pixel = &pixels[(std::size_t(spec.height / 2) * std::size_t(spec.width) + std::size_t(spec.width / 2)) * 4];

    return std::vector<int> { pixel[0], pixel[1], pixel[2], pixel[3] };
}

// The 8-bit RGBA image at path, rows top-down. False when it cannot be read as one.
bool
readRgba8(const QString& path,
          int* width,
          int* height,
          std::vector<unsigned char>* pixels)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path.toStdString());

    if (!in) {
        return false;
    }
    const OIIO::ImageSpec spec = in->spec();
    if (spec.nchannels != 4) {
        in->close();

        return false;
    }
    *width = spec.width;
    *height = spec.height;
    pixels->assign(std::size_t(spec.width) * std::size_t(spec.height) * 4, 0);
    const bool read = in->read_image(0, 0, 0, 4, OIIO::TypeDesc::UINT8, pixels->data());
    in->close();

    return read;
}

// The mean x of the pixels of the image with any alpha, weighted by it; -1 when none has.
double
alphaCentroidX(int width,
               int height,
               const std::vector<unsigned char>& pixels)
{
    double sum = 0.;
    double weight = 0.;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double alpha = pixels[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4 + 3];
            sum += alpha * x;
            weight += alpha;
        }
    }

    return (weight > 0.) ? (sum / weight) : -1.;
}

void
expectWithinOneLsb(const std::vector<int>& expected,
                   const std::vector<int>& actual)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_LE(std::abs(expected[i] - actual[i]), 1) << "channel " << i << ": expected " << expected[i] << ", got " << actual[i];
    }
}
} // anonymous namespace

class USDComponentThumbnailTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        RenderDelegates::setRenderFaultHook(std::function<void()>());
        RenderDelegates::setRenderStartHook(std::function<void()>());
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static QString message(const NodePtr& node,
                           int* type)
    {
        QString text;

        *type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, type, false);
        }

        return text;
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    const Project& project() const
    {
        return *getApp()->getProject();
    }

    // A chair component, geometry and one material variant, into a USDComponentOutput whose
    // Location is <test dir>/assets/chair/chair.usd.
    NodePtr chairOutput(const char* render = kChairWithMaterial)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString renderPath = _dir.filePath(QString::fromUtf8("render.usda"));
        QFile renderFile(renderPath);
        EXPECT_TRUE(renderFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        renderFile.write(render);
        renderFile.close();

        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        NodePtr geometry = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
        NodePtr assign = make(PLUGINID_NATRON_USDASSIGNMATERIAL);
        NodePtr material = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);
        NodePtr output = make(PLUGINID_NATRON_USDCOMPONENTOUTPUT);
        if (!reader || !geometry || !assign || !material || !output) {
            return NodePtr();
        }
        KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(renderPath.toStdString());
        }
        EXPECT_TRUE(geometry->connectInput(reader, kUSDComponentGeometryInputRender));
        EXPECT_TRUE(assign->connectInput(geometry, kUSDAssignMaterialInputScene));
        setString(assign, kUSDAssignMaterialParamPrimPattern, "/ASSET/geo/chair/seat");
        setString(assign, kUSDAssignMaterialParamMaterialPath, "/ASSET/geo/mats/Cloth");
        EXPECT_TRUE(material->connectInput(geometry, kUSDComponentMaterialInputScene));
        EXPECT_TRUE(material->connectInput(assign, kUSDComponentMaterialInputLook));
        setString(material, kUSDComponentMaterialParamVariantName, "cloth");

        EXPECT_TRUE(output->connectInput(material, kUSDComponentOutputInputScene));
        setString(output, kUSDComponentOutputParamRootPrim, "chair");
        KnobOutputFile* location = getKnob<KnobOutputFile>(output, kUSDComponentOutputParamLocation);
        EXPECT_TRUE(location != NULL);
        if (location) {
            location->setValue(folder().filePath(QString::fromUtf8("chair.usd")).toStdString());
        }

        return output;
    }

    QDir folder() const
    {
        return QDir(_dir.filePath(QString::fromUtf8("assets/chair")));
    }

    QString thumbnailPath() const
    {
        return folder().filePath(QString::fromUtf8(ComponentLayout::kThumbnailFileName));
    }

    static void setMode(const NodePtr& node,
                        USDComponentOutput::ThumbnailModeEnum mode)
    {
        KnobChoice* knob = getKnob<KnobChoice>(node, kUSDComponentOutputParamThumbnailMode);

        ASSERT_TRUE(knob != NULL);
        knob->setValue((int)mode);
    }

    static void setThumbnailFile(const NodePtr& node,
                                 const QString& path)
    {
        KnobFile* knob = getKnob<KnobFile>(node, kUSDComponentOutputParamThumbnailFile);

        ASSERT_TRUE(knob != NULL);
        knob->setValue(path.toStdString());
    }

    // A write runs on a render thread, and the Thumbnail input is not rendered on the main
    // thread, which the tests run on.
    static StatusEnum write(const NodePtr& node)
    {
        USDComponentOutput* writer = dynamic_cast<USDComponentOutput*>(node->getEffectInstance().get());

        EXPECT_TRUE(writer != NULL);
        if (!writer) {
            return eStatusFailed;
        }
        StatusEnum status = eStatusFailed;
        std::thread renderThread([&]() { status = writer->writeFrameRange(1, 1, ViewIdx(0)); });
        renderThread.join();

        return status;
    }

    // As write(), over the frames first to last, under the abort state of abortInfo when set.
    static StatusEnum writeFrames(const NodePtr& node,
                                  int first,
                                  int last,
                                  const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr())
    {
        USDComponentOutput* writer = dynamic_cast<USDComponentOutput*>(node->getEffectInstance().get());

        EXPECT_TRUE(writer != NULL);
        if (!writer) {
            return eStatusFailed;
        }
        StatusEnum status = eStatusFailed;
        std::thread renderThread([&]() {
            const EffectInstance::InheritedAbortScope scope(false, abortInfo, EffectInstancePtr());
            status = writer->writeFrameRange(first, last, ViewIdx(0));
        });
        renderThread.join();

        return status;
    }

    // Natron Utility on the CPU, as a machine without a GPU renders, with side x side samples per pixel.
    static void renderUtilityOnCpu(int side)
    {
        std::map<std::string, PXR_NS::VtValue> settings;

        settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
        settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(side);
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, settings);
    }

    static void setResolution(const NodePtr& node,
                              int width,
                              int height)
    {
        KnobInt* knob = getKnob<KnobInt>(node, kUSDComponentOutputParamThumbnailResolution);

        ASSERT_TRUE(knob != NULL);
        knob->setValue(width, ViewSpec::all(), 0);
        knob->setValue(height, ViewSpec::all(), 1);
    }

    static void setThumbnailFrame(const NodePtr& node,
                                  int frame)
    {
        KnobInt* knob = getKnob<KnobInt>(node, kUSDComponentOutputParamThumbnailFrame);

        ASSERT_TRUE(knob != NULL);
        knob->setValue(frame);
    }

    // A USDRead of the text usda, written to name in the test directory.
    NodePtr readerOf(const char* name,
                     const char* usda)
    {
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(usda);
        file.close();
        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        if (!reader) {
            return NodePtr();
        }
        KnobFile* knob = getKnob<KnobFile>(reader, kUSDReadParamFile);
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    QString topPath() const
    {
        return folder().filePath(QString::fromUtf8("chair.usd"));
    }

    // A USDRead of kStudio, to connect to the Thumbnail Scene input.
    NodePtr studio()
    {
        const QString path = _dir.filePath(QString::fromUtf8("studio.usda"));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(kStudio);
        file.close();
        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        if (!reader) {
            return NodePtr();
        }
        KnobFile* knob = getKnob<KnobFile>(reader, kUSDReadParamFile);
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    static bool buildScene(const NodePtr& node,
                           ComponentThumbnail::Scene* scene,
                           QStringList* warnings,
                           const QString& top)
    {
        USDComponentOutput* writer = dynamic_cast<USDComponentOutput*>(node->getEffectInstance().get());

        EXPECT_TRUE(writer != NULL);

        return writer && writer->buildThumbnailScene(top, scene, warnings);
    }

    struct FileState {
        QByteArray bytes;
        QDateTime modified;
    };

    std::map<QString, FileState> layerFileStates() const
    {
        std::map<QString, FileState> states;

        for (const char* name : kLayerFiles) {
            const QString path = folder().filePath(QString::fromUtf8(name));
            QFile file(path);
            FileState state;
            if (file.open(QIODevice::ReadOnly)) {
                state.bytes = file.readAll();
            }
            state.modified = QFileInfo(path).lastModified();
            states[path] = state;
        }

        return states;
    }

    static USDComponentOutput* outputOf(const NodePtr& node)
    {
        USDComponentOutput* writer = dynamic_cast<USDComponentOutput*>(node->getEffectInstance().get());

        EXPECT_TRUE(writer != NULL);

        return writer;
    }

    // Waits for the thumbnail write to end and for what it queued to the main thread to run.
    static bool settleThumbnailWrite(const NodePtr& node)
    {
        const bool idle = outputOf(node)->waitThumbnailWrite(30000);

        QCoreApplication::processEvents();

        return idle;
    }

    static bool waitFor(const std::atomic<bool>& flag)
    {
        const Clock::time_point deadline = Clock::now() + std::chrono::seconds(20);

        while (!flag.load() && (Clock::now() < deadline)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        return flag.load();
    }

    // Holds the first render of the thumbnail write inside the render until release is set.
    static void holdFirstRender(std::atomic<int>* renders,
                                std::atomic<bool>* entered,
                                std::atomic<bool>* release)
    {
        RenderDelegates::setRenderFaultHook([renders, entered, release]() {
            if (renders->fetch_add(1) != 0) {
                return;
            }
            *entered = true;
            const Clock::time_point deadline = Clock::now() + std::chrono::seconds(20);
            while (!release->load() && (Clock::now() < deadline)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
    }

    void expectLayerFilesWritten()
    {
        for (const char* name : kLayerFiles) {
            EXPECT_TRUE(QFileInfo(folder().filePath(QString::fromUtf8(name))).isFile()) << name;
        }
    }

    QTemporaryDir _dir;
};

TEST_F(USDComponentThumbnailTest, FileModeCopiesAPngByteForByte)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    const QString source = _dir.filePath(QString::fromUtf8("picture.png"));
    const float colour[4] = { 0.25f, 0.5f, 0.75f, 1.f };
    ASSERT_TRUE(writeImage(source, OIIO::TypeDesc::UINT8, colour));
    setMode(output, USDComponentOutput::eThumbnailModeFile);
    setThumbnailFile(output, source);

    int type = 0;
    ASSERT_EQ(eStatusOK, write(output)) << message(output, &type).toStdString();
    const QString text = message(output, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
    const QByteArray expected = readBytes(source);
    ASSERT_FALSE(expected.isEmpty());
    EXPECT_TRUE(expected == readBytes(thumbnailPath()));
}

TEST_F(USDComponentThumbnailTest, FileModeConvertsAnExrToAnEightBitPng)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    const QString source = _dir.filePath(QString::fromUtf8("picture.exr"));
    const float colour[4] = { 0.18f, 0.5f, 0.9f, 1.f };
    ASSERT_TRUE(writeImage(source, OIIO::TypeDesc::HALF, colour));
    setMode(output, USDComponentOutput::eThumbnailModeFile);
    setThumbnailFile(output, source);

    int type = 0;
    ASSERT_EQ(eStatusOK, write(output)) << message(output, &type).toStdString();
    const QString text = message(output, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    ASSERT_TRUE(QFileInfo(thumbnailPath()).isFile());

    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(source.toStdString());
    ASSERT_TRUE(in != nullptr);
    const std::string inputSpace = IoColorSpace::defaultInputSpace(project(), source.toStdString(), in->spec());
    in->close();
    expectWithinOneLsb(expectedPixel(project(), inputSpace, thumbnailPath(), colour), centrePixel(thumbnailPath()));
}

TEST_F(USDComponentThumbnailTest, InputModeWritesTheConstantsColour)
{
    NodePtr output = chairOutput();
    NodePtr constant = make(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(output && constant);
    KnobColor* color = getKnob<KnobColor>(constant, kConstantParamColor);
    ASSERT_TRUE(color != NULL);
    const float colour[4] = { 0.2f, 0.4f, 0.6f, 1.f };
    for (int i = 0; i < 4; ++i) {
        color->setValue(colour[i], ViewSpec::all(), i);
    }
    ASSERT_TRUE(output->connectInput(constant, kUSDComponentOutputInputThumbnail));
    setMode(output, USDComponentOutput::eThumbnailModeInput);

    int type = 0;
    ASSERT_EQ(eStatusOK, write(output)) << message(output, &type).toStdString();
    const QString text = message(output, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    ASSERT_TRUE(QFileInfo(thumbnailPath()).isFile());
    expectWithinOneLsb(expectedPixel(project(), project().getWorkingColorSpace(), thumbnailPath(), colour), centrePixel(thumbnailPath()));
}

TEST_F(USDComponentThumbnailTest, DefaultModeIsAutomatic)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    KnobChoice* knob = getKnob<KnobChoice>(output, kUSDComponentOutputParamThumbnailMode);

    ASSERT_TRUE(knob != NULL);
    EXPECT_EQ((int)USDComponentOutput::eThumbnailModeAutomatic, (int)knob->getDefaultValue(0));
}

TEST_F(USDComponentThumbnailTest, InputModeWithNothingConnectedWarns)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeInput);

    ASSERT_EQ(eStatusOK, write(output));
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("Thumbnail input"))) << text.toStdString();
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    expectLayerFilesWritten();
}

TEST_F(USDComponentThumbnailTest, NoneRemovesTheStaleThumbnail)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    const QString source = _dir.filePath(QString::fromUtf8("picture.png"));
    const float colour[4] = { 1.f, 0.f, 0.f, 1.f };
    ASSERT_TRUE(writeImage(source, OIIO::TypeDesc::UINT8, colour));
    setMode(output, USDComponentOutput::eThumbnailModeFile);
    setThumbnailFile(output, source);
    ASSERT_EQ(eStatusOK, write(output));
    ASSERT_TRUE(QFileInfo(thumbnailPath()).isFile());
    const QString notes = folder().filePath(QString::fromUtf8("notes.png"));
    ASSERT_TRUE(QFile::copy(source, notes));

    setMode(output, USDComponentOutput::eThumbnailModeNone);
    int type = 0;
    ASSERT_EQ(eStatusOK, write(output)) << message(output, &type).toStdString();
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    EXPECT_TRUE(QFileInfo(notes).isFile());
    EXPECT_TRUE(QFileInfo(source).isFile());
    expectLayerFilesWritten();
}

TEST_F(USDComponentThumbnailTest, ABadThumbnailFileWarnsAndWritesEveryLayer)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeFile);
    setThumbnailFile(output, _dir.filePath(QString::fromUtf8("missing/picture.exr")));

    ASSERT_EQ(eStatusOK, write(output));
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("missing/picture.exr"))) << text.toStdString();
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    expectLayerFilesWritten();
}

TEST_F(USDComponentThumbnailTest, AutomaticRendersTheSphereInsideThePaddingOnTheCpu)
{
    renderUtilityOnCpu(1);
    NodePtr output = chairOutput(kSphereChair);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    const int width = 96;
    const int height = 64;
    const double padding = 0.25;
    setResolution(output, width, height);
    KnobDouble* paddingKnob = getKnob<KnobDouble>(output, kUSDComponentOutputParamThumbnailPadding);
    ASSERT_TRUE(paddingKnob != NULL);
    paddingKnob->setValue(padding);

    int type = 0;
    ASSERT_EQ(eStatusOK, write(output)) << message(output, &type).toStdString();
    const QString text = message(output, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
    expectLayerFilesWritten();

    int readWidth = 0;
    int readHeight = 0;
    std::vector<unsigned char> pixels;
    ASSERT_TRUE(readRgba8(thumbnailPath(), &readWidth, &readHeight, &pixels));
    ASSERT_EQ(width, readWidth);
    ASSERT_EQ(height, readHeight);
    const auto alphaAt = [&pixels, width](int x, int y) {
        return (int)pixels[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4 + 3];
    };
    EXPECT_EQ(255, alphaAt(width / 2, height / 2));
    EXPECT_EQ(0, alphaAt(0, 0));
    EXPECT_EQ(0, alphaAt(width - 1, 0));
    EXPECT_EQ(0, alphaAt(0, height - 1));
    EXPECT_EQ(0, alphaAt(width - 1, height - 1));

    // The padding is a fraction of the half-width and half-height; a pixel of slack for edge coverage.
    const double marginX = padding * width * 0.5 - 1.;
    const double marginY = padding * height * 0.5 - 1.;
    int outside = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const bool inPaddedFrame = (x >= marginX) && (x < width - marginX) && (y >= marginY) && (y < height - marginY);
            if ((alphaAt(x, y) > 0) && !inPaddedFrame) {
                ++outside;
            }
        }
    }
    EXPECT_EQ(0, outside);
}

TEST_F(USDComponentThumbnailTest, AColourBackgroundIsLaidUnderTheRender)
{
    renderUtilityOnCpu(1);
    NodePtr output = chairOutput(kSphereChair);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    setResolution(output, 32, 32);
    KnobChoice* background = getKnob<KnobChoice>(output, kUSDComponentOutputParamThumbnailBackground);
    ASSERT_TRUE(background != NULL);
    background->setValue((int)USDComponentOutput::eThumbnailBackgroundColour);
    KnobColor* color = getKnob<KnobColor>(output, kUSDComponentOutputParamThumbnailBackgroundColor);
    ASSERT_TRUE(color != NULL);
    const float colour[3] = { 0.1f, 0.3f, 0.6f };
    for (int i = 0; i < 3; ++i) {
        color->setValue(colour[i], ViewSpec::all(), i);
    }

    int type = 0;
    ASSERT_EQ(eStatusOK, write(output)) << message(output, &type).toStdString();
    int width = 0;
    int height = 0;
    std::vector<unsigned char> pixels;
    ASSERT_TRUE(readRgba8(thumbnailPath(), &width, &height, &pixels));
    ASSERT_EQ(32, width);
    ASSERT_EQ(32, height);
    const std::vector<int> corner { pixels[0], pixels[1], pixels[2], pixels[3] };
    expectWithinOneLsb(expectedPixel(project(), project().getWorkingColorSpace(), thumbnailPath(), colour), corner);
    EXPECT_EQ(255, centrePixel(thumbnailPath()).at(3));
}

TEST_F(USDComponentThumbnailTest, AnUnavailableRendererWarnsAndWritesEveryLayer)
{
    NodePtr output = chairOutput(kSphereChair);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    KnobChoice* renderer = getKnob<KnobChoice>(output, kUSDComponentOutputParamThumbnailRenderer);
    ASSERT_TRUE(renderer != NULL);
    renderer->appendChoice(ChoiceOption(kNoSuchRenderer, kNoSuchRenderer, ""));
    renderer->setValue(renderer->getNumEntries() - 1);
    ASSERT_EQ(std::string(kNoSuchRenderer), renderer->getActiveEntry().id);

    ASSERT_EQ(eStatusOK, write(output));
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8(kNoSuchRenderer))) << text.toStdString();
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    expectLayerFilesWritten();
}

TEST_F(USDComponentThumbnailTest, AnAbortMidRenderReturnsQuicklyWithoutAThumbnail)
{
    // Enough work that the render would run well past the bound if the abort did not stop it.
    renderUtilityOnCpu(16);
    NodePtr output = chairOutput(kSphereChair);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    setResolution(output, 768, 768);

    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<bool> hooked(false);
    std::atomic<Clock::rep> abortedAt(0);
    RenderDelegates::setRenderFaultHook([&hooked, &abortedAt, abortInfo]() {
        if (!hooked.exchange(true)) {
            abortedAt = Clock::now().time_since_epoch().count();
            abortInfo->setAborted();
        }
    });
    const StatusEnum status = writeFrames(output, 1, 1, abortInfo);
    const Clock::time_point returned = Clock::now();
    RenderDelegates::setRenderFaultHook(std::function<void()>());

    ASSERT_TRUE(hooked.load());
    EXPECT_EQ(eStatusFailed, status);
    const Clock::time_point stopped { Clock::duration(abortedAt.load()) };
    const std::chrono::milliseconds took = std::chrono::duration_cast<std::chrono::milliseconds>(returned - stopped);
    EXPECT_LT(took.count(), kAbortBound.count());
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("cancelled"))) << text.toStdString();
}

TEST_F(USDComponentThumbnailTest, ThumbnailFramePicksTheAnimatedSample)
{
    renderUtilityOnCpu(1);
    NodePtr output = chairOutput(kMovingSphereChair);
    NodePtr camera = readerOf("stillCam.usda", kStillCamera);
    ASSERT_TRUE(output && camera);
    ASSERT_TRUE(output->connectInput(camera, kUSDComponentOutputInputThumbnailScene));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    setString(output, kUSDComponentOutputParamThumbnailCamera, "/stillCam");
    const int size = 64;
    setResolution(output, size, size);

    double centroids[2] = { -1., -1. };
    for (int i = 0; i < 2; ++i) {
        setThumbnailFrame(output, 1 + i);
        int type = 0;
        ASSERT_EQ(eStatusOK, writeFrames(output, 1, 2)) << message(output, &type).toStdString();
        const QString text = message(output, &type);
        EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
        int width = 0;
        int height = 0;
        std::vector<unsigned char> pixels;
        ASSERT_TRUE(readRgba8(thumbnailPath(), &width, &height, &pixels));
        ASSERT_EQ(size, width);
        centroids[i] = alphaCentroidX(width, height, pixels);
        ASSERT_GE(centroids[i], 0.) << "frame " << (1 + i) << " shows nothing";
    }
    // The sphere moves from x = -1 to x = 1, towards the right of the image.
    EXPECT_GT(centroids[1] - centroids[0], size / 8.);
}

TEST_F(USDComponentThumbnailTest, AutomaticKnobsAreLabelledAndEnabledInAutomaticOnly)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    const std::pair<const char*, const char*> knobs[] = {
        { kUSDComponentOutputParamThumbnailYaw, "Thumbnail Yaw" },
        { kUSDComponentOutputParamThumbnailPitch, "Thumbnail Pitch" },
        { kUSDComponentOutputParamThumbnailPadding, "Thumbnail Padding" },
        { kUSDComponentOutputParamThumbnailRenderer, "Thumbnail Renderer" },
        { kUSDComponentOutputParamThumbnailResolution, "Thumbnail Resolution" },
        { kUSDComponentOutputParamThumbnailCamera, "Thumbnail Camera" },
        { kUSDComponentOutputParamThumbnailDefaultLights, "Thumbnail Default Lights" },
        { kUSDComponentOutputParamThumbnailBackground, "Thumbnail Background" },
    };
    setMode(output, USDComponentOutput::eThumbnailModeInput);
    for (const std::pair<const char*, const char*>& entry : knobs) {
        KnobIPtr knob = output->getKnobByName(entry.first);
        ASSERT_TRUE(bool(knob)) << entry.first;
        EXPECT_EQ(std::string(entry.second), knob->getLabel());
        EXPECT_FALSE(knob->isEnabled(0)) << entry.first;
    }
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    for (const std::pair<const char*, const char*>& entry : knobs) {
        EXPECT_TRUE(output->getKnobByName(entry.first)->isEnabled(0)) << entry.first;
    }
    KnobInt* resolution = getKnob<KnobInt>(output, kUSDComponentOutputParamThumbnailResolution);
    ASSERT_TRUE(resolution != NULL);
    EXPECT_EQ(512, resolution->getValue(0));
    EXPECT_EQ(512, resolution->getValue(1));
    KnobChoice* renderer = getKnob<KnobChoice>(output, kUSDComponentOutputParamThumbnailRenderer);
    ASSERT_TRUE(renderer != NULL);
    EXPECT_EQ(std::string(kRenderDelegateUtilityId), renderer->getActiveEntry().id);

    KnobIPtr color = output->getKnobByName(kUSDComponentOutputParamThumbnailBackgroundColor);
    ASSERT_TRUE(bool(color));
    EXPECT_EQ(std::string("Thumbnail Background Color"), color->getLabel());
    EXPECT_FALSE(color->isEnabled(0));
    KnobChoice* background = getKnob<KnobChoice>(output, kUSDComponentOutputParamThumbnailBackground);
    ASSERT_TRUE(background != NULL);
    background->setValue((int)USDComponentOutput::eThumbnailBackgroundColour);
    EXPECT_TRUE(color->isEnabled(0));
}

TEST_F(USDComponentThumbnailTest, AutomaticSceneHoldsTheComponentUnderItsDefaultPrimWithTheDefaultLights)
{
    NodePtr output = chairOutput(kChairWithBounds);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    ASSERT_EQ(eStatusOK, write(output));

    ComponentThumbnail::Scene scene;
    QStringList warnings;
    ASSERT_TRUE(buildScene(output, &scene, &warnings, topPath())) << warnings.join(QLatin1Char('\n')).toStdString();
    ASSERT_TRUE(bool(scene.stage));
    const PXR_NS::UsdPrim root = scene.stage->GetDefaultPrim();
    ASSERT_TRUE(root.IsValid());
    EXPECT_EQ(std::string("/chair"), root.GetPath().GetString());
    EXPECT_EQ(root.GetPath(), scene.rootPath);
    PXR_NS::TfToken kind;
    EXPECT_TRUE(PXR_NS::UsdModelAPI(root).GetKind(&kind));
    EXPECT_EQ(PXR_NS::KindTokens->component, kind);
    bool hasMesh = false;
    for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(root)) {
        hasMesh = hasMesh || bool(PXR_NS::UsdGeomMesh(prim));
    }
    EXPECT_TRUE(hasMesh);
    EXPECT_FALSE(scene.bounds.IsEmpty());
    EXPECT_GT(scene.bounds.GetSize().GetLength(), 0.);
    EXPECT_TRUE(scene.camera.IsEmpty());

    const PXR_NS::SdfPath rig(ComponentThumbnail::kRigPath);
    EXPECT_TRUE(bool(PXR_NS::UsdLuxDomeLight(scene.stage->GetPrimAtPath(rig.AppendChild(PXR_NS::TfToken(ComponentThumbnail::kRigFillName))))));
    EXPECT_TRUE(bool(PXR_NS::UsdLuxDistantLight(scene.stage->GetPrimAtPath(rig.AppendChild(PXR_NS::TfToken(ComponentThumbnail::kRigKeyName))))));
}

TEST_F(USDComponentThumbnailTest, DefaultLightsOffLeavesTheRigOut)
{
    NodePtr output = chairOutput(kChairWithBounds);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    KnobBool* lights = getKnob<KnobBool>(output, kUSDComponentOutputParamThumbnailDefaultLights);
    ASSERT_TRUE(lights != NULL);
    lights->setValue(false);
    ASSERT_EQ(eStatusOK, write(output));

    ComponentThumbnail::Scene scene;
    QStringList warnings;
    ASSERT_TRUE(buildScene(output, &scene, &warnings, topPath())) << warnings.join(QLatin1Char('\n')).toStdString();
    ASSERT_TRUE(bool(scene.stage));
    EXPECT_TRUE(scene.stage->GetPrimAtPath(PXR_NS::SdfPath("/chair")).IsValid());
    EXPECT_FALSE(scene.stage->GetPrimAtPath(PXR_NS::SdfPath(ComponentThumbnail::kRigPath)).IsValid());
}

TEST_F(USDComponentThumbnailTest, ThumbnailSceneBringsItsLightAndCameraAndKeepsTheComponentsMetadata)
{
    NodePtr output = chairOutput(kChairWithBounds);
    NodePtr reader = studio();
    ASSERT_TRUE(output && reader);
    ASSERT_TRUE(output->connectInput(reader, kUSDComponentOutputInputThumbnailScene));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    ASSERT_EQ(eStatusOK, write(output));

    ComponentThumbnail::Scene scene;
    QStringList warnings;
    ASSERT_TRUE(buildScene(output, &scene, &warnings, topPath())) << warnings.join(QLatin1Char('\n')).toStdString();
    ASSERT_TRUE(bool(scene.stage));
    EXPECT_EQ(PXR_NS::TfToken("SphereLight"), scene.stage->GetPrimAtPath(PXR_NS::SdfPath("/lamp")).GetTypeName());
    EXPECT_TRUE(bool(PXR_NS::UsdGeomCamera(scene.stage->GetPrimAtPath(PXR_NS::SdfPath("/thumbCam")))));
    EXPECT_TRUE(scene.stage->GetPrimAtPath(PXR_NS::SdfPath(ComponentThumbnail::kRigPath)).IsValid());
    EXPECT_EQ(std::string("/chair"), scene.stage->GetDefaultPrim().GetPath().GetString());
    const PXR_NS::UsdStageRefPtr top = PXR_NS::UsdStage::Open(topPath().toStdString(), PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(bool(top));
    EXPECT_EQ(PXR_NS::UsdGeomGetStageUpAxis(top), PXR_NS::UsdGeomGetStageUpAxis(scene.stage));

    setString(output, kUSDComponentOutputParamThumbnailCamera, "/thumbCam");
    warnings.clear();
    ASSERT_TRUE(buildScene(output, &scene, &warnings, topPath())) << warnings.join(QLatin1Char('\n')).toStdString();
    EXPECT_EQ(std::string("/thumbCam"), scene.camera.GetString());
}

TEST_F(USDComponentThumbnailTest, AnEmptyAssetHasNothingToFrame)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);

    ASSERT_EQ(eStatusOK, write(output));
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("nothing to frame"))) << text.toStdString();
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    expectLayerFilesWritten();
}

TEST_F(USDComponentThumbnailTest, ABadThumbnailCameraWarns)
{
    NodePtr output = chairOutput(kChairWithBounds);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    setString(output, kUSDComponentOutputParamThumbnailCamera, "/nowhere/cam");

    ASSERT_EQ(eStatusOK, write(output));
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/nowhere/cam"))) << text.toStdString();
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    expectLayerFilesWritten();

    ComponentThumbnail::Scene scene;
    QStringList warnings;
    EXPECT_FALSE(buildScene(output, &scene, &warnings, topPath()));
    EXPECT_TRUE(scene.camera.IsEmpty());
}

namespace {
// Largest |NDC| coordinate over the corners of bounds, and the smallest, so a fit can be checked
// to be inside the padded frame and to touch it.
void
ndcExtent(const PXR_NS::GfRange3d& bounds,
          const PXR_NS::GfFrustum& frustum,
          double* maxExtent,
          double* minDepth)
{
    const PXR_NS::GfMatrix4d viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    *maxExtent = 0.;
    *minDepth = 1e300;
    for (size_t i = 0; i < 8; ++i) {
        const PXR_NS::GfVec3d corner = bounds.GetCorner(i);
        const PXR_NS::GfVec3d ndc = viewProjection.Transform(corner);
        *maxExtent = std::max(*maxExtent, std::max(std::abs(ndc[0]), std::abs(ndc[1])));
        *minDepth = std::min(*minDepth, ndc[2]);
    }
}

void
expectTightFit(const PXR_NS::GfRange3d& bounds,
               ComponentThumbnail::UpAxis upAxis,
               double yaw,
               double pitch,
               double aspect,
               double fov,
               double padding)
{
    PXR_NS::GfFrustum frustum;
    ASSERT_TRUE(ComponentThumbnail::fitFrustum(bounds, upAxis, yaw, pitch, aspect, fov, padding, &frustum));
    double extent = 0.;
    double depth = 0.;
    ndcExtent(bounds, frustum, &extent, &depth);
    EXPECT_LE(extent, 1. - padding + 1e-6);
    EXPECT_GE(extent, 1. - padding - 1e-6);
    EXPECT_GE(depth, -1.);
    EXPECT_LE(depth, 1.);
}
} // anonymous namespace

TEST_F(USDComponentThumbnailTest, WriteThumbnailRewritesOnlyTheThumbnail)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeNone);
    ASSERT_EQ(eStatusOK, write(output));
    ASSERT_FALSE(QFileInfo::exists(thumbnailPath()));
    expectLayerFilesWritten();
    const std::map<QString, FileState> before = layerFileStates();

    const QString source = _dir.filePath(QString::fromUtf8("picture.png"));
    const float colour[4] = { 0.f, 1.f, 0.f, 1.f };
    ASSERT_TRUE(writeImage(source, OIIO::TypeDesc::UINT8, colour));
    setMode(output, USDComponentOutput::eThumbnailModeFile);
    setThumbnailFile(output, source);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    ASSERT_TRUE(outputOf(output)->startThumbnailWrite());
    ASSERT_TRUE(settleThumbnailWrite(output));
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    ASSERT_TRUE(QFileInfo(thumbnailPath()).isFile());

    const std::map<QString, FileState> after = layerFileStates();
    ASSERT_EQ(before.size(), after.size());
    for (const std::pair<const QString, FileState>& entry : before) {
        const std::map<QString, FileState>::const_iterator found = after.find(entry.first);
        ASSERT_TRUE(found != after.end());
        EXPECT_EQ(entry.second.bytes, found->second.bytes) << entry.first.toStdString();
        EXPECT_EQ(entry.second.modified, found->second.modified) << entry.first.toStdString();
    }
}

TEST_F(USDComponentThumbnailTest, WriteThumbnailPressedFromTheKnob)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeNone);
    ASSERT_EQ(eStatusOK, write(output));
    const QString source = _dir.filePath(QString::fromUtf8("picture.png"));
    const float colour[4] = { 1.f, 0.f, 0.f, 1.f };
    ASSERT_TRUE(writeImage(source, OIIO::TypeDesc::UINT8, colour));
    setMode(output, USDComponentOutput::eThumbnailModeFile);
    setThumbnailFile(output, source);

    KnobButton* button = getKnob<KnobButton>(output, kUSDComponentOutputParamWriteThumbnail);
    ASSERT_TRUE(button != NULL);
    EXPECT_EQ(std::string("Write Thumbnail"), button->getLabel());
    button->trigger();
    ASSERT_TRUE(settleThumbnailWrite(output));
    EXPECT_TRUE(QFileInfo(thumbnailPath()).isFile());
}

TEST_F(USDComponentThumbnailTest, WriteThumbnailWithoutTheTopFileIsAnError)
{
    NodePtr output = chairOutput();
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeInput);

    EXPECT_FALSE(outputOf(output)->startThumbnailWrite());
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_EQ((int)eMessageTypeError, type) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("chair.usd"))) << text.toStdString();
    EXPECT_TRUE(settleThumbnailWrite(output));
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
    EXPECT_FALSE(QFileInfo::exists(topPath()));
}

TEST_F(USDComponentThumbnailTest, ASecondWriteThumbnailCancelsTheFirst)
{
    renderUtilityOnCpu(1);
    NodePtr output = chairOutput(kSphereChair);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeNone);
    ASSERT_EQ(eStatusOK, write(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    setResolution(output, 64, 64);

    std::atomic<int> renders(0);
    std::atomic<bool> entered(false);
    std::atomic<bool> release(false);
    holdFirstRender(&renders, &entered, &release);
    ASSERT_TRUE(outputOf(output)->startThumbnailWrite());
    ASSERT_TRUE(waitFor(entered));
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));

    ASSERT_TRUE(outputOf(output)->startThumbnailWrite());
    release = true;
    ASSERT_TRUE(settleThumbnailWrite(output));
    RenderDelegates::setRenderFaultHook(std::function<void()>());

    EXPECT_EQ(2, renders.load());
    int type = 0;
    const QString text = message(output, &type);
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
    EXPECT_TRUE(QFileInfo(thumbnailPath()).isFile());
}

TEST_F(USDComponentThumbnailTest, AKnobChangeCancelsTheWriteThumbnailInFlight)
{
    renderUtilityOnCpu(1);
    NodePtr output = chairOutput(kSphereChair);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeNone);
    ASSERT_EQ(eStatusOK, write(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    setResolution(output, 64, 64);

    std::atomic<int> renders(0);
    std::atomic<bool> entered(false);
    std::atomic<bool> release(false);
    holdFirstRender(&renders, &entered, &release);
    ASSERT_TRUE(outputOf(output)->startThumbnailWrite());
    ASSERT_TRUE(waitFor(entered));

    setThumbnailFrame(output, 2);
    release = true;
    ASSERT_TRUE(settleThumbnailWrite(output));
    RenderDelegates::setRenderFaultHook(std::function<void()>());

    EXPECT_EQ(1, renders.load());
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
}

TEST_F(USDComponentThumbnailTest, ACancelAfterTheLastAbortCheckStartsNoRender)
{
    renderUtilityOnCpu(1);
    NodePtr output = chairOutput(kSphereChair);
    ASSERT_TRUE(bool(output));
    setMode(output, USDComponentOutput::eThumbnailModeNone);
    ASSERT_EQ(eStatusOK, write(output));
    setMode(output, USDComponentOutput::eThumbnailModeAutomatic);
    setResolution(output, 64, 64);

    USDComponentOutput* writer = outputOf(output);
    ASSERT_NE(writer, nullptr);
    std::atomic<int> entered(0);
    std::atomic<int> started(0);
    RenderDelegates::setRenderFaultHook([writer, &entered]() {
        if (entered.fetch_add(1) == 0) {
            writer->cancelThumbnailWrite();
        }
    });
    RenderDelegates::setRenderStartHook([&started]() { started.fetch_add(1); });
    ASSERT_TRUE(writer->startThumbnailWrite());
    ASSERT_TRUE(settleThumbnailWrite(output));
    RenderDelegates::setRenderFaultHook(std::function<void()>());
    RenderDelegates::setRenderStartHook(std::function<void()>());

    EXPECT_EQ(1, entered.load());
    EXPECT_EQ(0, started.load());
    EXPECT_FALSE(QFileInfo::exists(thumbnailPath()));
}

TEST(USDComponentThumbnailCameraTest, UnitCubesFitAtEveryScale)
{
    const double scales[] = { 1e-4, 1., 1e6 };
    for (double scale : scales) {
        const PXR_NS::GfRange3d cube(PXR_NS::GfVec3d(-0.5 * scale), PXR_NS::GfVec3d(0.5 * scale));
        expectTightFit(cube, ComponentThumbnail::eUpAxisY, 35., 25., 4. / 3., 35., 0.1);
        expectTightFit(cube, ComponentThumbnail::eUpAxisZ, -120., 10., 1., 50., 0.);
    }
}

TEST(USDComponentThumbnailCameraTest, OffCentreBoundsFit)
{
    const PXR_NS::GfRange3d bounds(PXR_NS::GfVec3d(1e5, -3e5, 2e5), PXR_NS::GfVec3d(1e5 + 40., -3e5 + 10., 2e5 + 5.));
    expectTightFit(bounds, ComponentThumbnail::eUpAxisY, 200., -30., 16. / 9., 40., 0.05);
}

TEST(USDComponentThumbnailCameraTest, ARodFitsInBothUpAxes)
{
    const PXR_NS::GfRange3d rod(PXR_NS::GfVec3d(-50., -0.5, -0.5), PXR_NS::GfVec3d(50., 0.5, 0.5));
    expectTightFit(rod, ComponentThumbnail::eUpAxisY, 30., 20., 1.5, 35., 0.08);
    expectTightFit(rod, ComponentThumbnail::eUpAxisZ, 30., 20., 1.5, 35., 0.08);
    expectTightFit(rod, ComponentThumbnail::eUpAxisY, 90., 0., 0.5, 35., 0.08);
}

TEST(USDComponentThumbnailCameraTest, APlanarCardFits)
{
    const PXR_NS::GfRange3d card(PXR_NS::GfVec3d(-2., 0., -1.), PXR_NS::GfVec3d(2., 0., 1.));
    expectTightFit(card, ComponentThumbnail::eUpAxisY, 0., 90., 1., 35., 0.1);
    expectTightFit(card, ComponentThumbnail::eUpAxisY, 45., 30., 2., 35., 0.1);
}

TEST(USDComponentThumbnailCameraTest, EmptyAndZeroExtentBoundsAreRejected)
{
    PXR_NS::GfFrustum frustum;
    EXPECT_FALSE(ComponentThumbnail::fitFrustum(PXR_NS::GfRange3d(), ComponentThumbnail::eUpAxisY, 0., 0., 1., 35., 0., &frustum));
    const PXR_NS::GfRange3d point(PXR_NS::GfVec3d(3., 4., 5.), PXR_NS::GfVec3d(3., 4., 5.));
    EXPECT_FALSE(ComponentThumbnail::fitFrustum(point, ComponentThumbnail::eUpAxisZ, 0., 0., 1., 35., 0., &frustum));
}
