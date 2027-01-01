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

#include "NetworkNode.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <mutex>
#include <set>
#include <sstream>
#include <variant>

#include <QCoreApplication>
#include <QDebug>
#include <QString>
#include <QStringList>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/MissingPluginNode.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"

#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct LayoutRegistry {
    std::mutex mutex;
    std::map<std::string, const NetworkNodeLayout*> byId;
    std::map<std::string, NetworkNode::LayoutBuilder> builders;
    std::deque<std::unique_ptr<NetworkNodeLayout>> storage;
    // The targets of every registered plug-in, by plug-in ID, in registration order.
    std::vector<std::pair<std::string, std::vector<std::string>>> registered;
};

LayoutRegistry&
layoutRegistry()
{
    static LayoutRegistry registry;

    return registry;
}

const NetworkNodeLayout&
emptyLayout()
{
    static const NetworkNodeLayout layout;

    return layout;
}

std::string
knobScriptName(const std::string& text)
{
    std::string ret;

    for (char c : text) {
        ret += std::isalnum((unsigned char)c) ? c : '_';
    }

    return ret;
}

KnobIPtr
createAttributeKnob(EffectInstance* holder,
                    const NetworkAttribute& attribute)
{
    const int dims = std::max(1, attribute.dimensions);
    KnobIPtr knob;

    switch (attribute.knob) {
    case NetworkKnobKind::None:
        return KnobIPtr();
    case NetworkKnobKind::Double: {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(holder, attribute.label, dims);
        for (int d = 0; d < dims; ++d) {
            if (d < (int)attribute.defaults.size()) {
                k->setDefaultValue(attribute.defaults[d], d);
            }
            if (attribute.hasMinimum) {
                k->setMinimum(attribute.minimum, d);
            }
            if (attribute.hasDisplayMinimum) {
                k->setDisplayMinimum(attribute.displayMinimum, d);
            }
            if (attribute.hasDisplayMaximum) {
                k->setDisplayMaximum(attribute.displayMaximum, d);
            }
        }
        knob = k;
        break;
    }
    case NetworkKnobKind::Int: {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(holder, attribute.label, dims);
        for (int d = 0; d < dims; ++d) {
            if (d < (int)attribute.defaults.size()) {
                k->setDefaultValue((int)attribute.defaults[d], d);
            }
            if (attribute.hasMinimum) {
                k->setMinimum((int)attribute.minimum, d);
            }
            if (attribute.hasDisplayMinimum) {
                k->setDisplayMinimum((int)attribute.displayMinimum, d);
            }
            if (attribute.hasDisplayMaximum) {
                k->setDisplayMaximum((int)attribute.displayMaximum, d);
            }
        }
        knob = k;
        break;
    }
    case NetworkKnobKind::Bool: {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(holder, attribute.label, 1);
        if (!attribute.defaults.empty()) {
            k->setDefaultValue(attribute.defaults[0] != 0.);
        }
        knob = k;
        break;
    }
    case NetworkKnobKind::Choice: {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(holder, attribute.label, 1);
        std::vector<ChoiceOption> options;
        for (const NetworkChoice& choice : attribute.choices) {
            options.push_back(ChoiceOption(choice.id, choice.label, std::string()));
        }
        (void)k->populateChoices(options);
        k->setDefaultValue(attribute.defaultChoice);
        knob = k;
        break;
    }
    case NetworkKnobKind::Color: {
        KnobColorPtr k = AppManager::createKnob<KnobColor>(holder, attribute.label, dims);
        for (int d = 0; d < dims; ++d) {
            if (d < (int)attribute.defaults.size()) {
                k->setDefaultValue(attribute.defaults[d], d);
            }
            if (attribute.hasDisplayMinimum) {
                k->setDisplayMinimum(attribute.displayMinimum, d);
            }
            if (attribute.hasDisplayMaximum) {
                k->setDisplayMaximum(attribute.displayMaximum, d);
            }
        }
        knob = k;
        break;
    }
    case NetworkKnobKind::String:
    case NetworkKnobKind::Table: {
        KnobStringPtr k = AppManager::createKnob<KnobString>(holder, attribute.label, 1);
        if (attribute.knob == NetworkKnobKind::Table) {
            k->setAsMultiLine();
        }
        k->setDefaultValue(attribute.defaultText);
        k->setAnimationEnabled(false);
        knob = k;
        break;
    }
    case NetworkKnobKind::File: {
        KnobFilePtr k = AppManager::createKnob<KnobFile>(holder, attribute.label, 1);
        k->setDefaultValue(attribute.defaultText);
        k->setAnimationEnabled(false);
        knob = k;
        break;
    }
    case NetworkKnobKind::Parametric: {
        KnobParametricPtr k = AppManager::createKnob<KnobParametric>(holder, attribute.label, dims);
        static const double colours[3][3] = { { 0.71, 0.16, 0.16 }, { 0., 0.55, 0. }, { 0.29, 0.29, 0.84 } };
        k->setParametricRange(0., 1.);
        for (int d = 0; d < dims; ++d) {
            if (dims == 3) {
                k->setCurveColor(d, colours[d][0], colours[d][1], colours[d][2]);
            }
            const bool seeded = (d < (int)attribute.curves.size()) && !attribute.curves[d].empty();
            if (!seeded) {
                StatusEnum first = k->addControlPoint(eValueChangedReasonPluginEdited, d, 0., 0., eKeyframeTypeCubic);
                StatusEnum second = k->addControlPoint(eValueChangedReasonPluginEdited, d, 1., 1., eKeyframeTypeCubic);
                Q_UNUSED(first);
                Q_UNUSED(second);
                continue;
            }
            for (const NetworkCurvePoint& point : attribute.curves[d]) {
                StatusEnum added = k->addControlPoint(eValueChangedReasonPluginEdited, d, point.x, point.y, point.interpolation);
                Q_UNUSED(added);
            }
        }
        k->setDefaultCurvesFromCurves();
        knob = k;
        break;
    }
    }
    for (int d = 0; (d < dims) && (d < (int)attribute.dimensionNames.size()); ++d) {
        knob->setDimensionName(d, attribute.dimensionNames[d]);
    }
    knob->setName(NetworkNode::knobNameOf(attribute.ramp.empty() ? attribute.name : attribute.ramp));
    if (!attribute.hint.empty()) {
        knob->setHintToolTip(attribute.hint);
    }

    return knob;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

KnobIPtr
createNetworkAttributeKnob(EffectInstance* holder,
                           const NetworkAttribute& attribute)
{
    return createAttributeKnob(holder, attribute);
}

std::string
networkJoinPorts(const std::vector<std::string>& ports)
{
    std::string ret;

    for (const std::string& port : ports) {
        if (!ret.empty()) {
            ret += ' ';
        }
        ret += port;
    }

    return ret;
}

std::vector<std::string>
networkSplitPorts(const std::string& text)
{
    std::vector<std::string> ret;
    std::istringstream in(text);
    std::string port;

    while (in >> port) {
        ret.push_back(port);
    }

    return ret;
}

const NetworkNodeLayout*
NetworkNode::addLayout(const NetworkNodeLayout& layout)
{
    LayoutRegistry& registry = layoutRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    registry.storage.push_back(std::make_unique<NetworkNodeLayout>(layout));
    const NetworkNodeLayout* ret = registry.storage.back().get();
    registry.byId[layout.pluginId] = ret;

    return ret;
}

const NetworkNodeLayout*
NetworkNode::findLayout(const std::string& pluginId)
{
    LayoutRegistry& registry = layoutRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const std::map<std::string, const NetworkNodeLayout*>::const_iterator it = registry.byId.find(pluginId);

    if (it != registry.byId.end()) {
        return it->second;
    }
    const std::map<std::string, LayoutBuilder>::iterator pending = registry.builders.find(pluginId);
    if (pending == registry.builders.end()) {
        return nullptr;
    }
    const LayoutBuilder build = pending->second;
    registry.builders.erase(pending);
    std::unique_ptr<NetworkNodeLayout> layout = std::make_unique<NetworkNodeLayout>();
    std::string error;
    if (!build(layout.get(), &error)) {
        qWarning() << "The layout of" << QString::fromUtf8(pluginId.c_str()) << "cannot be built:" << QString::fromUtf8(error.c_str());

        return nullptr;
    }
    registry.storage.push_back(std::move(layout));
    const NetworkNodeLayout* ret = registry.storage.back().get();
    registry.byId[pluginId] = ret;

    return ret;
}

void
NetworkNode::addLayoutBuilder(const std::string& pluginId,
                              const LayoutBuilder& builder)
{
    LayoutRegistry& registry = layoutRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    registry.builders[pluginId] = builder;
}

Plugin*
NetworkNode::registerPlugin(const NetworkNodeLayout& layout)
{
    std::map<std::string, void (*)()> functions;

    functions.insert(std::make_pair("BuildEffect", (void (*)())&NetworkNode::BuildEffect));
    LibraryBinary* binary = new LibraryBinary(functions);
    const QString label = QString::fromUtf8(layout.label.c_str());
    const QStringList grouping = QString::fromUtf8(layout.grouping.c_str()).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    Plugin* plugin = appPTR->registerPlugin(QString(), grouping, QString::fromUtf8(layout.pluginId.c_str()), label,
                                            QString::fromUtf8(layout.icon.c_str()), QStringList(), false, false, binary, false, 1, 0, false);

    if (!plugin) {
        return nullptr;
    }
    plugin->setForInternalUseOnly(true);
    plugin->setFirstInputDataKind(true, eDataKindNetwork);
    plugin->setInputDataKinds({ eDataKindNetwork });
    // Plug-ins registered after AppManager::load() get no script-name label from it.
    plugin->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(label));
    {
        LayoutRegistry& registry = layoutRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.registered.emplace_back(layout.pluginId, layout.targets);
    }

    return plugin;
}

std::vector<std::pair<std::string, std::vector<std::string>>>
NetworkNode::registeredPlugins()
{
    LayoutRegistry& registry = layoutRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    return registry.registered;
}

std::vector<const NetworkNodeLayout*>
NetworkNode::layoutsTakingOutput(const NetworkNodeLayout& layout,
                                 const std::string& attribute,
                                 const std::vector<std::string>& outputTargets,
                                 const OutputPortDescriptor& output)
{
    const std::vector<const NetworkNodeLayout*> candidates = layout.variantLayouts ? layout.variantLayouts(layout.pluginId) : std::vector<const NetworkNodeLayout*> { &layout };
    std::vector<const NetworkNodeLayout*> ret;

    for (const NetworkNodeLayout* candidate : candidates) {
        if (!candidate) {
            continue;
        }
        for (const NetworkAttribute& port : candidate->attributes) {
            if ((port.name != attribute) || !canShowPort(port) || port.image) {
                continue;
            }
            const std::vector<std::string>& inputTargets = port.targets.empty() ? candidate->targets : port.targets;
            if (canConnectPorts(outputTargets, output, inputTargets, port.port)) {
                ret.push_back(candidate);
            }
            break;
        }
    }

    return ret;
}

EffectInstance*
NetworkNode::BuildEffect(NodePtr node)
{
    const Plugin* plugin = node ? node->getPlugin() : nullptr;
    const NetworkNodeLayout* layout = plugin ? findLayout(plugin->getPluginID().toStdString()) : nullptr;

    return (layout && layout->buildEffect) ? layout->buildEffect(node) : new NetworkNode(node);
}

NetworkNode::NetworkNode(NodePtr node)
    : NativeEffectBase(node)
    , _layout(nullptr)
    , _spec()
    , _current()
    , _applyingPorts(false)
    , _attributeKnobs()
    , _variantKnobs()
    , _extraAttributes(nullptr)
    , _extraHistory()
    , _portsKnob()
    , _inputOutputsKnob()
{
    const Plugin* plugin = node ? node->getPlugin() : nullptr;

    const NetworkNodeLayout* found = plugin ? findLayout(plugin->getPluginID().toStdString()) : nullptr;
    _layout.store(found ? found : &emptyLayout(), std::memory_order_release);
    _attributeKnobs.store(std::make_shared<const AttributeKnobs>(AttributeKnobs { &layout(), {} }), std::memory_order_release);
    _spec = NodeSpec {
        .id = layout().pluginId,
        .label = layout().label,
        .description = layout().description,
        .grouping = layout().grouping,
        .majorVersion = 1,
        .minorVersion = 0,
        .internal = true,
        .outputKind = eDataKindNetwork,
    };
    publishSpec(sanitizePorts(layout().defaultPorts));
}

NetworkNode::~NetworkNode()
{
}

const NetworkAttribute*
NetworkNode::findAttribute(const std::string& name) const
{
    for (const NetworkAttribute& attribute : layout().attributes) {
        if (attribute.name == name) {
            return &attribute;
        }
    }
    if (const std::vector<NetworkAttribute>* extra = _extraAttributes.load(std::memory_order_acquire)) {
        for (const NetworkAttribute& attribute : *extra) {
            if (attribute.name == name) {
                return &attribute;
            }
        }
    }

    return nullptr;
}

void
NetworkNode::setExtraAttributes(std::vector<NetworkAttribute> attributes)
{
    _extraHistory.push_back(std::make_unique<const std::vector<NetworkAttribute>>(std::move(attributes)));
    _extraAttributes.store(_extraHistory.back().get(), std::memory_order_release);
}

void
NetworkNode::publishDefaultPorts()
{
    publishSpec(sanitizePorts(layout().defaultPorts));
}

std::string
NetworkNode::knobNameOf(const std::string& attribute)
{
    std::string ret = knobScriptName(attribute);

    if (!ret.empty() && std::isdigit((unsigned char)ret[0])) {
        ret.insert(ret.begin(), '_');
    }

    return ret;
}

KnobIPtr
NetworkNode::AttributeKnobs::knob(const std::string& attribute) const
{
    const std::map<std::string, KnobIPtr>::const_iterator it = knobs.find(attribute);

    return (it == knobs.end()) ? KnobIPtr() : it->second;
}

KnobIPtr
NetworkNode::getAttributeKnob(const std::string& attribute) const
{
    return getAttributeKnobs()->knob(attribute);
}

NetworkNode::AttributeKnobsPtr
NetworkNode::getAttributeKnobs() const
{
    return _attributeKnobs.load(std::memory_order_acquire);
}

NodePtr
NetworkNode::sourceThroughDots(const NodePtr& node)
{
    return networkThroughDots(node);
}

std::string
NetworkNode::findKnobAttribute(const KnobI* knob) const
{
    std::string found;

    if (!knob) {
        return found;
    }
    const AttributeKnobsPtr attributeKnobs = getAttributeKnobs();
    for (const auto& entry : attributeKnobs->knobs) {
        if (entry.second.get() != knob) {
            continue;
        }
        if (!found.empty()) {
            return std::string();
        }
        found = entry.first;
    }
    if (!found.empty()) {
        return found;
    }
    for (const auto& entry : _variantKnobs) {
        if (entry.second.lock().get() == knob) {
            return entry.first;
        }
    }

    return found;
}

KnobIPtr
NetworkNode::addVariantKnob(const std::string& attribute,
                            const NetworkAttribute& variant)
{
    const KnobIPtr base = getAttributeKnob(attribute);
    if (!base) {
        return KnobIPtr();
    }
    const KnobIPtr knob = createAttributeKnob(this, variant);
    if (!knob) {
        return KnobIPtr();
    }
    const int placed = (int)_variantKnobs.count(attribute) + 1;
    const KnobIPtr parent = base->getParentKnob();
    if (const KnobGroupPtr group = std::dynamic_pointer_cast<KnobGroup>(parent)) {
        const std::vector<KnobIPtr> children = group->getChildren();
        const std::vector<KnobIPtr>::const_iterator it = std::find(children.begin(), children.end(), base);
        group->insertKnob(std::min((int)(it - children.begin()) + placed, (int)children.size()), knob);
    } else if (const KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(parent)) {
        const std::vector<KnobIPtr> children = page->getChildren();
        const std::vector<KnobIPtr>::const_iterator it = std::find(children.begin(), children.end(), base);
        (void)page->insertKnob(std::min((int)(it - children.begin()) + placed, (int)children.size()), knob);
    }
    _variantKnobs.emplace(attribute, knob);

    return knob;
}

void
NetworkNode::createAttributeKnobs(const NetworkNodeLayout& current)
{
    std::map<std::string, KnobPagePtr> pages;
    std::map<std::pair<std::string, std::string>, KnobGroupPtr> groups;
    KnobPagePtr firstPage = _firstPage.lock();

    for (const std::string& pageLabel : current.pages) {
        const std::string pageName = knobScriptName(pageLabel) + "Page";
        KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(pageName));
        if (!page && firstPage && (firstPage->getLabel() == pageLabel)) {
            page = firstPage;
        }
        if (!page) {
            page = createKnob<KnobPage>(pageLabel);
            page->setName(pageName);
        }
        pages[pageLabel] = page;
        if (!firstPage) {
            firstPage = page;
        }
    }
    if (!firstPage) {
        firstPage = createKnob<KnobPage>(tr("Controls").toStdString());
    }
    _firstPage = firstPage;

    std::map<std::string, KnobIPtr> created;
    std::map<std::string, KnobIPtr> rampKnobs;
    for (const NetworkAttribute& attribute : current.attributes) {
        if (!attribute.ramp.empty()) {
            const std::map<std::string, KnobIPtr>::const_iterator rampIt = rampKnobs.find(attribute.ramp);
            if (rampIt != rampKnobs.end()) {
                created[attribute.name] = rampIt->second;
                continue;
            }
        }
        KnobIPtr knob = createAttributeKnob(this, attribute);
        if (!knob) {
            continue;
        }
        if (!attribute.ramp.empty()) {
            rampKnobs[attribute.ramp] = knob;
        }
        const std::map<std::string, KnobPagePtr>::const_iterator pageIt = pages.find(attribute.page);
        KnobPagePtr page = (pageIt == pages.end()) ? firstPage : pageIt->second;
        if (attribute.group.empty()) {
            page->addKnob(knob);
        } else {
            const std::pair<std::string, std::string> key(attribute.page, attribute.group);
            KnobGroupPtr& group = groups[key];
            if (!group) {
                group = createKnob<KnobGroup>(attribute.group);
                group->setName(knobScriptName(attribute.page) + "_" + knobScriptName(attribute.group));
                page->addKnob(group);
                _attributeGroups.push_back(group);
            }
            group->addKnob(knob);
        }
        created[attribute.name] = knob;
    }

    _layout.store(&current, std::memory_order_release);
    _attributeKnobs.store(std::make_shared<const AttributeKnobs>(AttributeKnobs { &current, std::move(created) }), std::memory_order_release);
}

void
NetworkNode::initializeKnobs()
{
    createAttributeKnobs(layout());
    KnobPagePtr firstPage = _firstPage.lock();

    KnobStringPtr ports = createKnob<KnobString>(tr("Ports").toStdString());
    ports->setName(kNetworkNodeParamPorts);
    ports->setAnimationEnabled(false);
    ports->setEvaluateOnChange(false);
    ports->setSecret(true);
    firstPage->addKnob(ports);
    _portsKnob = ports;
    // An empty default, so that only an empty port list goes unsaved and a node keeps its ports
    // when the layout's default ports change.
    writePortsKnob(networkJoinPorts(getPorts()));

    KnobStringPtr inputOutputs = createKnob<KnobString>(tr("Input Outputs").toStdString());
    inputOutputs->setName(kNetworkNodeParamInputOutputs);
    inputOutputs->setAnimationEnabled(false);
    inputOutputs->setEvaluateOnChange(false);
    inputOutputs->setSecret(true);
    firstPage->addKnob(inputOutputs);
    _inputOutputsKnob = inputOutputs;

    // The default is the fold a new node starts in, so a node saved in it reloads in it.
    KnobIntPtr portFold = createKnob<KnobInt>(tr("Port Fold").toStdString());
    portFold->setName(kNetworkNodeParamPortFold);
    portFold->setDefaultValue((int)defaultPortFold(layout()));
    portFold->setAnimationEnabled(false);
    portFold->setEvaluateOnChange(false);
    portFold->setSecret(true);
    firstPage->addKnob(portFold);
    _portFoldKnob = portFold;

    KnobStringPtr collapsedGroups = createKnob<KnobString>(tr("Collapsed Groups").toStdString());
    collapsedGroups->setName(kNetworkNodeParamCollapsedGroups);
    collapsedGroups->setAnimationEnabled(false);
    collapsedGroups->setEvaluateOnChange(false);
    collapsedGroups->setSecret(true);
    firstPage->addKnob(collapsedGroups);
    _collapsedGroupsKnob = collapsedGroups;
}

NetworkPortFold
NetworkNode::defaultPortFold(const NetworkNodeLayout& layout)
{
    std::set<std::string> ports;

    for (const std::string& name : layout.defaultPorts) {
        for (const NetworkAttribute& attribute : layout.attributes) {
            if ((attribute.name == name) && canShowPort(attribute)) {
                ports.insert(name);
                break;
            }
        }
    }
    for (const NetworkAttribute& attribute : layout.attributes) {
        if (attribute.portOnly) {
            ports.insert(attribute.name);
        }
    }

    return (ports.size() > kNetworkNodeFoldPortCount) ? NetworkPortFold::Connected : NetworkPortFold::All;
}

NetworkPortFold
NetworkNode::getPortFold() const
{
    KnobIntPtr knob = _portFoldKnob.lock();
    const int value = knob ? knob->getValue() : (int)NetworkPortFold::All;

    if ((value < (int)NetworkPortFold::All) || (value > (int)NetworkPortFold::Header)) {
        return NetworkPortFold::All;
    }

    return (NetworkPortFold)value;
}

void
NetworkNode::setPortFold(NetworkPortFold fold)
{
    KnobIntPtr knob = _portFoldKnob.lock();

    if (knob && (knob->getValue() != (int)fold)) {
        knob->setValue((int)fold);
    }
}

std::vector<std::string>
NetworkNode::getCollapsedGroups() const
{
    std::vector<std::string> pages;
    KnobStringPtr knob = _collapsedGroupsKnob.lock();
    const QStringList lines = knob ? QString::fromUtf8(knob->getValue().c_str()).split(QLatin1Char('\n'), Qt::SkipEmptyParts) : QStringList();

    for (const QString& line : lines) {
        const std::string page = line.toStdString();
        if (std::find(pages.begin(), pages.end(), page) == pages.end()) {
            pages.push_back(page);
        }
    }

    return pages;
}

bool
NetworkNode::isGroupCollapsed(const std::string& page) const
{
    const std::vector<std::string> pages = getCollapsedGroups();

    return std::find(pages.begin(), pages.end(), page) != pages.end();
}

void
NetworkNode::setCollapsedGroups(const std::vector<std::string>& pages)
{
    KnobStringPtr knob = _collapsedGroupsKnob.lock();
    std::string text;

    for (const std::string& page : pages) {
        if (page.empty() || (page.find('\n') != std::string::npos)) {
            continue;
        }
        if (!text.empty()) {
            text += '\n';
        }
        text += page;
    }
    if (knob && (knob->getValue() != text)) {
        knob->setValue(text);
    }
}

std::vector<std::string>
NetworkNode::sanitizePorts(const std::vector<std::string>& ports) const
{
    std::vector<std::string> ret;
    std::set<std::string> seen;

    for (const std::string& port : ports) {
        const NetworkAttribute* attribute = findAttribute(port);
        if (attribute && canShowPort(*attribute) && seen.insert(port).second) {
            ret.push_back(port);
        }
    }
    for (const NetworkAttribute& attribute : layout().attributes) {
        if (attribute.portOnly && seen.insert(attribute.name).second) {
            ret.push_back(attribute.name);
        }
    }
    if (const std::vector<NetworkAttribute>* extra = _extraAttributes.load(std::memory_order_acquire)) {
        for (const NetworkAttribute& attribute : *extra) {
            if (attribute.portOnly && seen.insert(attribute.name).second) {
                ret.push_back(attribute.name);
            }
        }
    }

    return ret;
}

void
NetworkNode::publishSpec(const std::vector<std::string>& ports)
{
    std::shared_ptr<SpecStorage> storage = std::make_shared<SpecStorage>();

    for (const std::string& port : ports) {
        storage->labels.push_back(port);
        const NetworkAttribute* attribute = findAttribute(port);
        PortDescriptor descriptor = attribute ? describeInputPort(*attribute) : PortDescriptor();
        descriptor.shown = true;
        storage->ports.push_back(descriptor);
    }
    _current.store(std::move(storage), std::memory_order_release);
}

void
NetworkNode::refreshInputPorts()
{
    publishSpec(getPorts());
    if (const NodePtr node = getNode()) {
        Q_EMIT node->outputsChanged();
    }
}

std::vector<std::string>
NetworkNode::getPorts() const
{
    return currentSpec()->labels;
}

int
NetworkNode::getNInputs() const
{
    return (int)currentSpec()->labels.size();
}

std::string
NetworkNode::getInputLabel(int inputNb) const
{
    const std::shared_ptr<const SpecStorage> current = currentSpec();

    if ((inputNb < 0) || (inputNb >= (int)current->labels.size())) {
        return EffectInstance::getInputLabel(inputNb);
    }

    return current->labels[inputNb];
}

bool
NetworkNode::isInputOptional(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < getNInputs());
}

bool
NetworkNode::isInputMask(int /*inputNb*/) const
{
    return false;
}

DataKindEnum
NetworkNode::getInputDataKind(int inputNb) const
{
    if ((inputNb < 0) || (inputNb >= getNInputs())) {
        return eDataKindImage;
    }
    const std::optional<PortDescriptor> port = getInputPortDescriptor(inputNb);
    const NetworkAttribute* attribute = port ? findAttribute(port->attribute) : nullptr;

    if (attribute && attribute->vdb) {
        return eDataKindGeometry;
    }

    return (attribute && attribute->image) ? eDataKindImage : eDataKindNetwork;
}

std::optional<PortDescriptor>
NetworkNode::getInputPortDescriptor(int inputNb) const
{
    const std::shared_ptr<const SpecStorage> current = currentSpec();

    if ((inputNb < 0) || (inputNb >= (int)current->ports.size())) {
        return std::nullopt;
    }

    return current->ports[inputNb];
}

std::vector<PortDescriptor>
NetworkNode::getPortDescriptors() const
{
    const std::vector<std::string> ports = getPorts();
    std::vector<PortDescriptor> ret;

    for (const NetworkAttribute& attribute : layout().attributes) {
        if (!attribute.linkable) {
            continue;
        }
        PortDescriptor descriptor = describeInputPort(attribute);
        descriptor.shown = std::find(ports.begin(), ports.end(), attribute.name) != ports.end();
        ret.push_back(descriptor);
    }
    if (const std::vector<NetworkAttribute>* extra = _extraAttributes.load(std::memory_order_acquire)) {
        for (const NetworkAttribute& attribute : *extra) {
            if (!attribute.linkable) {
                continue;
            }
            PortDescriptor descriptor = describeInputPort(attribute);
            descriptor.shown = std::find(ports.begin(), ports.end(), attribute.name) != ports.end();
            ret.push_back(descriptor);
        }
    }

    return ret;
}

void
NetworkNode::renamePort(const std::string& from,
                        const std::string& to)
{
    _pendingRename = std::make_pair(from, to);
}

void
NetworkNode::applyPorts(const std::vector<std::string>& requested)
{
    const std::vector<std::string> ports = sanitizePorts(requested);
    const std::vector<std::string> old = getPorts();
    const std::pair<std::string, std::string> rename = _pendingRename;

    _pendingRename = std::pair<std::string, std::string>();
    if (ports == old) {
        writePortsKnob(networkJoinPorts(ports));

        return;
    }
    NodePtr node = getNode();
    std::map<std::string, NodePtr> upstream;
    // A renamed port keeps its place in the maps under its new name.
    const auto nameAfter = [&rename](const std::string& name) {
        return (!rename.first.empty() && (name == rename.first)) ? rename.second : name;
    };

    if (!rename.first.empty()) {
        renamePortEntry(rename.first, rename.second);
    }
    for (std::size_t i = 0; i < old.size(); ++i) {
        NodePtr input = node->getRealInput((int)i);
        if (input) {
            upstream[nameAfter(old[i])] = input;
        }
    }
    // initializeInputs() keeps connections by input number, so every connection whose port moves
    // or goes away is undone first, which also clears it from the upstream node's outputs.
    _applyingPorts = true;
    for (std::size_t i = 0; i < old.size(); ++i) {
        if (upstream.count(nameAfter(old[i])) && ((i >= ports.size()) || (ports[i] != nameAfter(old[i])))) {
            node->disconnectInput((int)i);
        }
    }
    publishSpec(ports);
    node->initializeInputs();
    for (std::size_t i = 0; i < ports.size(); ++i) {
        const std::map<std::string, NodePtr>::const_iterator it = upstream.find(ports[i]);
        if ((it != upstream.end()) && !node->getRealInput((int)i)) {
            node->connectInput(it->second, (int)i);
        }
    }
    _applyingPorts = false;
    writePortsKnob(networkJoinPorts(ports));
    pruneInputOutputs();
    refreshKnobsEnabled();
}

std::map<std::string, KnobIPtr>
NetworkNode::replaceLayout(const NetworkNodeLayout& next)
{
    const NetworkNodeLayout& previousLayout = layout();
    const std::vector<std::string> oldPorts = getPorts();
    std::set<std::string> oldAttributes;
    for (const NetworkAttribute& attribute : previousLayout.attributes) {
        oldAttributes.insert(attribute.name);
    }
    const std::vector<NetworkAttribute>* extra = getExtraAttributes();
    const auto showsPort = [](const std::vector<NetworkAttribute>& attributes, const std::string& port) {
        for (const NetworkAttribute& attribute : attributes) {
            if (attribute.name == port) {
                return canShowPort(attribute);
            }
        }

        return false;
    };
    std::vector<std::string> ports;
    for (const std::string& port : oldPorts) {
        if (showsPort(next.attributes, port) || (extra && showsPort(*extra, port))) {
            ports.push_back(port);
        }
    }
    for (const std::string& port : next.defaultPorts) {
        if (!oldAttributes.count(port)) {
            ports.push_back(port);
        }
    }

    // Readers keep the previous layout and its knobs, deleted or not, until next's are made.
    std::map<std::string, KnobIPtr> previous = getAttributeKnobs()->knobs;
    // Deleting a group also deletes the children it still has, with their GUI. The attribute
    // knobs go first, without theirs, so that the groups are empty by then.
    std::set<KnobI*> deleted;
    for (const auto& entry : previous) {
        if (deleted.insert(entry.second.get()).second) {
            _disabledKnobs.erase(entry.second.get());
            deleteKnob(entry.second.get(), false);
        }
    }
    for (const auto& entry : _variantKnobs) {
        const KnobIPtr knob = entry.second.lock();
        if (knob && deleted.insert(knob.get()).second) {
            _disabledKnobs.erase(knob.get());
            deleteKnob(knob.get(), false);
        }
    }
    _variantKnobs.clear();
    for (std::vector<KnobIWPtr>::reverse_iterator it = _attributeGroups.rbegin(); it != _attributeGroups.rend(); ++it) {
        if (KnobIPtr group = it->lock()) {
            deleteKnob(group.get(), false);
        }
    }
    _attributeGroups.clear();

    createAttributeKnobs(next);

    const std::vector<std::string> sanitized = sanitizePorts(ports);
    if (sanitized == oldPorts) {
        // applyPorts() changes nothing for the same labels, but their descriptors are next's now.
        NodePtr node = getNode();
        _applyingPorts = true;
        publishSpec(sanitized);
        node->initializeInputs();
        _applyingPorts = false;
        writePortsKnob(networkJoinPorts(sanitized));
        pruneInputOutputs();
        refreshKnobsEnabled();
    } else {
        applyPorts(sanitized);
    }
    noteBuilderEdited();

    return previous;
}

void
NetworkNode::noteBuilderEdited() const
{
    const NodePtr node = getNode();
    const NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
    if (NetworkBuilder* builder = dynamic_cast<NetworkBuilder*>(group.get())) {
        builder->noteNetworkEdited();
    }
}

void
NetworkNode::writePortsKnob(const std::string& text)
{
    KnobStringPtr knob = _portsKnob.lock();

    if (!knob || (knob->getValue() == text)) {
        return;
    }
    knob->blockValueChanges();
    knob->setValue(text);
    knob->unblockValueChanges();
}

void
NetworkNode::setPorts(const std::vector<std::string>& ports)
{
    applyPorts(ports);
}

bool
NetworkNode::showPort(const std::string& name)
{
    const NetworkAttribute* attribute = findAttribute(name);

    if (!attribute || !canShowPort(*attribute)) {
        return false;
    }
    std::vector<std::string> ports = getPorts();
    if (std::find(ports.begin(), ports.end(), name) == ports.end()) {
        ports.push_back(name);
        setPorts(ports);
    }

    return true;
}

bool
NetworkNode::hidePort(const std::string& name)
{
    const NetworkAttribute* attribute = findAttribute(name);

    if (!attribute || !canHidePort(*attribute)) {
        return false;
    }
    std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::iterator it = std::find(ports.begin(), ports.end(), name);
    if (it != ports.end()) {
        ports.erase(it);
        setPorts(ports);
    }

    return true;
}

void
NetworkNode::refreshKnobsEnabled()
{
    NodePtr node = getNode();
    const std::vector<std::string> ports = getPorts();
    std::set<std::string> connected;

    for (std::size_t i = 0; node && (i < ports.size()); ++i) {
        if (node->getRealInput((int)i)) {
            connected.insert(ports[i]);
        }
    }
    std::map<KnobI*, KnobIPtr> knobs;
    std::set<KnobI*> driven;
    const AttributeKnobsPtr attributeKnobs = getAttributeKnobs();
    for (const auto& entry : attributeKnobs->knobs) {
        const KnobIPtr& knob = entry.second;
        if (!knob) {
            continue;
        }
        knobs[knob.get()] = knob;
        if (connected.count(entry.first)) {
            driven.insert(knob.get());
        }
    }
    for (const auto& entry : _variantKnobs) {
        KnobIPtr knob = entry.second.lock();
        if (!knob) {
            continue;
        }
        knobs[knob.get()] = knob;
        if (connected.count(entry.first)) {
            driven.insert(knob.get());
        }
    }
    for (const auto& entry : knobs) {
        KnobI* knob = entry.first;
        const bool disabledHere = _disabledKnobs.count(knob) != 0;
        if (driven.count(knob)) {
            if (!disabledHere && knob->isEnabled(0)) {
                knob->setAllDimensionsEnabled(false);
                _disabledKnobs.insert(knob);
            }
        } else if (disabledHere) {
            _disabledKnobs.erase(knob);
            enableUnlinkedDimensions(knob);
        }
    }
}

void
NetworkNode::enableUnlinkedDimensions(KnobI* knob)
{
    // A link disables the dimensions it drives too, and a port can be connected before a link
    // is made or, in a project load, before links are restored.
    for (int i = 0; i < knob->getDimension(); ++i) {
        if (!knob->isEnabled(i) && !knob->getMaster(i).second) {
            knob->setEnabled(i, true);
        }
    }
}

void
NetworkNode::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    if (!serialization) {
        return;
    }
    restoreExtraAttributes(serialization);
    onAboutToLoadKnobs(serialization);
    // The inputs must exist before the loader connects them, and it connects them by label. The
    // ports knob is saved unless it is empty, its default.
    std::vector<std::string> savedPorts;
    for (const Serialization::KnobSerialization& knob : serialization->knobs) {
        if ((knob.name != kNetworkNodeParamPorts) || knob.dimensions.empty() || !knob.dimensions[0].value) {
            continue;
        }
        if (const std::string* text = std::get_if<std::string>(&*knob.dimensions[0].value)) {
            savedPorts = networkSplitPorts(*text);
        }
    }
    applyPorts(savedPorts);
    // A renderer upgrade can remove an attribute: its saved value has no knob to go to.
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return;
    }
    const QString nodeName = QString::fromUtf8(serialization->scriptName.c_str());
    for (const Serialization::KnobSerialization& knob : serialization->knobs) {
        if (getKnobByName(NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(knob.name))) {
            continue;
        }
        project->addLoadWarning(tr("%1.%2: %3 has no such parameter; its value was dropped")
                                    .arg(nodeName)
                                    .arg(QString::fromUtf8(knob.name.c_str()))
                                    .arg(QString::fromUtf8(layout().pluginId.c_str())));
    }
}

void
NetworkNode::onKnobsLoaded()
{
    // The saved text may name ports the layout no longer has.
    writePortsKnob(networkJoinPorts(getPorts()));
    pruneInputOutputs();
    // The loader restores the saved enabled states, which only record which ports were connected
    // then; refreshKnobsEnabled() disables the knobs of the ports connected now.
    const AttributeKnobsPtr attributeKnobs = getAttributeKnobs();
    for (const auto& entry : attributeKnobs->knobs) {
        if (entry.second) {
            enableUnlinkedDimensions(entry.second.get());
        }
    }
    for (const auto& entry : _variantKnobs) {
        if (KnobIPtr knob = entry.second.lock()) {
            enableUnlinkedDimensions(knob.get());
        }
    }
    _disabledKnobs.clear();
    refreshKnobsEnabled();
}

bool
NetworkNode::knobChanged(KnobI* k,
                         ValueChangedReasonEnum reason,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    KnobStringPtr ports = _portsKnob.lock();

    if (!ports || (k != ports.get()) || (QThread::currentThread() != qApp->thread())) {
        return false;
    }
    // The knob's own default is empty; the node's default is the layout's.
    if (reason == eValueChangedReasonRestoreDefault) {
        applyPorts(layout().defaultPorts);
    } else {
        applyPorts(networkSplitPorts(ports->getValue()));
    }

    return true;
}

NodePtr
NetworkNode::getPortsNode() const
{
    return getNode();
}

KnobStringPtr
NetworkNode::getInputOutputsKnob() const
{
    return _inputOutputsKnob.lock();
}

void
NetworkNode::onInputConnectionChanged(int inputNb)
{
    if (_applyingPorts) {
        return;
    }
    noteInputConnected(inputNb);
    refreshKnobsEnabled();
    noteBuilderEdited();
}

void
NetworkNode::onInputChanged(int inputNb)
{
    if (_applyingPorts) {
        return;
    }
    noteInputChanged(inputNb);
    noteBuilderEdited();
    const NodePtr node = getNode();
    if (node && networkInputOf(*node, inputNb)) {
        onPortConnected(inputNb);
        // Read again: onPortConnected() may have retyped this node, rewiring the input.
        const NodePtr upstream = networkInputOf(*node, inputNb);
        if (NetworkNode* source = upstream ? dynamic_cast<NetworkNode*>(upstream->getEffectInstance().get()) : nullptr) {
            source->onReaderConnected(*this, inputNb);
        }
    }
}

bool
NetworkNode::acceptsInput(const NetworkAttribute& attribute,
                          const std::vector<std::string>& outputTargets,
                          const OutputPortDescriptor& output,
                          const std::vector<std::string>& inputTargets,
                          std::string* reason) const
{
    const std::vector<PortDescriptor> accepted = acceptedInputPorts(attribute);
    std::string why;

    for (std::size_t i = 0; i < accepted.size(); ++i) {
        std::string portWhy;
        if (canConnectPorts(outputTargets, output, inputTargets, accepted[i], &portWhy)) {
            return true;
        }
        if (i == 0) {
            why = portWhy;
        }
    }
    if (reason) {
        *reason = why;
    }

    return false;
}

NetworkNode::ConnectionCheckEnum
NetworkNode::checkPortInput(const std::string& inputLabel,
                            const std::vector<std::string>& outputTargets,
                            const OutputPortDescriptor& output,
                            std::string* reason) const
{
    const NetworkAttribute* attribute = findAttribute(inputLabel);

    if (!attribute) {
        return eConnectionNoSuchInput;
    }
    if (attribute->image) {
        return eConnectionImageOnly;
    }
    const std::vector<std::string>& inputTargets = attribute->targets.empty() ? layout().targets : attribute->targets;
    if (!portTargetsShared(outputTargets, inputTargets)) {
        return eConnectionNoCommonTarget;
    }
    if (!acceptsInput(*attribute, outputTargets, output, inputTargets, reason)) {
        return eConnectionTypeMismatch;
    }

    return eConnectionOk;
}

NetworkNode::ConnectionCheckEnum
NetworkNode::checkImagePortInput(const std::string& inputLabel,
                                 const std::vector<std::string>& outputTargets,
                                 const OutputPortDescriptor& output,
                                 std::string* reason) const
{
    const NetworkAttribute* attribute = findAttribute(inputLabel);

    if (!attribute || !attribute->image) {
        return eConnectionImageOnly;
    }
    const PortDescriptor port = describeInputPort(*attribute);
    // A path of another type, even one the port's type converts from, is no file of the port's.
    if (output.type != port.type) {
        return eConnectionImageOnly;
    }
    const std::vector<std::string>& inputTargets = attribute->targets.empty() ? layout().targets : attribute->targets;
    if (!portTargetsShared(outputTargets, inputTargets)) {
        return eConnectionNoCommonTarget;
    }

    return canConnectPorts(outputTargets, output, inputTargets, port, reason) ? eConnectionOk : eConnectionTypeMismatch;
}

NetworkNode::ConnectionCheckEnum
NetworkNode::checkGroupInputConnection(const Node& source,
                                       int inputNb) const
{
    if (source.getPluginID() != PLUGINID_NATRON_INPUT) {
        return eConnectionOk;
    }
    const std::optional<PortDescriptor> port = getInputPortDescriptor(inputNb);
    const NetworkAttribute* attribute = port ? findAttribute(port->attribute) : nullptr;

    return (attribute && attribute->image) ? eConnectionOk : eConnectionNotAnImage;
}

bool
NetworkNode::refusesInputNode(int inputNb,
                              const Node& upstream,
                              std::string* reason) const
{
    // Only a network-kind input judges its upstream: a geometry (VDB) or image port takes
    // what its own kind takes.
    if (getInputDataKind(inputNb) != eDataKindNetwork) {
        return false;
    }
    // A node with network ports, a network node, a builder such as a kernel graph or a Group of
    // network nodes showing its Group Outputs as ports, is of a network's own kind:
    // checkInputConnection() judges its ports. An Input of a builder stands in for a network
    // node's output; checkGroupInputConnection() judges which ports it feeds.
    if ((upstream.getPluginID() == PLUGINID_NATRON_INPUT) || dynamic_cast<const NetworkPorts*>(upstream.getEffectInstance().get())) {
        return false;
    }
    if (upstream.getEffectiveOutputDataKind() != eDataKindNetwork) {
        return false;
    }
    if (reason) {
        *reason = tr("it takes network nodes of its own kind only").toStdString();
    }

    return true;
}

StatusEnum
NetworkNode::render(const RenderActionArgs& /*args*/)
{
    return eStatusFailed;
}

NetworkEditPortsCommand::NetworkEditPortsCommand(const NodePtr& node,
                                                 const std::vector<std::string>& ports,
                                                 const std::string& text)
    : UndoCommand(text)
    , _node(node)
    , _before()
    , _after(ports)
    , _connections()
    , _outputs()
{
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    if (!effect) {
        return;
    }
    _before = effect->getPorts();
    for (std::size_t i = 0; i < _before.size(); ++i) {
        NodePtr input = node->getRealInput((int)i);
        if (input) {
            _connections[_before[i]] = input;
        }
        const std::string output = effect->getOutputForInput(_before[i]);
        if (!output.empty()) {
            _outputs[_before[i]] = output;
        }
    }
}

void
NetworkEditPortsCommand::redo()
{
    NodePtr node = _node.lock();
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    if (effect) {
        effect->setPorts(_after);
    }
}

void
NetworkEditPortsCommand::undo()
{
    NodePtr node = _node.lock();
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    if (!effect) {
        return;
    }
    effect->setPorts(_before);
    for (std::size_t i = 0; i < _before.size(); ++i) {
        const std::map<std::string, NodeWPtr>::const_iterator it = _connections.find(_before[i]);
        NodePtr input = (it == _connections.end()) ? NodePtr() : it->second.lock();
        if (input && !node->getRealInput((int)i)) {
            node->connectInput(input, (int)i);
        }
    }
    for (const auto& output : _outputs) {
        effect->setOutputForInput(output.first, output.second);
    }
}

bool
makeNetworkPortCommand(const NodePtr& node,
                       const std::string& attribute,
                       bool show,
                       UndoCommandPtr* command)
{
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;
    const NetworkAttribute* found = effect ? effect->findAttribute(attribute) : nullptr;

    command->reset();
    if (!found || !(show ? NetworkNode::canShowPort(*found) : NetworkNode::canHidePort(*found))) {
        return false;
    }
    std::vector<std::string> ports = effect->getPorts();
    const std::vector<std::string>::iterator it = std::find(ports.begin(), ports.end(), attribute);
    if (show == (it != ports.end())) {
        return true;
    }
    if (show) {
        ports.push_back(attribute);
    } else {
        ports.erase(it);
    }
    *command = std::make_shared<NetworkEditPortsCommand>(node, ports, (show ? "Show Port " : "Hide Port ") + found->label);

    return true;
}

bool
showNetworkPort(const NodePtr& node,
                const std::string& attribute)
{
    UndoCommandPtr command;

    if (!makeNetworkPortCommand(node, attribute, true, &command)) {
        return false;
    }
    if (command) {
        node->pushUndoCommand(command);
    }

    return true;
}

bool
hideNetworkPort(const NodePtr& node,
                const std::string& attribute)
{
    UndoCommandPtr command;

    if (!makeNetworkPortCommand(node, attribute, false, &command)) {
        return false;
    }
    if (command) {
        node->pushUndoCommand(command);
    }

    return true;
}

NetworkPresentationCommand::NetworkPresentationCommand(const NodePtr& node,
                                                       NetworkPortFold fold,
                                                       const std::vector<std::string>& collapsedGroups,
                                                       const std::string& text)
    : UndoCommand(text)
    , _node(node)
    , _beforeFold(NetworkPortFold::All)
    , _afterFold(fold)
    , _beforeGroups()
    , _afterGroups(collapsedGroups)
{
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    if (effect) {
        _beforeFold = effect->getPortFold();
        _beforeGroups = effect->getCollapsedGroups();
    }
}

void
NetworkPresentationCommand::apply(NetworkPortFold fold,
                                  const std::vector<std::string>& collapsedGroups)
{
    NodePtr node = _node.lock();
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    if (effect) {
        effect->setCollapsedGroups(collapsedGroups);
        effect->setPortFold(fold);
    }
}

void
NetworkPresentationCommand::redo()
{
    apply(_afterFold, _afterGroups);
}

void
NetworkPresentationCommand::undo()
{
    apply(_beforeFold, _beforeGroups);
}

bool
setNetworkPortFold(const NodePtr& node,
                   NetworkPortFold fold)
{
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    if (!effect) {
        return false;
    }
    if (effect->getPortFold() != fold) {
        static const char* const names[] = { "Show All Ports", "Show Connected Ports", "Show Header Only" };
        node->pushUndoCommand(std::make_shared<NetworkPresentationCommand>(node, fold, effect->getCollapsedGroups(), names[(int)fold]));
    }

    return true;
}

bool
setNetworkGroupCollapsed(const NodePtr& node,
                         const std::string& page,
                         bool collapsed)
{
    NetworkNode* effect = node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    if (!effect || page.empty()) {
        return false;
    }
    std::vector<std::string> pages = effect->getCollapsedGroups();
    const std::vector<std::string>::iterator it = std::find(pages.begin(), pages.end(), page);
    if (collapsed == (it != pages.end())) {
        return true;
    }
    if (collapsed) {
        pages.push_back(page);
    } else {
        pages.erase(it);
    }
    node->pushUndoCommand(std::make_shared<NetworkPresentationCommand>(node, effect->getPortFold(), pages, (collapsed ? "Collapse " : "Expand ") + page));

    return true;
}

NATRON_NAMESPACE_EXIT
