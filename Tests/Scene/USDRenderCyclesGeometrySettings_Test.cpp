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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <list>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "GeometrySettingsRenderTestUtils.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderGeometrySettings.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING
using namespace GeometrySettingsRenderTestUtils;

namespace {
const int kSamples = 4;
// Caustics through a glass ball converge on a small patch, which a few samples leave too noisy to
// measure.
const int kCausticSamples = 16;
const char* const kShadowCatcherAov = "cycles:shadow_catcher";

const char* const kShellFixture = NATRON_TESTS_FIXTURES_DIR "/scene-geometry-settings-shell.usda";
const char* const kShell = "/World/Shell";
const char* const kCard = "/World/Card";

// A difference two renders of one scene with the same seed stay well under.
const double kChangedMean = 0.01;

struct Frame {
    std::vector<float> rgba;
    std::string message;
};
} // anon namespace

class USDRenderCyclesGeometrySettingsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        useSamples(kSamples);
    }

    virtual void TearDown() OVERRIDE
    {
        _read.reset();
        _geometry[0].reset();
        _geometry[1].reset();
        _render.reset();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }

    static void useSamples(int samples)
    {
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(samples);
        settings["cycles:integrator:use_denoise"] = PXR_NS::VtValue(false);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    }

    // Writes the layer to a path of its own, as the layer registry hands back a layer still open
    // under the same path with its old contents; false after a gtest failure.
    bool write(const std::string& text,
               std::string* path)
    {
        if (!_dir.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        *path = (_dir.path() + QString::fromUtf8("/layer") + QString::number(_files++) + QString::fromUtf8(".usda")).toStdString();
        std::ofstream out(path->c_str());
        out << text;
        if (!out) {
            ADD_FAILURE() << "cannot write " << *path;

            return false;
        }
        out.close();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(*path);
        if (!stage || !stage->GetPrimAtPath(PXR_NS::SdfPath(_probe))) {
            ADD_FAILURE() << *path << " does not compose over the fixture:\n"
                          << text;

            return false;
        }

        return true;
    }

    // USDRead -> USDRenderGeometrySettings -> USDRenderGeometrySettings -> USDRenderSettings ->
    // USDRender with Cycles; false after a gtest failure.
    bool makeGraph()
    {
        _read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        _geometry[0] = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS));
        _geometry[1] = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!_read || !_geometry[0] || !_geometry[1] || !settings || !_render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
        if (!renderer) {
            ADD_FAILURE() << "USDRender lacks the Renderer knob";

            return false;
        }
        const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
        bool found = false;
        for (std::size_t i = 0; i < entries.size() && !found; ++i) {
            if (entries[i].id == kRenderDelegateCyclesId) {
                renderer->setValue((int)i);
                found = true;
            }
        }
        if (!found) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

            return false;
        }
        connectNodes(_read, _geometry[0], 0, true);
        connectNodes(_geometry[0], _geometry[1], 0, true);
        connectNodes(_geometry[1], settings, 0, true);
        connectNodes(settings, _render, 0, true);

        return RenderSettingsTestUtils::configure(settings, kCamera, kWidth, kHeight);
    }

    // Points the graph at a layer over the fixture with world inside /World, the first settings node
    // authoring edits[0] and the second edits[1], each nothing when there are fewer edits. False
    // after a gtest failure.
    bool setScene(const std::string& world,
                  const std::vector<Edit>& edits)
    {
        std::string path;
        if (!write(layerText(world, _fixture), &path)) {
            return false;
        }
        if (!_render && !makeGraph()) {
            return false;
        }
        if (edits.size() > 2) {
            ADD_FAILURE() << "the graph has two settings nodes, not " << edits.size();

            return false;
        }
        for (std::size_t i = 0; i < 2; ++i) {
            if (!applyEdit(_geometry[i], (i < edits.size()) ? &edits[i] : nullptr)) {
                return false;
            }
        }
        KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kUSDReadParamFile).get());
        if (!file) {
            ADD_FAILURE() << "USDRead lacks the file knob";

            return false;
        }
        file->setValue(path);

        return true;
    }

    // Renders the beauty of the scene setScene() makes on a new Cycles engine; false after a gtest
    // failure.
    bool render(const std::string& world,
                const std::vector<Edit>& edits,
                Frame* out)
    {
        if (!setScene(world, edits)) {
            return false;
        }
        HydraRender::releaseAllCpuEngines();

        CyclesTestUtils::CodingErrors errors;
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(_render, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error, true /*byPassCache*/)) {
            ADD_FAILURE() << "renderRoI failed: " << error;

            return false;
        }
        if (planes.size() != 1 || planes[0].pixels.size() != (std::size_t)kWidth * (std::size_t)kHeight * 4) {
            ADD_FAILURE() << "the render is not one RGBA plane of the format";

            return false;
        }
        out->rgba = planes[0].pixels;
        QString message;
        int type = (int)eMessageTypeInfo;
        _render->getPersistentMessage(&message, &type, false);
        out->message = (_render->hasPersistentMessage() && type != (int)eMessageTypeInfo) ? message.toStdString() : std::string();
        EXPECT_TRUE(errors.text().empty()) << errors.text();

        return true;
    }

    // Renders the scene setScene() makes, as the last settings node gives it, straight through
    // HydraRender for the colour and the shadow catcher pass, which USDRender would only hand out as
    // a layer of a render product. False after a gtest failure.
    bool renderShadowCatcher(const std::string& world,
                             const std::vector<Edit>& edits,
                             std::vector<float>* rgba,
                             std::vector<float>* catcher)
    {
        if (!setScene(world, edits)) {
            return false;
        }
        HydraRender::releaseAllCpuEngines();
        static const int owner = 0;
        HydraRender::Request request;
        std::string error;
        if (_geometry[1]->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &request.scene, &error) != EffectInstance::eRenderRoIRetCodeOk) {
            ADD_FAILURE() << error;

            return false;
        }
        {
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(request.scene, SceneLoadSet::everything(), &error);
            if (!lease.getStage()) {
                ADD_FAILURE() << error;

                return false;
            }
            request.time = PXR_NS::UsdTimeCode(1.);
            if (!HydraRender::cameraFrustum(lease.getStage(), PXR_NS::SdfPath(kCamera), request.time, (double)kWidth / (double)kHeight, HydraRender::eFitModeFill, &request.frustum, &error)) {
                ADD_FAILURE() << error;

                return false;
            }
        }
        request.owner = &owner;
        request.width = kWidth;
        request.height = kHeight;
        request.renderer = kRenderDelegateCyclesId;
        HydraRender::Aov aov;
        aov.name = PXR_NS::TfToken(kShadowCatcherAov);
        request.aovs.push_back(aov);

        HydraRender::Result result;
        const bool rendered = HydraRender::render(request, &result, &error);
        HydraRender::release(&owner);
        if (!rendered) {
            ADD_FAILURE() << error;

            return false;
        }
        EXPECT_TRUE(result.rejectedAovs.empty()) << "Cycles rejected " << kShadowCatcherAov;
        if (result.rgba.size() != (std::size_t)kWidth * (std::size_t)kHeight * 4) {
            ADD_FAILURE() << "rendered " << result.rgba.size() << " colour values";

            return false;
        }
        *rgba = result.rgba;
        for (const HydraRender::AovPlane& plane : result.aovs) {
            if ((plane.name.GetString() == kShadowCatcherAov) && (plane.channels == 3) && (plane.pixels.size() == (std::size_t)kWidth * (std::size_t)kHeight * 3)) {
                *catcher = plane.pixels;

                return true;
            }
        }
        ADD_FAILURE() << "Cycles rendered no 3-channel " << kShadowCatcherAov;

        return false;
    }

    const char* _fixture = kFixture;
    // A prim of the fixture, which a layer that composes over it has.
    const char* _probe = kGround;
    NodePtr _read;
    NodePtr _geometry[2];
    NodePtr _render;
    QTemporaryDir _dir;
    int _files = 0;
};

TEST_F(USDRenderCyclesGeometrySettingsTest, CameraVisibilityOffHidesTheBallButKeepsItsShadow)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    Region ball, shadow, open;
    ASSERT_TRUE(ballRegion(&ball));
    ASSERT_TRUE(shadowRegion(&shadow));
    ASSERT_TRUE(openGroundRegion(&open));

    Frame reference;
    Frame hidden;
    ASSERT_TRUE(render(std::string(), {}, &reference));
    ASSERT_TRUE(render(std::string(), { Edit { kBall, "camera", 0. } }, &hidden));
    EXPECT_TRUE(reference.message.empty()) << reference.message;
    EXPECT_TRUE(hidden.message.empty()) << hidden.message;

    const double lit = regionMean(reference.rgba, open);
    std::cout << "[   INFO   ] ball " << ball << ": green " << regionGreen(reference.rgba, ball) << " seen, " << regionGreen(hidden.rgba, ball)
              << " hidden; shadow " << shadow << ": mean " << regionMean(reference.rgba, shadow) << " seen, " << regionMean(hidden.rgba, shadow)
              << " hidden; open ground " << lit << std::endl;
    // The red ball gives way to the grey ground behind it.
    EXPECT_GT(regionDifference(reference.rgba, hidden.rgba, ball), 5. * kChangedMean);
    EXPECT_GT(regionGreen(hidden.rgba, ball), 2. * regionGreen(reference.rgba, ball));
    EXPECT_LT(regionMean(reference.rgba, shadow), 0.6 * lit) << "the ball casts no shadow to keep";
    EXPECT_LT(regionMean(hidden.rgba, shadow), 0.6 * lit);
    EXPECT_NEAR(regionMean(reference.rgba, shadow), regionMean(hidden.rgba, shadow), 0.15 * lit);
}

// The camera sees the card through the open side of the shell, with only the shell's top face
// between it and the light.
TEST_F(USDRenderCyclesGeometrySettingsTest, AShellHiddenFromTheCameraStillShadowsWhatItEncloses)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    _fixture = kShellFixture;
    _probe = kCard;
    // The card faces the camera along the optical axis, filling about 60 pixels around the centre.
    Region card;
    card.x0 = kWidth / 2 - 20;
    card.x1 = kWidth / 2 + 19;
    card.y0 = kHeight / 2 - 20;
    card.y1 = kHeight / 2 + 19;

    const std::string removeShell = "    over \"Shell\" (\n        active = false\n    )\n    {\n    }\n";
    Frame shadowing;
    Frame unshadowed;
    Frame removed;
    ASSERT_TRUE(render(std::string(), { Edit { kShell, "camera", 0. } }, &shadowing));
    ASSERT_TRUE(render(std::string(), { Edit { kShell, "camera", 0. }, Edit { kShell, "shadow", 0. } }, &unshadowed));
    ASSERT_TRUE(render(removeShell, {}, &removed));

    const double dark = regionMean(shadowing.rgba, card);
    const double lit = regionMean(unshadowed.rgba, card);
    const double open = regionMean(removed.rgba, card);
    std::cout << "[   INFO   ] card " << card << ": mean " << dark << " under the hidden shell, " << lit << " with its shadow off, " << open
              << " with no shell" << std::endl;
    EXPECT_GT(open, 5. * kChangedMean) << "the key light does not reach the bare card";
    EXPECT_LT(dark, 0.5 * lit);
    EXPECT_LT(dark, 0.5 * open);
    EXPECT_NEAR(lit, open, 0.2 * open);
}

TEST_F(USDRenderCyclesGeometrySettingsTest, ShadowVisibilityOffRemovesTheShadow)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    Region shadow;
    ASSERT_TRUE(shadowRegion(&shadow));

    Frame reference;
    Frame unshadowed;
    ASSERT_TRUE(render(std::string(), {}, &reference));
    ASSERT_TRUE(render(std::string(), { Edit { kBall, "shadow", 0. } }, &unshadowed));
    EXPECT_TRUE(unshadowed.message.empty()) << unshadowed.message;

    const double before = regionMean(reference.rgba, shadow);
    const double after = regionMean(unshadowed.rgba, shadow);
    std::cout << "[   INFO   ] shadow " << shadow << ": mean " << before << " casting, " << after << " not" << std::endl;
    EXPECT_GT(regionDifference(reference.rgba, unshadowed.rgba, shadow), kChangedMean);
    EXPECT_GT(after, 1.5 * before);
}

TEST_F(USDRenderCyclesGeometrySettingsTest, HoldoutMakesTheBallTransparent)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    Region ball, open;
    ASSERT_TRUE(ballRegion(&ball));
    ASSERT_TRUE(openGroundRegion(&open));

    Frame reference;
    Frame held;
    ASSERT_TRUE(render(std::string(), {}, &reference));
    ASSERT_TRUE(render(std::string(), { Edit { kBall, kUSDRenderGeometrySettingsParamHoldout, 1. } }, &held));
    EXPECT_TRUE(held.message.empty()) << held.message;

    std::cout << "[   INFO   ] ball " << ball << ": alpha " << regionAlpha(reference.rgba, ball) << " without holdout, " << regionAlpha(held.rgba, ball)
              << " with" << std::endl;
    EXPECT_GT(regionAlpha(reference.rgba, ball), 0.95);
    EXPECT_LT(regionAlpha(held.rgba, ball), 0.05);
    EXPECT_GT(regionAlpha(held.rgba, open), 0.95) << "the holdout reached the ground";
}

// A held-out gprim with no material keeps the look Cycles gives it without one, so the ground in
// front of it gets the same bounce light as before; turning its diffuse visibility off shows that the
// ground does get bounce light from it.
TEST_F(USDRenderCyclesGeometrySettingsTest, HoldoutKeepsTheBounceOfAnUnboundPrim)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string bare = "    def Sphere \"Bare\"\n    {\n        double radius = 1\n"
                             "        double3 xformOp:translate = (-3, 1, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n";
    Region sphere, front;
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(-3.4, 0.6, -0.4), PXR_NS::GfVec3d(-2.6, 1.4, 0.4), &sphere));
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(-3.8, 0., 1.05), PXR_NS::GfVec3d(-2.2, 0.01, 1.7), &front));

    Frame reference;
    Frame held;
    Frame unbounced;
    ASSERT_TRUE(render(bare, {}, &reference));
    ASSERT_TRUE(render(bare, { Edit { "/World/Bare", kUSDRenderGeometrySettingsParamHoldout, 1. } }, &held));
    ASSERT_TRUE(render(bare, { Edit { "/World/Bare", "diffuse", 0. } }, &unbounced));
    EXPECT_TRUE(held.message.empty()) << held.message;

    const double heldChange = regionDifference(reference.rgba, held.rgba, front);
    const double bounce = regionDifference(reference.rgba, unbounced.rgba, front);
    std::cout << "[   INFO   ] front ground " << front << ": change " << heldChange << " held out, " << bounce
              << " without its bounce; sphere " << sphere << ": alpha " << regionAlpha(held.rgba, sphere) << " held out" << std::endl;
    EXPECT_LT(regionAlpha(held.rgba, sphere), 0.05);
    EXPECT_GE(heldChange, 0.);
    EXPECT_LT(heldChange, kChangedMean);
    EXPECT_GT(bounce, heldChange);
}

// Once the scene has a catcher, the colour is Cycles' shadow catcher matte, in which the catcher is
// transparent; the shadow it caught is in the shadow catcher pass, which is 1 where nothing shadows it.
TEST_F(USDRenderCyclesGeometrySettingsTest, AShadowCatcherGroundIsTransparentAndCatchesTheShadow)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::vector<std::string>& published = CyclesAovs::support().publishedAovs;
    ASSERT_NE(published.end(), std::find(published.begin(), published.end(), kShadowCatcherAov)) << "hdCycles does not publish " << kShadowCatcherAov;
    Region ball, shadow, open;
    ASSERT_TRUE(ballRegion(&ball));
    ASSERT_TRUE(shadowRegion(&shadow));
    ASSERT_TRUE(openGroundRegion(&open));

    std::vector<float> reference, referencePass;
    std::vector<float> caught, caughtPass;
    ASSERT_TRUE(renderShadowCatcher(std::string(), {}, &reference, &referencePass));
    ASSERT_TRUE(renderShadowCatcher(std::string(), { Edit { kGround, "shadowCatcher", 1. } }, &caught, &caughtPass));

    const double underBall = regionChannelMean(caughtPass, 3, shadow, 0, 2);
    const double inTheOpen = regionChannelMean(caughtPass, 3, open, 0, 2);
    std::cout << "[   INFO   ] open ground " << open << ": alpha " << regionAlpha(reference, open) << " plain, " << regionAlpha(caught, open)
              << " catching; shadow catcher pass " << underBall << " in the shadow " << shadow << ", " << inTheOpen << " in the open" << std::endl;
    EXPECT_GT(regionAlpha(reference, open), 0.95);
    EXPECT_LT(regionAlpha(caught, open), 0.05);
    EXPECT_GT(regionAlpha(caught, ball), 0.9) << "the ball is not a catcher and stays opaque";
    EXPECT_LT(underBall, 0.6);
    EXPECT_NEAR(1., inTheOpen, 0.1);
}

// With caster and receiver set, only a light with caustics on lights the ground through the glass
// ball; with it off the ground under the ball stays in the ball's shadow.
TEST_F(USDRenderCyclesGeometrySettingsTest, ACausticsLightFocusesThroughTheCasterOntoTheReceiver)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    useSamples(kCausticSamples);
    Region focus;
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(0.9, 0., -0.4), PXR_NS::GfVec3d(1.7, 0.01, 0.4), &focus));

    const std::string glass = "    over \"Ball\"\n    {\n        rel material:binding = </World/Materials/Glass>\n    }\n";
    const std::string causticLight = std::string("    over \"Key\"\n    {\n        bool ") + kUSDLightCyclesUseCausticsAttribute + " = 1\n    }\n";
    const std::vector<Edit> casterAndReceiver = { Edit { kBall, "causticsCaster", 1. }, Edit { kGround, "causticsReceiver", 1. } };

    Frame without;
    Frame with;
    ASSERT_TRUE(render(glass, casterAndReceiver, &without));
    ASSERT_TRUE(render(glass + causticLight, casterAndReceiver, &with));
    EXPECT_TRUE(without.message.empty()) << without.message;
    EXPECT_TRUE(with.message.empty()) << with.message;

    const double changed = regionDifference(without.rgba, with.rgba, focus);
    std::cout << "[   INFO   ] focus " << focus << ": mean " << regionMean(without.rgba, focus) << " light caustics off, " << regionMean(with.rgba, focus)
              << " on, difference " << changed << std::endl;
    EXPECT_GT(changed, kChangedMean);
}

// Through an open shutter the moving ball smears along x; with its motion blur off it renders where
// it is at the frame, as a ball that does not move does.
TEST_F(USDRenderCyclesGeometrySettingsTest, MotionBlurOffRendersAMovingBallSharp)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    Region band;
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(-1.5, 0.5, -0.3), PXR_NS::GfVec3d(1.5, 1.5, 0.3), &band));

    const std::string shutter = "    over \"Cam\"\n    {\n        double shutter:open = -0.25\n        double shutter:close = 0.25\n    }\n";
    const std::string moving = "    over \"Ball\"\n    {\n        double3 xformOp:translate.timeSamples = { 0: (-1, 1, 0), 2: (1, 1, 0) }\n    }\n";

    Frame blurred;
    Frame sharp;
    Frame still;
    ASSERT_TRUE(render(shutter + moving, {}, &blurred));
    ASSERT_TRUE(render(shutter + moving, { Edit { kBall, "motionBlur", 0. } }, &sharp));
    ASSERT_TRUE(render(shutter, {}, &still));
    EXPECT_TRUE(sharp.message.empty()) << sharp.message;

    const double blur = regionDifference(blurred.rgba, sharp.rgba, band);
    const double fromStill = regionDifference(still.rgba, sharp.rgba, band);
    std::cout << "[   INFO   ] band " << band << ": blurred vs blur off " << blur << ", still vs blur off " << fromStill << std::endl;
    EXPECT_GT(blur, kChangedMean);
    EXPECT_LT(fromStill, 0.5 * blur);
}
