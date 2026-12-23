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

#include "USDLightFilter.h"

#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QByteArray>
#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usdLux/lightFilter.h>

NATRON_NAMESPACE_ENTER

namespace {
struct FilterType {
    const char* id;
    const char* label;
    const char* toolTip;
};

// The Type choice lists these first, then the MoonRay classes.
const FilterType kFilterTypes[] = {
    { kUSDLightFilterTypeLightFilterID, "Light Filter", "A generic light filter prim (UsdLuxLightFilter), with no inputs of its own." },
};

#define kMoonRayLightFilterManifest ":/Shaders/moonray_lightfilters.json"
#define kMoonRayBindingRelationship "relationship"
#define kMoonRayBindingShader "shader"
// hdMoonray builds the Map a shader binding is connected to from the shaders of the filter's own
// network, so a texture is an ImageMap child shader.
#define kMoonRayTextureShaderID "ImageMap"
#define kMoonRayTextureShaderInput "texture"
#define kMoonRayTextureShaderOutput "out"

struct MoonRayAttribute {
    // As parseShaderManifest() maps it, with the knob's label.
    NetworkAttribute attribute;
    // Empty for a value; else how MoonRay takes the object the attribute names.
    std::string binding;
    // The manifest group the knob sits in, empty for the page itself.
    std::string group;
    std::string knobName;
};

struct MoonRayClass {
    std::string id;
    std::string label;
    std::vector<MoonRayAttribute> attributes;
};

// text's words, split at '_', and at a capital after a lower case letter or a digit.
std::vector<std::string>
wordsOf(const std::string& text)
{
    std::vector<std::string> words;
    std::string word;

    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = (unsigned char)text[i];
        if (c == '_') {
            if (!word.empty()) {
                words.push_back(word);
            }
            word.clear();
            continue;
        }
        if (std::isupper(c) && !word.empty() && (std::islower((unsigned char)word.back()) || std::isdigit((unsigned char)word.back()))) {
            words.push_back(word);
            word.clear();
        }
        word += (char)c;
    }
    if (!word.empty()) {
        words.push_back(word);
    }

    return words;
}

std::string
capitalised(std::string word)
{
    if (!word.empty()) {
        word[0] = (char)std::toupper((unsigned char)word[0]);
    }

    return word;
}

std::string
camelCaseOf(const std::vector<std::string>& words)
{
    std::string ret;

    for (const std::string& word : words) {
        if (ret.empty()) {
            ret = word;
            ret[0] = (char)std::tolower((unsigned char)ret[0]);
        } else {
            ret += capitalised(word);
        }
    }

    return ret;
}

std::string
labelOf(const std::vector<std::string>& words)
{
    std::string ret;

    for (const std::string& word : words) {
        ret += (ret.empty() ? std::string() : std::string(" ")) + capitalised(word);
    }

    return ret;
}

// The words of a class's name that tell it from the others: BarnDoorLightFilter is Barn Door.
std::vector<std::string>
classWordsOf(const std::string& id)
{
    std::string stem = id;
    const std::string suffix = "LightFilter";
    const std::size_t at = stem.find(suffix);
    if (at != std::string::npos) {
        stem.erase(at, suffix.size());
    }

    return wordsOf(stem);
}

std::string
toStd(const QJsonValue& value)
{
    return value.toString().toStdString();
}

/**
 * @brief The classes of moonray_lightfilters.json, without node_xform, which hdMoonray sets from
 * the prim's transform. A knob is named after its attribute (a ramp's after the ramp) when every
 * class that has the attribute agrees on all of it but its comment; otherwise each class's knob
 * is prefixed with the class's words, so that no two differing attributes share a knob.
 **/
std::vector<MoonRayClass>
loadMoonRayClasses()
{
    std::vector<MoonRayClass> classes;
    QFile file(QString::fromUtf8(kMoonRayLightFilterManifest));

    if (!file.open(QIODevice::ReadOnly)) {
        qWarning() << "The MoonRay light filter manifest is missing from the build.";

        return classes;
    }
    const QByteArray manifest = file.readAll();
    std::vector<NetworkNodeLayout> layouts;
    std::string error;
    if (!parseShaderManifest(manifest, QByteArray("{}"), &layouts, &error)) {
        qWarning() << "The MoonRay light filter manifest cannot be read:" << QString::fromStdString(error);

        return classes;
    }
    const QJsonArray nodes = QJsonDocument::fromJson(manifest).object().value(QLatin1String("nodes")).toArray();
    if ((std::size_t)nodes.size() != layouts.size()) {
        return classes;
    }

    // What each class holds under a knob's unprefixed name, to tell whether the classes agree.
    std::map<std::string, std::map<std::string, QByteArray>> identities;
    for (int i = 0; i < nodes.size(); ++i) {
        const QJsonObject node = nodes[i].toObject();
        const QJsonArray attributes = node.value(QLatin1String("attributes")).toArray();
        const NetworkNodeLayout& layout = layouts[(std::size_t)i];
        if ((std::size_t)attributes.size() != layout.attributes.size()) {
            continue;
        }
        MoonRayClass moonRayClass;
        moonRayClass.id = toStd(node.value(QLatin1String("id")));
        moonRayClass.label = labelOf(classWordsOf(moonRayClass.id));
        for (int j = 0; j < attributes.size(); ++j) {
            QJsonObject json = attributes[j].toObject();
            MoonRayAttribute attribute;
            attribute.attribute = layout.attributes[(std::size_t)j];
            if (attribute.attribute.name == "node_xform") {
                continue;
            }
            attribute.binding = toStd(json.value(QLatin1String("binding")));
            attribute.group = toStd(json.value(QLatin1String("group")));
            json.remove(QLatin1String("comment"));
            json.remove(QLatin1String("aliases"));
            const std::string unit = attribute.attribute.ramp.empty() ? attribute.attribute.name : attribute.attribute.ramp;
            identities[unit][moonRayClass.id] += QJsonDocument(json).toJson(QJsonDocument::Compact);
            moonRayClass.attributes.push_back(attribute);
        }
        classes.push_back(moonRayClass);
    }

    for (MoonRayClass& moonRayClass : classes) {
        for (MoonRayAttribute& attribute : moonRayClass.attributes) {
            const std::string unit = attribute.attribute.ramp.empty() ? attribute.attribute.name : attribute.attribute.ramp;
            const std::map<std::string, QByteArray>& byClass = identities[unit];
            bool shared = true;
            for (const std::pair<const std::string, QByteArray>& other : byClass) {
                shared = shared && (other.second == byClass.begin()->second);
            }
            std::vector<std::string> words = shared ? std::vector<std::string>() : classWordsOf(moonRayClass.id);
            for (const std::string& word : wordsOf(unit)) {
                words.push_back(word);
            }
            attribute.knobName = camelCaseOf(words);
            attribute.attribute.label = labelOf(words);
        }
    }

    return classes;
} // loadMoonRayClasses

const std::vector<MoonRayClass>&
moonRayClasses()
{
    static const std::vector<MoonRayClass> classes = loadMoonRayClasses();

    return classes;
}

const MoonRayClass*
findMoonRayClass(const std::string& id)
{
    for (const MoonRayClass& moonRayClass : moonRayClasses()) {
        if (moonRayClass.id == id) {
            return &moonRayClass;
        }
    }

    return nullptr;
}

/**
 * @brief The prims expression names, for a filterLink relationship. A union of plain paths is taken
 * as given, since the geometry usually comes from nodes merged downstream; any other pattern is
 * matched against the node's own stage. Returns false with *errorMessage set when expression does
 * not parse.
 **/
bool
resolveLinkTargets(const PXR_NS::UsdStageRefPtr& stage,
                   const std::string& expression,
                   std::vector<PXR_NS::SdfPath>* targets,
                   bool* matchedOnStage,
                   std::string* errorMessage)
{
    *matchedOnStage = false;
    if (PrimSelector::isBlank(expression)) {
        return true;
    }
    PrimSelector::Reach reach;
    if (!PrimSelector::getReach(expression, &reach, errorMessage)) {
        return false;
    }
    if (reach.literalOnly) {
        for (const std::string& literal : reach.literals) {
            targets->push_back(PXR_NS::SdfPath(literal));
        }

        return true;
    }
    *matchedOnStage = true;

    return SceneOps::selectPrims(stage, expression, targets, errorMessage);
}

void
appendLine(std::string* text,
           const std::string& line)
{
    *text += (text->empty() ? std::string() : std::string("\n")) + line;
}

bool
authorMoonRayTexture(const PXR_NS::UsdStageRefPtr& stage,
                     const PXR_NS::UsdPrim& prim,
                     const MoonRayAttribute& attribute,
                     const std::string& file)
{
    PXR_NS::UsdShadeShader shader = PXR_NS::UsdShadeShader::Define(stage, prim.GetPath().AppendChild(PXR_NS::TfToken(attribute.knobName)));
    if (!shader || !shader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken(kMoonRayTextureShaderID)))) {
        return false;
    }
    const PXR_NS::UsdShadeInput texture = shader.CreateInput(PXR_NS::TfToken(kMoonRayTextureShaderInput), PXR_NS::SdfValueTypeNames->Asset);
    if (!texture || !texture.Set(PXR_NS::SdfAssetPath(file))) {
        return false;
    }
    const PXR_NS::UsdShadeOutput output = shader.CreateOutput(PXR_NS::TfToken(kMoonRayTextureShaderOutput), PXR_NS::SdfValueTypeNames->Token);
    const PXR_NS::UsdShadeInput input = PXR_NS::UsdLuxLightFilter(prim).CreateInput(PXR_NS::TfToken("moonray:" + attribute.attribute.name), PXR_NS::SdfValueTypeNames->Token);

    return output && input && input.ConnectToSource(output);
}

/**
 * @brief Authors moonray:class and the attributes of moonRayClass on prim from knobs and
 * selectors: a value only where its knob is animated or off its default, so that MoonRay's own
 * default holds otherwise. A target that is not found on the node's stage goes in *warning.
 **/
bool
authorMoonRayClass(const MoonRayClass& moonRayClass,
                   const std::map<std::string, KnobIWPtr>& knobs,
                   const std::map<std::string, PrimSelector>& selectors,
                   const PXR_NS::UsdStageRefPtr& stage,
                   const PXR_NS::UsdPrim& prim,
                   const SceneLayerEdit& edit,
                   std::string* warning,
                   std::string* errorMessage)
{
    const QString primPath = QString::fromStdString(prim.GetPath().GetString());
    const PXR_NS::UsdAttribute classAttribute = prim.CreateAttribute(PXR_NS::TfToken("moonray:class"), PXR_NS::SdfValueTypeNames->Token);

    if (!classAttribute || !classAttribute.Set(PXR_NS::TfToken(moonRayClass.id))) {
        *errorMessage = EffectInstance::tr("USD could not author moonray:class at %1.").arg(primPath).toStdString();

        return false;
    }
    for (const MoonRayAttribute& attribute : moonRayClass.attributes) {
        const std::map<std::string, KnobIWPtr>::const_iterator found = knobs.find(attribute.knobName);
        const KnobIPtr knob = (found == knobs.end()) ? KnobIPtr() : found->second.lock();
        if (!knob) {
            continue;
        }
        const std::string usdName = "moonray:" + attribute.attribute.name;
        const QString label = QString::fromStdString(attribute.attribute.label);
        if (attribute.binding == kMoonRayBindingRelationship) {
            const std::map<std::string, PrimSelector>::const_iterator selector = selectors.find(attribute.knobName);
            if (selector == selectors.end()) {
                continue;
            }
            std::vector<PXR_NS::SdfPath> targets;
            bool matchedOnStage = false;
            std::string linkError;
            if (!resolveLinkTargets(stage, selector->second.getExpression(), &targets, &matchedOnStage, &linkError)) {
                *errorMessage = EffectInstance::tr("%1: %2").arg(label).arg(QString::fromStdString(linkError)).toStdString();

                return false;
            }
            if (targets.empty()) {
                if (matchedOnStage) {
                    appendLine(warning, EffectInstance::tr("%1 matches no prim on this node's stage, so it is not authored.").arg(label).toStdString());
                }
                continue;
            }
            if (!attribute.attribute.port.array && (targets.size() > 1)) {
                appendLine(warning, EffectInstance::tr("%1 takes one prim; the first of the %2 it names, %3, is authored.").arg(label).arg((int)targets.size()).arg(QString::fromStdString(targets.front().GetString())).toStdString());
                targets.resize(1);
            }
            const PXR_NS::UsdRelationship rel = prim.CreateRelationship(PXR_NS::TfToken(usdName));
            if (!rel || !rel.SetTargets(targets)) {
                *errorMessage = EffectInstance::tr("USD could not author %1 at %2.").arg(QString::fromStdString(usdName)).arg(primPath).toStdString();

                return false;
            }
            continue;
        }
        if (attribute.binding == kMoonRayBindingShader) {
            const std::string file = SceneNodeAuthoring::getAnchoredFilePath(std::dynamic_pointer_cast<KnobFile>(knob));
            if (!file.empty() && !authorMoonRayTexture(stage, prim, attribute, file)) {
                *errorMessage = EffectInstance::tr("USD could not author the %1 shader of %2.").arg(QString::fromUtf8(kMoonRayTextureShaderID)).arg(primPath).toStdString();

                return false;
            }
            continue;
        }
        const bool animated = SceneNodeAuthoring::isAnimated(knob);
        if (!animated && !knob->differsFromDefault()) {
            continue;
        }
        const PXR_NS::SdfValueTypeName type = ShaderAuthoring::inputValueType(attribute.attribute);
        const PXR_NS::UsdAttribute usdAttribute = type ? prim.CreateAttribute(PXR_NS::TfToken(usdName), type) : PXR_NS::UsdAttribute();
        if (!ShaderAuthoring::authorKnobValue(attribute.attribute, knob, type, animated, usdAttribute, edit)) {
            *errorMessage = EffectInstance::tr("USD could not author %1 at %2.").arg(QString::fromStdString(usdName)).arg(primPath).toStdString();

            return false;
        }
    }

    return true;
} // authorMoonRayClass
} // anonymous namespace

USDLightFilter::USDLightFilter(NodePtr node)
    : NativeEffectBase(node)
{
}

USDLightFilter::~USDLightFilter()
{
}

const NodeSpec*
USDLightFilter::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDLightFilter::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "LightFilter"));
}

void
USDLightFilter::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "LightFilter"), tr("The path of the light filter prim the node authors."));

    KnobChoicePtr type = createKnob<KnobChoice>(tr("Type"));
    type->setName(kUSDLightFilterParamType);
    type->setHintToolTip(tr("The kind of light filter the node authors."));
    {
        std::vector<ChoiceOption> options;
        for (const FilterType& filterType : kFilterTypes) {
            options.push_back(ChoiceOption(filterType.id, tr(filterType.label).toStdString(), tr(filterType.toolTip).toStdString()));
        }
        for (const MoonRayClass& moonRayClass : moonRayClasses()) {
            options.push_back(ChoiceOption(moonRayClass.id, moonRayClass.label,
                                           tr("MoonRay's %1: a UsdLuxLightFilter with moonray:class %1, which renderers other than MoonRay leave out.")
                                               .arg(QString::fromStdString(moonRayClass.id))
                                               .toStdString()));
        }
        type->populateChoices(options);
    }
    type->setDefaultValue(0);
    type->setAnimationEnabled(false);
    page->addKnob(type);
    _type = type;

    createMoonRayKnobs(page);

    KnobGroupPtr transformGroup = createKnob<KnobGroup>(tr("Transform"));
    transformGroup->setName(kUSDLightFilterGroupTransform);
    transformGroup->setDefaultValue(true);
    page->addKnob(transformGroup);

    _transform.create(this, transformGroup);

    _includes.create(this, page, kUSDLightFilterParamIncludes, tr("Includes"),
                     tr("The prims the filter affects (the filterLink collection's includes). Blank leaves the filter "
                        "affecting everything. Plain paths are authored as given, for geometry other nodes author; a "
                        "pattern is matched against this node's own stage."));
    _excludes.create(this, page, kUSDLightFilterParamExcludes, tr("Excludes"),
                     tr("The prims the filter leaves alone (the filterLink collection's excludes). Blank excludes "
                        "nothing. Plain paths are authored as given; a pattern is matched against this node's own stage."));

    refreshKnobVisibility();
}

void
USDLightFilter::createMoonRayKnobs(const KnobPagePtr& page)
{
    // The knobs outside every group come first, so that the page reads the same for each type.
    for (int pass = 0; pass < 2; ++pass) {
        for (const MoonRayClass& moonRayClass : moonRayClasses()) {
            for (const MoonRayAttribute& attribute : moonRayClass.attributes) {
                if ((attribute.group.empty() != (pass == 0)) || _moonRayKnobs.count(attribute.knobName)) {
                    continue;
                }
                const QString label = QString::fromStdString(attribute.attribute.label);
                const QString hint = QString::fromStdString(attribute.attribute.hint);
                KnobIPtr knob;
                if (attribute.binding == kMoonRayBindingRelationship) {
                    PrimSelector selector;
                    knob = selector.createDetached(this, attribute.knobName, label,
                                                   hint + QLatin1Char(' ') + tr("Authored as the relationship moonray:%1. Plain paths are authored as given; a "
                                                                                "pattern is matched against this node's own stage.")
                                                                                 .arg(QString::fromStdString(attribute.attribute.name)));
                    _moonRaySelectors[attribute.knobName] = selector;
                } else if (attribute.binding == kMoonRayBindingShader) {
                    KnobFilePtr file = createKnob<KnobFile>(label);
                    file->setName(attribute.knobName);
                    file->setHintToolTip(hint + QLatin1Char(' ')
                                         + tr("Authored as a MoonRay %1 shader under the filter, connected to its moonray:%2 input; blank authors none.")
                                               .arg(QString::fromUtf8(kMoonRayTextureShaderID))
                                               .arg(QString::fromStdString(attribute.attribute.name)));
                    file->setAnimationEnabled(false);
                    knob = file;
                } else {
                    knob = createNetworkAttributeKnob(this, attribute.attribute);
                    if (knob) {
                        knob->setName(attribute.knobName);
                    }
                }
                if (!knob) {
                    continue;
                }
                _moonRayKnobs[attribute.knobName] = knob;
                if (attribute.group.empty()) {
                    page->addKnob(knob);
                    continue;
                }
                KnobGroupPtr group = _moonRayGroups[attribute.group].lock();
                if (!group) {
                    const std::vector<std::string> words = wordsOf(attribute.group);
                    group = createKnob<KnobGroup>(QString::fromStdString(labelOf(words)));
                    group->setName(camelCaseOf(words));
                    group->setDefaultValue(true);
                    page->addKnob(group);
                    _moonRayGroups[attribute.group] = group;
                }
                group->addKnob(knob);
            }
        }
    }
} // USDLightFilter::createMoonRayKnobs

void
USDLightFilter::refreshKnobVisibility()
{
    const KnobChoicePtr type = _type.lock();
    const MoonRayClass* selected = type ? findMoonRayClass(type->getActiveEntry().id) : nullptr;
    std::set<std::string> shown;
    std::set<std::string> shownGroups;

    if (selected) {
        for (const MoonRayAttribute& attribute : selected->attributes) {
            shown.insert(attribute.knobName);
            if (!attribute.group.empty()) {
                shownGroups.insert(attribute.group);
            }
            const KnobIPtr knob = _moonRayKnobs.count(attribute.knobName) ? _moonRayKnobs[attribute.knobName].lock() : KnobIPtr();
            // A shared knob takes the comment of the selected class, which can say more for it.
            if (knob && attribute.binding.empty() && !attribute.attribute.hint.empty()) {
                knob->setHintToolTip(attribute.attribute.hint);
            }
        }
    }
    for (const std::pair<const std::string, KnobIWPtr>& knob : _moonRayKnobs) {
        setSceneKnobSecret(knob.second.lock(), !shown.count(knob.first));
    }
    for (const std::pair<const std::string, KnobGroupWPtr>& group : _moonRayGroups) {
        setSceneKnobSecret(group.second.lock(), !shownGroups.count(group.first));
    }
}

bool
USDLightFilter::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr type = _type.lock();
    if (type && (k == type.get())) {
        refreshKnobVisibility();

        return true;
    }

    return false;
}

void
USDLightFilter::onKnobsLoaded()
{
    refreshKnobVisibility();
}

std::string
USDLightFilter::getMoonRayKnobName(const std::string& className,
                                   const std::string& attribute)
{
    const MoonRayClass* moonRayClass = findMoonRayClass(className);
    if (!moonRayClass) {
        return std::string();
    }
    for (const MoonRayAttribute& candidate : moonRayClass->attributes) {
        if (candidate.attribute.name == attribute) {
            return candidate.knobName;
        }
    }

    return std::string();
}

std::vector<std::string>
USDLightFilter::describeIgnoringRenderers(bool filterLinks)
{
    QStringList noFilter;
    QStringList noLink;
    for (const std::string& name : RenderDelegates::bundledWithout(&RenderDelegates::honoursLightFilters)) {
        noFilter.push_back(QString::fromStdString(name));
    }
    if (filterLinks) {
        for (const std::string& name : RenderDelegates::bundledWithout(&RenderDelegates::honoursFilterLinks)) {
            noLink.push_back(QString::fromStdString(name));
        }
    }
    const QString separator = QString::fromLatin1(", ");
    std::vector<std::string> lines;
    if (!noFilter.isEmpty() && (noFilter == noLink)) {
        lines.push_back(tr("Renderers that ignore light filters and filter links: %1. The filters and links are authored all the same.").arg(noFilter.join(separator)).toStdString());

        return lines;
    }
    if (!noFilter.isEmpty()) {
        lines.push_back(tr("Renderers that ignore light filters: %1. The filters are authored all the same.").arg(noFilter.join(separator)).toStdString());
    }
    if (!noLink.isEmpty()) {
        lines.push_back(tr("Renderers that ignore filter links: %1. The links are authored all the same.").arg(noLink.join(separator)).toStdString());
    }

    return lines;
}

bool
USDLightFilter::authorLayer(const SceneLayerEdit& edit,
                            std::string* errorMessage) const
{
    PXR_NS::SdfPath path;

    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }

    PXR_NS::UsdPrim prim;
    const KnobChoicePtr type = _type.lock();
    const std::string typeID = type ? type->getActiveEntry().id : std::string(kFilterTypes[0].id);

    const MoonRayClass* moonRayClass = findMoonRayClass(typeID);
    if ((typeID == kUSDLightFilterTypeLightFilterID) || moonRayClass) {
        prim = PXR_NS::UsdLuxLightFilter::Define(stage, path).GetPrim();
    }
    if (!prim) {
        *errorMessage = tr("USD could not author the light filter at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }

    std::string warning;
    if (moonRayClass && !authorMoonRayClass(*moonRayClass, _moonRayKnobs, _moonRaySelectors, stage, prim, edit, &warning, errorMessage)) {
        return false;
    }
    const struct {
        const PrimSelector* selector;
        const char* label;
        bool isInclude;
    } links[] = { { &_includes, "Includes", true }, { &_excludes, "Excludes", false } };
    for (const auto& link : links) {
        std::vector<PXR_NS::SdfPath> targets;
        bool matchedOnStage = false;
        std::string linkError;
        if (!resolveLinkTargets(stage, link.selector->getExpression(), &targets, &matchedOnStage, &linkError)) {
            *errorMessage = tr("%1: %2").arg(tr(link.label)).arg(QString::fromStdString(linkError)).toStdString();

            return false;
        }
        if (targets.empty()) {
            if (matchedOnStage) {
                const QString consequence = link.isInclude ? tr("so the filter keeps affecting everything") : tr("so nothing is excluded");
                appendLine(&warning, tr("%1 matches no prim on this node's stage, %2.").arg(tr(link.label)).arg(consequence).toStdString());
            }
            continue;
        }
        const PXR_NS::UsdCollectionAPI collection = PXR_NS::UsdLuxLightFilter(prim).GetFilterLinkCollectionAPI();
        const PXR_NS::UsdRelationship rel = link.isInclude ? collection.CreateIncludesRel() : collection.CreateExcludesRel();
        if (!rel || !rel.SetTargets(targets)) {
            *errorMessage = tr("USD could not author the filter link %1 at %2.").arg(tr(link.label)).arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        }
    }
    {
        std::lock_guard<std::mutex> guard(_warningLock);
        _warning = warning;
    }

    return SceneNodeAuthoring::authorTransform(_transform, PXR_NS::UsdGeomXformable(prim), edit, errorMessage);
}

StatusEnum
USDLightFilter::renderScene(const SceneRenderActionArgs& /*args*/,
                            ScenePayload* outputScene,
                            std::string* errorMessage)
{
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadNothing;
    if (!emitSceneLayer(ScenePayload(), reads, [this](const SceneLayerEdit& edit, std::string* error) { return authorLayer(edit, error); }, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    std::string warning;
    {
        std::lock_guard<std::mutex> guard(_warningLock);
        warning = _warning;
    }
    const bool linked = !_includes.getExpression().empty() || !_excludes.getExpression().empty();
    for (const std::string& line : describeIgnoringRenderers(linked)) {
        warning += (warning.empty() ? std::string() : std::string("\n")) + line;
    }
    setPersistentMessage(eMessageTypeWarning, warning);

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
