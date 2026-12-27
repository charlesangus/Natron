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

#include "Link.h"

#include <vector>

#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"

NATRON_NAMESPACE_ENTER

std::string
Link::getPluginDescription() const
{
    if (_local) {
        return "Carries the image of any node in the same graph level without a visible connection.";
    }

    return "Carries the image of an Anchor without a visible connection.";
}

void
Link::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));
    std::vector<KnobStringPtr> knobs;

    if (_local) {
        KnobStringPtr source = AppManager::createKnob<KnobString>(this, std::string("Source Name"));
        source->setName(kLocalLinkParamSourceName);
        knobs.push_back(source);
    } else {
        KnobStringPtr id = AppManager::createKnob<KnobString>(this, std::string("Anchor ID"));
        id->setName(kAnchorParamAnchorId);
        KnobStringPtr name = AppManager::createKnob<KnobString>(this, std::string("Anchor Name"));
        name->setName(kLinkParamAnchorName);
        knobs.push_back(id);
        knobs.push_back(name);
    }

    for (const KnobStringPtr& knob : knobs) {
        knob->setAnimationEnabled(false);
        knob->setEvaluateOnChange(false);
        knob->setHashExempt(true);
        knob->setSecretByDefault(true);
        knob->setSecret(true);
        page->addKnob(knob);
    }
}

namespace {
const char kArrow[] = "\xE2\x86\x92";
}

void
Link::dropListeners()
{
    QObject::disconnect(_renamed);
    QObject::disconnect(_recoloured);
    QObject::disconnect(_sourceDeleted);
}

void
Link::setTileLabel(const std::string& text)
{
    KnobStringPtr label = getKnobByNameAndType<KnobString>(kUserLabelKnobName);

    if (label) {
        label->setValue(text);
    }
}

void
Link::syncColor(const Node& source)
{
    if (source.hasUserColor()) {
        double r, g, b;
        source.getUserColor(&r, &g, &b);
        getNode()->setColor(r, g, b);
    } else {
        getNode()->resetColor();
    }
}

void
Link::warnLostSource(const std::string& message)
{
    _warned = true;
    setPersistentMessage(eMessageTypeWarning, message);
}

void
Link::followSource(const NodePtr& source)
{
    _source = source;
    _sourceName = _local ? source->getLabel_mt_safe() : Anchor::anchorName(source);
    if (_local) {
        KnobStringPtr sourceName = getKnobByNameAndType<KnobString>(kLocalLinkParamSourceName);
        if (sourceName) {
            sourceName->setValue(source->getScriptName_mt_safe());
        }
        setTileLabel("Local: " + _sourceName);

        return;
    }

    KnobStringPtr sourceId = std::dynamic_pointer_cast<KnobString>(source->getKnobByName(kAnchorParamAnchorId));
    KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);
    KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
    if (sourceId && id) {
        id->setValue(sourceId->getValue());
    }
    if (name) {
        name->setValue(_sourceName);
    }
    setTileLabel(std::string(kArrow) + " " + _sourceName);
    syncColor(*source);
}

std::string
Link::sourceKind() const
{
    return _local ? "Source " : "Anchor ";
}

void
Link::onEffectCreated(bool /*mayCreateFileDialog*/,
                      const CreateNodeArgs& /*args*/)
{
    // A load or a paste restores the stored name before this runs. A link that was connected when
    // it was saved or copied is connected again once every node exists, which clears the warning,
    // so the warning only remains on a link that was an orphan, or whose anchor was not copied
    // with it and is not live here.
    KnobStringPtr name = getKnobByNameAndType<KnobString>(_local ? kLocalLinkParamSourceName : kLinkParamAnchorName);

    if (!name || name->getValue().empty() || getNode()->getRealInput(0)) {
        return;
    }
    _sourceName = name->getValue();
    warnLostSource(sourceKind() + _sourceName + " no longer exists");
}

void
Link::onInputSourceDeleted(int /*inputNo*/,
                           const std::string& /*sourceName*/)
{
    if (!_sourceName.empty() && !getNode()->getRealInput(0)) {
        warnLostSource(sourceKind() + _sourceName + " no longer exists");
    }
}

void
Link::onInputConnectionChanged(int inputNo)
{
    NodePtr source = getNode()->getRealInput(inputNo);
    const NodePtr previous = _source.lock();

    if (!source) {
        // Only a link that had a source has anything to report: a link loaded or created without
        // one is not an orphan.
        if (_sourceName.empty() || _warned) {
            return;
        }
        dropListeners();
        const std::string kind = sourceKind();
        // A disconnect queued behind a render lands after its source was deactivated.
        if (!previous || !previous->isActivated()) {
            warnLostSource(kind + _sourceName + " no longer exists");
            return;
        }
        // A deliberate disconnect leaves the source alive, so the first message stands unless the
        // source is deleted afterwards.
        warnLostSource(kind + _sourceName + " is disconnected");
        _sourceDeleted = QObject::connect(previous.get(), &Node::deactivated, this, [this, kind](bool) {
            if (!getNode()->getRealInput(0)) {
                setPersistentMessage(eMessageTypeWarning, kind + _sourceName + " no longer exists");
            } }, Qt::SingleShotConnection);
        return;
    }
    dropListeners();
    if (!_local && !Anchor::isAnchor(source)) {
        return;
    }
    if (_warned) {
        _warned = false;
        clearPersistentMessage(false);
    }
    followSource(source);
    const NodeWPtr weak = source;
    if (!_local && (source->getPluginID() == PLUGINID_NATRON_DOT)) {
        // A dot anchor is named by its label, not its script name.
        _renamed = QObject::connect(source.get(), &Node::nodeExtraLabelChanged, this, [this, weak](const QString&) {
            NodePtr anchor = weak.lock();
            if (!anchor) {
                return;
            }
            _sourceName = Anchor::anchorName(anchor);
            KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
            if (name) {
                name->setValue(_sourceName);
            }
            setTileLabel(std::string(kArrow) + " " + _sourceName);
        });
        _recoloured = QObject::connect(source.get(), &Node::userColorChanged, this, [this, weak]() {
            NodePtr anchor = weak.lock();
            if (anchor) {
                syncColor(*anchor);
            }
        });

        return;
    }
    _renamed = QObject::connect(source.get(), &Node::scriptNameChanged, this, [this](const QString& newName) {
        _sourceName = newName.toStdString();
        if (_local) {
            KnobStringPtr sourceName = getKnobByNameAndType<KnobString>(kLocalLinkParamSourceName);
            if (sourceName) {
                sourceName->setValue(_sourceName);
            }
            setTileLabel("Local: " + _sourceName);
            return;
        }
        KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
        if (name) {
            name->setValue(_sourceName);
        }
        setTileLabel(std::string(kArrow) + " " + _sourceName);
    });
    if (!_local) {
        _recoloured = QObject::connect(source.get(), &Node::userColorChanged, this, [this, weak]() {
            NodePtr anchor = weak.lock();
            if (anchor) {
                syncColor(*anchor);
            }
        });
    }
}

Link::OrphanState
Link::getOrphanState() const
{
    OrphanState state;
    KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);
    KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
    const NodePtr node = getNode();

    state.anchorId = id ? id->getValue() : std::string();
    state.anchorName = name ? name->getValue() : std::string();
    state.hasColor = node->hasUserColor();
    if (state.hasColor) {
        node->getUserColor(&state.r, &state.g, &state.b);
    }

    return state;
}

void
Link::restoreOrphan(const OrphanState& state)
{
    if (_local) {
        return;
    }
    const NodePtr node = getNode();

    if (node->getRealInput(0)) {
        node->disconnectInput(0);
    }
    dropListeners();
    _source.reset();
    _sourceName = state.anchorName;

    KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);
    KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
    if (id) {
        id->setValue(state.anchorId);
    }
    if (name) {
        name->setValue(state.anchorName);
    }
    setTileLabel(std::string(kArrow) + " " + state.anchorName);
    if (state.hasColor) {
        node->setColor(state.r, state.g, state.b);
    } else {
        node->resetColor();
    }
    if (!state.anchorName.empty()) {
        warnLostSource(sourceKind() + state.anchorName + " no longer exists");
    }
}

bool
Link::reconnectToAnchor(const NodePtr& link)
{
    if (!link || (link->getPluginID() != PLUGINID_NATRON_LINK) || link->getRealInput(0)) {
        return false;
    }
    const NodeCollectionPtr group = link->getGroup();
    KnobStringPtr id = std::dynamic_pointer_cast<KnobString>(link->getKnobByName(kAnchorParamAnchorId));
    KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(link->getKnobByName(kLinkParamAnchorName));
    const std::string wantedId = id ? id->getValue() : std::string();
    const std::string wantedName = name ? name->getValue() : std::string();

    if (!group || (wantedId.empty() && wantedName.empty())) {
        return false;
    }
    NodePtr byName;
    const NodesList nodes = group->getNodes();
    for (const NodePtr& candidate : nodes) {
        if (!candidate->isActivated() || !Anchor::isAnchor(candidate)) {
            continue;
        }
        KnobStringPtr anchorId = std::dynamic_pointer_cast<KnobString>(candidate->getKnobByName(kAnchorParamAnchorId));
        if (!wantedId.empty() && anchorId && (anchorId->getValue() == wantedId)) {
            return NodeCollection::connectNodes(0, candidate, link);
        }
        if (!byName && !wantedName.empty() && (Anchor::anchorName(candidate) == wantedName)) {
            byName = candidate;
        }
    }

    return byName && NodeCollection::connectNodes(0, byName, link);
}

void
Link::warnSourceMissing(const std::string& sourceName)
{
    if (!_local || sourceName.empty() || getNode()->getRealInput(0)) {
        return;
    }
    _sourceName = sourceName;
    KnobStringPtr knob = getKnobByNameAndType<KnobString>(kLocalLinkParamSourceName);
    if (knob) {
        knob->setValue(sourceName);
    }
    warnLostSource(sourceKind() + sourceName + " no longer exists");
}

bool
Link::reconnectToSource(const NodePtr& localLink,
                        const std::string& sourceName)
{
    if (!localLink || (localLink->getPluginID() != PLUGINID_NATRON_LOCALLINK) || localLink->getRealInput(0) || sourceName.empty()) {
        return false;
    }
    const NodeCollectionPtr group = localLink->getGroup();
    const NodePtr source = group ? group->getNodeByName(sourceName) : NodePtr();

    if (!source || (source == localLink) || !source->isActivated()) {
        return false;
    }

    return NodeCollection::connectNodes(0, source, localLink);
}

void
LinkAdoptions::recordOrphans(const NodePtr& anchor)
{
    _links.clear();
    // A Dot counts too: labelling it may be what promotes it to a dot anchor.
    const bool mayAdopt = Anchor::isAnchor(anchor) || (anchor && (anchor->getPluginID() == PLUGINID_NATRON_DOT));
    const NodeCollectionPtr group = mayAdopt ? anchor->getGroup() : NodeCollectionPtr();

    if (!group) {
        return;
    }
    const NodesList nodes = group->getNodes();
    for (const NodePtr& candidate : nodes) {
        Link* link = dynamic_cast<Link*>(candidate->getEffectInstance().get());
        if (link && !link->isLocal() && candidate->isActivated() && !candidate->getRealInput(0)) {
            _links.push_back(std::make_pair(NodeWPtr(candidate), link->getOrphanState()));
        }
    }
}

void
LinkAdoptions::keepAdoptedBy(const NodePtr& anchor)
{
    for (std::list<std::pair<NodeWPtr, Link::OrphanState>>::iterator it = _links.begin(); it != _links.end();) {
        const NodePtr link = it->first.lock();
        if (anchor && link && (link->getRealInput(0) == anchor)) {
            ++it;
        } else {
            it = _links.erase(it);
        }
    }
}

void
LinkAdoptions::restoreOrphans()
{
    for (const std::pair<NodeWPtr, Link::OrphanState>& adopted : _links) {
        const NodePtr link = adopted.first.lock();
        Link* effect = link ? dynamic_cast<Link*>(link->getEffectInstance().get()) : nullptr;
        if (effect) {
            effect->restoreOrphan(adopted.second);
        }
    }
    _links.clear();
}

NATRON_NAMESPACE_EXIT
