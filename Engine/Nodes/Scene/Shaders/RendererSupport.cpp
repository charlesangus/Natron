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

#include "RendererSupport.h"

#include <QMetaObject>
#include <QTimer>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"

NATRON_NAMESPACE_ENTER

namespace RendererSupport {
std::vector<std::string>
checkRendererChoices()
{
    std::vector<std::string> choices;

    choices.push_back(kRendererSupportNone);
    for (const std::string& renderer : MtlxSceneIndex::registeredRenderers()) {
        choices.push_back(renderer);
    }

    return choices;
}

std::vector<UnsupportedNode>
findUnsupportedNodes(const NetworkBuilder& builder,
                     const std::string& renderer)
{
    const std::shared_ptr<const MtlxBackend> backend = (renderer == kRendererSupportNone) ? nullptr : MtlxSceneIndex::makeBackend(renderer);

    return backend ? findUnsupportedNodes(builder, *backend) : std::vector<UnsupportedNode>();
}

std::vector<UnsupportedNode>
findUnsupportedNodes(const NetworkBuilder& builder,
                     const MtlxBackend& backend)
{
    return findUnsupportedNodes(builder.getNestedResultUpstreamNodes(), backend);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct Reader {
    // Empty for a builder's result, which stands for a terminal.
    std::string nodeDef;
    std::string input;
};

// The readers among nodes of each node they read. Only MaterialX nodes and results are kept: a
// Group or a connector passes the value on to readers this cannot see.
std::map<const Node*, std::vector<Reader>>
readersAmong(const std::vector<NodePtr>& nodes)
{
    std::map<const Node*, std::vector<Reader>> readers;

    for (const NodePtr& node : nodes) {
        const EffectInstance* effect = node->getEffectInstance().get();
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(effect);
        if (!network) {
            continue;
        }
        Reader reader;
        if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect)) {
            reader.nodeDef = mtlx->getShaderId();
        } else if (!network->layout().builderResult) {
            continue;
        }
        const std::vector<std::string> ports = network->getPorts();
        for (int i = 0; i < (int)ports.size(); ++i) {
            const NodePtr upstream = networkInputOf(*node, i);
            if (upstream) {
                reader.input = ports[i];
                readers[upstream.get()].push_back(reader);
            }
        }
    }

    return readers;
}

// The rule the translator applies to a node whose mapping names its readers.
bool
readByOthers(const MtlxNodeMapping& mapping,
             const std::vector<Reader>& readers)
{
    for (const Reader& reader : readers) {
        if ((mapping.readers.count(reader.nodeDef) == 0) || (!mapping.readerInput.empty() && (reader.input != mapping.readerInput))) {
            return true;
        }
    }

    return false;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

std::vector<UnsupportedNode>
findUnsupportedNodes(const std::vector<NodePtr>& nodes,
                     const MtlxBackend& backend)
{
    std::vector<UnsupportedNode> found;
    const MtlxLibrary& library = MtlxLibrary::standard();
    const MtlxTranslator translator(backend, library);
    const std::map<const Node*, std::vector<Reader>> readers = readersAmong(nodes);

    for (const NodePtr& node : nodes) {
        const EffectInstance* effect = node->getEffectInstance().get();
        UnsupportedNode entry;

        entry.node = node;
        if (const ShaderPlaceholder* placeholder = dynamic_cast<const ShaderPlaceholder*>(effect)) {
            const std::string shaderId = placeholder->getPlaceholderShaderId();
            entry.reason = shaderId.empty() ? std::string("a shader with no id has no node") : ("the shader " + shaderId + " has no node");
            found.push_back(entry);
        } else if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect)) {
            const std::string nodeDefName = mtlx->getShaderId();
            const MtlxSupport support = translator.supports(library.nodeDef(nodeDefName));

            if (!support.supported) {
                entry.reason = support.reason.empty() ? nodeDefName : support.reason;
                found.push_back(entry);
                continue;
            }
            const MtlxNodeMapping* mapping = backend.mapping(nodeDefName);
            const std::map<const Node*, std::vector<Reader>>::const_iterator read = readers.find(node.get());
            if (mapping && !mapping->readers.empty() && (read != readers.end()) && readByOthers(*mapping, read->second)) {
                entry.reason = mapping->readerError.empty() ? std::string("nothing that reads it translates") : mapping->readerError;
                found.push_back(entry);
            }
        }
    }

    return found;
}

std::string
describeUnsupported(const std::string& renderer,
                    std::size_t count)
{
    if ((count == 0) || (renderer == kRendererSupportNone)) {
        return std::string();
    }

    return std::to_string(count) + ((count == 1) ? " shader cannot be rendered by " : " shaders cannot be rendered by ") + renderer;
}

void
RendererCheck::createKnobs(KnobHolder* holder,
                           const KnobPagePtr& page)
{
    KnobChoicePtr renderer = AppManager::createKnob<KnobChoice>(holder, QObject::tr("Check Renderer"));
    std::vector<ChoiceOption> options;

    for (const std::string& choice : checkRendererChoices()) {
        options.push_back(ChoiceOption(choice));
    }
    renderer->setName(kRendererSupportParamCheckRenderer);
    renderer->populateChoices(options);
    renderer->setHintToolTip(QObject::tr("Marks the shaders this renderer cannot translate. The check only reports; "
                                         "it changes nothing the node authors.")
                                 .toStdString());
    renderer->setAnimationEnabled(false);
    renderer->setEvaluateOnChange(false);
    renderer->setHashExempt(true);
    page->addKnob(renderer);
    _renderer = renderer;

    KnobStringPtr result = AppManager::createKnob<KnobString>(holder, QObject::tr("Unsupported Shaders"));
    result->setName(kRendererSupportParamCheckResult);
    result->setAnimationEnabled(false);
    result->setAsLabel();
    result->setEvaluateOnChange(false);
    result->setIsPersistent(false);
    result->setHashExempt(true);
    page->addKnob(result);
    _result = result;
}

bool
RendererCheck::isCheckKnob(const KnobI* k) const
{
    const KnobChoicePtr renderer = _renderer.lock();

    return renderer && (k == renderer.get());
}

std::string
RendererCheck::getRenderer() const
{
    const KnobChoicePtr renderer = _renderer.lock();

    return renderer ? renderer->getActiveEntry().id : std::string(kRendererSupportNone);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

const int kRefreshDebounceMs = 150;
const std::size_t kGroupSummaryEntries = 5;

std::string
groupSummary(const std::string& renderer,
             const std::vector<std::pair<std::string, std::string>>& inside)
{
    std::string text = describeUnsupported(renderer, inside.size());
    const std::size_t shown = std::min(inside.size(), kGroupSummaryEntries);

    for (std::size_t i = 0; i < shown; ++i) {
        text += "\n" + inside[i].first + ": " + inside[i].second;
    }
    if (inside.size() > shown) {
        text += "\nand " + std::to_string(inside.size() - shown) + " more";
    }

    return text;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

std::vector<UnsupportedNode>
RendererCheck::refresh(NetworkBuilder& builder)
{
    const std::string renderer = getRenderer();
    const std::vector<UnsupportedNode> found = findUnsupportedNodes(builder, renderer);
    const KnobStringPtr result = _result.lock();

    if (result) {
        result->setValue(describeUnsupported(renderer, found.size()));
    }

    std::map<const Node*, std::pair<NodePtr, std::string>> wanted;
    // Per Group holding a node, in the order found.
    std::map<const Node*, std::pair<NodePtr, std::vector<std::pair<std::string, std::string>>>> groups;
    const NodeGroup* root = &builder;

    for (const UnsupportedNode& entry : found) {
        wanted[entry.node.get()] = std::make_pair(entry.node, entry.reason);
        const std::pair<std::string, std::string> line(entry.node->getLabel_mt_safe(), entry.reason);
        NodeCollectionPtr parent = entry.node->getGroup();

        while (parent) {
            const NodeGroup* group = dynamic_cast<const NodeGroup*>(parent.get());
            const NodePtr groupNode = group ? group->getNode() : NodePtr();
            if (!group || (group == root) || !groupNode) {
                break;
            }
            std::pair<NodePtr, std::vector<std::pair<std::string, std::string>>>& slot = groups[groupNode.get()];
            slot.first = groupNode;
            slot.second.push_back(line);
            parent = groupNode->getGroup();
        }
    }
    for (const auto& group : groups) {
        wanted[group.first] = std::make_pair(group.second.first, groupSummary(renderer, group.second.second));
    }
    applyMarks(wanted);

    return found;
}

void
RendererCheck::applyMarks(const std::map<const Node*, std::pair<NodePtr, std::string>>& wanted)
{
    // A mark is ours only while the node still holds the text we put there.
    const auto holdsText = [](const NodePtr& node, const std::string& text) {
        QString held;
        int type = 0;
        node->getPersistentMessage(&held, &type, false);

        return held == QString::fromUtf8(text.c_str());
    };

    for (std::map<const Node*, Mark>::iterator it = _marks.begin(); it != _marks.end();) {
        const NodePtr node = it->second.node.lock();
        const std::map<const Node*, std::pair<NodePtr, std::string>>::const_iterator keep = wanted.find(it->first);

        if (node && ((keep == wanted.end()) || (keep->second.second != it->second.text))) {
            if (holdsText(node, it->second.text)) {
                node->clearPersistentMessage(false);
            }
        }
        if (!node || (keep == wanted.end())) {
            it = _marks.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& entry : wanted) {
        const NodePtr& node = entry.second.first;
        const std::string& text = entry.second.second;
        const std::map<const Node*, Mark>::const_iterator existing = _marks.find(entry.first);

        if ((existing != _marks.end()) && (existing->second.text == text) && holdsText(node, text)) {
            continue;
        }
        if (node->hasPersistentMessage()) {
            _marks.erase(entry.first);
            continue;
        }
        node->setPersistentMessage(eMessageTypeWarning, text);
        Mark mark;
        mark.node = node;
        mark.text = text;
        _marks[entry.first] = mark;
    }
}

void
RendererCheck::scheduleRefresh(NetworkBuilder& owner)
{
    if (_refreshPending.exchange(true)) {
        return;
    }
    NetworkBuilder* builder = &owner;
    // The owner is the context, so a timer that outlives the node does nothing.
    QMetaObject::invokeMethod(builder, [this, builder]() { QTimer::singleShot(kRefreshDebounceMs, builder, [this, builder]() {
                                                               _refreshPending.store(false);
                                                               ignore_result(refresh(*builder));
                                                           }); }, Qt::QueuedConnection);
}
} // namespace RendererSupport

NATRON_NAMESPACE_EXIT
