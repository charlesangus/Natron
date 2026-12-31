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

#ifndef NATRON_TESTS_SCENE_SHADERRENDERTESTUTILS_H
#define NATRON_TESTS_SCENE_SHADERRENDERTESTUTILS_H

// Include after Python.h and UsdIncludes.h, as the tests that use it do.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/vt/value.h>

#include "BaseTest.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Scene/ShaderBuilderTestUtils.h"

#include "Engine/AppManager.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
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

namespace ShaderRenderTestUtils {
const char* const kPlane = "/World/Plane";
const char* const kBox = "/World/Box";
const char* const kCamera = "/World/Cam";
const char* const kMaterialPath = "/Looks/Shader";
const int kSize = 48;
const int kSamples = 4;

// Every TfWarning issued while it lives, from any thread: render delegates warn from render threads.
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

struct ShaderRender {
    RenderedPlane rgba;
    // The USDRender node's warning or error after the render, empty when it has none.
    std::string warning;
    std::vector<std::string> delegateWarnings;
};

inline const float*
pixelAt(const ShaderRender& render,
        int x,
        int y)
{
    return &render.rgba.pixels[((std::size_t)y * (std::size_t)kSize + (std::size_t)x) * 4];
}

// The mean absolute difference of every channel of every pixel of a and b.
inline double
meanDifference(const ShaderRender& a,
               const ShaderRender& b)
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
 * A USDMaterialBuilder's material assigned to one prim of a fixture and rendered by one render
 * delegate: USDRead -> USDAssignMaterial (material from the builder) -> USDRenderSettings -> USDRender.
 */
class ShaderRenderTest
    : public BaseTest {
protected:
    explicit ShaderRenderTest(const char* rendererId)
        : _rendererId(rendererId)
    {
    }

    // The renderer settings every render of the test uses, so that a render is quick and repeats exactly.
    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const = 0;

    // Undoes what the test set on the renderer.
    virtual void resetRenderer()
    {
        HydraRender::setRendererSettings(_rendererId, std::map<std::string, PXR_NS::VtValue>());
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        HydraRender::setRendererSettings(_rendererId, rendererSettings());
    }

    virtual void TearDown() OVERRIDE
    {
        _output.reset();
        _read.reset();
        _graph.reset();
        _builder.reset();
        _render.reset();
        getApp()->getProject()->reset(false, true);
        resetRenderer();
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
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
        if (!selectEntry(renderer, _rendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << _rendererId;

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
    // emptied here on both sides of a render through them. That also empties the VDB cache
    // directory, so what a render wrote there is only seen by afterRender, run before the clear.
    bool render(ShaderRender* out,
                std::string* failure = nullptr,
                double frame = 1.,
                const std::function<void()>& afterRender = std::function<void()>())
    {
        DelegateWarnings warnings;
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        bool rendered = false;
        appPTR->clearAllCaches();
        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(_render, frame, ViewIdx(0), 0, RectI(0, 0, _size, _size), layers, &planes, &error, false /*byPassCache*/);
        });
        worker.join();
        const long long elapsedMs = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        if (afterRender) {
            afterRender();
        }
        appPTR->clearAllCaches();
        out->delegateWarnings = warnings.messages();
        if (!rendered || (planes.size() != 1) || (planes[0].pixels.size() != (std::size_t)_size * (std::size_t)_size * 4)) {
            // The wait has no timeout, so a false return is the render finishing, never a stall.
            std::ostringstream why;
            why << (rendered ? std::string("the render returned") : std::string("renderRoI failed")) << " after " << elapsedMs << " ms (the helper waits with no timeout); ";
            if (!rendered) {
                why << "error string: " << (error.empty() ? std::string("(none; the render was aborted or failed without a message)") : error) << "; ";
            } else if (!error.empty()) {
                why << "error string: " << error << "; ";
            }
            why << planes.size() << " plane(s)";
            if (planes.size() == 1) {
                why << " of " << planes[0].pixels.size() << " values, expected " << (std::size_t)_size * (std::size_t)_size * 4;
            }
            why << ", wanted one " << _size << " x " << _size << " RGBA plane; ";
            why << out->delegateWarnings.size() << " delegate warning(s)";
            for (std::size_t i = 0; i < out->delegateWarnings.size(); ++i) {
                why << "\n  delegate: " << out->delegateWarnings[i];
            }
            QString nodeMessage;
            int nodeType = (int)eMessageTypeInfo;
            _render->getPersistentMessage(&nodeMessage, &nodeType, false);
            why << "\n  node status: " << (nodeMessage.isEmpty() ? std::string("(none)") : "type " + std::to_string(nodeType) + ": " + nodeMessage.toStdString());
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

    bool render(ShaderRender* out,
                double frame)
    {
        return render(out, nullptr, frame);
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

    const std::string _rendererId;
    // The width and height of the render; pixelAt reads kSize renders only.
    int _size = kSize;
    NodePtr _read;
    NodePtr _render;
    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};
} // namespace ShaderRenderTestUtils

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_SCENE_SHADERRENDERTESTUTILS_H
