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

#ifndef NATRON_TESTS_SCENE_MOONRAYSHADERTESTUTILS_H
#define NATRON_TESTS_SCENE_MOONRAYSHADERTESTUTILS_H

// Include after Python.h and UsdIncludes.h, as the tests that use it do.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/vt/value.h>

#include "BaseTest.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Scene/ShaderBuilderTestUtils.h"
#include "Tests/TestWatchdog.h"

#include "Engine/AppManager.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace MoonRayShaderTestUtils {
// A tilted grid of 48 x 48 quads, 4 x 4 units, with st running 0..1 along x and y, seen from /Cam
// at (0, 0, 10) under a distant light and a dim dome; the grid spans pixels 8..40 across a 48
// pixel frame.
const char* const kPlaneFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-shaders.usda";
const char* const kPlane = "/World/Plane";
// A closed 3 x 3 x 3 box at the origin, turned to show three faces, under the same camera and lights.
const char* const kBoxFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-shaders-box.usda";
const char* const kBox = "/World/Box";
const char* const kCamera = "/World/Cam";
const char* const kMaterialPath = "/Looks/Shader";
const int kSize = 48;
const int kSamples = 4;

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_MOONRAY=1 turns that skip into a failure.
inline bool
moonRayOrSkip()
{
    if (PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("hd_moonray")) {
        return true;
    }
    const char* reason = "OpenUSD has no hd_moonray plug-in registered; this build image predates the "
                         "MoonRay render delegate (tools/ci/local/build-moonray.sh), or the CPU lacks AVX2";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

// Renders with samples pixel samples, so that a render is quick and repeats exactly.
inline std::map<std::string, PXR_NS::VtValue>
pixelSamples(int samples)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(samples);

    return settings;
}

// Every TfWarning issued while it lives, from any thread: the delegate warns from render threads.
class DelegateWarnings
    : public PXR_NS::TfDiagnosticMgr::Delegate {
public:
    DelegateWarnings() { PXR_NS::TfDiagnosticMgr::GetInstance().AddDelegate(this); }

    ~DelegateWarnings() override { PXR_NS::TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }

    void IssueError(const PXR_NS::TfError&) override { }

    void IssueFatalError(const PXR_NS::TfCallContext&,
                         const std::string&) override { }

    void IssueStatus(const PXR_NS::TfStatus&) override { }

    void IssueWarning(const PXR_NS::TfWarning& warning) override
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _messages.push_back(warning.GetCommentary());
    }

    std::vector<std::string> messages()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _messages;
    }

private:
    std::mutex _mutex;
    std::vector<std::string> _messages;
};

struct MoonRayRender {
    RenderedPlane rgba;
    // The USDRender node's warning or error after the render, empty when it has none.
    std::string warning;
    std::vector<std::string> delegateWarnings;
};

inline const float*
pixelAt(const MoonRayRender& render,
        int x,
        int y)
{
    return &render.rgba.pixels[((std::size_t)y * (std::size_t)kSize + (std::size_t)x) * 4];
}

// The mean absolute difference of every channel of every pixel of a and b.
inline double
meanDifference(const MoonRayRender& a,
               const MoonRayRender& b)
{
    if (a.rgba.pixels.size() != b.rgba.pixels.size() || a.rgba.pixels.empty()) {
        return -1.;
    }
    double sum = 0.;
    for (std::size_t i = 0; i < a.rgba.pixels.size(); ++i) {
        sum += std::fabs(a.rgba.pixels[i] - b.rgba.pixels[i]);
    }

    return sum / (double)a.rgba.pixels.size();
}

/*
 * A USDMaterialBuilder's material assigned to one prim of a fixture and rendered by MoonRay:
 * USDRead -> USDAssignMaterial (material from the builder) -> USDRenderSettings -> USDRender.
 */
class MoonRayShaderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("setup");
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(kSamples));
        TestWatchdog::setPhase("test body");
    }

    virtual void TearDown() OVERRIDE
    {
        _output.reset();
        _read.reset();
        _graph.reset();
        _builder.reset();
        _render.reset();
        _watchdog.start();
        TestWatchdog::setPhase("teardown");
        getApp()->getProject()->reset(false, true);
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::setRenderStatsForTests(kMoonRayRendererId, PXR_NS::VtDictionary());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
        _watchdog.stop();
    }

    // Builds the graph that renders the builder's material on prim of fixture; false after a gtest
    // failure.
    bool buildGraph(const char* fixture,
                    const char* prim)
    {
        _read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        const NodePtr read = _read;
        NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        EXPECT_TRUE(read && assign && settings && _render && _builder && _graph && _output);
        if (!read || !assign || !settings || !_render || !_builder || !_graph || !_output) {
            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
        KnobStringBase* primPath = dynamic_cast<KnobStringBase*>(_builder->getKnobByName(kSceneParamPrimPath).get());
        KnobStringBase* pattern = dynamic_cast<KnobStringBase*>(assign->getKnobByName(kUSDAssignMaterialParamPrimPattern).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
        EXPECT_TRUE(file && primPath && pattern && renderer);
        if (!file || !primPath || !pattern || !renderer) {
            return false;
        }
        file->setValue(std::string(fixture));
        primPath->setValue(std::string(kMaterialPath));
        pattern->setValue(std::string(prim));
        if (!selectEntry(renderer, kMoonRayRendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kMoonRayRendererId;

            return false;
        }
        EXPECT_TRUE(assign->connectInput(read, kUSDAssignMaterialInputScene));
        EXPECT_TRUE(assign->connectInput(_builder, kUSDAssignMaterialInputMaterial));
        connectNodes(assign, settings, 0, true);
        connectNodes(settings, _render, 0, true);

        return RenderSettingsTestUtils::configure(settings, kCamera, _size, _size);
    }

    NodePtr shader(const std::string& id)
    {
        NodePtr node = createShaderNode(getApp(), id, _graph);
        EXPECT_TRUE(bool(node)) << "no shader node " << id;

        return node;
    }

    // Connects output of upstream to port of downstream, showing the port first.
    static bool connect(const NodePtr& upstream,
                        const std::string& output,
                        const NodePtr& downstream,
                        const std::string& port)
    {
        NetworkNode* network = shaderEffect(downstream);
        if (!network || !upstream) {
            ADD_FAILURE() << "no shader node to connect " << port << " of";

            return false;
        }
        const std::vector<std::string> ports = network->getPorts();
        if (std::find(ports.begin(), ports.end(), port) == ports.end()) {
            EXPECT_TRUE(network->showPort(port)) << downstream->getPluginID() << " has no port " << port;
        }
        const bool connected = connectShaderPort(upstream, downstream, port, output);
        EXPECT_TRUE(connected) << upstream->getPluginID() << "." << output << " does not connect to " << downstream->getPluginID() << "." << port;

        return connected;
    }

    bool connectTerminal(const NodePtr& upstream,
                         const std::string& output,
                         const std::string& terminal)
    {
        return connect(upstream, output, _output, terminal);
    }

    // Disconnects the terminal of the Output node; false after a gtest failure.
    bool disconnectTerminal(const std::string& terminal)
    {
        const std::vector<std::string> ports = shaderEffect(_output)->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), terminal);
        if (it == ports.end()) {
            ADD_FAILURE() << "the Output node has no terminal " << terminal;

            return false;
        }
        const int input = (int)(it - ports.begin());
        const bool disconnected = (_output->disconnectInput(input) == input);
        EXPECT_TRUE(disconnected) << terminal << " was not connected";

        return disconnected;
    }

    // Sets the knob of attribute to values, one per dimension.
    static bool set(const NodePtr& node,
                    const std::string& attribute,
                    const std::vector<double>& values)
    {
        NetworkNode* network = shaderEffect(node);
        const KnobIPtr knob = network ? network->getAttributeKnob(attribute) : KnobIPtr();
        if (!knob) {
            ADD_FAILURE() << (node ? node->getPluginID() : std::string("no node")) << " has no knob for " << attribute;

            return false;
        }
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (KnobDoubleBase* d = dynamic_cast<KnobDoubleBase*>(knob.get())) {
                d->setValue(values[i], ViewSpec::all(), (int)i);
            } else if (KnobIntBase* n = dynamic_cast<KnobIntBase*>(knob.get())) {
                n->setValue((int)values[i], ViewSpec::all(), (int)i);
            } else if (KnobBoolBase* b = dynamic_cast<KnobBoolBase*>(knob.get())) {
                b->setValue(values[i] != 0., ViewSpec::all(), (int)i);
            } else {
                ADD_FAILURE() << attribute << " of " << node->getPluginID() << " is not a number knob";

                return false;
            }
        }

        return true;
    }

    // Sets the menu knob of attribute to the entry of id text, or the file or string one to text.
    static bool setText(const NodePtr& node,
                        const std::string& attribute,
                        const std::string& text)
    {
        NetworkNode* network = shaderEffect(node);
        const KnobIPtr knob = network ? network->getAttributeKnob(attribute) : KnobIPtr();
        if (KnobChoice* choice = dynamic_cast<KnobChoice*>(knob.get())) {
            (void)choice->setValueFromID(text, 0);
            EXPECT_EQ(text, choice->getActiveEntry().id) << attribute << " has no entry " << text;

            return choice->getActiveEntry().id == text;
        }
        if (KnobStringBase* string = dynamic_cast<KnobStringBase*>(knob.get())) {
            string->setValue(text);

            return true;
        }
        ADD_FAILURE() << (node ? node->getPluginID() : std::string("no node")) << " has no text or menu knob for " << attribute;

        return false;
    }

    // Renders the RGBA of the USDRender node; false after a gtest failure, or with *failure set
    // instead when failure is given. The render runs off the main thread, as renders do outside the
    // tests: LiveTextureStore renders no natron:// texture on the main thread, so a plate would show
    // the missing-texture colour. clearAllCaches() belongs to the main thread, so the caches are
    // emptied here on both sides of a render through them.
    bool render(MoonRayRender* out,
                std::string* failure = nullptr,
                double frame = 1.)
    {
        DelegateWarnings warnings;
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        bool rendered = false;
        appPTR->clearAllCaches();
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(_render, frame, ViewIdx(0), 0, RectI(0, 0, _size, _size), layers, &planes, &error, false /*byPassCache*/);
        });
        worker.join();
        appPTR->clearAllCaches();
        out->delegateWarnings = warnings.messages();
        if (!rendered || (planes.size() != 1) || (planes[0].pixels.size() != (std::size_t)_size * (std::size_t)_size * 4)) {
            std::ostringstream why;
            why << (rendered ? std::string() : "renderRoI failed: " + error + "; ") << "the render gave no " << _size << " x " << _size << " RGBA plane";
            if (failure) {
                *failure = why.str();
            } else {
                ADD_FAILURE() << why.str();
            }

            return false;
        }
        out->rgba = planes[0];
        QString message;
        int type = (int)eMessageTypeInfo;
        _render->getPersistentMessage(&message, &type, false);
        out->warning = ((type == (int)eMessageTypeWarning) || (type == (int)eMessageTypeError)) ? message.toStdString() : std::string();

        return true;
    }

    static bool selectEntry(KnobChoice* knob,
                            const std::string& id)
    {
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == id) {
                knob->setValue((int)i);

                return true;
            }
        }

        return false;
    }

    TestWatchdog _watchdog;
    // The width and height of the render; pixelAt reads kSize renders only.
    int _size = kSize;
    NodePtr _read;
    NodePtr _render;
    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};
} // namespace MoonRayShaderTestUtils

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_SCENE_MOONRAYSHADERTESTUTILS_H
