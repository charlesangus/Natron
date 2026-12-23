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

#include <mutex>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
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

// The Type choice lists these in order, and its index selects the authoring in authorLayer.
const FilterType kFilterTypes[] = {
    { kUSDLightFilterTypeLightFilterID, "Light Filter", "A generic light filter prim (UsdLuxLightFilter), with no inputs of its own." },
};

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
        type->populateChoices(options);
    }
    type->setDefaultValue(0);
    type->setAnimationEnabled(false);
    page->addKnob(type);
    _type = type;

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

    if (typeID == kUSDLightFilterTypeLightFilterID) {
        prim = PXR_NS::UsdLuxLightFilter::Define(stage, path).GetPrim();
    }
    if (!prim) {
        *errorMessage = tr("USD could not author the light filter at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }

    std::string warning;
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
                if (!warning.empty()) {
                    warning += "\n";
                }
                warning += tr("%1 matches no prim on this node's stage, %2.").arg(tr(link.label)).arg(consequence).toStdString();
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
