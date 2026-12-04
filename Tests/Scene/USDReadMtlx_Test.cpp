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

#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>

#include "Global/Macros.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <list>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kMtlxFile = NATRON_TESTS_FIXTURES_DIR "/mtlx/surface.mtlx";
const char* const kReferencingScene = NATRON_TESTS_FIXTURES_DIR "/mtlx/surface-ref.usda";
const char* const kMaterialPath = "/MaterialX/Materials/OpenPbr";
const char* const kRenderCamera = "/World/Cam";
const int kWidth = 64;
const int kHeight = 36;

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] USDReadMtlx: " << error << std::endl;

    return true;
}

bool
writeFileLater(const std::string& path,
               const std::string& content,
               int secondsAhead)
{
    {
        QFile f(QString::fromStdString(path));

        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return false;
        }
        f.write(content.c_str(), (qint64)content.size());
    }
    // A layer reloads only when its file's modification time moved.
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(secondsAhead), ec);

    return !ec;
}

std::string
materialWithBaseColor(const char* color)
{
    return std::string("<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n"
                       "  <open_pbr_surface name=\"Surface\" type=\"surfaceshader\">\n"
                       "    <input name=\"base_color\" type=\"color3\" value=\"")
        + color + "\" />\n"
                  "  </open_pbr_surface>\n"
                  "  <surfacematerial name=\"OpenPbr\" type=\"material\">\n"
                  "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
                  "  </surfacematerial>\n</materialx>\n";
}
} // anonymous namespace

class USDReadMtlxTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr createReader(const char* path)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));

        if (!reader) {
            return reader;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        if (!file) {
            return NodePtr();
        }
        file->setValue(std::string(path));

        return reader;
    }

    // The USDRender over a reader of path, framing kRenderCamera at kWidth x kHeight.
    NodePtr createRenderOf(const char* path)
    {
        NodePtr reader = createReader(path);
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));

        if (!reader || !settings || !render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return NodePtr();
        }
        connectNodes(reader, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kRenderCamera, kWidth, kHeight)) {
            return NodePtr();
        }

        return render;
    }

    // Whether the stage read from path holds a material at materialPath with a MaterialX surface.
    void expectMaterialWithSurface(const char* path,
                                   const char* materialPath)
    {
        NodePtr reader = createReader(path);

        ASSERT_TRUE(bool(reader));
        ScenePayload payload;
        std::string error;
        // A file with no authored meters per unit raises the unit-mismatch message against the test
        // project, so the persistent message says nothing about this read.
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;

        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage));

        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(materialPath));
        ASSERT_TRUE(prim.IsValid()) << materialPath;
        PXR_NS::UsdShadeMaterial material(prim);
        ASSERT_TRUE(bool(material)) << materialPath << " is not a Material";
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource(PXR_NS::TfToken("mtlx"));
        EXPECT_TRUE(bool(surface)) << materialPath << " has no mtlx surface";
    }

    // Renders the planes of render and expects the sphere in view and no error.
    void expectSphereRenders(const NodePtr& render)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        layers.push_back(ImageLayerDesc("primId", std::vector<std::string>(1, "id")));
        std::vector<RenderedPlane> planes;
        std::string error;

        ASSERT_TRUE(renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error)) << error;
        EXPECT_FALSE(render->hasPersistentMessage());
        ASSERT_EQ(2u, planes.size());
        std::size_t covered = 0;
        for (float id : planes[1].pixels) {
            covered += (id != 0.f) ? 1 : 0;
        }
        EXPECT_GT(covered, 50u);
    }
};

TEST_F(USDReadMtlxTest, OpeningAMtlxFileListsItsMaterialsUnderMaterialX)
{
    expectMaterialWithSurface(kMtlxFile, kMaterialPath);
}

TEST_F(USDReadMtlxTest, AUsdFileReferencingAMtlxFileComposesItsMaterial)
{
    expectMaterialWithSurface(kReferencingScene, kMaterialPath);
}

TEST_F(USDReadMtlxTest, StormRendersASphereBoundToTheReferencedMaterial)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr render = createRenderOf(kReferencingScene);

    ASSERT_TRUE(bool(render));
    expectSphereRenders(render);
}

TEST_F(USDReadMtlxTest, ReloadReadsTheRewrittenMtlxFileUnderAReference)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string mtlx = dir.filePath(QString::fromUtf8("material.mtlx")).toStdString();
    const std::string scene = dir.filePath(QString::fromUtf8("scene.usda")).toStdString();
    ASSERT_TRUE(writeFileLater(mtlx, materialWithBaseColor("1, 0, 0"), 1));
    ASSERT_TRUE(writeFileLater(scene, "#usda 1.0\n\ndef Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n", 1));
    NodePtr reader = createReader(scene.c_str());
    ASSERT_TRUE(bool(reader));

    const auto baseColor = [&reader](PXR_NS::GfVec3f* color) {
        ScenePayload payload;
        std::string error;
        if (reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error) != EffectInstance::eRenderRoIRetCodeOk) {
            ADD_FAILURE() << error;

            return false;
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        if (!lease.isValid() || !lease.getStage()) {
            ADD_FAILURE() << error;

            return false;
        }
        PXR_NS::UsdShadeMaterial material(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath(kMaterialPath)));
        const PXR_NS::UsdShadeShader surface = material ? material.ComputeSurfaceSource(PXR_NS::TfToken("mtlx")) : PXR_NS::UsdShadeShader();
        const PXR_NS::UsdShadeInput input = surface ? surface.GetInput(PXR_NS::TfToken("base_color")) : PXR_NS::UsdShadeInput();

        return bool(input) && input.Get(color);
    };

    PXR_NS::GfVec3f before(0.f);
    ASSERT_TRUE(baseColor(&before));
    EXPECT_FLOAT_EQ(1.f, before[0]);
    EXPECT_FLOAT_EQ(0.f, before[2]);

    ASSERT_TRUE(writeFileLater(mtlx, materialWithBaseColor("0, 0, 1"), 5));
    KnobButton* reload = dynamic_cast<KnobButton*>(reader->getKnobByName(kUSDReadParamReload).get());
    ASSERT_TRUE(reload != NULL);
    reload->trigger();

    PXR_NS::GfVec3f after(0.f);
    ASSERT_TRUE(baseColor(&after));
    EXPECT_FLOAT_EQ(0.f, after[0]);
    EXPECT_FLOAT_EQ(1.f, after[2]);
}
