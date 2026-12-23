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

#include <string>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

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
    clearPersistentMessage(false);

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
