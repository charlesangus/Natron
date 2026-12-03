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
#include "MtlxSpikeFilter.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/legacyRenderControlInterface.h>
#include <pxr/imaging/hd/materialFilteringSceneIndexBase.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/pluginRendererUniqueHandle.h>
#include <pxr/imaging/hd/renderer.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/usd/sdr/registry.h>
#include <pxr/usd/sdr/shaderNode.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>

#ifdef NATRON_MTLX_SPIKE_HDMTLX
#include <MaterialXCore/Document.h>
#include <MaterialXCore/Util.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/Util.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace MtlxSpike {
namespace {
    const std::chrono::steady_clock::time_point gStart = std::chrono::steady_clock::now();
    std::mutex gLogMutex;
    FILE* gLog = nullptr;

    std::string
    envOr(const char* name,
          const std::string& fallback)
    {
        const char* value = std::getenv(name);

        return (value && *value) ? std::string(value) : fallback;
    }

    std::vector<std::string>
    splitList(const std::string& text)
    {
        std::vector<std::string> out;
        std::string item;
        std::istringstream in(text);
        while (std::getline(in, item, ',')) {
            if (!item.empty()) {
                out.push_back(item);
            }
        }

        return out;
    }

    std::string
    jstr(const std::string& text)
    {
        std::string out = "\"";
        for (const char c : text) {
            switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                    out += buf;
                } else {
                    out += c;
                }
            }
        }
        out += "\"";

        return out;
    }

    std::string
    jlist(const std::vector<std::string>& items)
    {
        std::string out = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            out += (i ? "," : "") + jstr(items[i]);
        }

        return out + "]";
    }

    std::string
    jtokens(const TfTokenVector& tokens)
    {
        std::vector<std::string> items;
        for (const TfToken& t : tokens) {
            items.push_back(t.GetString());
        }

        return jlist(items);
    }

    struct Fields {
        std::string text;

        Fields& str(const char* key, const std::string& value)
        {
            text += std::string(",") + jstr(key) + ":" + jstr(value);

            return *this;
        }
        Fields& raw(const char* key, const std::string& json)
        {
            text += std::string(",") + jstr(key) + ":" + json;

            return *this;
        }
        Fields& num(const char* key, long long value)
        {
            return raw(key, std::to_string(value));
        }
        Fields& flag(const char* key, bool value)
        {
            return raw(key, value ? "true" : "false");
        }
    };

    void
    emit(const char* event,
         const Fields& fields)
    {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - gStart).count();
        std::lock_guard<std::mutex> lock(gLogMutex);
        if (!gLog) {
            const std::string path = envOr("NATRON_MTLX_SPIKE_LOG", std::string());
            gLog = path.empty() ? nullptr : std::fopen(path.c_str(), "a");
            if (!gLog) {
                gLog = stderr;
            }
        }
        std::fprintf(gLog, "{\"t\":%.4f,\"pid\":%d,\"event\":%s%s}\n", t, static_cast<int>(getpid()), jstr(event).c_str(), fields.text.c_str());
        std::fflush(gLog);
    }

    // Arrays such as a texture's lookup table would otherwise swamp the log.
    const std::size_t kMaxValueChars = 2048;
    const int kMaxDepth = 32;

    std::string
    valueJson(const VtValue& value)
    {
        std::ostringstream os;
        os << value;
        std::string text = os.str();
        if (text.size() > kMaxValueChars) {
            text = text.substr(0, kMaxValueChars) + "...";
        }

        return "{\"type\":" + jstr(value.GetTypeName()) + ",\"value\":" + jstr(text) + "}";
    }

    std::string
    dataSourceJson(const HdDataSourceBaseHandle& ds,
                   int depth = 0)
    {
        if (!ds) {
            return "null";
        }
        if (depth > kMaxDepth) {
            return "\"<too deep>\"";
        }
        if (const HdContainerDataSourceHandle container = HdContainerDataSource::Cast(ds)) {
            std::string out = "{";
            bool first = true;
            for (const TfToken& name : container->GetNames()) {
                out += (first ? "" : ",") + jstr(name.GetString()) + ":" + dataSourceJson(container->Get(name), depth + 1);
                first = false;
            }

            return out + "}";
        }
        if (const HdVectorDataSourceHandle vec = HdVectorDataSource::Cast(ds)) {
            std::string out = "[";
            const std::size_t n = vec->GetNumElements();
            for (std::size_t i = 0; i < n; ++i) {
                out += (i ? "," : "") + dataSourceJson(vec->GetElement(i), depth + 1);
            }

            return out + "]";
        }
        if (const HdSampledDataSourceHandle sampled = HdSampledDataSource::Cast(ds)) {
            return valueJson(sampled->GetValue(0.0f));
        }

        return "\"<opaque data source>\"";
    }

    std::string
    sampledText(const HdDataSourceBaseHandle& ds)
    {
        const HdSampledDataSourceHandle sampled = HdSampledDataSource::Cast(ds);
        if (!sampled) {
            return std::string();
        }
        const VtValue value = sampled->GetValue(0.0f);
        if (value.IsHolding<TfToken>()) {
            return value.UncheckedGet<TfToken>().GetString();
        }
        if (value.IsHolding<std::string>()) {
            return value.UncheckedGet<std::string>();
        }
        std::ostringstream os;
        os << value;

        return os.str();
    }

    struct Config {
        bool enabled = false;
        std::string insert = "registry";
        std::vector<std::string> renderers;
        int phase = 0;
        std::string order = "start";
        std::vector<std::string> remap;
        std::string remapFrom = "mtlx";
    };

    const Config&
    config()
    {
        static const Config c = []() {
            Config c;
            c.enabled = (envOr("NATRON_MTLX_SPIKE", "0") == "1");
            c.insert = envOr("NATRON_MTLX_SPIKE_INSERT", "registry");
            c.renderers = splitList(envOr("NATRON_MTLX_SPIKE_RENDERERS", "Cycles,Moonray,GL"));
            c.phase = std::atoi(envOr("NATRON_MTLX_SPIKE_PHASE", "0").c_str());
            c.order = envOr("NATRON_MTLX_SPIKE_ORDER", "start");
            c.remap = splitList(envOr("NATRON_MTLX_SPIKE_REMAP", std::string()));
            c.remapFrom = envOr("NATRON_MTLX_SPIKE_REMAP_FROM", "mtlx");

            return c;
        }();

        return c;
    }

    const char* const kNoEngineInsertion = "UsdImagingGLEngine hands its terminal scene index straight to HdRendererPlugin::CreateRenderer; "
                                           "the merging and terminal scene indices are private and the chain builder is not virtual, so "
                                           "only HdSceneIndexPluginRegistry can put a filter in its chain";

    bool
    insertsAt(const char* where)
    {
        const std::string& mode = config().insert;

        return (mode == where) || (mode == "both");
    }

    // Logs a line only when its content differs from the last one under the same key: Hydra asks
    // for a material many times over, and only a change says anything new.
    bool
    changed(const std::string& key,
            const std::string& content)
    {
        static std::mutex mutex;
        static std::map<std::string, std::size_t> seen;
        const std::size_t hash = std::hash<std::string>()(content);
        std::lock_guard<std::mutex> lock(mutex);
        auto found = seen.find(key);
        if ((found != seen.end()) && (found->second == hash)) {
            return false;
        }
        seen[key] = hash;

        return true;
    }

    struct Site {
        std::string id;
        std::string renderer;
        std::string insertion;
    };

    Fields
    siteFields(const Site& site)
    {
        Fields f;
        f.str("site", site.id).str("renderer", site.renderer).str("insertion", site.insertion);

        return f;
    }

    void
    dumpMaterial(const Site& site,
                 const SdfPath& path,
                 const HdContainerDataSourceHandle& primDs)
    {
        const HdContainerDataSourceHandle material = HdContainerDataSource::Cast(primDs->Get(HdMaterialSchemaTokens->material));
        const std::string full = dataSourceJson(material);
        if (!changed(site.id + "|raw|" + path.GetString(), full)) {
            return;
        }
        const TfTokenVector contexts = material ? material->GetNames() : TfTokenVector();
        emit("material", siteFields(site).str("path", path.GetString()).raw("primDataSourceNames", jtokens(primDs->GetNames())).raw("renderContexts", jtokens(contexts)).raw("data", full));
        if (!material) {
            return;
        }
        static const TfToken kNodes("nodes");
        static const TfToken kTerminals("terminals");
        static const TfToken kInterfaceMappings("interfaceMappings");
        static const TfToken kConfig("config");
        static const TfToken kNodeIdentifier("nodeIdentifier");
        static const TfToken kParameters("parameters");
        static const TfToken kInputConnections("inputConnections");
        for (const TfToken& context : contexts) {
            const HdContainerDataSourceHandle network = HdContainerDataSource::Cast(material->Get(context));
            if (!network) {
                emit("network", siteFields(site).str("path", path.GetString()).str("context", context.GetString()).str("error", "not a container"));
                continue;
            }
            const HdContainerDataSourceHandle nodes = HdContainerDataSource::Cast(network->Get(kNodes));
            const TfTokenVector nodeNames = nodes ? nodes->GetNames() : TfTokenVector();
            std::set<std::string> parents;
            for (const TfToken& nodeName : nodeNames) {
                const SdfPath nodePath(nodeName.GetString());
                if (nodePath.IsAbsolutePath()) {
                    parents.insert(nodePath.GetParentPath().GetString());
                }
            }
            emit("network",
                 siteFields(site)
                     .str("path", path.GetString())
                     .str("context", context.GetString())
                     .raw("networkKeys", jtokens(network->GetNames()))
                     .num("nodeCount", static_cast<long long>(nodeNames.size()))
                     .raw("nodeParents", jlist(std::vector<std::string>(parents.begin(), parents.end())))
                     .raw("terminals", dataSourceJson(network->Get(kTerminals)))
                     .raw("interfaceMappings", dataSourceJson(network->Get(kInterfaceMappings)))
                     .raw("config", dataSourceJson(network->Get(kConfig))));
            for (const TfToken& nodeName : nodeNames) {
                const HdContainerDataSourceHandle node = HdContainerDataSource::Cast(nodes->Get(nodeName));
                if (!node) {
                    continue;
                }
                Fields extra;
                for (const TfToken& key : node->GetNames()) {
                    if ((key != kNodeIdentifier) && (key != kParameters) && (key != kInputConnections)) {
                        extra.raw(key.GetText(), dataSourceJson(node->Get(key)));
                    }
                }
                const SdfPath nodePath(nodeName.GetString());
                emit("node",
                     siteFields(site)
                         .str("path", path.GetString())
                         .str("context", context.GetString())
                         .str("node", nodeName.GetString())
                         .str("parent", nodePath.IsAbsolutePath() ? nodePath.GetParentPath().GetString() : std::string())
                         .str("nodeIdentifier", sampledText(node->Get(kNodeIdentifier)))
                         .raw("parameters", dataSourceJson(node->Get(kParameters)))
                         .raw("inputConnections", dataSourceJson(node->Get(kInputConnections)))
                         .raw("other", "{" + (extra.text.empty() ? std::string() : extra.text.substr(1)) + "}"));
            }
        }
    }

    // The material filter's data source fetches one render context's network from ContextProbe and
    // runs the filtering function on it in the same call, on the same thread; the interface itself
    // does not say which context it holds.
    thread_local std::string tCurrentContext;

    void
    logInterface(const Site& site,
                 HdMaterialNetworkInterface* network)
    {
        if (!network) {
            return;
        }
        const std::string context = tCurrentContext;
        tCurrentContext.clear();
        std::string configJson = "{";
        bool firstKey = true;
        for (const TfToken& key : network->GetMaterialConfigKeys()) {
            configJson += (firstKey ? "" : ",") + jstr(key.GetString()) + ":" + valueJson(network->GetMaterialConfigValue(key));
            firstKey = false;
        }
        configJson += "}";
        std::string terminals = "{";
        bool first = true;
        for (const TfToken& terminal : network->GetTerminalNames()) {
            const HdMaterialNetworkInterface::InputConnectionResult result = network->GetTerminalConnection(terminal);
            terminals += (first ? "" : ",") + jstr(terminal.GetString()) + ":" + (result.first ? ("{\"node\":" + jstr(result.second.upstreamNodeName.GetString()) + ",\"output\":" + jstr(result.second.upstreamOutputName.GetString()) + "}") : std::string("null"));
            first = false;
        }
        terminals += "}";
        std::string nodes = "[";
        first = true;
        for (const TfToken& nodeName : network->GetNodeNames()) {
            std::string params = "{";
            bool firstParam = true;
            for (const TfToken& param : network->GetAuthoredNodeParameterNames(nodeName)) {
                const HdMaterialNetworkInterface::NodeParamData data = network->GetNodeParameterData(nodeName, param);
                params += (firstParam ? "" : ",") + jstr(param.GetString()) + ":{\"value\":" + valueJson(data.value) + ",\"colorSpace\":" + jstr(data.colorSpace.GetString()) + ",\"typeName\":" + jstr(data.typeName.GetString()) + "}";
                firstParam = false;
            }
            params += "}";
            std::string typeInfo = "{";
            bool firstInfo = true;
            for (const TfToken& key : network->GetNodeTypeInfoKeys(nodeName)) {
                typeInfo += (firstInfo ? "" : ",") + jstr(key.GetString()) + ":" + valueJson(network->GetNodeTypeInfoValue(nodeName, key));
                firstInfo = false;
            }
            typeInfo += "}";
            std::string inputs = "{";
            bool firstInput = true;
            for (const TfToken& input : network->GetNodeInputConnectionNames(nodeName)) {
                std::string conns = "[";
                bool firstConn = true;
                for (const HdMaterialNetworkInterface::InputConnection& c : network->GetNodeInputConnection(nodeName, input)) {
                    conns += (firstConn ? "" : ",") + std::string("{\"node\":") + jstr(c.upstreamNodeName.GetString()) + ",\"output\":" + jstr(c.upstreamOutputName.GetString()) + "}";
                    firstConn = false;
                }
                inputs += (firstInput ? "" : ",") + jstr(input.GetString()) + ":" + conns + "]";
                firstInput = false;
            }
            inputs += "}";
            nodes += (first ? "" : ",") + std::string("{\"name\":") + jstr(nodeName.GetString()) + ",\"type\":" + jstr(network->GetNodeType(nodeName).GetString()) + ",\"typeInfo\":" + typeInfo + ",\"parameters\":" + params + ",\"inputs\":" + inputs + "}";
            first = false;
        }
        nodes += "]";
        const std::string path = network->GetMaterialPrimPath().GetString();
        const std::string modelAssetName = network->GetModelAssetName();
        if (!changed(site.id + "|iface|" + path + "|" + context, configJson + terminals + nodes + modelAssetName)) {
            return;
        }
        emit("interface_network",
             siteFields(site)
                 .str("path", path)
                 .str("context", context)
                 .str("modelAssetName", modelAssetName)
                 .raw("config", configJson)
                 .raw("terminals", terminals)
                 .raw("nodes", nodes));
    }

    // Records which render contexts the delegate asks the material for, and answers each remapped
    // one with the source context's network.
    class MaterialContainer
        : public HdContainerDataSource {
    public:
        HD_DECLARE_DATASOURCE(MaterialContainer);

        TfTokenVector GetNames() override
        {
            TfTokenVector names = _input->GetNames();
            if (!hasSource(names)) {
                return names;
            }
            for (const std::string& target : config().remap) {
                const TfToken token(target);
                if (std::find(names.begin(), names.end(), token) == names.end()) {
                    names.push_back(token);
                }
            }

            return names;
        }

        HdDataSourceBaseHandle Get(const TfToken& name) override
        {
            const TfTokenVector names = _input->GetNames();
            const bool present = (std::find(names.begin(), names.end(), name) != names.end());
            const bool remapped = hasSource(names) && (std::find(config().remap.begin(), config().remap.end(), name.GetString()) != config().remap.end());
            const HdDataSourceBaseHandle result = remapped ? _input->Get(TfToken(config().remapFrom)) : _input->Get(name);
            tCurrentContext = name.GetString();
            const std::string key = _site.id + "|get|" + _path.GetString() + "|" + name.GetString();
            const std::string state = std::string(remapped ? "r" : "-") + (present ? "p" : "-") + (result ? "f" : "-");
            if (changed(key, state)) {
                emit("context_get",
                     siteFields(_site)
                         .str("path", _path.GetString())
                         .str("context", name.GetString())
                         .flag("presentInInput", present)
                         .flag("remapped", remapped)
                         .str("remapFrom", remapped ? config().remapFrom : std::string())
                         .flag("returned", static_cast<bool>(result)));
            }

            return result;
        }

    private:
        MaterialContainer(const HdContainerDataSourceHandle& input,
                          const Site& site,
                          const SdfPath& path)
            : _input(input)
            , _site(site)
            , _path(path)
        {
        }

        static bool hasSource(const TfTokenVector& names)
        {
            return !config().remap.empty() && (std::find(names.begin(), names.end(), TfToken(config().remapFrom)) != names.end());
        }

        HdContainerDataSourceHandle _input;
        Site _site;
        SdfPath _path;
    };

    class PrimContainer
        : public HdContainerDataSource {
    public:
        HD_DECLARE_DATASOURCE(PrimContainer);

        TfTokenVector GetNames() override
        {
            return _input->GetNames();
        }

        HdDataSourceBaseHandle Get(const TfToken& name) override
        {
            HdDataSourceBaseHandle result = _input->Get(name);
            if (name != HdMaterialSchemaTokens->material) {
                return result;
            }
            const HdContainerDataSourceHandle material = HdContainerDataSource::Cast(result);
            if (!material) {
                return result;
            }

            return MaterialContainer::New(material, _site, _path);
        }

    private:
        PrimContainer(const HdContainerDataSourceHandle& input,
                      const Site& site,
                      const SdfPath& path)
            : _input(input)
            , _site(site)
            , _path(path)
        {
        }

        HdContainerDataSourceHandle _input;
        Site _site;
        SdfPath _path;
    };

    class ContextProbe;
    typedef TfRefPtr<ContextProbe> ContextProbeRefPtr;

    // HdMaterialFilteringSceneIndexBase makes GetPrim final, so the raw material dump and the
    // context remap live in this pass-through index placed directly in front of SpikeFilter.
    class ContextProbe
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static ContextProbeRefPtr New(const HdSceneIndexBaseRefPtr& input,
                                      const Site& site)
        {
            return TfCreateRefPtr(new ContextProbe(input, site));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if ((prim.primType != HdPrimTypeTokens->material) || !prim.dataSource) {
                return prim;
            }
            dumpMaterial(_site, path, prim.dataSource);
            prim.dataSource = PrimContainer::New(prim.dataSource, _site, path);

            return prim;
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            return _GetInputSceneIndex()->GetChildPrimPaths(path);
        }

    protected:
        void _PrimsAdded(const HdSceneIndexBase& /*sender*/,
                         const HdSceneIndexObserver::AddedPrimEntries& entries) override
        {
            _SendPrimsAdded(entries);
        }

        void _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            _SendPrimsRemoved(entries);
        }

        void _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            _SendPrimsDirtied(entries);
        }

    private:
        ContextProbe(const HdSceneIndexBaseRefPtr& input,
                     const Site& site)
            : HdSingleInputFilteringSceneIndexBase(input)
            , _site(site)
        {
        }

        Site _site;
    };

    class SpikeFilter;
    typedef TfRefPtr<SpikeFilter> SpikeFilterRefPtr;

    class SpikeFilter
        : public HdMaterialFilteringSceneIndexBase {
    public:
        static SpikeFilterRefPtr New(const HdSceneIndexBaseRefPtr& input,
                                     const Site& site)
        {
            return TfCreateRefPtr(new SpikeFilter(ContextProbe::New(input, site), site));
        }

    protected:
        FilteringFnc _GetFilteringFunction() const override
        {
            const Site site = _site;

            return [site](HdMaterialNetworkInterface* network) { logInterface(site, network); };
        }

    private:
        SpikeFilter(const HdSceneIndexBaseRefPtr& input,
                    const Site& site)
            : HdMaterialFilteringSceneIndexBase(input)
            , _site(site)
        {
            emit("filter_created", siteFields(_site));
        }

        Site _site;
    };

    class EngineAccess
        : public UsdImagingGLEngine {
    public:
        EngineAccess() = delete;

        static HdLegacyRenderControlInterface* renderControl(UsdImagingGLEngine* engine)
        {
            const HdPluginRendererUniqueHandle& renderer = engine->*(&EngineAccess::_renderer);

            return renderer ? renderer->GetLegacyRenderControl() : nullptr;
        }

        static SdfPath sceneDelegateId(UsdImagingGLEngine* engine)
        {
            return engine->*(&EngineAccess::_sceneDelegateId);
        }
    };

    void
    probeEnvironment()
    {
        const Config& c = config();
        Fields env;
        env.str("insert", c.insert)
            .raw("renderers", jlist(c.renderers))
            .num("phase", c.phase)
            .str("order", c.order)
            .raw("remap", jlist(c.remap))
            .str("remapFrom", c.remapFrom);
        for (const char* name : { "PXR_PLUGINPATH_NAME", "PXR_MTLX_STDLIB_SEARCH_PATHS", "PXR_MTLX_PLUGIN_SEARCH_PATHS", "MATERIALX_SEARCH_PATH", "USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX", "LD_LIBRARY_PATH", "APPDIR" }) {
            env.str(name, envOr(name, std::string()));
        }
        std::error_code ec;
        env.str("exe", std::filesystem::read_symlink("/proc/self/exe", ec).string());
        emit("env", env);

        std::string plugins = "[";
        bool first = true;
        for (const PlugPluginPtr& plugin : PlugRegistry::GetInstance().GetAllPlugins()) {
            plugins += (first ? "" : ",") + std::string("{\"name\":") + jstr(plugin->GetName()) + ",\"path\":" + jstr(plugin->GetPath()) + ",\"loaded\":" + (plugin->IsLoaded() ? "true" : "false") + "}";
            first = false;
        }
        plugins += "]";
        emit("plugins", Fields().raw("plugins", plugins));

        const PlugPluginPtr usdMtlx = PlugRegistry::GetInstance().GetPluginWithName("usdMtlx");
        const SdfFileFormatConstPtr mtlxFormat = SdfFileFormat::FindByExtension("mtlx");
        emit("usdMtlx",
             Fields()
                 .flag("pluginRegistered", static_cast<bool>(usdMtlx))
                 .str("pluginPath", usdMtlx ? usdMtlx->GetPath() : std::string())
                 .flag("fileFormatFound", static_cast<bool>(mtlxFormat))
                 .str("fileFormatId", mtlxFormat ? mtlxFormat->GetFormatId().GetString() : std::string())
                 .str("fileFormatTarget", mtlxFormat ? mtlxFormat->GetTarget().GetString() : std::string()));

        for (const char* id : { "ND_open_pbr_surface_surfaceshader", "ND_standard_surface_surfaceshader", "ND_UsdPreviewSurface_surfaceshader", "ND_image_color3", "ND_noise3d_color3" }) {
            const SdrShaderNodeConstPtr node = SdrRegistry::GetInstance().GetShaderNodeByIdentifier(TfToken(id));
            emit("sdr_node", Fields().str("identifier", id).flag("found", static_cast<bool>(node)).str("sourceType", node ? node->GetSourceType().GetString() : std::string()));
        }

#ifdef NATRON_MTLX_SPIKE_HDMTLX
        Fields mx;
        mx.flag("hdMtlxLinked", true).str("materialxVersion", MaterialX::getVersionString());
        std::vector<std::string> hdPaths;
        std::vector<std::string> hdPathsExisting;
        for (const MaterialX::FilePath& p : HdMtlxSearchPaths()) {
            hdPaths.push_back(p.asString());
            if (p.exists()) {
                hdPathsExisting.push_back(p.asString());
            }
        }
        std::vector<std::string> defaultPaths;
        for (const MaterialX::FilePath& p : MaterialX::getDefaultDataSearchPath()) {
            defaultPaths.push_back(p.asString() + (p.exists() ? "" : " (missing)"));
        }
        mx.raw("hdMtlxSearchPaths", jlist(hdPaths)).raw("hdMtlxSearchPathsExisting", jlist(hdPathsExisting)).raw("materialxDefaultDataSearchPath", jlist(defaultPaths));
        const MaterialX::DocumentPtr stdlib = HdMtlxStdLibraries();
        mx.flag("stdLibrariesLoaded", static_cast<bool>(stdlib));
        if (stdlib) {
            mx.num("nodeDefCount", static_cast<long long>(stdlib->getNodeDefs().size()));
            for (const char* id : { "ND_open_pbr_surface_surfaceshader", "ND_standard_surface_surfaceshader", "ND_UsdPreviewSurface_surfaceshader", "ND_gltf_pbr_surfaceshader", "ND_image_color3", "ND_noise3d_color3" }) {
                mx.flag(id, static_cast<bool>(stdlib->getNodeDef(id)));
            }
        }
        emit("materialx", mx);
#else
        emit("materialx", Fields().flag("hdMtlxLinked", false));
#endif
    }
} // anon namespace

bool
isEnabled()
{
    return config().enabled;
}

void
setUp()
{
    if (!isEnabled()) {
        return;
    }
    static std::once_flag once;
    std::call_once(once, []() {
        probeEnvironment();
        if (insertsAt("engine")) {
            emit("engine_insert_unavailable", Fields().str("reason", kNoEngineInsertion).str("fallback", "registry"));
        }
        if (!insertsAt("registry") && !insertsAt("engine")) {
            emit("registry_skipped", Fields().str("insert", config().insert));

            return;
        }
        const int phase = config().phase;
        const bool atEnd = (config().order == "end");
        for (const std::string& renderer : config().renderers) {
            HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
                renderer,
                [renderer, phase, atEnd](const std::string& renderInstanceId, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                    const Site site { "registry:" + renderer + "#" + renderInstanceId, renderer, "registry phase " + std::to_string(phase) + (atEnd ? " end" : " start") };
                    emit("registry_callback_fired", siteFields(site).str("renderInstanceId", renderInstanceId).num("phase", phase));

                    return SpikeFilter::New(input, site);
                },
                HdContainerDataSourceHandle(),
                phase,
                atEnd ? HdSceneIndexPluginRegistry::InsertionOrderAtEnd : HdSceneIndexPluginRegistry::InsertionOrderAtStart);
            emit("registry_registered", Fields().str("renderer", renderer).num("phase", phase).str("order", atEnd ? "end" : "start"));
        }
    });
}

void
engineBuilt(UsdImagingGLEngine* engine)
{
    if (!isEnabled() || !engine) {
        return;
    }
    setUp();
    const TfToken rendererId = engine->GetCurrentRendererId();
    const std::string displayName = UsdImagingGLEngine::GetRendererDisplayName(rendererId);
    HdLegacyRenderControlInterface* control = EngineAccess::renderControl(engine);
    emit("engine_built",
         Fields()
             .str("rendererId", rendererId.GetString())
             .str("displayName", displayName)
             .flag("usesUsdImagingSceneIndex", UsdImagingGLEngine::UseUsdImagingSceneIndex())
             .str("sceneDelegateId", EngineAccess::sceneDelegateId(engine).GetString())
             .flag("hasRenderControl", control != nullptr)
             .raw("materialRenderContexts", control ? jtokens(control->GetMaterialRenderContexts()) : std::string("null"))
             .raw("shaderSourceTypes", control ? jtokens(control->GetShaderSourceTypes()) : std::string("null")));
    if (insertsAt("engine")) {
        emit("engine_insert_unavailable", Fields().str("rendererId", rendererId.GetString()).str("reason", kNoEngineInsertion));
    }
}
} // namespace MtlxSpike

NATRON_NAMESPACE_EXIT
