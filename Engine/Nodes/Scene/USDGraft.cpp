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

#include "USDGraft.h"

#include <algorithm>
#include <cstdint>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneLayerEmitter.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/relationshipSpec.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/tokens.h>

NATRON_NAMESPACE_ENTER

namespace {
typedef std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> GraftList;
typedef std::vector<std::pair<std::string, std::string>> GraftTextList;

const int kMaxRows = 1024;
const std::size_t kGraftMemoSlots = 4;

QString
rowName(int row)
{
    return EffectInstance::tr("Source %1").arg(row);
}

/**
 * @brief Reads Prim Path: "/" or an absolute prim path, blank reading as "/". False with
 * *errorMessage set for anything else.
 **/
bool
parsePrimPath(const std::string& value,
              PXR_NS::SdfPath* path,
              std::string* errorMessage)
{
    if (PrimSelector::isBlank(value)) {
        *path = PXR_NS::SdfPath::AbsoluteRootPath();

        return true;
    }
    if (PXR_NS::SdfPath::IsValidPathString(value)) {
        const PXR_NS::SdfPath parsed(value);
        if (parsed.IsAbsoluteRootPath() || (parsed.IsAbsolutePath() && parsed.IsPrimPath())) {
            *path = parsed;

            return true;
        }
    }
    *errorMessage = EffectInstance::tr("Prim Path \"%1\" is not / or an absolute prim path such as /World/Group.").arg(QString::fromStdString(value)).toStdString();

    return false;
}

/**
 * @brief Reads a row's Source Path: an absolute prim path other than /, or blank, which sets
 * *path empty. False with *errorMessage set for anything else.
 **/
bool
parseSourcePath(const std::string& value,
                int row,
                PXR_NS::SdfPath* path,
                std::string* errorMessage)
{
    *path = PXR_NS::SdfPath();
    if (PrimSelector::isBlank(value)) {
        return true;
    }
    if (PXR_NS::SdfPath::IsValidPathString(value)) {
        const PXR_NS::SdfPath parsed(value);
        if (parsed.IsAbsolutePath() && parsed.IsPrimPath() && !parsed.IsAbsoluteRootPath()) {
            *path = parsed;

            return true;
        }
    }
    *errorMessage = EffectInstance::tr("%1: Source Path \"%2\" is not an absolute prim path such as /geo/sphere.").arg(rowName(row), QString::fromStdString(value)).toStdString();

    return false;
}

/**
 * @brief The prim a row's Destination Path names under primPath: primPath itself for a blank
 * value, else the value, leading slashes and all, appended to it. False with *errorMessage set
 * when the value is no prim path or leaves primPath.
 **/
bool
parseDestinationPath(const std::string& value,
                     const PXR_NS::SdfPath& primPath,
                     int row,
                     PXR_NS::SdfPath* path,
                     std::string* errorMessage)
{
    std::string relative = QString::fromStdString(value).trimmed().toStdString();
    const std::size_t first = relative.find_first_not_of('/');
    relative = (first == std::string::npos) ? std::string() : relative.substr(first);
    if (relative.empty()) {
        *path = primPath;

        return true;
    }
    if (PXR_NS::SdfPath::IsValidPathString(relative)) {
        const PXR_NS::SdfPath parsed(relative);
        if (!parsed.IsAbsolutePath() && parsed.IsPrimPath()) {
            const PXR_NS::SdfPath appended = primPath.AppendPath(parsed);
            if (!appended.IsEmpty() && appended.HasPrefix(primPath) && (appended != primPath)) {
                *path = appended;

                return true;
            }
        }
    }
    *errorMessage = EffectInstance::tr("%1: Destination Path \"%2\" is not a prim path under Prim Path, such as new/ball.").arg(rowName(row), QString::fromStdString(value)).toStdString();

    return false;
}

PXR_NS::TfToken
getKindToken(int kind)
{
    switch ((USDGraft::KindEnum)kind) {
    case USDGraft::eKindGroup:
        return PXR_NS::KindTokens->group;
    case USDGraft::eKindAssembly:
        return PXR_NS::KindTokens->assembly;
    case USDGraft::eKindComponent:
        return PXR_NS::KindTokens->component;
    case USDGraft::eKindSubcomponent:
        return PXR_NS::KindTokens->subcomponent;
    case USDGraft::eKindNone:
        break;
    }

    return PXR_NS::TfToken();
}

std::string
getParentTypeName(int type)
{
    switch ((USDGraft::ParentTypeEnum)type) {
    case USDGraft::eParentTypeXform:
        return "Xform";
    case USDGraft::eParentTypeScope:
        return "Scope";
    case USDGraft::eParentTypeNone:
        break;
    }

    return std::string();
}

/**
 * @brief The first of path, then path's parent's child "<name>_<n>" for n from 1, that taken
 * does not hold and, given a stage, the stage has no prim at.
 **/
PXR_NS::SdfPath
uniquePath(const PXR_NS::SdfPath& path,
           const std::set<PXR_NS::SdfPath>& taken,
           const PXR_NS::UsdStageRefPtr& stage)
{
    const auto isFree = [&taken, &stage](const PXR_NS::SdfPath& candidate) {
        return !taken.count(candidate) && !(stage && stage->GetPrimAtPath(candidate));
    };
    if (isFree(path)) {
        return path;
    }
    const PXR_NS::SdfPath parent = path.GetParentPath();
    const std::string name = path.GetName();
    for (U64 n = 1;; ++n) {
        const PXR_NS::SdfPath candidate = parent.AppendChild(PXR_NS::TfToken(name + "_" + std::to_string(n)));
        if (isFree(candidate)) {
            return candidate;
        }
    }
}

struct ParentSpec {
    PXR_NS::SdfPath path;
    PXR_NS::TfToken kind;
};

bool
authorParents(const PXR_NS::SdfLayerRefPtr& layer,
              const std::vector<ParentSpec>& parents,
              PXR_NS::SdfSpecifier specifier,
              const std::string& typeName,
              std::string* error)
{
    for (const ParentSpec& parent : parents) {
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, parent.path);
        if (!spec) {
            *error = EffectInstance::tr("USD could not author the parent %1.").arg(QString::fromStdString(parent.path.GetString())).toStdString();

            return false;
        }
        spec->SetSpecifier(specifier);
        if (!typeName.empty()) {
            spec->SetTypeName(typeName);
        }
        if (!parent.kind.IsEmpty()) {
            spec->SetKind(parent.kind);
        }
    }

    return true;
}

GraftTextList
toGraftText(const GraftList& grafts)
{
    GraftTextList text;
    text.reserve(grafts.size());
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& graft : grafts) {
        text.push_back(std::make_pair(graft.first.GetString(), graft.second.GetString()));
    }

    return text;
}

GraftList
toGraftList(const GraftTextList& text)
{
    GraftList grafts;
    grafts.reserve(text.size());
    for (const std::pair<std::string, std::string>& graft : text) {
        grafts.push_back(std::make_pair(PXR_NS::SdfPath(graft.first), PXR_NS::SdfPath(graft.second)));
    }

    return grafts;
}

RepeatedBlockSpec
sourceRows()
{
    RepeatedBlockSpec spec;
    spec.countName = kUSDGraftParamSourceCount;
    spec.countLabel = EffectInstance::tr("Source Count").toStdString();
    spec.countHint = EffectInstance::tr("How many prims of the Source scene the node grafts, one per row, in row order.").toStdString();
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = kMaxRows;
    spec.groupStem = "source";
    spec.groupLabel = EffectInstance::tr("Source").toStdString();
    spec.rowButtons = true;

    RepeatedKnobSpec enable;
    enable.type = RepeatedKnobSpec::Type::Bool;
    enable.stem = kUSDGraftRowEnable;
    enable.label = EffectInstance::tr("Enable").toStdString();
    enable.hint = EffectInstance::tr("Off, the row grafts nothing, as if it were not there.").toStdString();
    enable.defaults = { 1. };
    enable.animates = false;
    spec.knobs.push_back(enable);

    RepeatedKnobSpec source;
    source.type = RepeatedKnobSpec::Type::String;
    source.stem = kUSDGraftRowSourcePath;
    source.label = EffectInstance::tr("Source Path").toStdString();
    source.hint = EffectInstance::tr("The prim of the Source scene the row grafts, with everything under it, such as /geo/sphere. "
                                     "Blank, the row grafts nothing; a path Source has no prim at grafts nothing and warns.")
                      .toStdString();
    source.animates = false;
    source.configure = [](const KnobIPtr& knob, int /*block*/) {
        if (const KnobStringPtr text = std::dynamic_pointer_cast<KnobString>(knob)) {
            text->setPrimPathHint(KnobString::ePrimPathHintPath);
        }
    };
    spec.knobs.push_back(source);

    RepeatedKnobSpec destination;
    destination.type = RepeatedKnobSpec::Type::String;
    destination.stem = kUSDGraftRowDestinationPath;
    destination.label = EffectInstance::tr("Destination Path").toStdString();
    destination.hint = EffectInstance::tr("Where the row grafts, appended to Prim Path, such as new/ball; a leading / is the same as "
                                          "none. With Destination As Parent, the prim keeps its name under this path; off, it takes "
                                          "this path. Blank stands for Prim Path itself.")
                           .toStdString();
    destination.animates = false;
    spec.knobs.push_back(destination);

    RepeatedKnobSpec keepPosition;
    keepPosition.type = RepeatedKnobSpec::Type::Bool;
    keepPosition.stem = kUSDGraftRowKeepPosition;
    keepPosition.label = EffectInstance::tr("Keep Position").toStdString();
    keepPosition.hint = EffectInstance::tr("On, the grafted prim stays where it is in the Source scene's world space, whatever transform "
                                           "its new parent has: a transform op, first in its op order, cancels the difference between the "
                                           "two parents. Off, it takes its new parent's transform.")
                            .toStdString();
    keepPosition.defaults = { 0. };
    keepPosition.animates = false;
    spec.knobs.push_back(keepPosition);

    RepeatedKnobSpec keepMaterial;
    keepMaterial.type = RepeatedKnobSpec::Type::Bool;
    keepMaterial.stem = kUSDGraftRowKeepMaterial;
    keepMaterial.label = EffectInstance::tr("Keep Material").toStdString();
    keepMaterial.hint = EffectInstance::tr("On, a material the grafted prim gets from a binding on one of its Source ancestors stays bound: "
                                           "the prim gets a binding of its own to that material, which follows the graft when another row grafts "
                                           "it, or stays where it is under the Materials Scope. A material elsewhere is not bound, and warns. "
                                           "Off, the prim takes the bindings of its new ancestors.")
                            .toStdString();
    keepMaterial.defaults = { 0. };
    keepMaterial.animates = false;
    spec.knobs.push_back(keepMaterial);

    return spec;
} // sourceRows
// The start time code the strongest layer of stage's stack authors, in the stage's time codes.
bool
getAuthoredStartTimeCode(const PXR_NS::UsdStageRefPtr& stage,
                         double* start)
{
    const double stageRate = stage->GetTimeCodesPerSecond();

    for (const PXR_NS::SdfLayerHandle& layer : stage->GetLayerStack(false)) {
        if (layer && layer->HasStartTimeCode()) {
            const double layerRate = layer->GetTimeCodesPerSecond();

            *start = layer->GetStartTimeCode() * ((layerRate > 0.) ? stageRate / layerRate : 1.);

            return true;
        }
    }

    return false;
}

// The earliest time sample of the properties of the prims at paths and everything under them, in
// the stage's time codes.
bool
getEarliestSample(const PXR_NS::UsdStageRefPtr& stage,
                  const std::vector<PXR_NS::SdfPath>& paths,
                  double* earliest)
{
    bool found = false;
    std::vector<double> times;

    for (const PXR_NS::SdfPath& path : paths) {
        const PXR_NS::UsdPrim root = stage->GetPrimAtPath(path);

        if (!root) {
            continue;
        }
        for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(root, PXR_NS::UsdTraverseInstanceProxies())) {
            for (const PXR_NS::UsdAttribute& attribute : prim.GetAuthoredAttributes()) {
                times.clear();
                if (attribute.GetTimeSamples(&times) && !times.empty() && (!found || (times.front() < *earliest))) {
                    *earliest = times.front();
                    found = true;
                }
            }
        }
    }

    return found;
}

/**
 * @brief The offset every graft reference carries, in the time codes of the layer authoring it,
 * which are Main's. USD itself scales a reference by the referenced layer's time codes per second
 * over the referencing stack's, so the offset adds no scale of its own.
 **/
PXR_NS::SdfLayerOffset
getFrameLayerOffset(int mode,
                    double frameOffset,
                    double framesPerSecond,
                    double firstFrame,
                    const PXR_NS::UsdStageRefPtr& sourceStage,
                    const PXR_NS::UsdStageRefPtr& mainStage,
                    const std::vector<PXR_NS::SdfPath>& sourcePaths)
{
    const double rate = (framesPerSecond > 0.) ? framesPerSecond : 24.;
    const double mainRate = mainStage ? mainStage->GetTimeCodesPerSecond() : rate;
    const double framesToTimeCodes = mainRate / rate;
    double shift = 0.;

    if ((mode == (int)USDGraft::eFrameOffsetModeMatchStartTimes) || (mode == (int)USDGraft::eFrameOffsetModeMatchAndOffset)) {
        double sourceStart = 0.;
        bool hasSource = getAuthoredStartTimeCode(sourceStage, &sourceStart);

        if (!hasSource) {
            hasSource = getEarliestSample(sourceStage, sourcePaths, &sourceStart);
        }
        if (hasSource) {
            double mainStart = firstFrame * framesToTimeCodes;

            if (mainStage) {
                getAuthoredStartTimeCode(mainStage, &mainStart);
            }
            shift = mainStart - sourceStart * mainRate / sourceStage->GetTimeCodesPerSecond();
        }
    }
    if ((mode == (int)USDGraft::eFrameOffsetModeOffset) || (mode == (int)USDGraft::eFrameOffsetModeMatchAndOffset)) {
        shift += frameOffset * framesToTimeCodes;
    }

    return PXR_NS::SdfLayerOffset(shift, 1.);
}
// One grafted prim whose position the node keeps.
struct KeepPlan {
    PXR_NS::SdfPath grafted;
    PXR_NS::SdfPath source;
    // The grafted prim's xformOpOrder as the graft output composes it, so Main's wins where the
    // graft composes with a prim of Main.
    PXR_NS::VtTokenArray ops;
    bool timeVarying = false;
    PXR_NS::SdfLayerOffset offset;
};

const PXR_NS::TfToken&
keepOpName()
{
    static const PXR_NS::TfToken name("xformOp:transform:graftKeep");

    return name;
}

bool
startsWithReset(const PXR_NS::VtTokenArray& ops)
{
    return !ops.empty() && (ops[0] == PXR_NS::UsdGeomXformOpTypes->resetXformStack);
}

// The nearest prim at or above path that stage holds, or an invalid one.
PXR_NS::UsdPrim
nearestExisting(const PXR_NS::UsdStageRefPtr& stage,
                PXR_NS::SdfPath path)
{
    if (!stage) {
        return PXR_NS::UsdPrim();
    }
    for (; !path.IsEmpty(); path = path.GetParentPath()) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (prim) {
            return prim;
        }
    }

    return PXR_NS::UsdPrim();
}

bool
mightVary(const PXR_NS::UsdPrim& prim)
{
    for (PXR_NS::UsdPrim above = prim; above && !above.IsPseudoRoot(); above = above.GetParent()) {
        const PXR_NS::UsdGeomXformable xformable(above);
        if (xformable && xformable.TransformMightBeTimeVarying()) {
            return true;
        }
    }

    return false;
}

PXR_NS::GfMatrix4d
worldOf(PXR_NS::UsdGeomXformCache& cache,
        const PXR_NS::UsdPrim& prim,
        PXR_NS::UsdTimeCode time)
{
    if (!prim || prim.IsPseudoRoot()) {
        return PXR_NS::GfMatrix4d(1.);
    }
    cache.SetTime(time);

    return cache.GetLocalToWorldTransform(prim);
}

// The keep ops of a set of plans, each worked out on the graft output, which lacks them: a plan
// whose destination lies inside another plan's grafted prim takes that prim's keep op into its
// destination's world transform.
class KeepSolver {
public:
    KeepSolver(const std::vector<KeepPlan>& plans,
               const PXR_NS::UsdStageRefPtr& sourceStage,
               const PXR_NS::UsdStageRefPtr& outputStage,
               double sourceTimeScale)
        : _plans(plans)
        , _sourceStage(sourceStage)
        , _outputStage(outputStage)
        , _sourceTimeScale(sourceTimeScale)
    {
        for (std::size_t i = 0; i < plans.size(); ++i) {
            _planAt.insert(std::make_pair(plans[i].grafted, i));
        }
    }

    // The op value that carries plan i's prim from under its destination parent to where the
    // source parent has it. USD composes row vectors, a prim's world matrix being its local matrix
    // times its parent's, and the first op in the order being the rightmost factor of the local
    // matrix: the new world matrix is local * keep * destination, which must equal local * source.
    PXR_NS::GfMatrix4d keepAt(std::size_t i,
                              PXR_NS::UsdTimeCode outputTime)
    {
        const KeepPlan& plan = _plans[i];
        if (startsWithReset(plan.ops)) {
            return PXR_NS::GfMatrix4d(1.);
        }
        const SolvedKey key(i, outputTime.IsDefault(), outputTime.IsDefault() ? 0. : outputTime.GetValue());
        const std::map<SolvedKey, PXR_NS::GfMatrix4d>::const_iterator known = _solved.find(key);
        if (known != _solved.end()) {
            return known->second;
        }
        PXR_NS::UsdTimeCode sourceTime = PXR_NS::UsdTimeCode::Default();
        if (!outputTime.IsDefault()) {
            sourceTime = PXR_NS::UsdTimeCode((plan.offset.GetInverse() * outputTime.GetValue()) * _sourceTimeScale);
        }
        const PXR_NS::GfMatrix4d sourceWorld = worldOf(_sourceCache, _sourceStage->GetPrimAtPath(plan.source.GetParentPath()), sourceTime);
        const PXR_NS::GfMatrix4d destinationWorld = destinationWorldOf(plan.grafted.GetParentPath(), outputTime);
        const PXR_NS::GfMatrix4d keep = sourceWorld * destinationWorld.GetInverse();
        _solved.insert(std::make_pair(key, keep));

        return keep;
    }

private:
    typedef std::tuple<std::size_t, bool, double> SolvedKey;

    PXR_NS::GfMatrix4d destinationWorldOf(const PXR_NS::SdfPath& parent,
                                          PXR_NS::UsdTimeCode time)
    {
        PXR_NS::GfMatrix4d world(1.);
        for (PXR_NS::UsdPrim prim = nearestExisting(_outputStage, parent); prim && !prim.IsPseudoRoot(); prim = prim.GetParent()) {
            const std::map<PXR_NS::SdfPath, std::size_t>::const_iterator kept = _planAt.find(prim.GetPath());
            const PXR_NS::GfMatrix4d keep = (kept != _planAt.end()) ? keepAt(kept->second, time) : PXR_NS::GfMatrix4d(1.);
            bool resets = false;
            _outputCache.SetTime(time);
            const PXR_NS::GfMatrix4d local = _outputCache.GetLocalTransformation(prim, &resets);
            world = world * (local * keep);
            if (resets) {
                break;
            }
        }

        return world;
    }

    const std::vector<KeepPlan>& _plans;
    PXR_NS::UsdStageRefPtr _sourceStage;
    PXR_NS::UsdStageRefPtr _outputStage;
    double _sourceTimeScale;
    std::map<PXR_NS::SdfPath, std::size_t> _planAt;
    std::map<SolvedKey, PXR_NS::GfMatrix4d> _solved;
    PXR_NS::UsdGeomXformCache _sourceCache;
    PXR_NS::UsdGeomXformCache _outputCache;
};

bool
authorKeepOps(const SceneLayerEdit& edit,
              const std::vector<KeepPlan>& plans,
              const PXR_NS::UsdStageRefPtr& sourceStage,
              const PXR_NS::UsdStageRefPtr& outputStage,
              std::string* error)
{
    SceneNodeAuthoring::authorLayerMetadata(edit);
    const double outputRate = SceneNodeAuthoring::getTimeCodesPerSecond(edit);
    const double sourceTimeScale = (outputRate > 0.) ? sourceStage->GetTimeCodesPerSecond() / outputRate : 1.;
    KeepSolver solver(plans, sourceStage, outputStage, sourceTimeScale);

    for (std::size_t i = 0; i < plans.size(); ++i) {
        const KeepPlan& plan = plans[i];
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, plan.grafted);
        if (!spec) {
            *error = EffectInstance::tr("USD could not author the position of %1.").arg(QString::fromStdString(plan.grafted.GetString())).toStdString();

            return false;
        }
        spec->SetSpecifier(PXR_NS::SdfSpecifierOver);
        const PXR_NS::SdfAttributeSpecHandle op = PXR_NS::SdfAttributeSpec::New(spec, keepOpName().GetString(), PXR_NS::SdfValueTypeNames->Matrix4d, PXR_NS::SdfVariabilityVarying, false);
        bool authored = bool(op);
        if (authored && plan.timeVarying) {
            for (double frame : SceneNodeAuthoring::getSampleFrames(edit)) {
                const PXR_NS::UsdTimeCode time = SceneNodeAuthoring::frameToTimeCode(edit, frame);

                edit.layer->SetTimeSample(op->GetPath(), time.GetValue(), solver.keepAt(i, time));
            }
        } else if (authored) {
            authored = op->SetDefaultValue(PXR_NS::VtValue(solver.keepAt(i, PXR_NS::UsdTimeCode::Default())));
        }

        PXR_NS::VtTokenArray order;
        const std::size_t next = startsWithReset(plan.ops) ? 1 : 0;
        for (std::size_t j = 0; j < next; ++j) {
            order.push_back(plan.ops[j]);
        }
        order.push_back(keepOpName());
        for (std::size_t j = next; j < plan.ops.size(); ++j) {
            order.push_back(plan.ops[j]);
        }
        const PXR_NS::SdfAttributeSpecHandle orderSpec = PXR_NS::SdfAttributeSpec::New(spec, PXR_NS::UsdGeomTokens->xformOpOrder.GetString(), PXR_NS::SdfValueTypeNames->TokenArray, PXR_NS::SdfVariabilityUniform, false);
        if (!authored || !orderSpec || !orderSpec->SetDefaultValue(PXR_NS::VtValue(order))) {
            *error = EffectInstance::tr("USD could not author the position of %1.").arg(QString::fromStdString(plan.grafted.GetString())).toStdString();

            return false;
        }
    }

    return true;
}
// A binding a grafted prim keeps, to a material as the output scene names it.
struct KeepBinding {
    PXR_NS::TfToken relationship;
    PXR_NS::SdfPath target;
};

struct MaterialKeepPlan {
    PXR_NS::SdfPath grafted;
    std::vector<KeepBinding> bindings;
};

// Where the material at target, as Source names it, is in the output: under the deepest source a
// row grafts, there; under materialsRoot, where it is. False for a material elsewhere.
bool
mapKeptMaterial(const PXR_NS::SdfPath& target,
                const std::vector<SceneGraftPrim>& grafts,
                const std::string& materialsRoot,
                PXR_NS::SdfPath* mapped,
                bool* passedThrough)
{
    const SceneGraftPrim* deepest = NULL;
    for (const SceneGraftPrim& graft : grafts) {
        if (target.HasPrefix(graft.sourcePath) && (!deepest || (graft.sourcePath.GetPathElementCount() > deepest->sourcePath.GetPathElementCount()))) {
            deepest = &graft;
        }
    }
    *passedThrough = false;
    if (deepest) {
        *mapped = target.ReplacePrefix(deepest->sourcePath, deepest->graftedPath);

        return true;
    }
    if (!materialsRoot.empty() && target.HasPrefix(PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(materialsRoot)))) {
        *mapped = target;
        *passedThrough = true;

        return true;
    }

    return false;
}

bool
authorKeepMaterials(const SceneLayerEdit& edit,
                    const std::vector<MaterialKeepPlan>& plans,
                    std::string* error)
{
    for (const MaterialKeepPlan& plan : plans) {
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, plan.grafted);
        if (!spec) {
            *error = EffectInstance::tr("USD could not author the material of %1.").arg(QString::fromStdString(plan.grafted.GetString())).toStdString();

            return false;
        }
        spec->SetSpecifier(PXR_NS::SdfSpecifierOver);
        PXR_NS::SdfTokenListOp schemas;
        schemas.SetPrependedItems(PXR_NS::TfTokenVector(1, PXR_NS::TfToken("MaterialBindingAPI")));
        spec->SetInfo(PXR_NS::TfToken("apiSchemas"), PXR_NS::VtValue(schemas));
        for (const KeepBinding& binding : plan.bindings) {
            const PXR_NS::SdfRelationshipSpecHandle rel = PXR_NS::SdfRelationshipSpec::New(spec, binding.relationship.GetString(), false);
            if (!rel) {
                *error = EffectInstance::tr("USD could not author the material of %1.").arg(QString::fromStdString(plan.grafted.GetString())).toStdString();

                return false;
            }
            rel->GetTargetPathList().ClearEditsAndMakeExplicit();
            rel->GetTargetPathList().Add(binding.target);
        }
    }

    return true;
}
} // anonymous namespace

struct USDGraft::Knobs {
    struct Row {
        int number = 0;
        PXR_NS::SdfPath sourcePath;
        // Where the row grafts before Make Unique moves it off a taken path.
        PXR_NS::SdfPath graftedPath;
        bool keepPosition = false;
        bool keepMaterial = false;
    };

    PXR_NS::SdfPath primPath;
    int kind = (int)eKindNone;
    int parentType = (int)eParentTypeXform;
    int parentSpecifier = (int)eParentSpecifierDefine;
    bool makeUnique = false;
    int frameOffsetMode = (int)eFrameOffsetModeOffset;
    double frameOffset = 0.;
    // The enabled rows with a Source Path, in row order.
    std::vector<Row> rows;
    // What the graft memo keys the rows' grafts by.
    std::string key;
};

struct USDGraft::Implementation {
    struct GraftMemo {
        struct Entry {
            U64 context = 0;
            std::string key;
            GraftTextList grafts;
            // The grafted paths that composed with a prim Main already held there.
            std::vector<std::string> composed;
            // The root passed through at its own path, or empty.
            std::string passedThrough;
        };

        mutable std::mutex mutex;
        // Most recently stored first, at most kGraftMemoSlots.
        std::list<Entry> entries;

        void store(const Entry& entry)
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (std::list<Entry>::iterator it = entries.begin(); it != entries.end(); ++it) {
                if (it->context == entry.context) {
                    entries.erase(it);
                    break;
                }
            }
            entries.push_front(entry);
            if (entries.size() > kGraftMemoSlots) {
                entries.pop_back();
            }
        }

        bool find(U64 context,
                  const std::string& key,
                  Entry* found) const
        {
            std::lock_guard<std::mutex> lock(mutex);
            const Entry* fallback = nullptr;
            for (const Entry& entry : entries) {
                if (entry.key != key) {
                    continue;
                }
                if (entry.context == context) {
                    *found = entry;

                    return true;
                }
                if (!fallback) {
                    fallback = &entry;
                }
            }
            if (fallback) {
                *found = *fallback;
            }

            return fallback != nullptr;
        }
    };

    NativeKnobRepeat rows;
    KnobStringWPtr primPath;
    KnobChoiceWPtr kind;
    KnobChoiceWPtr parentType;
    KnobChoiceWPtr parentSpecifier;
    KnobBoolWPtr makeUnique;
    KnobBoolWPtr destinationAsParent;
    KnobChoiceWPtr frameOffsetMode;
    KnobDoubleWPtr frameOffset;
    SceneGraftMemo graftMemo;
    GraftMemo grafts;
    SceneLayerEmitter keepLayer;

    Implementation()
        : rows(sourceRows())
    {
    }
};

USDGraft::USDGraft(NodePtr node)
    : NativeEffectBase(node)
    , _imp(new Implementation)
{
}

USDGraft::~USDGraft()
{
}

const NodeSpec*
USDGraft::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDGraft::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    const auto addChoice = [this, &page](const QString& label,
                                         const char* name,
                                         const QString& toolTip,
                                         const std::vector<ChoiceOption>& options,
                                         int defaultValue) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto addBool = [this, &page](const QString& label,
                                       const char* name,
                                       bool defaultValue,
                                       const QString& toolTip) {
        KnobBoolPtr knob = createKnob<KnobBool>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    {
        KnobStringPtr primPath = createKnob<KnobString>(tr("Prim Path"));
        primPath->setName(kUSDGraftParamPrimPath);
        primPath->setPrimPathHint(KnobString::ePrimPathHintPath);
        primPath->setHintToolTip(tr("The prim every row's Destination Path is appended to; / or blank grafts at the root. The "
                                    "node creates it, and the ancestors of each graft, where the Main scene has none."));
        primPath->setDefaultValue("/");
        primPath->setAnimationEnabled(false);
        page->addKnob(primPath);
        _imp->primPath = primPath;
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("None").toStdString(), ""));
        options.push_back(ChoiceOption("group", "group", ""));
        options.push_back(ChoiceOption("assembly", "assembly", ""));
        options.push_back(ChoiceOption("component", "component", ""));
        options.push_back(ChoiceOption("subcomponent", "subcomponent", ""));
        _imp->kind = addChoice(tr("Kind"), kUSDGraftParamKind,
                               tr("The model kind the Prim Path prim is created with, when the Main scene has no such prim. A "
                                  "prim the Main scene has keeps its own. None authors no kind."),
                               options, (int)eKindNone);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("Xform", "Xform", ""));
        options.push_back(ChoiceOption("Scope", "Scope", ""));
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("Typeless prims.").toStdString()));
        _imp->parentType = addChoice(tr("Parent Type"), kUSDGraftParamParentType,
                                     tr("The schema type of the missing ancestors of the grafts the node creates, Prim Path "
                                        "included."),
                                     options, (int)eParentTypeXform);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("define", tr("Define").toStdString(), tr("Defines the ancestors, so they and the grafts are on the stage.").toStdString()));
        options.push_back(ChoiceOption("over", tr("Over").toStdString(),
                                       tr("Authors the ancestors as overrides only: unless a stronger or later layer defines them, "
                                          "they and the grafts under them are not drawn or rendered.")
                                           .toStdString()));
        _imp->parentSpecifier = addChoice(tr("Parent Specifier"), kUSDGraftParamParentSpecifier,
                                          tr("The specifier the missing ancestors of the grafts are created with."), options,
                                          (int)eParentSpecifierDefine);
    }
    _imp->makeUnique = addBool(tr("Make Unique"), kUSDGraftParamMakeUnique, false,
                               tr("Renames a graft whose path the Main scene, or an earlier row, already holds, adding the first "
                                  "free _1, _2... to its name. Off, the graft and that prim compose into one, the Main "
                                  "scene's own opinions winning."));
    _imp->destinationAsParent = addBool(tr("Destination As Parent"), kUSDGraftParamDestinationAsParent, true,
                                        tr("Grafts each prim under its Destination Path, keeping its name: /geo/sphere to new "
                                           "grafts as <Prim Path>/new/sphere. Off, the prim takes the Destination Path itself, "
                                           "<Prim Path>/new."));

    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("matchStartTimes", tr("Match Start Times").toStdString(),
                                       tr("Moves Source's start time onto Main's. Source's is its start time code, or else the "
                                          "earliest time sample on the grafted prims, and Main's is its start time code, or "
                                          "else the project's first frame. Without either, nothing moves.")
                                           .toStdString()));
        options.push_back(ChoiceOption("offset", tr("Offset").toStdString(), tr("Moves the samples by Frame Offset.").toStdString()));
        options.push_back(ChoiceOption("matchAndOffset", tr("Match And Offset").toStdString(),
                                       tr("Matches the start times, then moves the samples by Frame Offset.").toStdString()));
        _imp->frameOffsetMode = addChoice(tr("Frame Offset Mode"), kUSDGraftParamFrameOffsetMode,
                                          tr("How the time samples of the grafted prims are moved in time, all rows alike."), options,
                                          (int)eFrameOffsetModeOffset);
    }
    {
        KnobDoublePtr frameOffset = createKnob<KnobDouble>(tr("Frame Offset"));
        frameOffset->setName(kUSDGraftParamFrameOffset);
        frameOffset->setHintToolTip(tr("Frames, at the project frame rate, added to the time of every sample of the grafted prims: "
                                       "10 shows what Source has at frame f at frame f + 10. Ignored by Match Start Times."));
        frameOffset->setDefaultValue(0.);
        frameOffset->setAnimationEnabled(false);
        page->addKnob(frameOffset);
        _imp->frameOffset = frameOffset;
    }

    _imp->rows.create(this, page);
} // USDGraft::initializeKnobs

void
USDGraft::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _imp->rows.onKnobsAboutToBeLoaded(serialization);
}

void
USDGraft::onKnobsLoaded()
{
    _imp->rows.onKnobsLoaded();
}

bool
USDGraft::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    return _imp->rows.onKnobChanged(k);
}

std::string
USDGraft::getDefinedPrimPath() const
{
    return std::string();
}

bool
USDGraft::readKnobs(double time,
                    ViewIdx view,
                    Knobs* knobs,
                    std::string* errorMessage) const
{
    const auto choiceValue = [time, view](const KnobChoiceWPtr& weak,
                                          int defaultValue) {
        KnobChoicePtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : defaultValue;
    };
    const auto boolValue = [time, view](const KnobBoolWPtr& weak,
                                        bool defaultValue) {
        KnobBoolPtr knob = weak.lock();

        return knob ? (bool)knob->getValueAtTime(time, 0, view) : defaultValue;
    };

    KnobStringPtr primPathKnob = _imp->primPath.lock();
    if (!parsePrimPath(primPathKnob ? primPathKnob->getValueAtTime(time, 0, view) : std::string("/"), &knobs->primPath, errorMessage)) {
        return false;
    }
    knobs->kind = choiceValue(_imp->kind, (int)eKindNone);
    knobs->parentType = choiceValue(_imp->parentType, (int)eParentTypeXform);
    knobs->parentSpecifier = choiceValue(_imp->parentSpecifier, (int)eParentSpecifierDefine);
    knobs->makeUnique = boolValue(_imp->makeUnique, false);
    const bool destinationAsParent = boolValue(_imp->destinationAsParent, true);
    knobs->frameOffsetMode = choiceValue(_imp->frameOffsetMode, (int)eFrameOffsetModeOffset);
    {
        KnobDoublePtr frameOffset = _imp->frameOffset.lock();

        knobs->frameOffset = frameOffset ? frameOffset->getValueAtTime(time, 0, view) : 0.;
    }

    knobs->rows.clear();
    const int count = _imp->rows.getBlockCount();
    for (int row = 1; row <= count; ++row) {
        const KnobBoolPtr enable = _imp->rows.getKnob<KnobBool>(row, kUSDGraftRowEnable);
        if (!enable || !enable->getValueAtTime(time, 0, view)) {
            continue;
        }
        const KnobStringPtr sourceKnob = _imp->rows.getKnob<KnobString>(row, kUSDGraftRowSourcePath);
        const KnobStringPtr destinationKnob = _imp->rows.getKnob<KnobString>(row, kUSDGraftRowDestinationPath);
        Knobs::Row parsed;
        parsed.number = row;
        if (!parseSourcePath(sourceKnob ? sourceKnob->getValueAtTime(time, 0, view) : std::string(), row, &parsed.sourcePath, errorMessage)) {
            return false;
        }
        if (parsed.sourcePath.IsEmpty()) {
            continue;
        }
        PXR_NS::SdfPath destination;
        if (!parseDestinationPath(destinationKnob ? destinationKnob->getValueAtTime(time, 0, view) : std::string(), knobs->primPath, row, &destination, errorMessage)) {
            return false;
        }
        const KnobBoolPtr keepKnob = _imp->rows.getKnob<KnobBool>(row, kUSDGraftRowKeepPosition);
        parsed.keepPosition = keepKnob && keepKnob->getValueAtTime(time, 0, view);
        const KnobBoolPtr keepMaterialKnob = _imp->rows.getKnob<KnobBool>(row, kUSDGraftRowKeepMaterial);
        parsed.keepMaterial = keepMaterialKnob && keepMaterialKnob->getValueAtTime(time, 0, view);
        parsed.graftedPath = destinationAsParent ? destination.AppendChild(parsed.sourcePath.GetNameToken()) : destination;
        if (parsed.graftedPath.IsAbsoluteRootPath()) {
            *errorMessage = tr("%1 would graft %2 at /: give it a Destination Path, a Prim Path, or turn on Destination As Parent.").arg(rowName(row), QString::fromStdString(parsed.sourcePath.GetString())).toStdString();

            return false;
        }
        knobs->rows.push_back(parsed);
    }

    knobs->key = std::string(knobs->makeUnique ? "u" : "c");
    knobs->key += '\n' + std::to_string(knobs->frameOffsetMode) + '\t' + std::to_string(knobs->frameOffset);
    for (const Knobs::Row& row : knobs->rows) {
        knobs->key += '\n' + row.sourcePath.GetString() + '\t' + row.graftedPath.GetString();
    }

    return true;
} // USDGraft::readKnobs

bool
USDGraft::getGrafts(double time,
                    ViewIdx view,
                    U64 context,
                    std::vector<std::pair<std::string, std::string>>* grafts,
                    std::vector<std::string>* composed,
                    std::string* passedThrough) const
{
    grafts->clear();
    if (composed) {
        composed->clear();
    }
    if (passedThrough) {
        passedThrough->clear();
    }
    Knobs knobs;
    std::string error;
    if (!readKnobs(time, view, &knobs, &error) || knobs.rows.empty()) {
        return false;
    }
    Implementation::GraftMemo::Entry found;
    if (_imp->grafts.find(context, knobs.key, &found)) {
        *grafts = found.grafts;
        if (composed) {
            *composed = found.composed;
        }
        if (passedThrough) {
            *passedThrough = found.passedThrough;
        }

        return !grafts->empty();
    }
    std::set<PXR_NS::SdfPath> taken;
    GraftList resolved;
    for (const Knobs::Row& row : knobs.rows) {
        const PXR_NS::SdfPath grafted = knobs.makeUnique ? uniquePath(row.graftedPath, taken, PXR_NS::UsdStageRefPtr()) : row.graftedPath;
        taken.insert(grafted);
        resolved.push_back(std::make_pair(row.sourcePath, grafted));
    }
    *grafts = toGraftText(resolved);

    return !grafts->empty();
}

std::string
USDGraft::mapToInputPath(int inputNb,
                         const std::string& outputPath) const
{
    if (((inputNb != 0) && (inputNb != 1)) || !PXR_NS::SdfPath::IsValidPathString(outputPath)) {
        return std::string();
    }
    const PXR_NS::SdfPath path(outputPath);
    if (!path.IsAbsolutePath()) {
        return std::string();
    }
    GraftTextList text;
    std::vector<std::string> composed;
    std::string passedThrough;
    getGrafts(getCurrentTime(), ViewIdx(0), SceneEvaluationContext::current().id, &text, &composed, &passedThrough);
    if (!passedThrough.empty() && path.HasPrefix(PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(passedThrough)))) {
        return outputPath;
    }
    // The deepest graft holding the path wins, the first row among equals.
    const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>* holder = nullptr;
    const GraftList grafts = toGraftList(text);
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& graft : grafts) {
        if (path.HasPrefix(graft.second) && (!holder || (graft.second.GetPathElementCount() > holder->second.GetPathElementCount()))) {
            holder = &graft;
        }
    }
    if (!holder) {
        return (inputNb == 0) ? outputPath : std::string();
    }
    if (inputNb == 0) {
        const bool mainHeld = std::find(composed.begin(), composed.end(), holder->second.GetString()) != composed.end();

        return mainHeld ? outputPath : std::string();
    }

    return path.ReplacePrefix(holder->second, holder->first).GetString();
}

SceneEvaluationContext
USDGraft::getSceneInputContext(int inputNb,
                               const SceneEvaluationContext& ctx,
                               double time,
                               ViewIdx view) const
{
    GraftTextList grafts;
    if ((inputNb != 1) || !getGrafts(time, view, ctx.id, &grafts)) {
        return ctx;
    }
    // One move per row, united: the rows are no nested moves, and two may share a source.
    SceneLoadSetPtr loadSet;
    bool first = true;
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& graft : toGraftList(grafts)) {
        const SceneLoadSetPtr mapped = SceneOps::mapMovesLoadSet(ctx.loadSet, GraftList(1, graft));
        loadSet = first ? mapped : SceneLoadSet::unite(loadSet, mapped);
        first = false;
    }

    return SceneEvaluationContext(ctx.id, loadSet);
}

void
USDGraft::mapSceneInputReach(int inputNb,
                             double time,
                             ViewIdx view,
                             const std::vector<std::string>& in,
                             std::vector<std::string>* out) const
{
    GraftTextList grafts;
    if ((inputNb != 1) || !getGrafts(time, view, SceneEvaluationContext::current().id, &grafts)) {
        *out = in;

        return;
    }
    std::set<std::string> united;
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& graft : toGraftList(grafts)) {
        std::vector<std::string> mapped;
        SceneOps::mapMovesReach(GraftList(1, graft), in, &mapped);
        united.insert(mapped.begin(), mapped.end());
    }
    out->assign(united.begin(), united.end());
}

StatusEnum
USDGraft::renderScene(const SceneRenderActionArgs& args,
                      ScenePayload* outputScene,
                      std::string* errorMessage)
{
    Knobs knobs;
    Implementation::GraftMemo::Entry memoEntry;
    memoEntry.context = args.context.id;
    bool knobsRead = false;
    // A failure grafts nothing, so the mapping must stop following older grafts.
    const auto fail = [this, errorMessage, &memoEntry, &knobsRead]() {
        if (knobsRead) {
            Implementation::GraftMemo::Entry cleared;
            cleared.context = memoEntry.context;
            cleared.key = memoEntry.key;
            _imp->grafts.store(cleared);
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    };

    if (!readKnobs(args.time, args.view, &knobs, errorMessage)) {
        return fail();
    }
    knobsRead = true;
    memoEntry.key = knobs.key;
    const ScenePayload main = args.getInputScene(0);
    const ScenePayload source = args.getInputScene(1);
    if (knobs.rows.empty() || source.isEmpty()) {
        *outputScene = main;
        _imp->grafts.store(memoEntry);
        clearPersistentMessage(false);

        return eStatusOK;
    }

    const SceneEvaluationContext& mainContext = args.getInputContext(0);
    const SceneEvaluationContext& sourceContext = args.getInputContext(1);
    SceneQueryPool::Lease sourceLease = SceneQueryPool::instance().borrow(source, sourceContext.loadSet, errorMessage);
    const PXR_NS::UsdStageRefPtr sourceStage = sourceLease.isValid() ? sourceLease.getStage() : PXR_NS::UsdStageRefPtr();
    if (!sourceStage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the Source scene.").toStdString();
        }

        return fail();
    }
    SceneQueryPool::Lease mainLease;
    PXR_NS::UsdStageRefPtr mainStage;
    if (!main.isEmpty()) {
        mainLease = SceneQueryPool::instance().borrow(main, mainContext.loadSet, errorMessage);
        mainStage = mainLease.isValid() ? mainLease.getStage() : PXR_NS::UsdStageRefPtr();
        if (!mainStage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the Main scene.").toStdString();
            }

            return fail();
        }
    }

    QStringList warnings;
    std::set<PXR_NS::SdfPath> taken;
    std::vector<SceneGraftPrim> toGraft;
    std::vector<int> graftRows;
    std::vector<bool> graftKeeps;
    std::vector<bool> graftKeepsMaterial;
    std::vector<std::string> sourceReach;
    std::vector<std::string> mainReach;
    for (const Knobs::Row& row : knobs.rows) {
        sourceReach.push_back(row.sourcePath.GetString());
        const PXR_NS::UsdPrim prim = sourceStage->GetPrimAtPath(row.sourcePath);
        if (!prim || !prim.IsDefined()) {
            warnings.push_back(tr("%1: the Source scene has no prim at %2, so the row grafts nothing.").arg(rowName(row.number), QString::fromStdString(row.sourcePath.GetString())));
            continue;
        }
        const PXR_NS::SdfPath grafted = knobs.makeUnique ? uniquePath(row.graftedPath, taken, mainStage) : row.graftedPath;
        taken.insert(grafted);
        mainReach.push_back(grafted.GetParentPath().GetString());
        SceneGraftPrim graft;
        graft.inputIndex = 0;
        graft.sourcePath = row.sourcePath;
        graft.graftedPath = grafted;
        toGraft.push_back(graft);
        graftRows.push_back(row.number);
        graftKeeps.push_back(row.keepPosition);
        graftKeepsMaterial.push_back(row.keepMaterial);
    }
    {
        std::vector<PXR_NS::SdfPath> sourcePaths;
        double firstFrame = 1.;
        double lastFrame = 1.;
        const AppInstancePtr project = getApp();

        for (const SceneGraftPrim& graft : toGraft) {
            sourcePaths.push_back(graft.sourcePath);
        }
        if (project) {
            project->getProject()->getFrameRange(&firstFrame, &lastFrame);
        }
        const PXR_NS::SdfLayerOffset offset = getFrameLayerOffset(knobs.frameOffsetMode, knobs.frameOffset,
                                                                  project ? project->getProject()->getProjectFrameRate() : 24.,
                                                                  firstFrame, sourceStage, mainStage, sourcePaths);
        for (SceneGraftPrim& graft : toGraft) {
            graft.layerOffset = offset;
        }
    }
    if (sourceContext.reach) {
        sourceContext.reach->add(sourceReach);
    }
    if (mainContext.reach && !mainReach.empty()) {
        mainContext.reach->add(mainReach);
    }

    // The ancestors each graft lacks, up to the first one the Main scene or another graft holds.
    std::vector<ParentSpec> parents;
    std::set<PXR_NS::SdfPath> parentPaths;
    const PXR_NS::TfToken kindToken = getKindToken(knobs.kind);
    for (const SceneGraftPrim& graft : toGraft) {
        std::vector<ParentSpec> chain;
        bool unknown = false;
        for (PXR_NS::SdfPath above = graft.graftedPath.GetParentPath(); !above.IsEmpty() && !above.IsAbsoluteRootPath(); above = above.GetParentPath()) {
            const bool grafted = std::any_of(toGraft.begin(), toGraft.end(), [&above](const SceneGraftPrim& other) {
                return above.HasPrefix(other.graftedPath);
            });
            if (grafted || parentPaths.count(above)) {
                break;
            }
            if (const PXR_NS::UsdPrim existing = mainStage ? mainStage->GetPrimAtPath(above) : PXR_NS::UsdPrim()) {
                // A prim inside a payload that is not loaded is not on the stage at all, so the
                // ancestor may well exist there.
                unknown = !existing.IsLoaded();
                break;
            }
            ParentSpec spec;
            spec.path = above;
            if (above == knobs.primPath) {
                spec.kind = kindToken;
            }
            chain.insert(chain.begin(), spec);
        }
        if (unknown) {
            continue;
        }
        for (const ParentSpec& spec : chain) {
            parentPaths.insert(spec.path);
            parents.push_back(spec);
        }
    }

    ScenePayload base = main;
    if (!parents.empty()) {
        const PXR_NS::SdfSpecifier specifier = (knobs.parentSpecifier == (int)eParentSpecifierOver) ? PXR_NS::SdfSpecifierOver : PXR_NS::SdfSpecifierDef;
        const std::string typeName = getParentTypeName(knobs.parentType);
        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(main, &facts);
        facts.appendI64((std::int64_t)specifier);
        facts.appendString(typeName);
        facts.appendU64(parents.size());
        for (const ParentSpec& parent : parents) {
            facts.appendString(parent.path.GetString());
            facts.appendString(parent.kind.GetString());
        }
        SceneLayerMemo::AuthorFunc author = [parents, specifier, typeName](const SceneLayerEdit& edit,
                                                                           std::string* error) {
            SceneNodeAuthoring::authorLayerMetadata(edit);

            return authorParents(edit.layer, parents, specifier, typeName, error);
        };
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = false;
        if (!emitSceneLayer(main, reads, author, &base, errorMessage)) {
            return fail();
        }
    }

    const AppInstancePtr app = getApp();
    const std::string materialsRoot = app ? app->getProject()->getProjectMaterialsScope(args.time, args.view) : std::string();
    std::vector<MaterialKeepPlan> materialKeeps;
    bool materialsPassThrough = false;
    for (std::size_t i = 0; i < toGraft.size(); ++i) {
        if (!graftKeepsMaterial[i]) {
            continue;
        }
        const SceneGraftPrim& graft = toGraft[i];
        const PXR_NS::UsdPrim prim = sourceStage->GetPrimAtPath(graft.sourcePath);
        MaterialKeepPlan plan;
        plan.grafted = graft.graftedPath;
        for (const PXR_NS::TfToken& purpose : { PXR_NS::UsdShadeTokens->allPurpose, PXR_NS::UsdShadeTokens->full, PXR_NS::UsdShadeTokens->preview }) {
            PXR_NS::UsdRelationship winner;
            const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purpose, &winner);
            if (!material || !winner || winner.GetPrimPath().HasPrefix(graft.sourcePath)) {
                continue;
            }
            const bool seen = std::any_of(plan.bindings.begin(), plan.bindings.end(), [&winner](const KeepBinding& binding) {
                return binding.relationship == winner.GetName();
            });
            if (seen) {
                continue;
            }
            PXR_NS::SdfPath mapped;
            bool passedThrough = false;
            if (mapKeptMaterial(material.GetPath(), toGraft, materialsRoot, &mapped, &passedThrough)) {
                KeepBinding binding;
                binding.relationship = winner.GetName();
                binding.target = mapped;
                plan.bindings.push_back(binding);
                materialsPassThrough = materialsPassThrough || passedThrough;
            } else {
                warnings.push_back(tr("%1: the material %2 bound to %3 lies outside the Materials Scope and every grafted prim, so it is not kept.").arg(rowName(graftRows[i]), QString::fromStdString(material.GetPath().GetString()), QString::fromStdString(graft.sourcePath.GetString())));
            }
        }
        if (!plan.bindings.empty()) {
            materialKeeps.push_back(plan);
        }
    }
    SceneGraftPrimsArgs graftArgs;
    graftArgs.inputs.push_back(source);
    graftArgs.grafts = toGraft;
    graftArgs.base = base;
    graftArgs.passThroughRoot = materialsRoot;
    graftArgs.passThroughForced = materialsPassThrough;
    graftArgs.carryInputMetadata = false;
    graftArgs.layerTag = getScriptName_mt_safe();
    graftArgs.author = getNode();
    graftArgs.inputContexts.push_back(sourceContext);
    std::vector<SceneRootGraft> grafted;
    std::vector<SceneUnmappedLink> unmapped;
    if (toGraft.empty()) {
        *outputScene = base;
    } else if (!SceneOps::graftPrims(graftArgs, &_imp->graftMemo, outputScene, &grafted, &unmapped, errorMessage)) {
        if (errorMessage->empty()) {
            *errorMessage = tr("Could not graft the Source prims.").toStdString();
        }

        return fail();
    }

    GraftList authored;
    std::vector<KeepPlan> keeps;
    for (std::size_t i = 0; i < toGraft.size(); ++i) {
        const SceneGraftPrim& graft = toGraft[i];
        const bool found = std::any_of(grafted.begin(), grafted.end(), [&graft](const SceneRootGraft& root) {
            return !root.passedThrough && (root.sourcePath == graft.sourcePath.GetString()) && (root.graftedPath == graft.graftedPath.GetString());
        });
        if (found) {
            authored.push_back(std::make_pair(graft.sourcePath, graft.graftedPath));
            if (graftKeeps[i]) {
                const PXR_NS::UsdPrim prim = sourceStage->GetPrimAtPath(graft.sourcePath);
                if (!PXR_NS::UsdGeomXformable(prim)) {
                    warnings.push_back(tr("%1: %2 is not transformable, so its position is not kept.").arg(rowName(graftRows[i]), QString::fromStdString(graft.sourcePath.GetString())));
                } else {
                    KeepPlan plan;
                    plan.grafted = graft.graftedPath;
                    plan.source = graft.sourcePath;
                    plan.timeVarying = mightVary(prim.GetParent());
                    plan.offset = graft.layerOffset;
                    keeps.push_back(plan);
                }
            }
        } else {
            warnings.push_back(tr("%1: %2 could not be grafted, so the row grafts nothing.").arg(rowName(graftRows[i]), QString::fromStdString(graft.sourcePath.GetString())));
        }
    }
    // The destination parents and op orders come from the graft output: a parent may be another
    // row's graft, and a graft composing with a prim of Main takes Main's stronger op order.
    SceneQueryPool::Lease outputLease;
    PXR_NS::UsdStageRefPtr outputStage;
    if (!keeps.empty()) {
        outputLease = SceneQueryPool::instance().borrow(*outputScene, args.context.loadSet, errorMessage);
        outputStage = outputLease.isValid() ? outputLease.getStage() : PXR_NS::UsdStageRefPtr();
        if (!outputStage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the grafted scene.").toStdString();
            }

            return fail();
        }
        for (KeepPlan& plan : keeps) {
            const PXR_NS::UsdGeomXformable xformable(outputStage->GetPrimAtPath(plan.grafted));
            if (xformable) {
                xformable.GetXformOpOrderAttr().Get(&plan.ops);
            }
            plan.timeVarying = plan.timeVarying || mightVary(nearestExisting(outputStage, plan.grafted.GetParentPath()));
        }
        // A keep op that varies moves every graft nested under its prim in time too.
        for (bool changed = true; changed;) {
            changed = false;
            for (KeepPlan& plan : keeps) {
                if (plan.timeVarying) {
                    continue;
                }
                for (const KeepPlan& outer : keeps) {
                    if (outer.timeVarying && (outer.grafted != plan.grafted) && plan.grafted.HasPrefix(outer.grafted)) {
                        plan.timeVarying = true;
                        changed = true;
                        break;
                    }
                }
            }
        }
    }
    for (const SceneUnmappedLink& link : unmapped) {
        warnings.push_back(tr("%1 points to %2, which no row grafts, so the link is dropped.").arg(QString::fromStdString(link.propertyPath), QString::fromStdString(link.targetPath)));
    }
    memoEntry.grafts = toGraftText(authored);
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& graft : authored) {
        if (mainStage && mainStage->GetPrimAtPath(graft.second)) {
            memoEntry.composed.push_back(graft.second.GetString());
        }
    }
    for (const SceneRootGraft& root : grafted) {
        if (root.passedThrough) {
            memoEntry.passedThrough = PXR_NS::SdfPath(root.graftedPath).GetName();
        }
    }
    _imp->grafts.store(memoEntry);

    if (!keeps.empty() || !materialKeeps.empty()) {
        SceneLayerMemo::AuthorFunc author = [keeps, materialKeeps, sourceStage, outputStage](const SceneLayerEdit& edit,
                                                                                             std::string* error) {
            if (!keeps.empty()) {
                if (!authorKeepOps(edit, keeps, sourceStage, outputStage, error)) {
                    return false;
                }
            } else {
                SceneNodeAuthoring::authorLayerMetadata(edit);
            }

            return authorKeepMaterials(edit, materialKeeps, error);
        };
        const ScenePayload stacked = *outputScene;
        if (!_imp->keepLayer.emitLayer(*this, stacked, SceneLayerReads(), author, outputScene, errorMessage)) {
            return fail();
        }
    }

    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDGraft::renderScene

NATRON_NAMESPACE_EXIT
