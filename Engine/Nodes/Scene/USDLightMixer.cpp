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

#include "USDLightMixer.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/AuthoredKnobSet.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLightMixerLights.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
// Whether hiding a light deactivates it rather than making it invisible: the fallback for a
// render delegate that keeps lighting the scene with an invisible light.
const bool kHideByActive = false;

const U64 kLightFilterKey = 0x4c4d584c49474854ULL;
const int kMaxWarnings = 20;
const int kMaxMissingNamed = 5;

enum AttributeEnum {
    eAttributeIntensity = 0,
    eAttributeExposure,
    eAttributeColor,
    eAttributeEnableColorTemperature,
    eAttributeColorTemperature,
    eAttributeDiffuse,
    eAttributeSpecular,
    eAttributeNormalize,
    eAttributeCount
};

std::string
lightKnobName(int index,
              const char* attribute)
{
    return std::string(kUSDLightMixerLightPrefix) + std::to_string(index) + "_" + attribute;
}

std::string
groupKnobName(int index,
              const char* attribute)
{
    return std::string(kUSDLightMixerGroupPrefix) + std::to_string(index) + "_" + attribute;
}

// The N of a name prefix<N>suffix.
bool
parseIndexedName(const std::string& name,
                 const std::string& prefix,
                 const std::string& suffix,
                 int* index)
{
    if ((name.size() <= prefix.size() + suffix.size()) || (name.compare(0, prefix.size(), prefix) != 0) || (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)) {
        return false;
    }
    const std::string digits = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    if (digits.empty() || (digits.size() > 9) || !std::all_of(digits.begin(), digits.end(), [](char c) { return (c >= '0') && (c <= '9'); })) {
        return false;
    }
    *index = std::stoi(digits);

    return *index > 0;
}

std::vector<int>
decodeGroupList(const std::string& text)
{
    std::vector<int> indices;
    std::istringstream in(text);
    std::string token;

    while (in >> token) {
        int index = 0;
        if (parseIndexedName(token, std::string(), std::string(), &index) && (std::find(indices.begin(), indices.end(), index) == indices.end())) {
            indices.push_back(index);
        }
    }

    return indices;
}

bool
isLightPrim(const PXR_NS::UsdPrim& prim)
{
    return USDLightMixerLights::isLight(prim);
}

bool
hideLight(const PXR_NS::UsdPrim& prim)
{
    if (kHideByActive) {
        return prim.SetActive(false);
    }

    return prim.CreateAttribute(PXR_NS::UsdGeomTokens->visibility, PXR_NS::SdfValueTypeNames->Token, false).Set(PXR_NS::UsdGeomTokens->invisible);
}

PXR_NS::UsdAttribute
createLightAttribute(const PXR_NS::UsdLuxLightAPI& light,
                     AttributeEnum attribute)
{
    switch (attribute) {
    case eAttributeIntensity:
        return light.CreateIntensityAttr();
    case eAttributeExposure:
        return light.CreateExposureAttr();
    case eAttributeColor:
        return light.CreateColorAttr();
    case eAttributeEnableColorTemperature:
        return light.CreateEnableColorTemperatureAttr();
    case eAttributeColorTemperature:
        return light.CreateColorTemperatureAttr();
    case eAttributeDiffuse:
        return light.CreateDiffuseAttr();
    case eAttributeSpecular:
        return light.CreateSpecularAttr();
    case eAttributeNormalize:
        return light.CreateNormalizeAttr();
    case eAttributeCount:
        break;
    }

    return PXR_NS::UsdAttribute();
}

PXR_NS::UsdAttribute
getLightAttribute(const PXR_NS::UsdLuxLightAPI& light,
                  AttributeEnum attribute)
{
    switch (attribute) {
    case eAttributeIntensity:
        return light.GetIntensityAttr();
    case eAttributeExposure:
        return light.GetExposureAttr();
    case eAttributeColor:
        return light.GetColorAttr();
    default:
        break;
    }

    return PXR_NS::UsdAttribute();
}

// The master controls of a light's groups that are not at their identity; an animated one never is.
struct Masters {
    std::vector<KnobDoublePtr> intensities;
    std::vector<KnobDoublePtr> exposures;
    std::vector<KnobColorPtr> tints;
};

bool
isIdentityValue(const KnobDoublePtr& knob,
                double identity)
{
    return !knob || (!SceneNodeAuthoring::isAnimated(knob) && (knob->getValue() == identity));
}

bool
isIdentityTint(const KnobColorPtr& knob)
{
    if (!knob) {
        return true;
    }
    if (SceneNodeAuthoring::isAnimated(knob)) {
        return false;
    }
    for (int d = 0; d < 3; ++d) {
        if (knob->getValue(d) != 1.) {
            return false;
        }
    }

    return true;
}

// What the node authors on one light.
struct Target {
    PXR_NS::SdfPath path;
    bool writeActive = false;
    bool active = true;
    bool hide = false;
    KnobIPtr overrides[eAttributeCount];
    Masters masters;
    // The input's attribute a master scales when the light has no override for it.
    PXR_NS::UsdAttribute upstream[eAttributeColor + 1];
    bool animated[eAttributeCount] = {};

    bool writes(int attribute) const
    {
        if (overrides[attribute]) {
            return true;
        }
        switch (attribute) {
        case eAttributeIntensity:
            return !masters.intensities.empty();
        case eAttributeExposure:
            return !masters.exposures.empty();
        case eAttributeColor:
            return !masters.tints.empty();
        default:
            return false;
        }
    }

    bool writesAnything() const
    {
        if (writeActive || hide) {
            return true;
        }
        for (int a = 0; a < eAttributeCount; ++a) {
            if (writes(a)) {
                return true;
            }
        }

        return false;
    }
};

struct CollectionTarget {
    std::string name;
    std::vector<PXR_NS::SdfPath> members;
};

double
upstreamNumber(const PXR_NS::UsdAttribute& attribute,
               PXR_NS::UsdTimeCode time,
               double fallback)
{
    float value = 0.f;

    return (attribute && attribute.Get(&value, time)) ? (double)value : fallback;
}
} // anonymous namespace

struct LightSet {
    LightMixerOverrides knobs;
    AuthoredKnobSet authored;
};

struct GroupSet {
    LightMixerGroup knobs;
};

namespace {
void
deleteLightSet(KnobHolder* holder,
               LightSet* set)
{
    set->authored.deleteAll(holder);
    if (set->knobs.lightPath) {
        holder->deleteKnob(set->knobs.lightPath.get(), false);
    }
    if (set->knobs.group) {
        holder->deleteKnob(set->knobs.group.get(), false);
    }
}

void
deleteGroupSet(KnobHolder* holder,
               GroupSet* set)
{
    const LightMixerGroup& knobs = set->knobs;
    const KnobIPtr children[] = { knobs.groupName, knobs.includes, knobs.excludes, knobs.masterIntensity, knobs.masterExposure, knobs.tint, knobs.group };

    for (const KnobIPtr& knob : children) {
        if (knob) {
            holder->deleteKnob(knob.get(), false);
        }
    }
}
} // anonymous namespace

struct USDLightMixer::Implementation {
    PrimSelector lightPattern;
    KnobBoolWPtr showDiffuse;
    KnobBoolWPtr showSpecular;
    KnobBoolWPtr showNormalize;
    KnobStringWPtr mixerTable;
    KnobPageWPtr overridesPage;
    KnobPageWPtr groupsPage;
    KnobButtonWPtr addGroup;
    KnobStringWPtr groupList;
    mutable std::mutex lock;
    std::vector<std::shared_ptr<LightSet>> lights;
    std::vector<std::shared_ptr<GroupSet>> groups;
    PrimPatternCache lightMatches;
    std::atomic<bool> guiRefreshPending { false };

    std::vector<std::shared_ptr<LightSet>> getLights() const
    {
        std::lock_guard<std::mutex> l(lock);

        return lights;
    }

    std::vector<std::shared_ptr<GroupSet>> getGroups() const
    {
        std::lock_guard<std::mutex> l(lock);

        return groups;
    }
};

USDLightMixer::USDLightMixer(NodePtr node)
    : NativeEffectBase(node)
    , _imp(new Implementation)
{
}

USDLightMixer::~USDLightMixer()
{
}

const NodeSpec*
USDLightMixer::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDLightMixer::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _imp->lightPattern.create(this, page, kUSDLightMixerParamLightPattern, tr("Light Pattern"),
                              tr("The lights the mixer lists, and the lights Solo hides while another light is soloed. Only "
                                 "prims with the USD light API are taken, mesh lights included."));
    if (KnobStringPtr pattern = _imp->lightPattern.getKnob()) {
        pattern->setDefaultValue("//*");
    }

    KnobStringPtr table = createKnob<KnobString>(tr("Mixer Table"));
    table->setName(kUSDLightMixerParamMixerTable);
    table->setHintToolTip(tr("Every light of the input scene, with its values. Editing a value creates the light's override "
                             "knobs on the Overrides page."));
    table->setAnimationEnabled(false);
    table->setEvaluateOnChange(false);
    table->setIsPersistent(false);
    page->addKnob(table);
    _imp->mixerTable = table;

    const auto createShowToggle = [this, &page](const char* name,
                                                const QString& label,
                                                const QString& toolTip) {
        KnobBoolPtr knob = createKnob<KnobBool>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(false);
        knob->setAnimationEnabled(false);
        knob->setEvaluateOnChange(false);
        knob->setAddNewLine(false);
        page->addKnob(knob);

        return knob;
    };
    _imp->showDiffuse = createShowToggle(kUSDLightMixerParamShowDiffuse, tr("Show Diffuse"), tr("Shows the Diffuse column, the light's multiplier on diffuse reflection (inputs:diffuse)."));
    _imp->showSpecular = createShowToggle(kUSDLightMixerParamShowSpecular, tr("Show Specular"), tr("Shows the Specular column, the light's multiplier on specular reflection (inputs:specular)."));
    _imp->showNormalize = createShowToggle(kUSDLightMixerParamShowNormalize, tr("Show Normalize"), tr("Shows the Normalize column (inputs:normalize), which divides the light's power by its area."));
    if (KnobBoolPtr last = _imp->showNormalize.lock()) {
        last->setAddNewLine(true);
    }

    KnobPagePtr overrides = createKnob<KnobPage>(tr("Overrides"));
    _imp->overridesPage = overrides;

    KnobPagePtr groups = createKnob<KnobPage>(tr("Groups"));
    _imp->groupsPage = groups;

    KnobButtonPtr addGroup = createKnob<KnobButton>(tr("Add Group"));
    addGroup->setName(kUSDLightMixerParamAddGroup);
    addGroup->setHintToolTip(tr("Adds a light group, which authors a collection of the lights its Includes pattern selects and "
                                "its Excludes pattern does not, and scales, offsets and tints their intensity, exposure and colour."));
    addGroup->setEvaluateOnChange(false);
    groups->addKnob(addGroup);
    _imp->addGroup = addGroup;

    KnobStringPtr groupList = createKnob<KnobString>(tr("Group List"));
    groupList->setName(kUSDLightMixerParamGroupList);
    groupList->setHintToolTip(tr("The indices of the light groups, saved so that loading the project rebuilds their knobs."));
    groupList->setAnimationEnabled(false);
    groupList->setEvaluateOnChange(false);
    groupList->setSecret(true);
    groups->addKnob(groupList);
    _imp->groupList = groupList;
} // USDLightMixer::initializeKnobs

std::string
USDLightMixer::getLightPattern() const
{
    return _imp->lightPattern.getExpression();
}

void
USDLightMixer::createLightOverrides(int index,
                                    const std::string& path,
                                    const LightMixerValues* seed)
{
    KnobPagePtr page = _imp->overridesPage.lock();

    if (!page) {
        return;
    }
    std::shared_ptr<LightSet> set = std::make_shared<LightSet>();
    LightMixerOverrides& knobs = set->knobs;
    knobs.index = index;
    knobs.path = path;

    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(this, QString::fromStdString(path));
    group->setName(std::string(kUSDLightMixerLightPrefix) + std::to_string(index));
    group->setHintToolTip(tr("The overrides of the light %1. Only the values whose toggle is on are written.").arg(QString::fromStdString(path)));
    page->addKnob(group);
    knobs.group = group;

    KnobStringPtr lightPath = AppManager::createKnob<KnobString>(this, tr("Light Path"));
    lightPath->setName(lightKnobName(index, kUSDLightMixerLightPath));
    lightPath->setHintToolTip(tr("The path of the light the overrides apply to."));
    lightPath->setAnimationEnabled(false);
    lightPath->setSecret(true);
    lightPath->setValue(path);
    (void)group->addKnob(lightPath);
    knobs.lightPath = lightPath;

    const auto addBool = [this, &set, &group, index](const char* name,
                                                     const QString& label,
                                                     const QString& toolTip,
                                                     bool defaultValue,
                                                     bool animatable) {
        KnobBoolPtr knob = AppManager::createKnob<KnobBool>(this, label);
        knob->setName(lightKnobName(index, name));
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(animatable);
        (void)set->authored.add(this, group, knob);

        return knob;
    };
    const auto addDouble = [this, &set, &group, index](const char* name,
                                                       const QString& label,
                                                       const QString& toolTip,
                                                       double defaultValue,
                                                       double displayMinimum,
                                                       double displayMaximum) {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(this, label);
        knob->setName(lightKnobName(index, name));
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setDisplayMinimum(displayMinimum);
        knob->setDisplayMaximum(displayMaximum);
        (void)set->authored.add(this, group, knob);

        return knob;
    };

    knobs.enable = addBool(kUSDLightMixerEnable, tr("Enable"),
                           tr("Whether the light is active. Off deactivates the light and every prim under it."), true, false);
    knobs.mute = addBool(kUSDLightMixerMute, tr("Mute"),
                         tr("Hides the light from the render by making it invisible. A muted light stays hidden even when soloed."), false, false);
    knobs.solo = addBool(kUSDLightMixerSolo, tr("Solo"),
                         tr("While any light is soloed, every light the Light Pattern matches that is not soloed is made invisible."), false, false);
    knobs.intensity = addDouble(kUSDLightMixerIntensity, tr("Intensity"), tr("Scales the light's brightness linearly (inputs:intensity)."), 1., 0., 10.);
    knobs.exposure = addDouble(kUSDLightMixerExposure, tr("Exposure"), tr("Scales the light's brightness by 2 to the power of the exposure (inputs:exposure)."), 0., -10., 10.);

    KnobColorPtr color = AppManager::createKnob<KnobColor>(this, tr("Color"), 3);
    color->setName(lightKnobName(index, kUSDLightMixerColor));
    color->setHintToolTip(tr("The light's colour (inputs:color), in the project working space, written unchanged."));
    for (int d = 0; d < 3; ++d) {
        color->setDefaultValue(1., d);
    }
    (void)set->authored.add(this, group, color);
    knobs.color = color;

    knobs.enableColorTemperature = addBool(kUSDLightMixerEnableColorTemperature, tr("Enable Color Temperature"),
                                           tr("Whether the light's colour is multiplied by the colour of a blackbody at Color Temperature (inputs:enableColorTemperature)."), false, true);
    knobs.colorTemperature = addDouble(kUSDLightMixerColorTemperature, tr("Color Temperature"),
                                       tr("The blackbody temperature, in kelvin, that tints the light when Enable Color Temperature is on (inputs:colorTemperature)."), 6500., 1000., 10000.);
    knobs.diffuse = addDouble(kUSDLightMixerDiffuse, tr("Diffuse"), tr("Multiplies the light's effect on diffuse reflection (inputs:diffuse)."), 1., 0., 2.);
    knobs.specular = addDouble(kUSDLightMixerSpecular, tr("Specular"), tr("Multiplies the light's effect on specular reflection (inputs:specular)."), 1., 0., 2.);
    knobs.normalize = addBool(kUSDLightMixerNormalize, tr("Normalize"),
                              tr("Divides the light's power by its area, so resizing it keeps its brightness (inputs:normalize)."), false, true);

    if (seed) {
        knobs.enable->setValueFromPlugin(seed->active, ViewSpec::all(), 0);
        knobs.intensity->setValueFromPlugin(seed->intensity, ViewSpec::all(), 0);
        knobs.exposure->setValueFromPlugin(seed->exposure, ViewSpec::all(), 0);
        for (int d = 0; d < 3; ++d) {
            knobs.color->setValueFromPlugin(seed->color[d], ViewSpec::all(), d);
        }
        knobs.enableColorTemperature->setValueFromPlugin(seed->enableColorTemperature, ViewSpec::all(), 0);
        knobs.colorTemperature->setValueFromPlugin(seed->colorTemperature, ViewSpec::all(), 0);
        knobs.diffuse->setValueFromPlugin(seed->diffuse, ViewSpec::all(), 0);
        knobs.specular->setValueFromPlugin(seed->specular, ViewSpec::all(), 0);
        knobs.normalize->setValueFromPlugin(seed->normalize, ViewSpec::all(), 0);
    }

    std::lock_guard<std::mutex> l(_imp->lock);
    _imp->lights.push_back(set);
} // USDLightMixer::createLightOverrides

void
USDLightMixer::afterKnobsRebuilt()
{
    NodePtr node = getNode();

    if (node && node->isNodeCreated()) {
        try {
            node->declarePythonFields();
        } catch (const std::logic_error&) {
            // The node is not in Python yet: creating it declares every knob.
        }
    }
    if (node) {
        node->markHashDirty();
    }
    scheduleGuiRefresh();
}

void
USDLightMixer::scheduleGuiRefresh()
{
    // Deferred: the knob that triggered the rebuild may be the one whose GUI is being edited.
    if (!qApp || _imp->guiRefreshPending.exchange(true)) {
        return;
    }
    NodeWPtr weakNode = getNode();
    QMetaObject::invokeMethod(qApp, [weakNode]() {
        NodePtr node = weakNode.lock();
        USDLightMixer* effect = node ? dynamic_cast<USDLightMixer*>(node->getEffectInstance().get()) : NULL;
        if (!effect) {
            return;
        }
        effect->_imp->guiRefreshPending.store(false);
        effect->recreateKnobs(true); }, Qt::QueuedConnection);
}

LightMixerOverrides
USDLightMixer::ensureLightOverrides(const std::string& path,
                                    const LightMixerValues* seed)
{
    LightMixerOverrides found;

    if (findLightOverrides(path, &found)) {
        return found;
    }
    int index = 1;
    for (const std::shared_ptr<LightSet>& set : _imp->getLights()) {
        index = std::max(index, set->knobs.index + 1);
    }
    createLightOverrides(index, path, seed);
    afterKnobsRebuilt();
    (void)findLightOverrides(path, &found);

    return found;
}

bool
USDLightMixer::removeLightOverrides(const std::string& path)
{
    std::shared_ptr<LightSet> removed;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        for (std::vector<std::shared_ptr<LightSet>>::iterator it = _imp->lights.begin(); it != _imp->lights.end(); ++it) {
            const KnobStringPtr lightPath = (*it)->knobs.lightPath;
            if ((lightPath ? lightPath->getValue() : (*it)->knobs.path) == path) {
                removed = *it;
                _imp->lights.erase(it);
                break;
            }
        }
    }
    if (!removed) {
        return false;
    }
    deleteLightSet(this, removed.get());
    afterKnobsRebuilt();
    // Deleting knobs evaluates nothing: without this the viewers keep the removed overrides.
    incrHashAndEvaluate(true, false);

    return true;
}

std::vector<LightMixerOverrides>
USDLightMixer::getLightOverrides() const
{
    std::vector<LightMixerOverrides> result;

    for (const std::shared_ptr<LightSet>& set : _imp->getLights()) {
        LightMixerOverrides knobs = set->knobs;
        if (knobs.lightPath) {
            knobs.path = knobs.lightPath->getValue();
        }
        result.push_back(knobs);
    }

    return result;
}

bool
USDLightMixer::findLightOverrides(const std::string& path,
                                  LightMixerOverrides* overrides) const
{
    for (const LightMixerOverrides& knobs : getLightOverrides()) {
        if (knobs.path == path) {
            *overrides = knobs;

            return true;
        }
    }

    return false;
}

KnobBoolPtr
USDLightMixer::getAuthoredCompanion(const KnobIPtr& knob) const
{
    if (!knob) {
        return KnobBoolPtr();
    }
    for (const std::shared_ptr<LightSet>& set : _imp->getLights()) {
        KnobBoolPtr companion = set->authored.getCompanion(knob.get());
        if (companion) {
            return companion;
        }
    }

    return KnobBoolPtr();
}

void
USDLightMixer::createLightGroup(int index)
{
    KnobPagePtr page = _imp->groupsPage.lock();

    if (!page) {
        return;
    }
    std::shared_ptr<GroupSet> set = std::make_shared<GroupSet>();
    LightMixerGroup& knobs = set->knobs;
    knobs.index = index;
    const std::string defaultName = std::string(kUSDLightMixerGroupPrefix) + std::to_string(index);

    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(this, QString::fromStdString(defaultName));
    group->setName(defaultName);
    group->setHintToolTip(tr("A light group: a collection of lights on %1, with master controls for its members.").arg(QString::fromUtf8(kUSDLightMixerCollectionsPrim)));
    page->addKnob(group);
    knobs.group = group;

    KnobStringPtr name = AppManager::createKnob<KnobString>(this, tr("Group Name"));
    name->setName(groupKnobName(index, kUSDLightMixerGroupName));
    name->setHintToolTip(tr("The group's collection is collection:<name> on %1. The name must be a USD identifier, and no two "
                            "groups may share one.")
                             .arg(QString::fromUtf8(kUSDLightMixerCollectionsPrim)));
    name->setAnimationEnabled(false);
    name->setDefaultValue(defaultName);
    (void)group->addKnob(name);
    knobs.groupName = name;

    PrimSelector includes;
    knobs.includes = includes.createDetached(this, groupKnobName(index, kUSDLightMixerIncludes), tr("Includes"),
                                             tr("A prim pattern selecting the lights in the group. Prims that are not lights are ignored."));
    (void)group->addKnob(knobs.includes);
    PrimSelector excludes;
    knobs.excludes = excludes.createDetached(this, groupKnobName(index, kUSDLightMixerExcludes), tr("Excludes"),
                                             tr("A prim pattern selecting lights to leave out of the group, even when Includes selects them."));
    (void)group->addKnob(knobs.excludes);

    KnobDoublePtr masterIntensity = AppManager::createKnob<KnobDouble>(this, tr("Master Intensity"));
    masterIntensity->setName(groupKnobName(index, kUSDLightMixerMasterIntensity));
    masterIntensity->setHintToolTip(tr("Multiplies the intensity of every light in the group. A light in several groups takes the product of their master intensities."));
    masterIntensity->setDefaultValue(1.);
    masterIntensity->setDisplayMinimum(0.);
    masterIntensity->setDisplayMaximum(10.);
    (void)group->addKnob(masterIntensity);
    knobs.masterIntensity = masterIntensity;

    KnobDoublePtr masterExposure = AppManager::createKnob<KnobDouble>(this, tr("Master Exposure"));
    masterExposure->setName(groupKnobName(index, kUSDLightMixerMasterExposure));
    masterExposure->setHintToolTip(tr("Added to the exposure of every light in the group. A light in several groups takes the sum of their master exposures."));
    masterExposure->setDefaultValue(0.);
    masterExposure->setDisplayMinimum(-10.);
    masterExposure->setDisplayMaximum(10.);
    (void)group->addKnob(masterExposure);
    knobs.masterExposure = masterExposure;

    KnobColorPtr tint = AppManager::createKnob<KnobColor>(this, tr("Tint"), 3);
    tint->setName(groupKnobName(index, kUSDLightMixerTint));
    tint->setHintToolTip(tr("Multiplies the colour of every light in the group, component by component."));
    for (int d = 0; d < 3; ++d) {
        tint->setDefaultValue(1., d);
    }
    (void)group->addKnob(tint);
    knobs.tint = tint;

    std::lock_guard<std::mutex> l(_imp->lock);
    _imp->groups.push_back(set);
} // USDLightMixer::createLightGroup

void
USDLightMixer::writeGroupList()
{
    KnobStringPtr groupList = _imp->groupList.lock();

    if (!groupList) {
        return;
    }
    std::string text;
    for (const std::shared_ptr<GroupSet>& set : _imp->getGroups()) {
        if (!text.empty()) {
            text += ' ';
        }
        text += std::to_string(set->knobs.index);
    }
    if (groupList->getValue() != text) {
        (void)groupList->setValue(text);
    }
}

LightMixerGroup
USDLightMixer::addLightGroup(const std::string& name,
                             const std::string& includes)
{
    int index = 1;
    for (const std::shared_ptr<GroupSet>& set : _imp->getGroups()) {
        index = std::max(index, set->knobs.index + 1);
    }
    createLightGroup(index);
    LightMixerGroup created;
    for (const std::shared_ptr<GroupSet>& set : _imp->getGroups()) {
        if (set->knobs.index == index) {
            created = set->knobs;
        }
    }
    if (created.groupName && !name.empty()) {
        created.groupName->setValue(name);
        if (created.group) {
            created.group->setLabel(name);
        }
    }
    if (created.includes && !includes.empty()) {
        created.includes->setValue(includes);
    }
    writeGroupList();
    afterKnobsRebuilt();
    incrHashAndEvaluate(true, false);

    return created;
}

bool
USDLightMixer::removeLightGroup(int index)
{
    std::shared_ptr<GroupSet> removed;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        for (std::vector<std::shared_ptr<GroupSet>>::iterator it = _imp->groups.begin(); it != _imp->groups.end(); ++it) {
            if ((*it)->knobs.index == index) {
                removed = *it;
                _imp->groups.erase(it);
                break;
            }
        }
    }
    if (!removed) {
        return false;
    }
    deleteGroupSet(this, removed.get());
    writeGroupList();
    afterKnobsRebuilt();
    incrHashAndEvaluate(true, false);

    return true;
}

std::vector<LightMixerGroup>
USDLightMixer::getLightGroups() const
{
    std::vector<LightMixerGroup> result;

    for (const std::shared_ptr<GroupSet>& set : _imp->getGroups()) {
        result.push_back(set->knobs);
    }

    return result;
}

bool
USDLightMixer::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    if (k == _imp->addGroup.lock().get()) {
        (void)addLightGroup(std::string(), std::string());

        return true;
    }
    for (const std::shared_ptr<GroupSet>& set : _imp->getGroups()) {
        if (set->knobs.groupName && (k == set->knobs.groupName.get())) {
            if (set->knobs.group) {
                const std::string name = set->knobs.groupName->getValue();
                set->knobs.group->setLabel(name.empty() ? set->knobs.group->getName() : name);
            }

            return true;
        }
    }
    for (const std::shared_ptr<LightSet>& set : _imp->getLights()) {
        if (set->authored.onKnobChanged(k, reason)) {
            return true;
        }
    }

    return false;
}

// Builds the saved override and group knobs before the saved values load into them.
void
USDLightMixer::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    const KnobStringPtr probe = _imp->groupList.lock();

    if (!serialization || !probe) {
        return;
    }
    std::vector<std::shared_ptr<LightSet>> oldLights;
    std::vector<std::shared_ptr<GroupSet>> oldGroups;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        oldLights.swap(_imp->lights);
        oldGroups.swap(_imp->groups);
    }
    for (const std::shared_ptr<LightSet>& set : oldLights) {
        deleteLightSet(this, set.get());
    }
    for (const std::shared_ptr<GroupSet>& set : oldGroups) {
        deleteGroupSet(this, set.get());
    }

    const std::string lightPrefix(kUSDLightMixerLightPrefix);
    const std::string pathSuffix = std::string("_") + kUSDLightMixerLightPath;
    std::map<int, std::string> lights;
    std::vector<int> groups;
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        int index = 0;
        const bool isLightPath = parseIndexedName(saved.name, lightPrefix, pathSuffix, &index);
        if (!isLightPath && (saved.name != kUSDLightMixerParamGroupList)) {
            continue;
        }
        const Serialization::KnobSerialization knob = completeKnobSerializationForKnob(*probe, saved);
        std::string text;
        if (!knob.dimensions.empty() && knob.dimensions[0].value) {
            if (const std::string* value = std::get_if<std::string>(&*knob.dimensions[0].value)) {
                text = *value;
            }
        }
        if (isLightPath) {
            if (!text.empty()) {
                lights[index] = text;
            }
        } else {
            groups = decodeGroupList(text);
        }
    }
    for (const std::pair<const int, std::string>& light : lights) {
        createLightOverrides(light.first, light.second, nullptr);
    }
    std::sort(groups.begin(), groups.end());
    for (int index : groups) {
        createLightGroup(index);
    }
    writeGroupList();
    afterKnobsRebuilt();
} // USDLightMixer::onKnobsAboutToBeLoaded

bool
USDLightMixer::makeListing(LightMixerListing* listing)
{
    EffectInstancePtr input = getInput(0);

    if (!input) {
        return false;
    }
    // Without a showing viewer there is no load set the user chose, and listing must not load payloads on its own.
    SceneEvaluationContext context;
    if (!SceneNodeAuthoring::getShowingViewerContext(this, &context)) {
        return false;
    }
    listing->input = input;
    listing->context = context;
    listing->pattern = getLightPattern();
    listing->time = getCurrentTime();
    AppInstancePtr app = getApp();
    listing->framesPerSecond = app ? app->getProjectFrameRate() : 0.;
    listing->overridePaths.clear();
    for (const LightMixerOverrides& set : getLightOverrides()) {
        listing->overridePaths.push_back(set.path);
    }
    listing->groups.clear();
    for (const LightMixerGroup& group : getLightGroups()) {
        LightMixerListing::GroupPatterns patterns;
        patterns.index = group.index;
        patterns.includes = group.includes ? group.includes->getValue() : std::string();
        patterns.excludes = group.excludes ? group.excludes->getValue() : std::string();
        listing->groups.push_back(patterns);
    }

    return true;
}

bool
USDLightMixer::listLights(const LightMixerListing& listing,
                          std::vector<LightMixerRow>* rows,
                          std::string* errorMessage)
{
    rows->clear();
    // The listing may hold the last reference to the input; it is released on the main thread.
    SceneNodeAuthoring::EffectReleasedOnMainThread held(listing.input.lock());
    if (!held.get()) {
        *errorMessage = tr("Nothing is connected to the Scene input.").toStdString();

        return false;
    }
    ScenePayload scene;
    if (held.get()->evaluateScene(EvaluateSceneArgs(listing.time, ViewIdx(0), listing.context), &scene, errorMessage) != eRenderRoIRetCodeOk) {
        if (errorMessage->empty()) {
            *errorMessage = tr("The input scene could not be evaluated.").toStdString();
        }

        return false;
    }
    if (scene.isEmpty()) {
        return true;
    }
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, listing.context.loadSet, errorMessage);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }

        return false;
    }
    const double timeCodesPerSecond = scene.getMetadata().timeCodesPerSecond;
    const PXR_NS::UsdTimeCode time((listing.framesPerSecond > 0.) && (timeCodesPerSecond > 0.) ? listing.time * timeCodesPerSecond / listing.framesPerSecond : listing.time);
    if (!USDLightMixerLights::collectLights(stage, listing.pattern, time, rows, errorMessage)) {
        return false;
    }
    for (const LightMixerListing::GroupPatterns& group : listing.groups) {
        std::vector<PXR_NS::SdfPath> members;
        std::string error;
        if (!USDLightMixerLights::selectGroupMembers(stage, group.includes, group.excludes, &members, &error)) {
            continue;
        }
        const std::set<PXR_NS::SdfPath> memberSet(members.begin(), members.end());
        for (LightMixerRow& row : *rows) {
            if (memberSet.count(PXR_NS::SdfPath(row.path))) {
                row.groups.push_back(group.index);
            }
        }
    }
    std::sort(rows->begin(), rows->end(), [](const LightMixerRow& a, const LightMixerRow& b) { return a.path < b.path; });
    std::set<std::string> listed;
    for (const LightMixerRow& row : *rows) {
        listed.insert(row.path);
    }
    for (const std::string& pathText : listing.overridePaths) {
        if (listed.count(pathText) || !PXR_NS::SdfPath::IsValidPathString(pathText)) {
            continue;
        }
        const PXR_NS::SdfPath path(pathText);
        if (!path.IsAbsolutePath() || !path.IsPrimPath() || !USDLightMixerLights::isOnStage(stage, path)) {
            continue;
        }
        LightMixerRow row;
        row.path = pathText;
        row.matched = false;
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (prim) {
            row.typeName = prim.GetTypeName().GetString();
            row.instanceProxy = prim.IsInstanceProxy();
            row.values = USDLightMixerLights::readValues(prim, time);
        }
        rows->push_back(row);
        listed.insert(pathText);
    }

    return true;
} // USDLightMixer::listLights

StatusEnum
USDLightMixer::renderScene(const SceneRenderActionArgs& args,
                           ScenePayload* outputScene,
                           std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);

    // Taken before any knob is read, so that an edit landing during the reads moves the key
    // emitSceneLayer() takes past this one and the values read are not memoized under it.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    const std::string lightPattern = getLightPattern();
    if (!PrimSelector::validate(lightPattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    struct LightState {
        PXR_NS::SdfPath path;
        KnobIPtr overrides[eAttributeCount];
        bool writeActive = false;
        bool active = true;
        bool muted = false;
        bool soloed = false;
    };
    QStringList warnings;
    std::vector<LightState> lights;
    for (const std::shared_ptr<LightSet>& set : _imp->getLights()) {
        const LightMixerOverrides& knobs = set->knobs;
        const std::string pathText = knobs.lightPath ? knobs.lightPath->getValue() : knobs.path;
        if (!PXR_NS::SdfPath::IsValidPathString(pathText) || !PXR_NS::SdfPath(pathText).IsAbsolutePath() || !PXR_NS::SdfPath(pathText).IsPrimPath()) {
            warnings += tr("\"%1\" is not a prim path, so its overrides author nothing.").arg(QString::fromStdString(pathText));
            continue;
        }
        std::set<const KnobI*> authored;
        set->authored.forEachAuthored([&authored](const KnobIPtr& knob) { authored.insert(knob.get()); });
        const auto ifAuthored = [&authored](const KnobIPtr& knob) { return (knob && authored.count(knob.get())) ? knob : KnobIPtr(); };
        LightState state;
        state.path = PXR_NS::SdfPath(pathText);
        state.overrides[eAttributeIntensity] = ifAuthored(knobs.intensity);
        state.overrides[eAttributeExposure] = ifAuthored(knobs.exposure);
        state.overrides[eAttributeColor] = ifAuthored(knobs.color);
        state.overrides[eAttributeEnableColorTemperature] = ifAuthored(knobs.enableColorTemperature);
        state.overrides[eAttributeColorTemperature] = ifAuthored(knobs.colorTemperature);
        state.overrides[eAttributeDiffuse] = ifAuthored(knobs.diffuse);
        state.overrides[eAttributeSpecular] = ifAuthored(knobs.specular);
        state.overrides[eAttributeNormalize] = ifAuthored(knobs.normalize);
        if (ifAuthored(knobs.enable)) {
            state.writeActive = true;
            state.active = knobs.enable->getValue();
        }
        state.muted = ifAuthored(knobs.mute) && knobs.mute->getValue();
        state.soloed = ifAuthored(knobs.solo) && knobs.solo->getValue();
        lights.push_back(state);
    }

    struct GroupState {
        std::shared_ptr<GroupSet> set;
        std::string name;
        std::string includes;
        std::string excludes;
    };
    std::vector<GroupState> groups;
    std::set<std::string> groupNames;
    for (const std::shared_ptr<GroupSet>& set : _imp->getGroups()) {
        const LightMixerGroup& knobs = set->knobs;
        GroupState state;
        state.set = set;
        state.name = QString::fromStdString(knobs.groupName ? knobs.groupName->getValue() : std::string()).trimmed().toStdString();
        state.includes = knobs.includes ? knobs.includes->getValue() : std::string();
        state.excludes = knobs.excludes ? knobs.excludes->getValue() : std::string();
        const QString label = QString::fromStdString(knobs.group ? knobs.group->getName() : std::string());
        if (!PXR_NS::SdfPath::IsValidIdentifier(state.name)) {
            *errorMessage = tr("%1: \"%2\" is not a valid collection name: use letters, digits and underscores, not starting with a digit.")
                                .arg(label)
                                .arg(QString::fromStdString(state.name))
                                .toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (!groupNames.insert(state.name).second) {
            *errorMessage = tr("Two light groups are named %1; each group needs its own collection name.").arg(QString::fromStdString(state.name)).toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        std::string patternError;
        if (!PrimSelector::validate(state.includes, &patternError) || !PrimSelector::validate(state.excludes, &patternError)) {
            *errorMessage = tr("%1: %2").arg(label).arg(QString::fromStdString(patternError)).toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        groups.push_back(state);
    }

    if (upstream.isEmpty() || (lights.empty() && groups.empty())) {
        *outputScene = upstream;
        if (warnings.isEmpty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
        }

        return eStatusOK;
    }

    SceneQueryPool::Lease lease;
    // Whether Solo hides anything is only known once the soloed lights are checked on the stage below.
    const bool soloRequested = std::any_of(lights.begin(), lights.end(), [](const LightState& light) { return light.soloed; });
    SceneNodeAuthoring::PatternMatches soloMatches;
    if (soloRequested && !PrimSelector::isBlank(lightPattern)) {
        if (!SceneNodeAuthoring::matchPattern(&_imp->lightMatches, upstream, lightPattern, args.context, kLightFilterKey, isLightPrim, &lease, &soloMatches, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (!soloMatches.warnings.empty()) {
            warnings += QString::fromStdString(SceneNodeAuthoring::describeReferenceWarnings(soloMatches));
        }
    }
    if (!lease.isValid()) {
        lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
    }
    // Held until the layer is emitted: the author reads the input values group masters scale.
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (args.context.reach) {
        std::vector<std::string> paths;
        for (const LightState& light : lights) {
            paths.push_back(light.path.GetString());
        }
        if (!groups.empty()) {
            paths.push_back(kUSDLightMixerCollectionsPrim);
        }
        args.context.reach->add(paths);
    }

    std::vector<std::vector<PXR_NS::SdfPath>> groupMembers(groups.size());
    for (std::size_t g = 0; g < groups.size(); ++g) {
        const GroupState& group = groups[g];
        if (args.context.reach) {
            for (const std::string* pattern : { &group.includes, &group.excludes }) {
                PrimSelector::Reach reach;
                std::string reachError;
                if (!PrimSelector::isBlank(*pattern) && PrimSelector::getReach(*pattern, &reach, &reachError)) {
                    args.context.reach->add(SceneOps::getLoadReach(stage, reach.prefixes));
                }
            }
        }
        SceneNodeAuthoring::PatternMatches matches;
        if (!USDLightMixerLights::selectGroupMembers(stage, group.includes, group.excludes, &groupMembers[g], errorMessage, &matches.warnings)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (groupMembers[g].empty()) {
            warnings += QString::fromStdString(SceneNodeAuthoring::describeNoMatch(group.includes, matches,
                                                                                   tr("light group %1 has no member, so its collection is authored empty")
                                                                                       .arg(QString::fromStdString(group.name))
                                                                                       .toStdString()));
        } else if (!matches.warnings.empty()) {
            warnings += QString::fromStdString(SceneNodeAuthoring::describeReferenceWarnings(matches));
        }
    }

    std::map<PXR_NS::SdfPath, Target> targets;
    std::set<PXR_NS::SdfPath> soloed;
    QStringList missing;
    for (const LightState& light : lights) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(light.path);
        const QString pathText = QString::fromStdString(light.path.GetString());
        if (prim && prim.IsInstanceProxy()) {
            warnings += tr("%1 is inside a native instance, whose prims cannot be edited, so its overrides author nothing.").arg(pathText);
            continue;
        }
        if (!USDLightMixerLights::isOnStage(stage, light.path)) {
            missing += pathText;
            continue;
        }
        if (light.soloed) {
            soloed.insert(light.path);
        }
        Target& target = targets[light.path];
        target.path = light.path;
        for (int a = 0; a < eAttributeCount; ++a) {
            target.overrides[a] = light.overrides[a];
        }
        target.writeActive = light.writeActive;
        target.active = light.active;
        target.hide = light.muted;
    }
    if (!soloed.empty()) {
        for (const PXR_NS::SdfPath& path : soloMatches.paths) {
            if (soloed.count(path)) {
                continue;
            }
            Target& target = targets[path];
            target.path = path;
            target.hide = true;
        }
    }
    std::vector<CollectionTarget> collections;
    for (std::size_t g = 0; g < groups.size(); ++g) {
        const LightMixerGroup& knobs = groups[g].set->knobs;
        CollectionTarget collection;
        collection.name = groups[g].name;
        collection.members = groupMembers[g];
        collections.push_back(collection);
        const bool intensity = !isIdentityValue(knobs.masterIntensity, 1.);
        const bool exposure = !isIdentityValue(knobs.masterExposure, 0.);
        const bool tint = !isIdentityTint(knobs.tint);
        if (!intensity && !exposure && !tint) {
            continue;
        }
        for (const PXR_NS::SdfPath& path : groupMembers[g]) {
            if (stage->GetPrimAtPath(path).IsInstanceProxy()) {
                warnings += tr("%1 is inside a native instance, whose prims cannot be edited, so light group %2 leaves it unchanged.")
                                .arg(QString::fromStdString(path.GetString()))
                                .arg(QString::fromStdString(groups[g].name));
                continue;
            }
            Target& target = targets[path];
            target.path = path;
            if (intensity) {
                target.masters.intensities.push_back(knobs.masterIntensity);
            }
            if (exposure) {
                target.masters.exposures.push_back(knobs.masterExposure);
            }
            if (tint) {
                target.masters.tints.push_back(knobs.tint);
            }
        }
    }

    bool readsUpstream = false;
    bool anyAnimated = false;
    std::vector<Target> authoredTargets;
    for (std::pair<const PXR_NS::SdfPath, Target>& entry : targets) {
        Target& target = entry.second;
        if (!target.writesAnything()) {
            continue;
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(target.path);
        for (int a = 0; a < eAttributeCount; ++a) {
            if (!target.writes(a)) {
                continue;
            }
            bool animated = target.overrides[a] && SceneNodeAuthoring::isAnimated(target.overrides[a]);
            const std::vector<KnobDoublePtr>& numbers = (a == eAttributeIntensity) ? target.masters.intensities : target.masters.exposures;
            if ((a == eAttributeIntensity) || (a == eAttributeExposure)) {
                for (const KnobDoublePtr& master : numbers) {
                    animated = animated || SceneNodeAuthoring::isAnimated(master);
                }
            } else if (a == eAttributeColor) {
                for (const KnobColorPtr& tint : target.masters.tints) {
                    animated = animated || SceneNodeAuthoring::isAnimated(tint);
                }
            }
            if (!target.overrides[a] && (a <= eAttributeColor) && prim) {
                target.upstream[a] = getLightAttribute(PXR_NS::UsdLuxLightAPI(prim), (AttributeEnum)a);
                readsUpstream = true;
                animated = animated || (target.upstream[a] && target.upstream[a].ValueMightBeTimeVarying());
            }
            target.animated[a] = animated;
            anyAnimated = anyAnimated || animated;
        }
        authoredTargets.push_back(target);
    }

    if (!missing.isEmpty()) {
        const int count = missing.size();
        QStringList named = missing.mid(0, kMaxMissingNamed);
        if (count > kMaxMissingNamed) {
            named += tr("and %1 more").arg(count - kMaxMissingNamed);
        }
        warnings += tr("Lights the input scene does not have, whose overrides author nothing (%1): %2.")
                        .arg(count)
                        .arg(named.join(QString::fromUtf8(", ")));
    }
    if (warnings.size() > kMaxWarnings) {
        const int more = warnings.size() - kMaxWarnings;
        warnings = warnings.mid(0, kMaxWarnings);
        warnings += tr("%1 more warnings.").arg(more);
    }

    if (authoredTargets.empty() && collections.empty()) {
        *outputScene = upstream;
        if (warnings.isEmpty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
        }

        return eStatusOK;
    }

    const PXR_NS::SdfPath collectionsPath(kUSDLightMixerCollectionsPrim);
    const bool collectionsExist = bool(stage->GetPrimAtPath(collectionsPath));

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    // Masters scale the input's own values, anywhere in the stack, so the whole stack keys the layer.
    if (readsUpstream) {
        facts.appendU64(upstream.getContentHash());
    }
    facts.appendU64(authoredTargets.size());
    for (const Target& target : authoredTargets) {
        facts.appendString(target.path.GetString());
        facts.appendBool(target.writeActive);
        facts.appendBool(target.active);
        facts.appendBool(target.hide);
        for (int a = 0; a < eAttributeCount; ++a) {
            facts.appendBool(bool(target.overrides[a]));
            facts.appendBool(target.animated[a]);
        }
        facts.appendU64(target.masters.intensities.size());
        facts.appendU64(target.masters.exposures.size());
        facts.appendU64(target.masters.tints.size());
    }
    facts.appendBool(collectionsExist);
    facts.appendU64(collections.size());
    for (const CollectionTarget& collection : collections) {
        facts.appendString(collection.name);
        facts.appendU64(collection.members.size());
        for (const PXR_NS::SdfPath& member : collection.members) {
            facts.appendString(member.GetString());
        }
    }

    SceneLayerMemo::AuthorFunc author = [&authoredTargets, &collections, &collectionsPath, collectionsExist](const SceneLayerEdit& edit,
                                                                                                             std::string* error) {
        PXR_NS::UsdStageRefPtr layerStage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!layerStage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        const auto failed = [error](const QString& what,
                                    const PXR_NS::SdfPath& path) {
            *error = tr("USD could not author %1 on %2.").arg(what).arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        };
        for (const Target& target : authoredTargets) {
            const PXR_NS::UsdPrim prim = layerStage->OverridePrim(target.path);
            if (!prim) {
                return failed(tr("an override"), target.path);
            }
            const PXR_NS::UsdLuxLightAPI light(prim);
            for (int a = 0; a < eAttributeCount; ++a) {
                if (!target.writes(a)) {
                    continue;
                }
                const AttributeEnum attribute = (AttributeEnum)a;
                const PXR_NS::UsdAttribute usdAttribute = createLightAttribute(light, attribute);
                bool authored = false;
                if (attribute == eAttributeColor) {
                    const KnobColorPtr knob = std::dynamic_pointer_cast<KnobColor>(target.overrides[a]);
                    const PXR_NS::UsdAttribute& from = target.upstream[a];
                    authored = SceneNodeAuthoring::authorValue(usdAttribute, edit, target.animated[a], [&knob, &from, &target, &edit](double frame) {
                        PXR_NS::GfVec3f color(1.f, 1.f, 1.f);
                        if (knob) {
                            for (int d = 0; d < 3; ++d) {
                                color[d] = (float)knob->getValueAtTime(frame, d);
                            }
                        } else if (from) {
                            (void)from.Get(&color, SceneNodeAuthoring::frameToTimeCode(edit, frame));
                        }
                        for (const KnobColorPtr& tint : target.masters.tints) {
                            for (int d = 0; d < 3; ++d) {
                                color[d] *= (float)tint->getValueAtTime(frame, d);
                            }
                        }

                        return color;
                    });
                } else if ((attribute == eAttributeEnableColorTemperature) || (attribute == eAttributeNormalize)) {
                    const KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(target.overrides[a]);
                    authored = knob && SceneNodeAuthoring::authorValue(usdAttribute, edit, target.animated[a], [&knob](double frame) {
                                   return (bool)knob->getValueAtTime(frame);
                               });
                } else {
                    const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(target.overrides[a]);
                    const PXR_NS::UsdAttribute from = (a <= eAttributeColor) ? target.upstream[a] : PXR_NS::UsdAttribute();
                    const double fallback = (attribute == eAttributeIntensity) ? 1. : 0.;
                    authored = SceneNodeAuthoring::authorValue(usdAttribute, edit, target.animated[a], [&knob, &from, &target, &edit, attribute, fallback](double frame) {
                        double value = knob ? knob->getValueAtTime(frame) : upstreamNumber(from, SceneNodeAuthoring::frameToTimeCode(edit, frame), fallback);
                        if (attribute == eAttributeIntensity) {
                            for (const KnobDoublePtr& master : target.masters.intensities) {
                                value *= master->getValueAtTime(frame);
                            }
                        } else if (attribute == eAttributeExposure) {
                            for (const KnobDoublePtr& master : target.masters.exposures) {
                                value += master->getValueAtTime(frame);
                            }
                        }

                        return (float)value;
                    });
                }
                if (!authored) {
                    return failed(QString::fromStdString(usdAttribute ? usdAttribute.GetName().GetString() : std::string("a light input")), target.path);
                }
            }
            if (!kHideByActive && target.hide && !hideLight(prim)) {
                return failed(tr("visibility"), target.path);
            }
        }
        if (!collections.empty()) {
            const PXR_NS::UsdPrim holder = collectionsExist ? layerStage->OverridePrim(collectionsPath) : layerStage->DefinePrim(collectionsPath, PXR_NS::TfToken("Scope"));
            if (!holder) {
                return failed(tr("the collections prim"), collectionsPath);
            }
            for (const CollectionTarget& collection : collections) {
                SceneNodeAuthoring::SceneCollectionSpec spec;
                spec.name = collection.name;
                spec.expansionRule = PXR_NS::UsdTokens->explicitOnly;
                spec.includes = collection.members;
                if (!SceneNodeAuthoring::authorCollection(holder, spec, error)) {
                    return false;
                }
            }
        }
        // Last, children before their parents: an override cannot be authored under a prim already deactivated.
        for (std::vector<Target>::const_reverse_iterator it = authoredTargets.rbegin(); it != authoredTargets.rend(); ++it) {
            const Target& target = *it;
            if (!target.writeActive && !(kHideByActive && target.hide)) {
                continue;
            }
            const PXR_NS::UsdPrim prim = layerStage->OverridePrim(target.path);
            if (!prim) {
                return failed(tr("an override"), target.path);
            }
            if (target.writeActive && !prim.SetActive(target.active)) {
                return failed(tr("active"), target.path);
            }
            if (kHideByActive && target.hide && !hideLight(prim)) {
                return failed(tr("active"), target.path);
            }
        }

        return true;
    };

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = anyAnimated;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDLightMixer::renderScene

NATRON_NAMESPACE_EXIT
