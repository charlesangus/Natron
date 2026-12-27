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

#include <memory>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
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
    std::vector<UnsupportedNode> found;
    const MtlxLibrary& library = MtlxLibrary::standard();
    const MtlxTranslator translator(backend, library);

    for (const NodePtr& node : builder.getNestedResultUpstreamNodes()) {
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

std::vector<UnsupportedNode>
RendererCheck::refresh(const NetworkBuilder& builder)
{
    const std::string renderer = getRenderer();
    const std::vector<UnsupportedNode> found = findUnsupportedNodes(builder, renderer);
    const KnobStringPtr result = _result.lock();

    if (result) {
        result->setValue(describeUnsupported(renderer, found.size()));
    }

    return found;
}
} // namespace RendererSupport

NATRON_NAMESPACE_EXIT
