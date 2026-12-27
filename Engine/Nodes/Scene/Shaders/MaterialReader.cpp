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

#include "MaterialReader.h"

#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/input.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/nodeGraph.h>
#include <pxr/usd/usdShade/output.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usd/usdShade/utils.h>

#include <algorithm>
#include <map>
#include <set>

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"

NATRON_NAMESPACE_ENTER

namespace MaterialReader {
namespace {
    const PXR_NS::TfToken kMtlxContext("mtlx");

    // A universal output reaches its shader through at most this many nodegraph outputs.
    const int kMaxGraphHops = 64;

    QString
    tr(const char* text)
    {
        return QCoreApplication::translate("MaterialReader", text);
    }

    QString
    pathText(const PXR_NS::SdfPath& path)
    {
        return QString::fromStdString(path.GetString());
    }

    QString
    tokenText(const PXR_NS::TfToken& token)
    {
        return QString::fromStdString(token.GetString());
    }

    void
    addProblem(MaterialDescription* description,
               ProblemKindEnum kind,
               const PXR_NS::SdfPath& path,
               const QString& message)
    {
        Problem problem;
        problem.kind = kind;
        problem.path = path;
        problem.message = message.toStdString();
        description->problems.push_back(problem);
    }

    bool
    isGraph(const PXR_NS::UsdPrim& prim)
    {
        return prim.IsA<PXR_NS::UsdShadeNodeGraph>() && !prim.IsA<PXR_NS::UsdShadeMaterial>();
    }

    // The innermost nodegraph holding prim, stopping at a material.
    PXR_NS::UsdPrim
    enclosingGraph(const PXR_NS::UsdPrim& prim)
    {
        for (PXR_NS::UsdPrim at = prim.GetParent(); at && !at.IsPseudoRoot() && !at.IsA<PXR_NS::UsdShadeMaterial>(); at = at.GetParent()) {
            if (isGraph(at)) {
                return at;
            }
        }

        return PXR_NS::UsdPrim();
    }

    Input
    readInput(const PXR_NS::UsdAttribute& attribute)
    {
        Input input;
        input.name = PXR_NS::UsdShadeUtils::GetBaseNameAndType(attribute.GetName()).first;
        input.typeName = attribute.GetTypeName();
        (void)attribute.Get(&input.value, PXR_NS::UsdTimeCode::Default());
        std::vector<double> times;
        if (attribute.GetTimeSamples(&times)) {
            for (double time : times) {
                TimeSample sample;
                sample.time = time;
                if (attribute.Get(&sample.value, PXR_NS::UsdTimeCode(time))) {
                    input.samples.push_back(sample);
                }
            }
        }
        if (attribute.HasColorSpace()) {
            input.colorSpace = attribute.GetColorSpace();
        }

        return input;
    }

    template <typename Ports>
    std::vector<Input>
    readInputs(const Ports& ports)
    {
        std::vector<Input> inputs;
        for (const PXR_NS::UsdShadeInput& port : ports) {
            inputs.push_back(readInput(port.GetAttr()));
        }

        return inputs;
    }

    template <typename Ports>
    std::vector<Output>
    readOutputs(const Ports& ports)
    {
        std::vector<Output> outputs;
        for (const PXR_NS::UsdShadeOutput& port : ports) {
            Output output;
            output.name = port.GetBaseName();
            output.typeName = port.GetTypeName();
            outputs.push_back(output);
        }

        return outputs;
    }

    QString
    outputList(const std::vector<Output>& outputs)
    {
        if (outputs.empty()) {
            return tr("no outputs");
        }
        QStringList names;
        for (const Output& output : outputs) {
            names.push_back(tokenText(output.name));
        }

        return tr("the outputs %1").arg(names.join(QStringLiteral(", ")));
    }

    // The terminal and render context an output's base name stands for, such as "mtlx:surface".
    bool
    parseTerminal(const PXR_NS::TfToken& baseName,
                  PXR_NS::TfToken* renderContext,
                  TerminalEnum* terminal)
    {
        const std::string& name = baseName.GetString();
        const std::size_t colon = name.rfind(':');
        const std::string last = (colon == std::string::npos) ? name : name.substr(colon + 1);
        if (last == PXR_NS::UsdShadeTokens->surface.GetString()) {
            *terminal = eTerminalSurface;
        } else if (last == PXR_NS::UsdShadeTokens->displacement.GetString()) {
            *terminal = eTerminalDisplacement;
        } else if (last == PXR_NS::UsdShadeTokens->volume.GetString()) {
            *terminal = eTerminalVolume;
        } else {
            return false;
        }
        *renderContext = (colon == std::string::npos) ? PXR_NS::TfToken() : PXR_NS::TfToken(name.substr(0, colon));

        return true;
    }

    bool
    isMaterialXId(const PXR_NS::TfToken& id,
                  const MtlxLibrary& library)
    {
        return !id.IsEmpty() && ((id.GetString().compare(0, 3, "ND_") == 0) || library.nodeDef(id.GetString()));
    }

    // Whether the shader a universal output reaches, through any nodegraph outputs, is a MaterialX one.
    bool
    reachesMaterialXShader(const PXR_NS::UsdShadeConnectionSourceInfo& start,
                           const MtlxLibrary& library)
    {
        PXR_NS::UsdShadeConnectionSourceInfo source = start;
        for (int hop = 0; hop < kMaxGraphHops; ++hop) {
            const PXR_NS::UsdPrim prim = source.source.GetPrim();
            if (prim.IsA<PXR_NS::UsdShadeShader>()) {
                PXR_NS::TfToken id;
                (void)PXR_NS::UsdShadeShader(prim).GetShaderId(&id);

                return isMaterialXId(id, library);
            }
            if (!isGraph(prim) || (source.sourceType != PXR_NS::UsdShadeAttributeType::Output)) {
                return false;
            }
            const PXR_NS::UsdShadeSourceInfoVector next = PXR_NS::UsdShadeConnectableAPI::GetConnectedSources(PXR_NS::UsdShadeNodeGraph(prim).GetOutput(source.sourceName));
            if (next.empty()) {
                return false;
            }
            source = next.front();
        }

        return false;
    }

    /**
     * Follows connections upstream from material outputs, reading each shader reached once and
     * marking the nodegraphs the walk passes through or finds a shader in. It stops at the material's
     * own ports, so its interface inputs are sources and never walked past.
     **/
    class Walker {
    public:
        Walker(const PXR_NS::UsdPrim& material,
               const MtlxLibrary& library,
               MaterialDescription* description)
            : _material(material)
            , _library(library)
            , _description(description)
        {
        }

        void walkFrom(const PXR_NS::UsdAttribute& start)
        {
            std::vector<PXR_NS::UsdAttribute> pending(1, start);
            while (!pending.empty()) {
                const PXR_NS::UsdAttribute attribute = pending.back();
                pending.pop_back();
                if (!_followed.insert(attribute.GetPath()).second) {
                    continue;
                }
                PXR_NS::SdfPathVector invalid;
                const PXR_NS::UsdShadeSourceInfoVector sources = PXR_NS::UsdShadeConnectableAPI::GetConnectedSources(attribute, &invalid);
                for (const PXR_NS::SdfPath& missing : invalid) {
                    addProblem(_description, eProblemKindBrokenConnection, attribute.GetPath(), tr("%1 connects to %2, which is not on the stage; the connection is not read.").arg(pathText(attribute.GetPath())).arg(pathText(missing)));
                }
                for (const PXR_NS::UsdShadeConnectionSourceInfo& source : sources) {
                    Connection connection;
                    connection.target = attribute.GetPath();
                    connection.source = PXR_NS::UsdShadeUtils::GetConnectedSourcePath(source);
                    _description->connections.push_back(connection);
                    visitSource(source, &pending);
                }
            }
        }

        const std::set<PXR_NS::SdfPath>& shaders() const
        {
            return _shaders;
        }

        const std::set<PXR_NS::SdfPath>& graphs() const
        {
            return _graphs;
        }

    private:
        void visitSource(const PXR_NS::UsdShadeConnectionSourceInfo& source,
                         std::vector<PXR_NS::UsdAttribute>* pending)
        {
            const PXR_NS::UsdPrim prim = source.source.GetPrim();
            if (prim.GetPath() == _material.GetPath()) {
                return;
            }
            if (!prim.GetPath().HasPrefix(_material.GetPath()) && _outside.insert(prim.GetPath()).second) {
                addProblem(_description, eProblemKindOutsideMaterial, prim.GetPath(), tr("%1 is outside the material %2; editing it changes every material that reads it.").arg(pathText(prim.GetPath())).arg(pathText(_material.GetPath())));
            }
            if (prim.IsA<PXR_NS::UsdShadeShader>()) {
                visitShader(prim, pending);

                return;
            }
            if (!isGraph(prim)) {
                return;
            }
            markGraphs(prim);
            const PXR_NS::UsdShadeNodeGraph graph(prim);
            if (source.sourceType == PXR_NS::UsdShadeAttributeType::Output) {
                const PXR_NS::UsdShadeOutput output = graph.GetOutput(source.sourceName);
                if (output) {
                    pending->push_back(output.GetAttr());
                }
            } else if (source.sourceType == PXR_NS::UsdShadeAttributeType::Input) {
                const PXR_NS::UsdShadeInput input = graph.GetInput(source.sourceName);
                if (input) {
                    pending->push_back(input.GetAttr());
                }
            }
        }

        void markGraphs(const PXR_NS::UsdPrim& prim)
        {
            for (PXR_NS::UsdPrim at = isGraph(prim) ? prim : enclosingGraph(prim); at; at = enclosingGraph(at)) {
                if (!_graphs.insert(at.GetPath()).second) {
                    return;
                }
            }
        }

        void visitShader(const PXR_NS::UsdPrim& prim,
                         std::vector<PXR_NS::UsdAttribute>* pending)
        {
            if (!_shaders.insert(prim.GetPath()).second) {
                return;
            }
            markGraphs(prim);
            const PXR_NS::UsdShadeShader schema(prim);
            Shader shader;
            shader.path = prim.GetPath();
            (void)schema.GetShaderId(&shader.id);
            const PXR_NS::UsdPrim graph = enclosingGraph(prim);
            if (graph) {
                shader.graph = graph.GetPath();
            }
            for (const PXR_NS::UsdShadeInput& input : schema.GetInputs()) {
                shader.inputs.push_back(readInput(input.GetAttr()));
                pending->push_back(input.GetAttr());
            }
            shader.outputs = readOutputs(schema.GetOutputs());
            describeNodeDef(&shader);
            _description->shaders.push_back(shader);
        }

        void describeNodeDef(Shader* shader)
        {
            const QString shaderText = pathText(shader->path);
            if (shader->id.IsEmpty()) {
                addProblem(_description, eProblemKindNoShaderId, shader->path, tr("%1 has no info:id; it is read as a placeholder with %2.").arg(shaderText).arg(outputList(shader->outputs)));

                return;
            }
            const MaterialX::NodeDefPtr nodeDef = _library.nodeDef(shader->id.GetString());
            if (!nodeDef) {
                addProblem(_description, eProblemKindUnknownShaderId, shader->path, tr("%1 uses %2, which no MaterialX nodedef defines; it is read as a placeholder with %3.").arg(shaderText).arg(tokenText(shader->id)).arg(outputList(shader->outputs)));

                return;
            }
            shader->hasNodeDef = true;
            if (!nodeDef->hasVersionString() || nodeDef->getDefaultVersion()) {
                return;
            }
            MaterialX::NodeDefPtr current;
            for (const MaterialX::NodeDefPtr& candidate : _library.document()->getMatchingNodeDefs(nodeDef->getNodeString())) {
                if ((candidate != nodeDef) && candidate->getDefaultVersion() && (candidate->getType() == nodeDef->getType())) {
                    current = candidate;
                    break;
                }
            }
            if (!current) {
                return;
            }
            shader->currentNodeDef = current->getName();
            QStringList missing;
            for (const Input& input : shader->inputs) {
                if (!current->getActiveInput(input.name.GetString())) {
                    shader->inputsMissingFromCurrent.push_back(input.name);
                    missing.push_back(tokenText(input.name));
                }
            }
            QString message = tr("%1 uses %2 (version %3), an older version of %4; it keeps %2.").arg(shaderText).arg(tokenText(shader->id)).arg(QString::fromStdString(nodeDef->getVersionString())).arg(QString::fromStdString(current->getName()));
            if (!missing.isEmpty()) {
                message += QLatin1Char(' ') + tr("%1 has no inputs %2.").arg(QString::fromStdString(current->getName())).arg(missing.join(QStringLiteral(", ")));
            }
            addProblem(_description, eProblemKindOlderNodeDef, shader->path, message);
        }

        PXR_NS::UsdPrim _material;
        const MtlxLibrary& _library;
        MaterialDescription* _description;
        std::set<PXR_NS::SdfPath> _followed;
        std::set<PXR_NS::SdfPath> _shaders;
        std::set<PXR_NS::SdfPath> _graphs;
        std::set<PXR_NS::SdfPath> _outside;
    };

    NodeGraph
    buildGraph(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& path,
               const std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>>& children,
               const std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>>& shaders)
    {
        NodeGraph graph;
        graph.path = path;
        const PXR_NS::UsdShadeNodeGraph schema(stage->GetPrimAtPath(path));
        graph.inputs = readInputs(schema.GetInputs());
        graph.outputs = readOutputs(schema.GetOutputs());
        const auto nested = children.find(path);
        if (nested != children.end()) {
            for (const PXR_NS::SdfPath& child : nested->second) {
                graph.graphs.push_back(buildGraph(stage, child, children, shaders));
            }
        }
        const auto held = shaders.find(path);
        if (held != shaders.end()) {
            graph.shaders = held->second;
        }

        return graph;
    }

    void
    buildGraphs(const PXR_NS::UsdStageRefPtr& stage,
                const std::set<PXR_NS::SdfPath>& reached,
                MaterialDescription* description)
    {
        std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>> children;
        std::vector<PXR_NS::SdfPath> roots;
        for (const PXR_NS::SdfPath& path : reached) {
            const PXR_NS::UsdPrim parent = enclosingGraph(stage->GetPrimAtPath(path));
            if (parent && reached.count(parent.GetPath())) {
                children[parent.GetPath()].push_back(path);
            } else {
                roots.push_back(path);
            }
        }
        std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>> shaders;
        for (const Shader& shader : description->shaders) {
            if (!shader.graph.IsEmpty()) {
                shaders[shader.graph].push_back(shader.path);
            }
        }
        for (const PXR_NS::SdfPath& root : roots) {
            description->graphs.push_back(buildGraph(stage, root, children, shaders));
        }
    }

    const NodeGraph*
    findGraphIn(const std::vector<NodeGraph>& graphs,
                const PXR_NS::SdfPath& path)
    {
        for (const NodeGraph& graph : graphs) {
            if (graph.path == path) {
                return &graph;
            }
            if (const NodeGraph* nested = findGraphIn(graph.graphs, path)) {
                return nested;
            }
        }

        return nullptr;
    }

    // False, with a problem added, when the prim at path cannot be read as a material.
    bool
    checkMaterialPrim(const PXR_NS::UsdStageRefPtr& stage,
                      const std::string& materialPath,
                      MaterialDescription* description,
                      PXR_NS::UsdPrim* material)
    {
        if (materialPath.empty()) {
            addProblem(description, eProblemKindNoPath, PXR_NS::SdfPath(), tr("No Material Path is set."));

            return false;
        }
        const QString text = QString::fromStdString(materialPath);
        if (!PXR_NS::SdfPath::IsValidPathString(materialPath)) {
            addProblem(description, eProblemKindInvalidPath, PXR_NS::SdfPath(), tr("\"%1\" is not a prim path.").arg(text));

            return false;
        }
        const PXR_NS::SdfPath path(materialPath);
        if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
            addProblem(description, eProblemKindInvalidPath, PXR_NS::SdfPath(), tr("\"%1\" is not an absolute prim path.").arg(text));

            return false;
        }
        description->material = path;
        if (!stage) {
            addProblem(description, eProblemKindMissing, path, tr("There is no scene to read %1 from.").arg(text));

            return false;
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim) {
            PXR_NS::UsdPrim ancestor;
            for (PXR_NS::SdfPath at = path.GetParentPath(); !at.IsEmpty() && !ancestor; at = at.GetParentPath()) {
                ancestor = stage->GetPrimAtPath(at);
            }
            if (ancestor && ancestor.HasAuthoredPayloads() && !ancestor.IsLoaded()) {
                addProblem(description, eProblemKindUnloaded, ancestor.GetPath(), tr("%1 is inside the payload %2, which is not loaded; load it to edit the material.").arg(text).arg(pathText(ancestor.GetPath())));
            } else {
                addProblem(description, eProblemKindMissing, path, tr("There is no prim %1 in the scene.").arg(text));
            }

            return false;
        }
        if (prim.IsInstanceProxy()) {
            PXR_NS::UsdPrim instance = prim;
            while (instance && instance.IsInstanceProxy()) {
                instance = instance.GetParent();
            }
            const PXR_NS::SdfPath instancePath = instance ? instance.GetPath() : PXR_NS::SdfPath();
            addProblem(description, eProblemKindInstance, instancePath, tr("%1 is inside the instance %2, whose prims cannot be edited.").arg(text).arg(pathText(instancePath)));

            return false;
        }
        if (!prim.IsA<PXR_NS::UsdShadeMaterial>()) {
            const PXR_NS::TfToken typeName = prim.GetTypeName();
            addProblem(description, eProblemKindNotMaterial, path, typeName.IsEmpty() ? tr("%1 is a typeless prim, not a material.").arg(text) : tr("%1 is a %2, not a material.").arg(text).arg(tokenText(typeName)));

            return false;
        }
        if (prim.HasAuthoredPayloads() && !prim.IsLoaded()) {
            addProblem(description, eProblemKindUnloaded, path, tr("The material %1 is a payload that is not loaded; load it to edit the material.").arg(text));

            return false;
        }
        if (prim.IsInstance()) {
            addProblem(description, eProblemKindInstance, path, tr("The material %1 is an instance, whose prims cannot be edited.").arg(text));

            return false;
        }
        *material = prim;

        return true;
    }

    struct TerminalOutput {
        PXR_NS::TfToken renderContext;
        TerminalEnum terminal = eTerminalSurface;
        PXR_NS::UsdShadeOutput output;
        PXR_NS::UsdShadeSourceInfoVector sources;
    };

    QString
    contextText(const PXR_NS::TfToken& renderContext)
    {
        return renderContext.IsEmpty() ? tr("universal") : tokenText(renderContext);
    }
} // anonymous namespace

const Shader*
MaterialDescription::findShader(const PXR_NS::SdfPath& path) const
{
    for (const Shader& shader : shaders) {
        if (shader.path == path) {
            return &shader;
        }
    }

    return nullptr;
}

const NodeGraph*
MaterialDescription::findGraph(const PXR_NS::SdfPath& path) const
{
    return findGraphIn(graphs, path);
}

const Terminal*
MaterialDescription::findTerminal(TerminalEnum terminal) const
{
    for (const Terminal& found : terminals) {
        if (found.terminal == terminal) {
            return &found;
        }
    }

    return nullptr;
}

bool
MaterialDescription::hasProblem(ProblemKindEnum kind) const
{
    for (const Problem& problem : problems) {
        if (problem.kind == kind) {
            return true;
        }
    }

    return false;
}

MaterialDescription
readMaterial(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& materialPath,
             const MtlxLibrary& library)
{
    MaterialDescription description;
    PXR_NS::UsdPrim prim;
    if (!checkMaterialPrim(stage, materialPath, &description, &prim)) {
        return description;
    }
    description.read = true;
    const PXR_NS::UsdShadeMaterial material(prim);
    const QString materialText = pathText(prim.GetPath());

    std::vector<TerminalOutput> outputs;
    for (const PXR_NS::UsdShadeOutput& output : material.GetOutputs()) {
        TerminalOutput found;
        if (!parseTerminal(output.GetBaseName(), &found.renderContext, &found.terminal)) {
            continue;
        }
        found.output = output;
        PXR_NS::SdfPathVector invalid;
        found.sources = PXR_NS::UsdShadeConnectableAPI::GetConnectedSources(output, &invalid);
        if (found.sources.empty()) {
            // With any valid source the walk from the terminal reports these itself.
            if (found.renderContext.IsEmpty() || (found.renderContext == kMtlxContext)) {
                for (const PXR_NS::SdfPath& missing : invalid) {
                    addProblem(&description, eProblemKindBrokenConnection, output.GetAttr().GetPath(), tr("%1 connects to %2, which is not on the stage; the connection is not read.").arg(pathText(output.GetAttr().GetPath())).arg(pathText(missing)));
                }
            }
            continue;
        }
        outputs.push_back(found);
        if (std::find(description.renderContexts.begin(), description.renderContexts.end(), found.renderContext) == description.renderContexts.end()) {
            description.renderContexts.push_back(found.renderContext);
        }
    }

    Walker walker(prim, library, &description);
    MaterialDescription unread;
    Walker others(prim, library, &unread);
    std::set<std::size_t> readOutputs;
    for (TerminalEnum terminal : { eTerminalSurface, eTerminalDisplacement, eTerminalVolume }) {
        int mtlx = -1;
        int universal = -1;
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            if (outputs[i].terminal != terminal) {
                continue;
            }
            if (outputs[i].renderContext == kMtlxContext) {
                mtlx = (int)i;
            } else if (outputs[i].renderContext.IsEmpty()) {
                universal = (int)i;
            }
        }
        int chosen = mtlx;
        if ((chosen < 0) && (universal >= 0) && reachesMaterialXShader(outputs[universal].sources.front(), library)) {
            chosen = universal;
        }
        if (chosen < 0) {
            continue;
        }
        const TerminalOutput& found = outputs[chosen];
        Terminal read;
        read.terminal = terminal;
        read.output = found.output.GetBaseName();
        read.renderContext = found.renderContext;
        read.source = PXR_NS::UsdShadeUtils::GetConnectedSourcePath(found.sources.front());
        description.terminals.push_back(read);
        readOutputs.insert((std::size_t)chosen);
        walker.walkFrom(found.output.GetAttr());
    }

    std::map<PXR_NS::TfToken, QStringList> nativeOutputs;
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        const TerminalOutput& found = outputs[i];
        if (readOutputs.count(i)) {
            continue;
        }
        others.walkFrom(found.output.GetAttr());
        if (found.renderContext.IsEmpty() || (found.renderContext == kMtlxContext)) {
            continue;
        }
        NativeNetwork native;
        native.renderContext = found.renderContext;
        native.output = found.output.GetBaseName();
        description.nativeNetworks.push_back(native);
        nativeOutputs[found.renderContext].push_back(QStringLiteral("outputs:") + tokenText(native.output));
    }
    for (const auto& entry : nativeOutputs) {
        addProblem(&description, eProblemKindNativeNetwork, prim.GetPath(), tr("%1 also has a %2 network (%3), which the %2 renderer draws instead of the MaterialX one.").arg(materialText).arg(tokenText(entry.first)).arg(entry.second.join(QStringLiteral(", "))));
    }

    if (description.terminals.empty()) {
        QStringList networks;
        for (const PXR_NS::TfToken& renderContext : description.renderContexts) {
            QStringList names;
            for (const TerminalOutput& found : outputs) {
                if (found.renderContext == renderContext) {
                    names.push_back(QStringLiteral("outputs:") + tokenText(found.output.GetBaseName()));
                }
            }
            networks.push_back(tr("%1 (%2)").arg(contextText(renderContext)).arg(names.join(QStringLiteral(", "))));
        }
        addProblem(&description, eProblemKindNoMaterialXNetwork, prim.GetPath(), networks.isEmpty() ? tr("%1 has no MaterialX network, and no other network either.").arg(materialText) : tr("%1 has no MaterialX network; it has %2.").arg(materialText).arg(networks.join(QStringLiteral(", "))));
    }

    description.interfaceInputs = readInputs(material.GetInputs());
    buildGraphs(stage, walker.graphs(), &description);

    for (const PXR_NS::UsdPrim& under : PXR_NS::UsdPrimRange(prim)) {
        if (under.IsA<PXR_NS::UsdShadeShader>() && !walker.shaders().count(under.GetPath()) && !others.shaders().count(under.GetPath())) {
            ++description.unreachedShaders;
        }
    }

    return description;
}

MaterialDescription
readMaterial(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& materialPath)
{
    return readMaterial(stage, materialPath, MtlxLibrary::standard());
}
} // namespace MaterialReader

NATRON_NAMESPACE_EXIT
