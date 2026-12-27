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

#include "SessionShared.h"

#include <algorithm>
#include <cctype>
#include <list>
#include <set>
#include <string_view>
#include <type_traits>
#include <variant>

#include <QtCore/QCryptographicHash>
#include <QtCore/QString>

#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"

#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/Bundle/ZipStore.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/SnapshotDiff.h"
#include "Serialization/ProjectSerialization.h"
#include "Serialization/Yaml/ManifestYaml.h"

NATRON_NAMESPACE_ENTER
namespace LiveSession {

namespace {

    class VectorZipOutput
        : public Serialization::ZipOutput {
    public:
        explicit VectorZipOutput(std::vector<std::byte>* bytes)
            : _bytes(bytes)
        {
        }

        void write(const void* data,
                   std::size_t size) override
        {
            const std::byte* begin = static_cast<const std::byte*>(data);
            _bytes->insert(_bytes->end(), begin, begin + size);
        }

    private:
        std::vector<std::byte>* _bytes;
    };

    const char*
    knobOwner(const std::optional<std::string>& nodeId)
    {
        return nodeId ? nodeId->c_str() : "project";
    }

    void
    clearSceneViews(const std::list<Serialization::NodeSerializationPtr>& nodes)
    {
        for (const Serialization::NodeSerializationPtr& node : nodes) {
            node->sceneView = Serialization::SceneViewSerialization();
            clearSceneViews(node->children);
        }
    }

    void
    writerFor(const ProjectPtr& project,
              Serialization::ProjectBundleWriter* writer)
    {
        Serialization::ProjectSerialization serialization;
        {
            DefaultFoldStateSerializationScope defaultFoldState;
            AllKnobValuesSerializationScope allValues;
            project->toSerialization(&serialization);
        }
        // Cache IDs, the saving version and the creation date are each process's own, so a
        // node one peer had to make with a fresh cache ID would differ on every checksum after.
        Serialization::ProjectSerialization state = Serialization::editableState(serialization);
        clearSceneViews(state.nodes.nodes);
        writer->setProject(state);
    }

    std::vector<std::string_view>
    splitLines(const std::string& text)
    {
        std::vector<std::string_view> lines;
        std::size_t start = 0;
        while (start < text.size()) {
            std::size_t end = text.find('\n', start);
            if (end == std::string::npos) {
                end = text.size();
            }
            lines.push_back(std::string_view(text).substr(start, end - start));
            start = end + 1;
        }

        return lines;
    }

    std::size_t
    indentOf(std::string_view line)
    {
        std::size_t indent = 0;
        while ((indent < line.size()) && ((line[indent] == ' ') || (line[indent] == '-'))) {
            ++indent;
        }

        return indent;
    }

    std::string
    keyOf(std::string_view line)
    {
        line.remove_prefix(indentOf(line));
        const std::size_t colon = line.find(':');

        return std::string(line.substr(0, colon));
    }

    std::string
    shortLine(std::string_view line)
    {
        line.remove_prefix(std::min(line.size(), line.find_first_not_of(' ')));
        const std::size_t kMaxChars = 160;
        if (line.size() > kMaxChars) {
            return std::string(line.substr(0, kMaxChars)) + "...";
        }

        return std::string(line);
    }

    // The keys of the lines enclosing lines[index], outermost first.
    std::string
    yamlPathOf(const std::vector<std::string_view>& lines,
               std::size_t index)
    {
        std::vector<std::string> keys;
        std::size_t indent = (index < lines.size()) ? indentOf(lines[index]) : 0;
        for (std::size_t i = std::min(index, lines.size()); (i-- > 0) && (indent > 0);) {
            if (lines[i].find_first_not_of(' ') == std::string_view::npos) {
                continue;
            }
            const std::size_t lineIndent = indentOf(lines[i]);
            if (lineIndent < indent) {
                keys.push_back(keyOf(lines[i]));
                indent = lineIndent;
            }
        }
        std::string path;
        for (std::vector<std::string>::const_reverse_iterator it = keys.rbegin(); it != keys.rend(); ++it) {
            path += (path.empty() ? "" : " > ") + *it;
        }

        return path.empty() ? std::string("top level") : path;
    }

    // Connecting an input on the peer turns its mask switch on there, as an edit would, while
    // here it may have been turned off since: the switch is set to its state here afterwards.
    void
    appendMaskSwitch(const NodePtr& node,
                     int inputNb,
                     std::vector<Serialization::GraphOp>* switches)
    {
        KnobBoolPtr maskSwitch = node->getMaskEnabledKnob(inputNb);
        if (!maskSwitch) {
            return;
        }
        Serialization::SetKnobOp op;
        op.nodeId = node->getNodeId();
        op.knobName = maskSwitch->getName();
        Serialization::KnobSerialization value;
        if (maskSwitch->toSerialization(&value)) {
            op.value = value;
        }
        switches->push_back(Serialization::GraphOp(op));
    }

    void
    appendInputs(const NodePtr& node,
                 std::vector<Serialization::GraphOp>* ops,
                 std::vector<Serialization::GraphOp>* switches)
    {
        if (node->getParentMultiInstance()) {
            return;
        }
        const int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            NodePtr source = node->getRealGuiInput(i);
            if (source) {
                ops->push_back(Serialization::GraphOp(Serialization::SetInputOp { node->getNodeId(), node->getInputLabel(i), source->getNodeId() }));
                appendMaskSwitch(node, i, switches);
            }
        }
    }

} // namespace

std::string
nodeExistenceKey(const std::string& nodeId)
{
    return "node:" + nodeId;
}

std::vector<std::string>
graphOpKeys(const Serialization::GraphOp& op)
{
    using namespace Serialization;

    return std::visit([](const auto& edit) -> std::vector<std::string> {
        using T = std::decay_t<decltype(edit)>;
        if constexpr (std::is_same_v<T, CreateNodeOp>) {
            return { nodeExistenceKey(edit.node ? edit.node->id : std::string()) };
        } else if constexpr (std::is_same_v<T, DeleteNodeOp>) {
            return { nodeExistenceKey(edit.nodeId) };
        } else if constexpr (std::is_same_v<T, SetKnobOp>) {
            return { std::string("knob:") + knobOwner(edit.nodeId) + "/" + edit.knobName };
        } else if constexpr (std::is_same_v<T, SetInputOp>) {
            return { "input:" + edit.nodeId + "/" + edit.inputLabel };
        } else if constexpr (std::is_same_v<T, RenameOp>) {
            return { "name:" + edit.nodeId };
        } else if constexpr (std::is_same_v<T, SetNodeUiOp>) {
            return { "ui:" + edit.nodeId };
        } else if constexpr (std::is_same_v<T, SetUserKnobsOp>) {
            return { std::string("userKnobs:") + knobOwner(edit.nodeId) };
        } else if constexpr (std::is_same_v<T, SetRotoDataOp>) {
            return { "roto:" + edit.nodeId };
        } else if constexpr (std::is_same_v<T, SetTrackerDataOp>) {
            return { "tracker:" + edit.nodeId };
        } else if constexpr (std::is_same_v<T, SetOriginOp>) {
            return { "origin:" + edit.nodeId };
        } else {
            static_assert(std::is_same_v<T, SetProjectDataOp>);
            std::vector<std::string> keys;
            if (edit.formats) {
                keys.push_back("project:formats");
            }
            if (edit.layers) {
                keys.push_back("project:layers");
            }
            if (edit.variables) {
                keys.push_back("project:variables");
            }

            return keys;
        }
    },
                      op);
}

std::optional<std::string>
graphOpTargetNode(const Serialization::GraphOp& op)
{
    using namespace Serialization;

    return std::visit([](const auto& edit) -> std::optional<std::string> {
        using T = std::decay_t<decltype(edit)>;
        if constexpr (std::is_same_v<T, CreateNodeOp>) {
            return edit.node ? std::optional<std::string>(edit.node->id) : std::nullopt;
        } else if constexpr (std::is_same_v<T, SetKnobOp>) {
            return edit.nodeId;
        } else if constexpr (std::is_same_v<T, SetProjectDataOp>) {
            return std::nullopt;
        } else {
            return edit.nodeId;
        }
    },
                      op);
}

std::vector<std::string>
graphOpNodeIds(const Serialization::GraphOp& op)
{
    std::vector<std::string> ids;
    if (std::optional<std::string> target = graphOpTargetNode(op)) {
        ids.push_back(*target);
    }
    if (const Serialization::SetInputOp* input = std::get_if<Serialization::SetInputOp>(&op)) {
        if (!input->sourceId.empty()) {
            ids.push_back(input->sourceId);
        }
    } else if (const Serialization::CreateNodeOp* create = std::get_if<Serialization::CreateNodeOp>(&op)) {
        if (!create->parentId.empty()) {
            ids.push_back(create->parentId);
        }
    }

    return ids;
}

std::string
canonicalProjectYaml(const ProjectPtr& project)
{
    Serialization::ProjectBundleWriter writer;
    writerFor(project, &writer);

    return writer.projectYaml();
}

std::string
describeYamlDifference(const std::string& hostYaml,
                       const std::string& peerYaml)
{
    if (hostYaml == peerYaml) {
        return std::string();
    }
    const std::vector<std::string_view> host = splitLines(hostYaml);
    const std::vector<std::string_view> peer = splitLines(peerYaml);
    std::size_t first = 0;
    while ((first < host.size()) && (first < peer.size()) && (host[first] == peer[first])) {
        ++first;
    }
    std::size_t common = 0;
    while ((common < host.size() - first) && (common < peer.size() - first) && (host[host.size() - 1 - common] == peer[peer.size() - 1 - common])) {
        ++common;
    }
    const std::size_t hostSpan = host.size() - first - common;
    const std::size_t peerSpan = peer.size() - first - common;
    const std::vector<std::string_view>& located = (first < host.size()) ? host : peer;
    std::string text = yamlPathOf(located, first) + " (line " + std::to_string(first + 1) + "): host ";
    text += (hostSpan > 0) ? ("\"" + shortLine(host[first]) + "\"") : std::string("has nothing");
    text += ", peer ";
    text += (peerSpan > 0) ? ("\"" + shortLine(peer[first]) + "\"") : std::string("has nothing");
    text += "; " + std::to_string(hostSpan) + " host line(s) against " + std::to_string(peerSpan) + " peer line(s) differ";

    return text;
}

std::string
projectChecksum(const ProjectPtr& project)
{
    Serialization::ProjectBundleWriter writer;
    writerFor(project, &writer);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const std::string& yaml = writer.projectYaml();
    hash.addData(QByteArrayView(yaml.data(), static_cast<qsizetype>(yaml.size())));
    for (const auto& member : writer.blobs().members()) {
        hash.addData(QByteArrayView(member.first.data(), static_cast<qsizetype>(member.first.size() + 1)));
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(member.second.data()), static_cast<qsizetype>(member.second.size())));
    }

    return hash.result().toHex().toStdString();
}

std::vector<std::byte>
projectBundleBytes(const ProjectPtr& project)
{
    Serialization::ProjectBundleWriter writer;
    Serialization::ProjectSerialization serialization;
    {
        // A peer loading this must end with every value the checksum covers, defaults included.
        AllKnobValuesSerializationScope allValues;
        project->toSerialization(&serialization);
    }
    writer.setProject(serialization);
    QString stem = project->getProjectFilename();
    if (stem.endsWith(QString::fromUtf8(".ntpz"), Qt::CaseInsensitive)) {
        stem.chop(5);
    }
    writer.setRootFolder(stem.toStdString());
    Serialization::BundleManifest manifest;
    manifest.appVersion = NATRON_VERSION_STRING;
    manifest.creationDate = project->getProjectCreationTime();
    writer.setManifest(manifest);

    std::vector<std::byte> bytes;
    VectorZipOutput output(&bytes);
    writer.write(output);

    return bytes;
}

std::string
parentIdOf(const NodePtr& node)
{
    if (NodePtr mainInstance = node->getParentMultiInstance()) {
        return mainInstance->getNodeId();
    }
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(node->getGroup());
    if (group) {
        NodePtr groupNode = group->getNode();
        if (groupNode) {
            return groupNode->getNodeId();
        }
    }

    return std::string();
}

NodeCollectionPtr
collectionForParent(const ProjectPtr& project,
                    const std::string& parentId)
{
    if (parentId.empty()) {
        return project;
    }
    NodePtr parent = project->findNodeById(parentId);
    if (!parent) {
        return NodeCollectionPtr();
    }
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(parent->getEffectInstance());
    if (group) {
        return group;
    }

    return parent->getGroup();
}

std::string
uniqueScriptName(const NodeCollectionPtr& collection,
                 const std::string& wanted,
                 const Node* except,
                 const std::set<std::string>& taken)
{
    const auto isFree = [&](const std::string& name) {
        return !name.empty() && !taken.count(name) && (!collection || !collection->checkIfNodeNameExists(name, except));
    };
    if (isFree(wanted)) {
        return wanted;
    }
    std::size_t end = wanted.size();
    while (end > 0 && std::isdigit(static_cast<unsigned char>(wanted[end - 1]))) {
        --end;
    }
    std::string base = wanted.substr(0, end);
    if (base.empty()) {
        base = "Node";
    }
    for (unsigned long number = 1;; ++number) {
        const std::string candidate = base + std::to_string(number);
        if (isFree(candidate)) {
            return candidate;
        }
    }
}

std::vector<Serialization::GraphOp>
nodeStateOps(const NodePtr& node)
{
    std::vector<Serialization::GraphOp> ops;
    Serialization::CreateNodeOp create;
    create.parentId = parentIdOf(node);
    create.node = std::make_shared<Serialization::NodeSerialization>();
    {
        AllKnobValuesSerializationScope allValues;
        node->toSerialization(create.node.get());
    }
    ops.push_back(Serialization::GraphOp(create));

    std::vector<Serialization::GraphOp> switches;
    appendInputs(node, &ops, &switches);
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance());
    if (group) {
        NodesList inside;
        group->getNodes_recursive(inside, true);
        for (const NodePtr& child : inside) {
            appendInputs(child, &ops, &switches);
        }
    }

    const NodesWList outputs = node->getOutputs();
    std::set<const Node*> done;
    for (const NodeWPtr& weak : outputs) {
        NodePtr output = weak.lock();
        if (!output || !output->isActivated() || output->getParentMultiInstance() || !done.insert(output.get()).second) {
            continue;
        }
        const int nInputs = output->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            if (output->getRealGuiInput(i) == node) {
                ops.push_back(Serialization::GraphOp(Serialization::SetInputOp { output->getNodeId(), output->getInputLabel(i), node->getNodeId() }));
                appendMaskSwitch(output, i, &switches);
            }
        }
    }
    ops.insert(ops.end(), switches.begin(), switches.end());

    return ops;
}

bool
hasDependents(const NodePtr& node)
{
    NodesList nodes;
    nodes.push_back(node);
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance());
    if (group) {
        group->getNodes_recursive(nodes, true);
    }
    std::set<const KnobHolder*> own;
    for (const NodePtr& each : nodes) {
        own.insert(each->getEffectInstance().get());
    }
    for (const NodePtr& each : nodes) {
        for (const KnobIPtr& knob : each->getKnobs()) {
            KnobI::ListenerDimsMap listeners;
            knob->getListeners(listeners);
            for (const KnobI::ListenerDimsMap::value_type& listener : listeners) {
                KnobIPtr other = listener.first.lock();
                if (other && !own.count(other->getHolder())) {
                    return true;
                }
            }
        }
    }

    return false;
}

} // namespace LiveSession
NATRON_NAMESPACE_EXIT
