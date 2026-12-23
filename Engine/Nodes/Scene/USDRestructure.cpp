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

#include "USDRestructure.h"

#include <algorithm>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/usd/collectionAPI.h>

NATRON_NAMESPACE_ENTER

namespace {
typedef std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> MoveList;
typedef std::vector<std::pair<std::string, std::string>> MoveTextList;

const std::size_t kMoveMemoSlots = 4;

/**
 * @brief Reads New Parent or Destination, named label: "/" or an absolute prim path. A blank
 * value sets *path empty, which leaves the scene as it is. False with *errorMessage set for
 * anything else.
 **/
bool
parseNewParent(const std::string& value,
               const QString& label,
               PXR_NS::SdfPath* path,
               std::string* errorMessage)
{
    *path = PXR_NS::SdfPath();
    if (PrimSelector::isBlank(value)) {
        return true;
    }
    if (PXR_NS::SdfPath::IsValidPathString(value)) {
        const PXR_NS::SdfPath parsed(value);
        if (parsed.IsAbsoluteRootPath() || (parsed.IsAbsolutePath() && parsed.IsPrimPath())) {
            *path = parsed;

            return true;
        }
    }
    *errorMessage = EffectInstance::tr("%1 \"%2\" is not / or an absolute prim path such as /World/Group.").arg(label, QString::fromStdString(value)).toStdString();

    return false;
}

// Fits name[ni..] to pattern[pi..], a "*" taking the shortest run that lets the rest fit and
// pushing what it took onto *captures.
bool
matchGlob(const std::string& pattern,
          std::size_t pi,
          const std::string& name,
          std::size_t ni,
          std::vector<std::string>* captures)
{
    if (pi == pattern.size()) {
        return ni == name.size();
    }
    if (pattern[pi] != '*') {
        return (ni < name.size()) && (name[ni] == pattern[pi]) && matchGlob(pattern, pi + 1, name, ni + 1, captures);
    }
    for (std::size_t end = ni; end <= name.size(); ++end) {
        captures->push_back(name.substr(ni, end - ni));
        if (matchGlob(pattern, pi + 1, name, end, captures)) {
            return true;
        }
        captures->pop_back();
    }

    return false;
}

// pattern with each token's name replaced by its value, the longest name first where several fit,
// and the k-th "*" by captures[k] while there is one.
std::string
substituteTokens(const std::string& pattern,
                 std::vector<std::pair<std::string, std::string>> tokens,
                 const std::vector<std::string>& captures)
{
    std::stable_sort(tokens.begin(), tokens.end(), [](const std::pair<std::string, std::string>& a, const std::pair<std::string, std::string>& b) {
        return a.first.size() > b.first.size();
    });
    std::string result;
    std::size_t nextCapture = 0;
    for (std::size_t i = 0; i < pattern.size();) {
        bool replaced = false;
        for (const std::pair<std::string, std::string>& token : tokens) {
            if (!token.first.empty() && (pattern.compare(i, token.first.size(), token.first) == 0)) {
                result += token.second;
                i += token.first.size();
                replaced = true;
                break;
            }
        }
        if (replaced) {
            continue;
        }
        if ((pattern[i] == '*') && (nextCapture < captures.size())) {
            result += captures[nextCapture++];
            ++i;
        } else {
            result += pattern[i++];
        }
    }

    return result;
}

// What the memo keys a Rename's moves by, in the place of New Parent.
std::string
renameMemoKey(const std::string& oldName,
              const std::string& newName)
{
    return oldName + std::string(1, '\n') + newName;
}

// paths without those under another of them, ancestors first.
std::vector<PXR_NS::SdfPath>
outermost(std::vector<PXR_NS::SdfPath> paths)
{
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    std::vector<PXR_NS::SdfPath> kept;
    for (const PXR_NS::SdfPath& path : paths) {
        if (kept.empty() || !path.HasPrefix(kept.back())) {
            kept.push_back(path);
        }
    }

    return kept;
}

// The moves of sources under newParent, leaving out a source already there.
MoveList
reparentMoves(const std::vector<PXR_NS::SdfPath>& sources,
              const PXR_NS::SdfPath& newParent)
{
    MoveList moves;
    for (const PXR_NS::SdfPath& source : sources) {
        const PXR_NS::SdfPath target = newParent.AppendChild(source.GetNameToken());
        if (target != source) {
            moves.push_back(std::make_pair(source, target));
        }
    }

    return moves;
}

MoveList
toMoveList(const MoveTextList& text)
{
    MoveList moves;
    for (const std::pair<std::string, std::string>& move : text) {
        moves.push_back(std::make_pair(PXR_NS::SdfPath(move.first), PXR_NS::SdfPath(move.second)));
    }

    return moves;
}

MoveTextList
toMoveText(const MoveList& moves)
{
    MoveTextList text;
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : moves) {
        text.push_back(std::make_pair(move.first.GetString(), move.second.GetString()));
    }

    return text;
}

// A parent prim the node authors, and how.
struct ParentSpec {
    PXR_NS::SdfPath path;
    PXR_NS::SdfSpecifier specifier = PXR_NS::SdfSpecifierDef;
    std::string typeName;
    PXR_NS::TfToken kind;
};

// How the parent knobs create a missing parent.
struct ParentOptions {
    bool create = true;
    bool onlyDefineMissing = true;
    std::string typeName;
    PXR_NS::SdfSpecifier specifier = PXR_NS::SdfSpecifierDef;
};

/**
 * @brief Appends to *parents, ancestors first, the specs that make parent, named label, and its
 * ancestors exist per options. False with *errorMessage set when parent is missing and options
 * do not create it.
 **/
bool
gatherParents(const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfPath& parent,
              const ParentOptions& options,
              const QString& label,
              std::vector<ParentSpec>* parents,
              std::string* errorMessage)
{
    if (parent.IsEmpty() || parent.IsAbsoluteRootPath()) {
        return true;
    }
    // A prim inside a payload that is not loaded is not on the stage at all, so a parent there
    // may well exist: it is neither created nor reported missing.
    bool unknown = false;
    if (!stage->GetPrimAtPath(parent)) {
        for (PXR_NS::SdfPath above = parent.GetParentPath(); !above.IsEmpty() && !above.IsAbsoluteRootPath(); above = above.GetParentPath()) {
            if (const PXR_NS::UsdPrim ancestor = stage->GetPrimAtPath(above)) {
                unknown = !ancestor.IsLoaded();
                break;
            }
        }
        if (!unknown && !options.create) {
            *errorMessage = EffectInstance::tr("%1 %2 does not exist; turn on Create Parents to create it.").arg(label, QString::fromStdString(parent.GetString())).toStdString();

            return false;
        }
    }
    if (!options.create || unknown) {
        return true;
    }
    std::vector<ParentSpec> chain;
    for (PXR_NS::SdfPath path = parent; !path.IsEmpty() && !path.IsAbsoluteRootPath(); path = path.GetParentPath()) {
        ParentSpec spec;
        spec.path = path;
        if (stage->GetPrimAtPath(path) && options.onlyDefineMissing) {
            spec.specifier = PXR_NS::SdfSpecifierOver;
        } else {
            spec.specifier = options.specifier;
            spec.typeName = options.typeName;
        }
        chain.insert(chain.begin(), spec);
    }
    parents->insert(parents->end(), chain.begin(), chain.end());

    return true;
}

bool
authorParents(const PXR_NS::SdfLayerRefPtr& layer,
              const std::vector<ParentSpec>& parents,
              std::string* error)
{
    for (const ParentSpec& parent : parents) {
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, parent.path);
        if (!spec) {
            *error = EffectInstance::tr("USD could not author the parent %1.").arg(QString::fromStdString(parent.path.GetString())).toStdString();

            return false;
        }
        spec->SetSpecifier(parent.specifier);
        if (!parent.typeName.empty()) {
            spec->SetTypeName(parent.typeName);
        }
        if (!parent.kind.IsEmpty()) {
            spec->SetKind(parent.kind);
        }
    }

    return true;
}

void
appendParents(const std::vector<ParentSpec>& parents,
              ContentHasher* h)
{
    h->appendU64(parents.size());
    for (const ParentSpec& parent : parents) {
        h->appendString(parent.path.GetString());
        h->appendI64((std::int64_t)parent.specifier);
        h->appendString(parent.typeName);
        h->appendString(parent.kind.GetString());
    }
}

void
appendRetargets(const std::vector<SceneMoveRetarget>& retargets,
                ContentHasher* h)
{
    h->appendU64(retargets.size());
    for (const SceneMoveRetarget& retarget : retargets) {
        h->appendString(retarget.property.GetString());
        h->appendBool(retarget.isConnection);
        h->appendBool(retarget.custom);
        h->appendI64((std::int64_t)retarget.variability);
        h->appendString(retarget.typeName.GetAsToken().GetString());
        h->appendU64(retarget.targets.size());
        for (const PXR_NS::SdfPath& target : retarget.targets) {
            h->appendString(target.GetString());
        }
    }
}

PXR_NS::TfToken
getParentKindToken(int kind)
{
    switch ((USDRestructure::ParentKindEnum)kind) {
    case USDRestructure::eParentKindAssembly:
        return PXR_NS::KindTokens->assembly;
    case USDRestructure::eParentKindGroup:
        return PXR_NS::KindTokens->group;
    case USDRestructure::eParentKindComponent:
        return PXR_NS::KindTokens->component;
    case USDRestructure::eParentKindSubcomponent:
        return PXR_NS::KindTokens->subcomponent;
    case USDRestructure::eParentKindAutomatic:
    case USDRestructure::eParentKindNone:
        break;
    }

    return PXR_NS::TfToken();
}

bool
isModel(const PXR_NS::UsdPrim& prim)
{
    PXR_NS::TfToken kind;

    return prim && PXR_NS::UsdModelAPI(prim).GetKind(&kind) && !kind.IsEmpty() && PXR_NS::KindRegistry::IsA(kind, PXR_NS::KindTokens->model);
}

// One copy Duplicate defines: the copy-th copy of source, at path.
struct DuplicateCopy {
    PXR_NS::SdfPath source;
    PXR_NS::SdfPath path;
    int copy = 0;
    // How many times the duplicate transform is composed for the copy; 0 leaves it untransformed.
    int power = 0;
    // The source's composed xformOpOrder, which the copy's own order continues after its duplicate op.
    PXR_NS::VtTokenArray sourceOps;
};

const PXR_NS::TfToken&
duplicateOpName()
{
    static const PXR_NS::TfToken name("xformOp:transform:duplicate");

    return name;
}

PXR_NS::GfMatrix4d
matrixPower(const PXR_NS::GfMatrix4d& matrix,
            int power)
{
    PXR_NS::GfMatrix4d result(1.);
    for (int i = 0; i < power; ++i) {
        result = result * matrix;
    }

    return result;
}

// Authors copy's xformOp:transform:duplicate as matrixAt(frame), a default or, when animated, a
// time sample at every sample frame, and an op order with it first so the source's ops, which the
// copy composes through its arc, apply before it. A reset of the xform stack stays first, since
// it only counts there.
template <typename MATRIX_AT>
bool
authorDuplicateTransform(const PXR_NS::SdfPrimSpecHandle& spec,
                         const DuplicateCopy& copy,
                         const SceneLayerEdit& edit,
                         bool animated,
                         const MATRIX_AT& matrixAt)
{
    const PXR_NS::SdfAttributeSpecHandle op = PXR_NS::SdfAttributeSpec::New(spec, duplicateOpName().GetString(), PXR_NS::SdfValueTypeNames->Matrix4d, PXR_NS::SdfVariabilityVarying, false);
    if (!op) {
        return false;
    }
    if (animated) {
        for (double frame : SceneNodeAuthoring::getSampleFrames(edit)) {
            edit.layer->SetTimeSample(op->GetPath(), SceneNodeAuthoring::frameToTimeCode(edit, frame).GetValue(), matrixAt(frame));
        }
    } else if (!op->SetDefaultValue(PXR_NS::VtValue(matrixAt(edit.firstFrame)))) {
        return false;
    }

    PXR_NS::VtTokenArray order;
    std::size_t next = 0;
    if (!copy.sourceOps.empty() && (copy.sourceOps[0] == PXR_NS::UsdGeomXformOpTypes->resetXformStack)) {
        next = 1;
    }
    for (std::size_t i = 0; i < next; ++i) {
        order.push_back(copy.sourceOps[i]);
    }
    order.push_back(duplicateOpName());
    for (std::size_t i = next; i < copy.sourceOps.size(); ++i) {
        order.push_back(copy.sourceOps[i]);
    }
    const PXR_NS::SdfAttributeSpecHandle orderSpec = PXR_NS::SdfAttributeSpec::New(spec, PXR_NS::UsdGeomTokens->xformOpOrder.GetString(), PXR_NS::SdfValueTypeNames->TokenArray, PXR_NS::SdfVariabilityUniform, false);

    return orderSpec && orderSpec->SetDefaultValue(PXR_NS::VtValue(order));
}

bool
authorVisibility(const PXR_NS::SdfPrimSpecHandle& spec,
                 const PXR_NS::TfToken& value)
{
    PXR_NS::SdfAttributeSpecHandle attribute = spec->GetAttributeAtPath(spec->GetPath().AppendProperty(PXR_NS::UsdGeomTokens->visibility));
    if (!attribute) {
        attribute = PXR_NS::SdfAttributeSpec::New(spec, PXR_NS::UsdGeomTokens->visibility.GetString(), PXR_NS::SdfValueTypeNames->Token, PXR_NS::SdfVariabilityVarying, false);
    }

    return attribute && attribute->SetDefaultValue(PXR_NS::VtValue(value));
}

std::string
getParentTypeName(int type)
{
    switch ((USDRestructure::ParentTypeEnum)type) {
    case USDRestructure::eParentTypeXform:
        return "Xform";
    case USDRestructure::eParentTypeScope:
        return "Scope";
    case USDRestructure::eParentTypeNone:
        break;
    }

    return std::string();
}

void
appendMoves(const MoveList& moves,
            ContentHasher* h)
{
    h->appendU64(moves.size());
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : moves) {
        h->appendString(move.first.GetString());
        h->appendString(move.second.GetString());
    }
}

// What Duplicate records about its copies, apart from the copies themselves.
struct DuplicateRecord {
    // The customData key; empty records nothing.
    std::string customDataName;
    std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::VtStringArray>> customData;
    // Empty authors no collection.
    PXR_NS::SdfPath collectionPrim;
    std::vector<SceneNodeAuthoring::SceneCollectionSpec> collections;
};

// The collections Duplicate authors, merged by name, each path in one at most once.
class CollectionSet {
public:
    void include(const std::string& name,
                 const PXR_NS::TfToken& expansionRule,
                 const PXR_NS::SdfPath& path)
    {
        Entry& entry = get(name, expansionRule);
        if (entry.included.insert(path).second) {
            entry.spec.includes.push_back(path);
        }
    }

    void exclude(const std::string& name,
                 const PXR_NS::TfToken& expansionRule,
                 const PXR_NS::SdfPath& path)
    {
        Entry& entry = get(name, expansionRule);
        if (entry.excluded.insert(path).second) {
            entry.spec.excludes.push_back(path);
        }
    }

    void includeRoot(const std::string& name,
                     const PXR_NS::TfToken& expansionRule)
    {
        Entry& entry = get(name, expansionRule);
        entry.spec.includeRoot = true;
        entry.spec.writeIncludeRoot = true;
    }

    // An empty collection called name, unless there is one.
    void ensure(const std::string& name)
    {
        get(name, PXR_NS::TfToken());
    }

    std::vector<SceneNodeAuthoring::SceneCollectionSpec> specs() const
    {
        std::vector<SceneNodeAuthoring::SceneCollectionSpec> result;
        for (const Entry& entry : _entries) {
            result.push_back(entry.spec);
        }

        return result;
    }

private:
    struct Entry {
        SceneNodeAuthoring::SceneCollectionSpec spec;
        std::set<PXR_NS::SdfPath> included;
        std::set<PXR_NS::SdfPath> excluded;
    };

    Entry& get(const std::string& name,
               const PXR_NS::TfToken& expansionRule)
    {
        for (Entry& entry : _entries) {
            if (entry.spec.name == name) {
                return entry;
            }
        }
        Entry entry;
        entry.spec.name = name;
        entry.spec.expansionRule = expansionRule;
        entry.spec.writeIncludeRoot = false;
        _entries.push_back(entry);

        return _entries.back();
    }

    std::vector<Entry> _entries;
};

// Whether name fits any of the space separated patterns; none fits when there are none.
bool
matchesAnyName(const std::string& patterns,
               const std::string& name)
{
    std::size_t begin = 0;
    while (begin < patterns.size()) {
        const std::size_t end = std::min(patterns.find_first_of(" \t\n", begin), patterns.size());
        if ((end > begin) && matchesOldName(patterns.substr(begin, end - begin), name)) {
            return true;
        }
        begin = end + 1;
    }

    return false;
}

PXR_NS::SdfPath
rewritePrefix(const PXR_NS::SdfPath& path,
              const PXR_NS::SdfPath& from,
              const PXR_NS::SdfPath& to)
{
    return path.HasPrefix(from) ? path.ReplacePrefix(from, to) : path;
}

/**
 * @brief Adds to *collections each collection named by patterns that sits on a source or a prim
 * under it, its targets under the source rewritten to each of the source's copies (copiesOf) and
 * the others kept, and its originals as well when keepSource. Relationship-mode collections only:
 * an expression cannot be rewritten, so those are named in *skipped.
 **/
void
promoteCollections(const PXR_NS::UsdStageRefPtr& stage,
                   const std::vector<PXR_NS::SdfPath>& sources,
                   const std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>>& copiesOf,
                   const std::string& patterns,
                   bool keepSource,
                   CollectionSet* collections,
                   std::set<std::string>* skipped)
{
    static const std::vector<PXR_NS::SdfPath> noCopies;

    for (const PXR_NS::SdfPath& source : sources) {
        const std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>>::const_iterator found = copiesOf.find(source);
        const std::vector<PXR_NS::SdfPath>& copies = (found == copiesOf.end()) ? noCopies : found->second;
        const PXR_NS::UsdPrim root = stage->GetPrimAtPath(source);
        if (!root) {
            continue;
        }
        for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(root, PXR_NS::UsdPrimAllPrimsPredicate)) {
            for (const PXR_NS::UsdCollectionAPI& collection : PXR_NS::UsdCollectionAPI::GetAllCollections(prim)) {
                const std::string name = collection.GetName().GetString();
                if (!matchesAnyName(patterns, name)) {
                    continue;
                }
                PXR_NS::TfToken mode;
                if (collection.GetModeAttr().Get(&mode) && (mode == PXR_NS::UsdTokens->expression)) {
                    skipped->insert(collection.GetCollectionPath().GetString());
                    continue;
                }
                PXR_NS::TfToken rule;
                collection.GetExpansionRuleAttr().Get(&rule);
                bool includeRoot = false;
                collection.GetIncludeRootAttr().Get(&includeRoot);
                PXR_NS::SdfPathVector includes;
                PXR_NS::SdfPathVector excludes;
                collection.GetIncludesRel().GetTargets(&includes);
                collection.GetExcludesRel().GetTargets(&excludes);
                if (includeRoot) {
                    collections->includeRoot(name, rule);
                }
                for (const PXR_NS::SdfPath& copy : copies) {
                    for (const PXR_NS::SdfPath& path : includes) {
                        collections->include(name, rule, rewritePrefix(path, source, copy));
                    }
                    for (const PXR_NS::SdfPath& path : excludes) {
                        collections->exclude(name, rule, rewritePrefix(path, source, copy));
                    }
                }
                if (keepSource) {
                    for (const PXR_NS::SdfPath& path : includes) {
                        collections->include(name, rule, path);
                    }
                    for (const PXR_NS::SdfPath& path : excludes) {
                        collections->exclude(name, rule, path);
                    }
                }
            }
        }
    }
}

bool
authorDuplicateRecord(const SceneLayerEdit& edit,
                      const DuplicateRecord& record,
                      std::string* error)
{
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::VtStringArray>& entry : record.customData) {
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, entry.first);
        if (!spec) {
            *error = EffectInstance::tr("USD could not author the source %1.").arg(QString::fromStdString(entry.first.GetString())).toStdString();

            return false;
        }
        spec->SetCustomData(record.customDataName, PXR_NS::VtValue(entry.second));
    }
    if (record.collectionPrim.IsEmpty()) {
        return true;
    }
    const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
    if (!stage) {
        if (error->empty()) {
            *error = EffectInstance::tr("USD could not open the node's layer.").toStdString();
        }

        return false;
    }
    const PXR_NS::UsdPrim prim = stage->OverridePrim(record.collectionPrim);
    for (const SceneNodeAuthoring::SceneCollectionSpec& spec : record.collections) {
        if (!SceneNodeAuthoring::authorCollection(prim, spec, error)) {
            return false;
        }
    }

    return true;
}

void
appendRecord(const DuplicateRecord& record,
             ContentHasher* h)
{
    h->appendString(record.customDataName);
    h->appendU64(record.customData.size());
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::VtStringArray>& entry : record.customData) {
        h->appendString(entry.first.GetString());
        h->appendU64(entry.second.size());
        for (const std::string& path : entry.second) {
            h->appendString(path);
        }
    }
    h->appendString(record.collectionPrim.GetString());
    h->appendU64(record.collections.size());
    for (const SceneNodeAuthoring::SceneCollectionSpec& spec : record.collections) {
        h->appendString(spec.name);
        h->appendString(spec.expansionRule.GetString());
        h->appendBool(spec.includeRoot);
        h->appendBool(spec.writeIncludeRoot);
        h->appendBool(spec.writeMode);
        h->appendU64(spec.includes.size());
        for (const PXR_NS::SdfPath& path : spec.includes) {
            h->appendString(path.GetString());
        }
        h->appendU64(spec.excludes.size());
        for (const PXR_NS::SdfPath& path : spec.excludes) {
            h->appendString(path.GetString());
        }
    }
}
} // anonymous namespace

bool
matchesOldName(const std::string& oldPattern,
               const std::string& name)
{
    std::vector<std::string> captures;

    return PrimSelector::isBlank(oldPattern) || matchGlob(oldPattern, 0, name, 0, &captures);
}

std::string
computeRenamedName(const std::string& oldPattern,
                   const std::string& newPattern,
                   const std::string& name,
                   int index)
{
    std::vector<std::string> captures;
    if (PrimSelector::isBlank(oldPattern)) {
        captures.push_back(name);
    } else if (!matchGlob(oldPattern, 0, name, 0, &captures)) {
        return std::string();
    }
    const std::vector<std::pair<std::string, std::string>> tokens = {
        { "@name", name },
        { "@index", std::to_string(index) },
    };

    return substituteTokens(newPattern, tokens, captures);
}

std::string
computeDuplicateName(const std::string& pattern,
                     int copy,
                     int numCopy,
                     int src,
                     int numSrc,
                     const std::string& srcName,
                     const std::string& srcPath)
{
    const std::vector<std::pair<std::string, std::string>> tokens = {
        { "@copy", std::to_string(copy) },
        { "@numcopy", std::to_string(numCopy) },
        { "@src", std::to_string(src) },
        { "@numsrc", std::to_string(numSrc) },
        { "@srcname", srcName },
        { "@srcpath", srcPath },
    };

    return substituteTokens(pattern, tokens, std::vector<std::string>());
}

struct USDRestructure::MoveMemo {
    struct Entry {
        U64 context = 0;
        std::string pattern;
        std::string newParent;
        MoveTextList moves;
    };

    mutable std::mutex mutex;
    // Most recently stored first, at most kMoveMemoSlots.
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
        if (entries.size() > kMoveMemoSlots) {
            entries.pop_back();
        }
    }

    bool find(U64 context,
              const std::string& pattern,
              const std::string& newParent,
              MoveTextList* moves) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        const Entry* fallback = nullptr;
        for (const Entry& entry : entries) {
            if ((entry.pattern != pattern) || (entry.newParent != newParent)) {
                continue;
            }
            if (entry.context == context) {
                *moves = entry.moves;

                return true;
            }
            if (!fallback) {
                fallback = &entry;
            }
        }
        if (fallback) {
            *moves = fallback->moves;
        }

        return fallback != nullptr;
    }
};

struct USDRestructure::DuplicateInputs {
    ScenePayload upstream;
    PXR_NS::UsdStageRefPtr stage;
    // The outermost matches, in stage order.
    std::vector<PXR_NS::SdfPath> sources;
    // Empty unless Separate Destination is on.
    PXR_NS::SdfPath destination;
    int sourceMode = (int)eSourceModeDeactivate;
    ParentOptions parents;
    QStringList warnings;
};

struct USDRestructure::RemoveArcsInputs {
    ScenePayload upstream;
    PXR_NS::UsdStageRefPtr stage;
    // Every match, nested ones included: each prim's own arcs are its own.
    std::vector<PXR_NS::SdfPath> matches;
    bool references = false;
    bool payloads = false;
    bool inherits = false;
    bool specializes = false;
    QStringList warnings;
};

USDRestructure::USDRestructure(NodePtr node)
    : NativeEffectBase(node)
    , _moveMemo(new MoveMemo)
{
}

USDRestructure::~USDRestructure()
{
}

const NodeSpec*
USDRestructure::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDRestructure::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPattern.create(this, page, kUSDRestructureParamPrimPattern, tr("Prim Pattern"),
                        tr("The prims to restructure. A match under another match moves with it and is not moved again."));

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
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("reparent", tr("Reparent").toStdString(),
                                       tr("Moves each match, with everything under it, under New Parent.").toStdString()));
        options.push_back(ChoiceOption("rename", tr("Rename").toStdString(), tr("Renames each match.").toStdString()));
        options.push_back(ChoiceOption("duplicate", tr("Duplicate").toStdString(), tr("Makes copies of each match.").toStdString()));
        options.push_back(ChoiceOption("removeArcs", tr("Remove Arcs").toStdString(),
                                       tr("Removes composition arcs from each match.").toStdString()));
        _operation = addChoice(tr("Operation"), kUSDRestructureParamOperation, tr("What the node does to the prims Prim Pattern matches."),
                               options, (int)eOperationReparent);
    }

    const auto addName = [this, &page](const QString& label,
                                       const char* name,
                                       const char* defaultValue,
                                       const QString& toolTip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    _oldName = addName(tr("Old Name"), kUSDRestructureParamOldName, "*",
                       tr("The names to rename, where each * stands for any run of characters (possibly none). A match "
                          "whose name does not fit is left alone. For example char_*_left."));
    _newName = addName(tr("New Name"), kUSDRestructureParamNewName, "@name",
                       tr("The new name. @name is the prim's current name, and @index its position among the matches in "
                          "stage order, counting from 0. The first * is replaced by the text the first * of Old Name "
                          "matched, the second by the second, and so on: with Old Name char_*_left, char_*_right renames "
                          "char_bob_left to char_bob_right."));

    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("deactivate", tr("Deactivate").toStdString(),
                                       tr("Deactivates the matches, so that only the copies show, each changed on its own.").toStdString()));
        options.push_back(ChoiceOption("hide", tr("Hide").toStdString(),
                                       tr("Makes the matches invisible and the copies visible. A match stays editable, and its "
                                          "edits show in every copy.")
                                           .toStdString()));
        options.push_back(ChoiceOption("firstDuplicate", tr("First Duplicate").toStdString(),
                                       tr("Leaves each match as it is and counts it as copy 0, so Total Number less one copies are "
                                          "made, numbered from 1. Edits to the match show in every copy.")
                                           .toStdString()));
        options.push_back(ChoiceOption("classes", tr("Classes").toStdString(),
                                       tr("Makes the matches classes, which are abstract and not drawn or rendered, so the copies "
                                          "derive from them. Best with Reference Type Inherits.")
                                           .toStdString()));
        options.push_back(ChoiceOption("deactivated", tr("Deactivated").toStdString(),
                                       tr("For matches that are inactive already: they are left as they are, and the copies are "
                                          "made active.")
                                           .toStdString()));
        options.push_back(ChoiceOption("hidden", tr("Hidden").toStdString(),
                                       tr("For matches that are invisible already: they are left as they are, and the copies are "
                                          "made visible.")
                                           .toStdString()));
        _sourceMode = addChoice(tr("Source Mode"), kUSDRestructureParamSourceMode,
                                tr("What happens to the matches, and whether they count as copies. With Deactivated the "
                                   "pattern matches inactive prims too, and with Classes class prims too."),
                                options, (int)eSourceModeDeactivate);
    }
    {
        KnobIntPtr totalNumber = createKnob<KnobInt>(tr("Total Number"));
        totalNumber->setName(kUSDRestructureParamTotalNumber);
        totalNumber->setHintToolTip(tr("How many copies of each match there are afterwards. With Source Mode First Duplicate "
                                       "the match is one of them."));
        totalNumber->setDefaultValue(1);
        totalNumber->setMinimum(0);
        totalNumber->setDisplayMinimum(0);
        totalNumber->setDisplayMaximum(20);
        totalNumber->setAnimationEnabled(false);
        page->addKnob(totalNumber);
        _totalNumber = totalNumber;
    }
    _duplicateName = addName(tr("Duplicate Name"), kUSDRestructureParamDuplicateName, "@srcname_@copy",
                             tr("The name of each copy, which must be unique among its siblings. @copy is the copy's "
                                "number, counting from 0, and @numcopy is Total Number. @src is the match's position "
                                "among the matches in stage order, counting from 0, and @numsrc the number of matches. "
                                "@srcname is the match's name and @srcpath its path."));
    _separateDestination = addBool(tr("Separate Destination"), kUSDRestructureParamSeparateDestination, false,
                                   tr("Puts the copies under Destination instead of beside their match."));
    {
        KnobStringPtr destination = createKnob<KnobString>(tr("Destination"));
        destination->setName(kUSDRestructureParamDestination);
        destination->setPrimPathHint(KnobString::ePrimPathHintPath);
        destination->setHintToolTip(tr("With Separate Destination, the prim the copies are made under; / makes them root "
                                       "prims. Create Parents creates it when it is missing. Left blank, the scene passes "
                                       "through unchanged. It cannot be at or under a match."));
        destination->setAnimationEnabled(false);
        page->addKnob(destination);
        _destination = destination;
    }

    KnobStringPtr newParent = createKnob<KnobString>(tr("New Parent"));
    newParent->setName(kUSDRestructureParamNewParent);
    newParent->setPrimPathHint(KnobString::ePrimPathHintPath);
    newParent->setHintToolTip(tr("The prim the matches move under, keeping their names; / makes them root prims. Left "
                                 "blank, the scene passes through unchanged. It cannot be at or under a match."));
    newParent->setAnimationEnabled(false);
    page->addKnob(newParent);
    _newParent = newParent;

    _createParents = addBool(tr("Create Parents"), kUSDRestructureParamCreateParents, true,
                             tr("Creates New Parent, or Destination, and its missing ancestors as Parent Type prims with "
                                "Parent Specifier. Off, a missing New Parent or Destination is an error."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("Xform", "Xform", ""));
        options.push_back(ChoiceOption("Scope", "Scope", ""));
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("Typeless prims.").toStdString()));
        _parentType = addChoice(tr("Parent Type"), kUSDRestructureParamParentType,
                                tr("The schema type of the parent prims Create Parents authors."), options, (int)eParentTypeXform);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("define", tr("Define").toStdString(), tr("Defines the parents, so they and the moved prims are on the stage.").toStdString()));
        options.push_back(ChoiceOption("over", tr("Over").toStdString(),
                                       tr("Authors the parents as overrides only: unless a stronger or later layer defines them, "
                                          "they and the prims moved under them are not drawn or rendered.")
                                           .toStdString()));
        _parentSpecifier = addChoice(tr("Parent Specifier"), kUSDRestructureParamParentSpecifier,
                                     tr("The specifier Create Parents authors the parent prims with."), options, (int)eParentSpecifierDefine);
    }
    _onlyDefineMissing = addBool(tr("Only Define Missing"), kUSDRestructureParamOnlyDefineMissing, true,
                                 tr("Authors only an override on New Parent or Destination and its ancestors where they exist, keeping their "
                                    "type and specifier. Off, Create Parents authors Parent Type and Parent Specifier on them "
                                    "too."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("automatic", tr("Automatic").toStdString(),
                                       tr("assembly when every match copied under the parent is a model (its kind is component, "
                                          "group or assembly), else group. A parent that has a kind already keeps it.")
                                           .toStdString()));
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("Authors no kind.").toStdString()));
        options.push_back(ChoiceOption("assembly", "assembly", ""));
        options.push_back(ChoiceOption("group", "group", ""));
        options.push_back(ChoiceOption("component", "component", ""));
        options.push_back(ChoiceOption("subcomponent", "subcomponent", ""));
        _parentKind = addChoice(tr("Parent Kind"), kUSDRestructureParamParentKind,
                                tr("The model kind authored on the prim the copies are made under: Destination, or the "
                                   "match's parent. Nothing is authored on the pseudo-root."),
                                options, (int)eParentKindAutomatic);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("reference", tr("Reference").toStdString(),
                                       tr("Each copy internally references its match.").toStdString()));
        options.push_back(ChoiceOption("inherits", tr("Inherits").toStdString(),
                                       tr("Each copy inherits from its match, so that the match's opinions, even ones authored "
                                          "after this node, apply to every copy.")
                                           .toStdString()));
        options.push_back(ChoiceOption("specializes", tr("Specializes").toStdString(),
                                       tr("Each copy specializes its match: the match's opinions are the weakest, so anything "
                                          "else authored on a copy wins.")
                                           .toStdString()));
        _referenceType = addChoice(tr("Reference Type"), kUSDRestructureParamReferenceType,
                                   tr("The composition arc from each copy to its match."), options, (int)eReferenceTypeReference);
    }
    _instanceable = addBool(tr("Instanceable"), kUSDRestructureParamInstanceable, false,
                            tr("Makes each copy instanceable, so that the copies of a match share one prototype. A copy's "
                               "own properties can still change, but not the prims under it."));
    _transform.create(this, page);
    {
        KnobDoublePtr pivot = createKnob<KnobDouble>(tr("Pivot"), 3);
        pivot->setName(kUSDRestructureParamPivot);
        pivot->setHintToolTip(tr("The point the rotation and scale are about, in the space the transform applies in: the "
                                 "parent's space, after the match's own ops."));
        for (int d = 0; d < 3; ++d) {
            pivot->setDefaultValue(0., d);
        }
        page->addKnob(pivot);
        _pivot = pivot;
    }
    _cumulative = addBool(tr("Cumulative"), kUSDRestructureParamCumulative, true,
                          tr("Applies the transform once more to each copy than to the one before it, so the copies "
                             "step along. Off, every copy gets the transform once. With Source Mode First Duplicate "
                             "the match is not transformed, and the first copy made gets it once."));
    _recordCustomData = addBool(tr("Record Custom Data"), kUSDRestructureParamRecordCustomData, false,
                                tr("Gives each match that has copies a string array of its copies' paths in its customData, "
                                   "under Custom Data Name."));
    _customDataName = addName(tr("Custom Data Name"), kUSDRestructureParamCustomDataName, "duplicates",
                              tr("The customData key the copies' paths are recorded under. A name with colons nests."));
    {
        KnobStringPtr collectionPrim = createKnob<KnobString>(tr("Collection Prim"));
        collectionPrim->setName(kUSDRestructureParamCollectionPrim);
        collectionPrim->setPrimPathHint(KnobString::ePrimPathHintPath);
        collectionPrim->setHintToolTip(tr("The prim that holds the collection of the copies, and the promoted collections. "
                                          "Create Parents creates it when it is missing. Left blank, no collection is authored."));
        collectionPrim->setAnimationEnabled(false);
        page->addKnob(collectionPrim);
        _collectionPrim = collectionPrim;
    }
    _collectionName = addName(tr("Collection Name"), kUSDRestructureParamCollectionName, "duplicates",
                              tr("The name of the collection on Collection Prim that includes every copy."));
    _promoteCollections = addName(tr("Promote Collections"), kUSDRestructureParamPromoteCollections, "",
                                  tr("Space separated patterns for the names of collections to copy onto Collection Prim, where "
                                     "each * stands for any run of characters. The collections are the ones on the matches and "
                                     "the prims under them. What they include and exclude under a match is rewritten to each "
                                     "copy, and collections of one name are merged. Left blank, none is promoted."));
    _promoteSourceCollections = addBool(tr("Promote Source Collections"), kUSDRestructureParamPromoteSourceCollections, false,
                                        tr("Keeps the original paths in the promoted collections, besides the copies' paths."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("auto", tr("Auto").toStdString(),
                                       tr("Relocates a move where that is valid, and references it otherwise, silently.").toStdString()));
        options.push_back(ChoiceOption("relocate", tr("Relocate").toStdString(),
                                       tr("Authors each move as a USD relocate. A prim that cannot be relocated is not moved, "
                                          "and Invalid Relocate says what is reported.")
                                           .toStdString()));
        options.push_back(ChoiceOption("reference", tr("Reference").toStdString(),
                                       tr("Defines each prim at its new path with an internal reference to its old path, which "
                                          "is deactivated.")
                                           .toStdString()));
        _method = addChoice(tr("Method"), kUSDRestructureParamMethod,
                            tr("How a move is authored. A relocate moves the prim itself, and needs the prim to come only "
                               "through a reference or payload: it is not a root prim, the scene's own layers hold no "
                               "opinion on it, and it is not inside an instance. Content a USDRead sublayers is in the "
                               "scene's own layers, so it is always referenced."),
                            options, (int)eMethodAuto);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("nothing", tr("Do Nothing").toStdString(), tr("Reports nothing.").toStdString()));
        options.push_back(ChoiceOption("message", tr("Message").toStdString(), tr("Shows a node message naming the prims.").toStdString()));
        options.push_back(ChoiceOption("warning", tr("Warning").toStdString(), tr("Shows a node warning naming the prims.").toStdString()));
        options.push_back(ChoiceOption("error", tr("Error").toStdString(), tr("Fails the node with an error naming the prims.").toStdString()));
        _invalidRelocate = addChoice(tr("Invalid Relocate"), kUSDRestructureParamInvalidRelocate,
                                     tr("With Method Relocate, what is reported when a match cannot be relocated. The other "
                                        "matches still move."),
                                     options, (int)eInvalidRelocateWarning);
    }
    _removeReferences = addBool(tr("Remove References"), kUSDRestructureParamRemoveReferences, true,
                                tr("Clears the references authored on each match."));
    _removePayloads = addBool(tr("Remove Payloads"), kUSDRestructureParamRemovePayloads, false,
                              tr("Clears the payloads authored on each match, loaded or not. A payload that is not loaded stays unloaded."));
    _removeInherits = addBool(tr("Remove Inherits"), kUSDRestructureParamRemoveInherits, false,
                              tr("Clears the inherits authored on each match."));
    _removeSpecializes = addBool(tr("Remove Specializes"), kUSDRestructureParamRemoveSpecializes, false,
                                 tr("Clears the specializes authored on each match."));
    refreshKnobVisibility();
} // USDRestructure::initializeKnobs

void
USDRestructure::refreshKnobVisibility()
{
    KnobChoicePtr operationKnob = _operation.lock();
    const int operation = operationKnob ? operationKnob->getValue() : (int)eOperationReparent;
    const bool reparent = operation == (int)eOperationReparent;
    const bool rename = operation == (int)eOperationRename;
    const bool duplicate = operation == (int)eOperationDuplicate;
    const bool moves = reparent || rename;
    const bool removeArcs = operation == (int)eOperationRemoveArcs;
    KnobBoolPtr createParentsKnob = _createParents.lock();
    const bool createParents = createParentsKnob && createParentsKnob->getValue();
    KnobBoolPtr separateKnob = _separateDestination.lock();
    const bool separate = separateKnob && separateKnob->getValue();
    KnobBoolPtr recordKnob = _recordCustomData.lock();
    KnobStringPtr collectionPrimKnob = _collectionPrim.lock();
    const bool record = recordKnob && recordKnob->getValue();
    const bool collects = collectionPrimKnob && !PrimSelector::isBlank(collectionPrimKnob->getValue());
    const bool makesParents = reparent || (duplicate && (separate || collects));
    KnobChoicePtr methodKnob = _method.lock();
    const bool relocate = methodKnob && (methodKnob->getValue() == (int)eMethodRelocate);

    const std::pair<KnobIPtr, bool> visibility[] = {
        { _oldName.lock(), rename },
        { _newName.lock(), rename },
        { _newParent.lock(), reparent },
        { _sourceMode.lock(), duplicate },
        { _totalNumber.lock(), duplicate },
        { _duplicateName.lock(), duplicate },
        { separateKnob, duplicate },
        { _destination.lock(), duplicate },
        { _parentKind.lock(), duplicate },
        { _referenceType.lock(), duplicate },
        { _instanceable.lock(), duplicate },
        { _pivot.lock(), duplicate },
        { _cumulative.lock(), duplicate },
        { _recordCustomData.lock(), duplicate },
        { _customDataName.lock(), duplicate },
        { _collectionPrim.lock(), duplicate },
        { _collectionName.lock(), duplicate },
        { _promoteCollections.lock(), duplicate },
        { _promoteSourceCollections.lock(), duplicate },
        { createParentsKnob, reparent || duplicate },
        { _parentType.lock(), reparent || duplicate },
        { _parentSpecifier.lock(), reparent || duplicate },
        { _onlyDefineMissing.lock(), reparent || duplicate },
        { methodKnob, moves },
        { _invalidRelocate.lock(), moves },
        { _removeReferences.lock(), removeArcs },
        { _removePayloads.lock(), removeArcs },
        { _removeInherits.lock(), removeArcs },
        { _removeSpecializes.lock(), removeArcs },
    };
    for (const std::pair<KnobIPtr, bool>& entry : visibility) {
        if (entry.first) {
            entry.first->setSecret(!entry.second);
        }
    }
    _transform.setSecret(!duplicate);
    const std::pair<KnobIPtr, bool> enabled[] = {
        { _destination.lock(), separate },
        { _customDataName.lock(), record },
        { _collectionName.lock(), collects },
        { _promoteCollections.lock(), collects },
        { _promoteSourceCollections.lock(), collects },
        { createParentsKnob, makesParents },
        { _parentType.lock(), makesParents && createParents },
        { _parentSpecifier.lock(), makesParents && createParents },
        { _onlyDefineMissing.lock(), makesParents && createParents },
        { _invalidRelocate.lock(), relocate },
    };
    for (const std::pair<KnobIPtr, bool>& entry : enabled) {
        if (entry.first) {
            entry.first->setAllDimensionsEnabled(entry.second);
        }
    }
} // USDRestructure::refreshKnobVisibility

void
USDRestructure::onKnobsLoaded()
{
    refreshKnobVisibility();
}

bool
USDRestructure::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobIPtr watched[] = { _operation.lock(), _createParents.lock(), _method.lock(), _separateDestination.lock(), _recordCustomData.lock(), _collectionPrim.lock() };

    for (const KnobIPtr& knob : watched) {
        if (knob && (k == knob.get())) {
            refreshKnobVisibility();

            return true;
        }
    }

    return false;
}

std::string
USDRestructure::getDefinedPrimPath() const
{
    return std::string();
}

bool
USDRestructure::getMoves(double time,
                         ViewIdx view,
                         U64 context,
                         MoveTextList* moves) const
{
    moves->clear();
    KnobChoicePtr operation = _operation.lock();
    KnobStringPtr newParentKnob = _newParent.lock();
    KnobStringPtr oldNameKnob = _oldName.lock();
    KnobStringPtr newNameKnob = _newName.lock();
    if (!operation || !newParentKnob || !oldNameKnob || !newNameKnob) {
        return false;
    }
    const int operationValue = operation->getValueAtTime(time, 0, view);
    const std::string pattern = _primPattern.getExpression();
    if (operationValue == (int)eOperationRename) {
        return !PrimSelector::isBlank(pattern) && _moveMemo->find(context, pattern, renameMemoKey(oldNameKnob->getValueAtTime(time, 0, view), newNameKnob->getValueAtTime(time, 0, view)), moves) && !moves->empty();
    }
    if (operationValue != (int)eOperationReparent) {
        return false;
    }
    const std::string newParentText = newParentKnob->getValueAtTime(time, 0, view);
    PXR_NS::SdfPath newParent;
    std::string error;
    if (PrimSelector::isBlank(pattern) || !parseNewParent(newParentText, tr("New Parent"), &newParent, &error) || newParent.IsEmpty()) {
        return false;
    }
    PrimSelector::Reach reach;
    if (!PrimSelector::getReach(pattern, &reach, &error)) {
        return false;
    }
    // Once rendered, the memo holds the moves actually authored, which leave out literals with no
    // prim, collisions and refused relocates.
    if (_moveMemo->find(context, pattern, newParentText, moves)) {
        return !moves->empty();
    }
    if (reach.literalOnly) {
        std::vector<PXR_NS::SdfPath> sources;
        for (const std::string& literal : reach.literals) {
            if (PXR_NS::SdfPath::IsValidPathString(literal)) {
                const PXR_NS::SdfPath path(literal);
                if (path.IsAbsolutePath() && path.IsPrimPath() && !newParent.HasPrefix(path)) {
                    sources.push_back(path);
                }
            }
        }
        *moves = toMoveText(reparentMoves(outermost(sources), newParent));

        return !moves->empty();
    }

    return false;
}

std::string
USDRestructure::mapToInputPath(int inputNb,
                               const std::string& outputPath) const
{
    if ((inputNb != 0) || !PXR_NS::SdfPath::IsValidPathString(outputPath)) {
        return std::string();
    }
    const PXR_NS::SdfPath path(outputPath);
    if (!path.IsAbsolutePath()) {
        return std::string();
    }
    MoveTextList moves;
    if (!getMoves(getCurrentTime(), ViewIdx(0), SceneEvaluationContext::current().id, &moves)) {
        return outputPath;
    }
    const PXR_NS::SdfPath input = SceneOps::mapMovedPathToInput(toMoveList(moves), path);

    return input.IsEmpty() ? std::string() : input.GetString();
}

SceneEvaluationContext
USDRestructure::getSceneInputContext(int inputNb,
                                     const SceneEvaluationContext& ctx,
                                     double time,
                                     ViewIdx view) const
{
    MoveTextList moves;
    if ((inputNb != 0) || !getMoves(time, view, ctx.id, &moves)) {
        return ctx;
    }

    return SceneEvaluationContext(ctx.id, SceneOps::mapMovesLoadSet(ctx.loadSet, toMoveList(moves)));
}

void
USDRestructure::mapSceneInputReach(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const std::vector<std::string>& in,
                                   std::vector<std::string>* out) const
{
    MoveTextList moves;
    if ((inputNb != 0) || !getMoves(time, view, SceneEvaluationContext::current().id, &moves)) {
        *out = in;

        return;
    }
    SceneOps::mapMovesReach(toMoveList(moves), in, out);
}

StatusEnum
USDRestructure::renderScene(const SceneRenderActionArgs& args,
                            ScenePayload* outputScene,
                            std::string* errorMessage)
{
    const auto choiceValue = [](const KnobChoiceWPtr& weak,
                                int defaultValue) {
        KnobChoicePtr knob = weak.lock();

        return knob ? knob->getValue() : defaultValue;
    };
    const auto boolValue = [](const KnobBoolWPtr& weak) {
        KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };

    const int operation = choiceValue(_operation, (int)eOperationReparent);
    const bool rename = operation == (int)eOperationRename;
    const bool duplicate = operation == (int)eOperationDuplicate;
    const bool reparent = operation == (int)eOperationReparent;
    const bool removeArcs = operation == (int)eOperationRemoveArcs;
    const std::string pattern = _primPattern.getExpression();
    KnobStringPtr newParentKnob = _newParent.lock();
    const std::string newParentText = newParentKnob ? newParentKnob->getValue() : std::string();
    KnobStringPtr oldNameKnob = _oldName.lock();
    KnobStringPtr newNameKnob = _newName.lock();
    const std::string oldName = oldNameKnob ? oldNameKnob->getValue() : std::string();
    const std::string newName = newNameKnob ? newNameKnob->getValue() : std::string();
    const auto rememberMoves = [&](const MoveList& authored) {
        MoveMemo::Entry entry;
        entry.context = args.context.id;
        entry.pattern = pattern;
        entry.newParent = rename ? renameMemoKey(oldName, newName) : newParentText;
        entry.moves = toMoveText(authored);
        _moveMemo->store(entry);
    };
    // A pass-through or a failure moves nothing, so the mapping must stop following older moves.
    const auto passThrough = [&]() {
        rememberMoves(MoveList());
    };
    const auto fail = [this, errorMessage, &passThrough]() {
        passThrough();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    };

    const bool blank = PrimSelector::isBlank(pattern);
    if (!blank && !PrimSelector::validate(pattern, errorMessage)) {
        return fail();
    }
    PXR_NS::SdfPath newParent;
    if (reparent && !parseNewParent(newParentText, tr("New Parent"), &newParent, errorMessage)) {
        return fail();
    }
    const bool separateDestination = duplicate && boolValue(_separateDestination);
    PXR_NS::SdfPath destination;
    if (separateDestination) {
        KnobStringPtr destinationKnob = _destination.lock();
        if (!parseNewParent(destinationKnob ? destinationKnob->getValue() : std::string(), tr("Destination"), &destination, errorMessage)) {
            return fail();
        }
    }
    if (rename && !blank && PrimSelector::isBlank(newName)) {
        *errorMessage = tr("New Name is empty.").toStdString();

        return fail();
    }
    const ScenePayload upstream = args.getInputScene(0);
    if (blank || (reparent && newParent.IsEmpty()) || (separateDestination && destination.IsEmpty()) || upstream.isEmpty()) {
        passThrough();
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    const bool createParents = boolValue(_createParents);
    const bool onlyDefineMissing = boolValue(_onlyDefineMissing);
    const std::string parentType = getParentTypeName(choiceValue(_parentType, (int)eParentTypeXform));
    const PXR_NS::SdfSpecifier parentSpecifier = (choiceValue(_parentSpecifier, (int)eParentSpecifierDefine) == (int)eParentSpecifierOver) ? PXR_NS::SdfSpecifierOver : PXR_NS::SdfSpecifierDef;
    const int method = choiceValue(_method, (int)eMethodAuto);
    const int invalidRelocate = choiceValue(_invalidRelocate, (int)eInvalidRelocateWarning);

    const SceneEvaluationContext& inputContext = args.getInputContext(0);
    SceneQueryPool::Lease lease;
    SceneNodeAuthoring::PatternMatches found;
    if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, inputContext, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
        return fail();
    }
    if (!lease.isValid()) {
        lease = SceneQueryPool::instance().borrow(upstream, inputContext.loadSet, errorMessage);
    }
    const PXR_NS::UsdStageRefPtr stage = lease.isValid() ? lease.getStage() : PXR_NS::UsdStageRefPtr();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }

        return fail();
    }
    const int sourceMode = choiceValue(_sourceMode, (int)eSourceModeDeactivate);
    if (duplicate && ((sourceMode == (int)eSourceModeDeactivated) || (sourceMode == (int)eSourceModeClasses))) {
        // These modes take sources the default traversal hides: inactive prims, or class prims.
        const PXR_NS::Usd_PrimFlagsPredicate predicate = (sourceMode == (int)eSourceModeDeactivated) ? PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract) : PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimIsDefined && PXR_NS::UsdPrimIsActive);
        std::vector<PXR_NS::SdfPath> hidden;
        if (!SceneOps::selectPrimsWithPredicate(stage, pattern, &hidden, errorMessage, predicate)) {
            return fail();
        }
        found.paths = hidden;
    }

    // A plain path below an unloaded payload is found without its prim, and is no loaded match.
    std::vector<PXR_NS::SdfPath> matched;
    for (const PXR_NS::SdfPath& path : found.paths) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (prim && prim.IsDefined() && !path.IsAbsoluteRootPath()) {
            matched.push_back(path);
        }
    }
    std::map<PXR_NS::SdfPath, int> matchIndex;
    std::vector<PXR_NS::SdfPath> sources;
    if (rename) {
        for (std::size_t i = 0; i < matched.size(); ++i) {
            matchIndex.insert(std::make_pair(matched[i], (int)i));
        }
        sources = matched;
        std::sort(sources.begin(), sources.end());
        sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
    } else {
        sources = outermost(matched);
    }
    QStringList warnings;
    const std::string referenceWarnings = SceneNodeAuthoring::describeReferenceWarnings(found);
    if (!referenceWarnings.empty()) {
        warnings += QString::fromStdString(referenceWarnings);
    }
    if (sources.empty()) {
        passThrough();
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning, SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));

        return eStatusOK;
    }
    for (const PXR_NS::SdfPath& source : sources) {
        if (reparent && newParent.HasPrefix(source)) {
            *errorMessage = tr("New Parent %1 is at or under %2, which cannot move into itself.").arg(QString::fromStdString(newParent.GetString()), QString::fromStdString(source.GetString())).toStdString();

            return fail();
        }
        if (separateDestination && destination.HasPrefix(source)) {
            *errorMessage = tr("Destination %1 is at or under %2, which cannot be copied into itself.").arg(QString::fromStdString(destination.GetString()), QString::fromStdString(source.GetString())).toStdString();

            return fail();
        }
    }
    if (removeArcs) {
        RemoveArcsInputs inputs;
        inputs.upstream = upstream;
        inputs.stage = stage;
        inputs.matches = matched;
        inputs.references = boolValue(_removeReferences);
        inputs.payloads = boolValue(_removePayloads);
        inputs.inherits = boolValue(_removeInherits);
        inputs.specializes = boolValue(_removeSpecializes);
        inputs.warnings = warnings;

        return renderRemoveArcs(args, inputs, outputScene, errorMessage);
    }
    if (duplicate) {
        DuplicateInputs inputs;
        inputs.upstream = upstream;
        inputs.stage = stage;
        inputs.sources = sources;
        inputs.destination = destination;
        inputs.sourceMode = sourceMode;
        inputs.parents.create = createParents;
        inputs.parents.onlyDefineMissing = onlyDefineMissing;
        inputs.parents.typeName = parentType;
        inputs.parents.specifier = parentSpecifier;
        inputs.warnings = warnings;

        return renderDuplicates(args, inputs, outputScene, errorMessage);
    }
    MoveList moves;
    if (rename) {
        for (const PXR_NS::SdfPath& source : sources) {
            const std::string name = source.GetName();
            if (!matchesOldName(oldName, name)) {
                continue;
            }
            const std::string renamed = computeRenamedName(oldName, newName, name, matchIndex[source]);
            if (!PXR_NS::SdfPath::IsValidIdentifier(renamed)) {
                *errorMessage = tr("Renaming %1 gives \"%2\", which is not a valid prim name.").arg(QString::fromStdString(source.GetString()), QString::fromStdString(renamed)).toStdString();

                return fail();
            }
            if (renamed != name) {
                moves.push_back(std::make_pair(source, source.GetParentPath().AppendChild(PXR_NS::TfToken(renamed))));
            }
        }
        if (moves.empty()) {
            warnings += tr("No matched prim has a name that fits Old Name and changes under New Name.");
        }
    } else {
        moves = reparentMoves(sources, newParent);
    }
    {
        std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> sourceOf;
        for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : moves) {
            const std::pair<std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::iterator, bool> inserted = sourceOf.insert(std::make_pair(move.second, move.first));
            if (!inserted.second) {
                *errorMessage = tr("%1 and %2 would both move to %3.").arg(QString::fromStdString(inserted.first->second.GetString()), QString::fromStdString(move.first.GetString()), QString::fromStdString(move.second.GetString())).toStdString();

                return fail();
            }
            if (stage->GetPrimAtPath(move.second)) {
                *errorMessage = tr("%1 cannot move to %2, which already holds a prim.").arg(QString::fromStdString(move.first.GetString()), QString::fromStdString(move.second.GetString())).toStdString();

                return fail();
            }
        }
    }

    std::vector<ParentSpec> parents;
    if (!rename && !moves.empty()) {
        ParentOptions options;
        options.create = createParents;
        options.onlyDefineMissing = onlyDefineMissing;
        options.typeName = parentType;
        options.specifier = parentSpecifier;
        if (!gatherParents(stage, newParent, options, tr("New Parent"), &parents, errorMessage)) {
            return fail();
        }
    }

    MoveList relocates;
    MoveList references;
    QStringList invalid;
    {
        // A nested move names its source and target by the paths the moves above it left. A prim
        // under a referenced one lives in the reference, so it is referenced as well.
        std::set<PXR_NS::SdfPath> appliedSources;
        std::set<PXR_NS::SdfPath> referencedSources;
        MoveList applied;
        const auto under = [](const std::set<PXR_NS::SdfPath>& set,
                              const PXR_NS::SdfPath& path) {
            for (PXR_NS::SdfPath above = path.GetParentPath(); !above.IsEmpty() && !above.IsAbsoluteRootPath(); above = above.GetParentPath()) {
                if (set.count(above)) {
                    return true;
                }
            }

            return false;
        };
        for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : moves) {
            std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath> authoredMove = move;
            if (under(appliedSources, move.first)) {
                authoredMove.first = SceneOps::mapMovedPath(applied, move.first);
                authoredMove.second = SceneOps::mapMovedPath(applied, move.second);
            }
            bool asReference = (method == (int)eMethodReference) || under(referencedSources, move.first);
            if (!asReference) {
                std::string reason;
                if (SceneOps::canRelocate(upstream, stage, move.first, move.second, &reason)) {
                    relocates.push_back(authoredMove);
                } else if (method == (int)eMethodAuto) {
                    asReference = true;
                } else {
                    invalid += QString::fromStdString(reason);
                    continue;
                }
            }
            if (asReference) {
                references.push_back(authoredMove);
                referencedSources.insert(move.first);
            }
            applied.push_back(authoredMove);
            appliedSources.insert(move.first);
        }
    }
    QString invalidText;
    if (!invalid.isEmpty()) {
        invalidText = tr("These prims cannot be relocated, so they are not moved:") + QLatin1Char('\n') + invalid.join(QLatin1Char('\n'));
        if (invalidRelocate == (int)eInvalidRelocateError) {
            *errorMessage = invalidText.toStdString();

            return fail();
        }
        if (invalidRelocate == (int)eInvalidRelocateWarning) {
            warnings += invalidText;
        }
    }

    MoveList authored = relocates;
    authored.insert(authored.end(), references.begin(), references.end());
    if (authored.empty()) {
        *outputScene = upstream;
    } else {
        // A link can sit in any prim, so a payload that loads later may add one.
        if (inputContext.reach) {
            inputContext.reach->add({ std::string("/") });
        }
        std::vector<bool> relocated(relocates.size(), true);
        relocated.resize(authored.size(), false);
        std::vector<SceneMoveRetarget> retargets;
        SceneOps::gatherMoveRetargets(stage, authored, &retargets, relocated);

        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
        appendMoves(relocates, &facts);
        appendMoves(references, &facts);
        appendRetargets(retargets, &facts);
        appendParents(parents, &facts);

        SceneLayerMemo::AuthorFunc author = [relocates, references, retargets, parents](const SceneLayerEdit& edit,
                                                                                        std::string* error) {
            // Sdf calls only: a stage opened on the layer alone would warn about the internal
            // references, whose targets only the upstream layers hold.
            SceneNodeAuthoring::authorLayerMetadata(edit);
            const PXR_NS::SdfLayerRefPtr& layer = edit.layer;
            SceneOps::authorRelocates(layer, relocates);

            return authorParents(layer, parents, error) && SceneOps::authorMoves(layer, references, retargets, true, error);
        };
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = false;
        if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
            return fail();
        }
    }

    rememberMoves(authored);

    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    } else if (!invalidText.isEmpty() && (invalidRelocate == (int)eInvalidRelocateMessage)) {
        setPersistentMessage(eMessageTypeInfo, invalidText.toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDRestructure::renderScene

StatusEnum
USDRestructure::renderRemoveArcs(const SceneRenderActionArgs& /*args*/,
                                 const RemoveArcsInputs& inputs,
                                 ScenePayload* outputScene,
                                 std::string* errorMessage)
{
    QStringList warnings = inputs.warnings;

    if (!inputs.references && !inputs.payloads && !inputs.inherits && !inputs.specializes) {
        *outputScene = inputs.upstream;
        warnings += tr("No arc type is chosen, so the scene is passed through unchanged.");
    } else {
        const std::set<std::string> local = SceneOps::getLocalStackIdentifiers(inputs.upstream, inputs.stage);
        std::vector<PXR_NS::SdfPath> targets;
        for (const PXR_NS::SdfPath& path : inputs.matches) {
            const PXR_NS::UsdPrim prim = inputs.stage->GetPrimAtPath(path);
            if (prim.IsInstanceProxy() || prim.IsInPrototype()) {
                warnings += tr("%1 is inside an instance, whose arcs cannot be edited, so it is skipped.").arg(QString::fromStdString(path.GetString()));
                continue;
            }
            targets.push_back(path);
            // Arcs a local layer authors inside a selected variant compose from the variant's own
            // site, which an empty list at the match's path does not reach.
            for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
                if (!spec) {
                    continue;
                }
                const PXR_NS::SdfPath specPath = spec->GetPath();
                if (specPath.ContainsPrimVariantSelection() && (specPath.StripAllVariantSelections() == path) && local.count(spec->GetLayer()->GetIdentifier()) && (std::find(targets.begin(), targets.end(), specPath) == targets.end())) {
                    targets.push_back(specPath);
                }
            }
            // Constructs a composition query, which reads the prim index without loading anything.
            const SceneOps::ScenePrimComposition composition = SceneOps::getPrimComposition(prim);
            for (const SceneOps::ScenePrimArc& arc : composition.arcs) {
                QString kind;
                switch (arc.type) {
                case SceneOps::ScenePrimArc::eReference:
                    kind = inputs.references ? tr("reference") : QString();
                    break;
                case SceneOps::ScenePrimArc::ePayload:
                    kind = inputs.payloads ? tr("payload") : QString();
                    break;
                case SceneOps::ScenePrimArc::eInherit:
                    kind = inputs.inherits ? tr("inherit") : QString();
                    break;
                case SceneOps::ScenePrimArc::eSpecialize:
                    kind = inputs.specializes ? tr("specialize") : QString();
                    break;
                default:
                    break;
                }
                // An ancestral arc belongs to an ancestor, which is the prim to match to remove it.
                if (kind.isEmpty() || arc.ancestral || (local.count(arc.introducingLayer) != 0)) {
                    continue;
                }
                warnings += tr("%1 keeps its %2 to %3 (%4), which a layer outside this scene's own layers introduces.")
                                .arg(QString::fromStdString(path.GetString()), kind, QString::fromStdString(arc.targetPath), QString::fromStdString(arc.targetLayer));
            }
        }
        if (targets.empty()) {
            *outputScene = inputs.upstream;
        } else {
            ContentHasher facts;
            SceneNodeAuthoring::appendUpstreamMetadata(inputs.upstream, &facts);
            facts.appendBool(inputs.references);
            facts.appendBool(inputs.payloads);
            facts.appendBool(inputs.inherits);
            facts.appendBool(inputs.specializes);
            facts.appendU64(targets.size());
            for (const PXR_NS::SdfPath& path : targets) {
                facts.appendString(path.GetString());
            }
            const bool references = inputs.references;
            const bool payloads = inputs.payloads;
            const bool inherits = inputs.inherits;
            const bool specializes = inputs.specializes;
            SceneLayerMemo::AuthorFunc author = [targets, references, payloads, inherits, specializes](const SceneLayerEdit& edit,
                                                                                                       std::string* error) {
                SceneNodeAuthoring::authorLayerMetadata(edit);
                for (const PXR_NS::SdfPath& path : targets) {
                    const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, path);
                    if (!spec) {
                        *error = EffectInstance::tr("USD could not author an override at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                        return false;
                    }
                    if (references) {
                        spec->GetReferenceList().ClearEditsAndMakeExplicit();
                    }
                    if (payloads) {
                        spec->GetPayloadList().ClearEditsAndMakeExplicit();
                    }
                    if (inherits) {
                        spec->GetInheritPathList().ClearEditsAndMakeExplicit();
                    }
                    if (specializes) {
                        spec->GetSpecializesList().ClearEditsAndMakeExplicit();
                    }
                }

                return true;
            };
            SceneLayerReads reads;
            reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
            reads.factsDigest = facts.finalize();
            reads.frameRange = false;
            if (!emitSceneLayer(inputs.upstream, reads, author, outputScene, errorMessage)) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
        }
    }
    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDRestructure::renderRemoveArcs

StatusEnum
USDRestructure::renderDuplicates(const SceneRenderActionArgs& args,
                                 const DuplicateInputs& inputs,
                                 ScenePayload* outputScene,
                                 std::string* errorMessage)
{
    const auto fail = [this, errorMessage]() {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    };
    KnobIntPtr totalKnob = _totalNumber.lock();
    KnobStringPtr nameKnob = _duplicateName.lock();
    KnobChoicePtr referenceTypeKnob = _referenceType.lock();
    KnobChoicePtr parentKindKnob = _parentKind.lock();
    KnobBoolPtr instanceableKnob = _instanceable.lock();
    const int total = totalKnob ? std::max(0, totalKnob->getValue()) : 1;
    const std::string namePattern = nameKnob ? nameKnob->getValue() : std::string();
    const int referenceType = referenceTypeKnob ? referenceTypeKnob->getValue() : (int)eReferenceTypeReference;
    const int parentKind = parentKindKnob ? parentKindKnob->getValue() : (int)eParentKindAutomatic;
    const bool instanceable = instanceableKnob && instanceableKnob->getValue();
    const int sourceMode = inputs.sourceMode;
    const PXR_NS::UsdStageRefPtr& stage = inputs.stage;
    const bool separate = !inputs.destination.IsEmpty();

    std::vector<DuplicateCopy> copies;
    {
        std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> sourceOf;
        const int first = (sourceMode == (int)eSourceModeFirstDuplicate) ? 1 : 0;
        const int numSrc = (int)inputs.sources.size();
        for (int src = 0; src < numSrc; ++src) {
            const PXR_NS::SdfPath& source = inputs.sources[src];
            const PXR_NS::SdfPath parent = separate ? inputs.destination : source.GetParentPath();
            for (int copy = first; copy < total; ++copy) {
                const std::string name = computeDuplicateName(namePattern, copy, total, src, numSrc, source.GetName(), source.GetString());
                if (!PXR_NS::SdfPath::IsValidIdentifier(name)) {
                    *errorMessage = tr("Duplicating %1 gives \"%2\", which is not a valid prim name.").arg(QString::fromStdString(source.GetString()), QString::fromStdString(name)).toStdString();

                    return fail();
                }
                DuplicateCopy entry;
                entry.source = source;
                entry.path = parent.AppendChild(PXR_NS::TfToken(name));
                entry.copy = copy;
                const std::pair<std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::iterator, bool> inserted = sourceOf.insert(std::make_pair(entry.path, source));
                if (!inserted.second) {
                    *errorMessage = tr("Copies of %1 and %2 would both be named %3.").arg(QString::fromStdString(inserted.first->second.GetString()), QString::fromStdString(source.GetString()), QString::fromStdString(entry.path.GetString())).toStdString();

                    return fail();
                }
                if (stage->GetPrimAtPath(entry.path)) {
                    *errorMessage = tr("A copy of %1 cannot be named %2, which already holds a prim.").arg(QString::fromStdString(source.GetString()), QString::fromStdString(entry.path.GetString())).toStdString();

                    return fail();
                }
                copies.push_back(entry);
            }
        }
    }

    QStringList warnings = inputs.warnings;
    KnobDoublePtr pivotKnob = _pivot.lock();
    KnobBoolPtr cumulativeKnob = _cumulative.lock();
    const bool cumulative = !cumulativeKnob || cumulativeKnob->getValue();
    const bool animatedTransform = SceneNodeAuthoring::isTransformAnimated(_transform, pivotKnob);
    const bool transforms = animatedTransform || (SceneNodeAuthoring::getTransformMatrixAt(_transform, pivotKnob, getCurrentTime()) != PXR_NS::GfMatrix4d(1.));
    if (transforms) {
        const int first = (sourceMode == (int)eSourceModeFirstDuplicate) ? 1 : 0;
        std::set<PXR_NS::SdfPath> unsupported;
        for (DuplicateCopy& copy : copies) {
            const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(copy.source));
            if (!xformable) {
                unsupported.insert(copy.source);
                continue;
            }
            copy.power = cumulative ? (copy.copy - first + 1) : 1;
            xformable.GetXformOpOrderAttr().Get(&copy.sourceOps);
        }
        if (!unsupported.empty()) {
            QStringList names;
            for (const PXR_NS::SdfPath& path : unsupported) {
                names += QString::fromStdString(path.GetString());
            }
            warnings += tr("These matches cannot hold a transform, so their copies are not transformed: %1.").arg(names.join(QStringLiteral(", ")));
        }
    }

    std::vector<ParentSpec> parents;
    if (separate && !copies.empty() && !gatherParents(stage, inputs.destination, inputs.parents, tr("Destination"), &parents, errorMessage)) {
        return fail();
    }
    if (parentKind != (int)eParentKindNone) {
        // Whether every source copied under each parent is a model.
        std::map<PXR_NS::SdfPath, bool> modelChildren;
        for (const DuplicateCopy& copy : copies) {
            const PXR_NS::SdfPath parent = copy.path.GetParentPath();
            if (parent.IsAbsoluteRootPath()) {
                continue;
            }
            const bool model = isModel(stage->GetPrimAtPath(copy.source));
            const std::pair<std::map<PXR_NS::SdfPath, bool>::iterator, bool> inserted = modelChildren.insert(std::make_pair(parent, model));
            inserted.first->second = inserted.first->second && model;
        }
        for (const std::pair<const PXR_NS::SdfPath, bool>& entry : modelChildren) {
            PXR_NS::TfToken kind = getParentKindToken(parentKind);
            if (parentKind == (int)eParentKindAutomatic) {
                PXR_NS::TfToken existing;
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(entry.first);
                if (prim && PXR_NS::UsdModelAPI(prim).GetKind(&existing) && !existing.IsEmpty()) {
                    continue;
                }
                kind = entry.second ? PXR_NS::KindTokens->assembly : PXR_NS::KindTokens->group;
            }
            std::vector<ParentSpec>::iterator it = std::find_if(parents.begin(), parents.end(), [&entry](const ParentSpec& parent) {
                return parent.path == entry.first;
            });
            if (it == parents.end()) {
                ParentSpec over;
                over.path = entry.first;
                over.specifier = PXR_NS::SdfSpecifierOver;
                parents.push_back(over);
                it = parents.end() - 1;
            }
            it->kind = kind;
        }
    }

    DuplicateRecord record;
    {
        KnobBoolPtr recordKnob = _recordCustomData.lock();
        KnobStringPtr collectionPrimKnob = _collectionPrim.lock();
        std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>> copiesOf;
        for (const DuplicateCopy& copy : copies) {
            copiesOf[copy.source].push_back(copy.path);
        }
        if (recordKnob && recordKnob->getValue()) {
            KnobStringPtr nameKnob = _customDataName.lock();
            record.customDataName = nameKnob ? nameKnob->getValue() : std::string();
            if (PrimSelector::isBlank(record.customDataName)) {
                *errorMessage = tr("Custom Data Name is empty.").toStdString();

                return fail();
            }
            for (const PXR_NS::SdfPath& source : inputs.sources) {
                const std::map<PXR_NS::SdfPath, std::vector<PXR_NS::SdfPath>>::const_iterator found = copiesOf.find(source);
                if (found == copiesOf.end()) {
                    continue;
                }
                PXR_NS::VtStringArray paths;
                for (const PXR_NS::SdfPath& path : found->second) {
                    paths.push_back(path.GetString());
                }
                record.customData.push_back(std::make_pair(source, paths));
            }
        }
        if (!parseNewParent(collectionPrimKnob ? collectionPrimKnob->getValue() : std::string(), tr("Collection Prim"), &record.collectionPrim, errorMessage)) {
            return fail();
        }
        if (record.collectionPrim.IsAbsoluteRootPath()) {
            *errorMessage = tr("Collection Prim must be a prim, not /.").toStdString();

            return fail();
        }
        KnobStringPtr promoteKnob = _promoteCollections.lock();
        const std::string promote = promoteKnob ? promoteKnob->getValue() : std::string();
        if (record.collectionPrim.IsEmpty()) {
            if (!PrimSelector::isBlank(promote)) {
                warnings += tr("Promote Collections needs a Collection Prim, so no collection is promoted.");
            }
        } else {
            KnobStringPtr collectionNameKnob = _collectionName.lock();
            const std::string collectionName = collectionNameKnob ? collectionNameKnob->getValue() : std::string();
            if (PrimSelector::isBlank(collectionName)) {
                *errorMessage = tr("Collection Name is empty.").toStdString();

                return fail();
            }
            CollectionSet collections;
            collections.ensure(collectionName);
            for (const DuplicateCopy& copy : copies) {
                collections.include(collectionName, PXR_NS::TfToken(), copy.path);
            }
            KnobBoolPtr keepSourceKnob = _promoteSourceCollections.lock();
            std::set<std::string> skipped;
            promoteCollections(stage, inputs.sources, copiesOf, promote, keepSourceKnob && keepSourceKnob->getValue(), &collections, &skipped);
            if (!skipped.empty()) {
                QStringList names;
                for (const std::string& name : skipped) {
                    names += QString::fromStdString(name);
                }
                warnings += tr("These collections use a membership expression, which cannot be rewritten for the copies, so they are not promoted: %1.").arg(names.join(QStringLiteral(", ")));
            }
            record.collections = collections.specs();
            const PXR_NS::UsdPrim existing = stage->GetPrimAtPath(record.collectionPrim);
            for (SceneNodeAuthoring::SceneCollectionSpec& spec : record.collections) {
                SceneNodeAuthoring::overrideCollectionMode(existing, &spec);
            }
        }
    }
    if (!record.collectionPrim.IsEmpty() && !gatherParents(stage, record.collectionPrim, inputs.parents, tr("Collection Prim"), &parents, errorMessage)) {
        return fail();
    }

    const bool editsSources = (sourceMode == (int)eSourceModeDeactivate) || (sourceMode == (int)eSourceModeHide) || (sourceMode == (int)eSourceModeClasses);
    if (copies.empty() && !editsSources && record.customData.empty() && record.collectionPrim.IsEmpty()) {
        *outputScene = inputs.upstream;
    } else {
        const SceneEvaluationContext& inputContext = args.getInputContext(0);
        // A prim a payload loads later may take a copy's name.
        if (inputContext.reach) {
            inputContext.reach->add({ std::string("/") });
        }
        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(inputs.upstream, &facts);
        facts.appendI64(sourceMode);
        facts.appendI64(referenceType);
        facts.appendBool(instanceable);
        facts.appendU64(inputs.sources.size());
        for (const PXR_NS::SdfPath& source : inputs.sources) {
            facts.appendString(source.GetString());
        }
        facts.appendU64(copies.size());
        for (const DuplicateCopy& copy : copies) {
            facts.appendString(copy.source.GetString());
            facts.appendString(copy.path.GetString());
            facts.appendI64(copy.copy);
            facts.appendI64(copy.power);
            facts.appendU64(copy.sourceOps.size());
            for (const PXR_NS::TfToken& op : copy.sourceOps) {
                facts.appendString(op.GetString());
            }
        }
        appendParents(parents, &facts);
        appendRecord(record, &facts);

        const std::vector<PXR_NS::SdfPath> sources = editsSources ? inputs.sources : std::vector<PXR_NS::SdfPath>();
        SceneLayerMemo::AuthorFunc author = [this, sources, copies, parents, record, sourceMode, referenceType, instanceable, animatedTransform](const SceneLayerEdit& edit,
                                                                                                                                                 std::string* error) {
            SceneNodeAuthoring::authorLayerMetadata(edit);
            KnobDoublePtr pivot = _pivot.lock();
            if (!pivot) {
                *error = tr("The node is being destroyed").toStdString();

                return false;
            }
            const PXR_NS::SdfLayerRefPtr& layer = edit.layer;
            if (!authorParents(layer, parents, error)) {
                return false;
            }
            for (const PXR_NS::SdfPath& source : sources) {
                const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, source);
                bool authored = bool(spec);
                if (authored && (sourceMode == (int)eSourceModeDeactivate)) {
                    spec->SetActive(false);
                } else if (authored && (sourceMode == (int)eSourceModeHide)) {
                    authored = authorVisibility(spec, PXR_NS::UsdGeomTokens->invisible);
                } else if (authored && (sourceMode == (int)eSourceModeClasses)) {
                    spec->SetSpecifier(PXR_NS::SdfSpecifierClass);
                }
                if (!authored) {
                    *error = EffectInstance::tr("USD could not author the source %1.").arg(QString::fromStdString(source.GetString())).toStdString();

                    return false;
                }
            }
            if (!authorDuplicateRecord(edit, record, error)) {
                return false;
            }
            // The arc composes the source from the whole layer stack, this layer's edits to it
            // included, so a copy undoes them. Internal references and class arcs keep the targets
            // outside the source as they are and map the ones inside it to the copy, so no link
            // needs authoring.
            const bool activate = (sourceMode == (int)eSourceModeDeactivate) || (sourceMode == (int)eSourceModeDeactivated);
            const bool reveal = (sourceMode == (int)eSourceModeHide) || (sourceMode == (int)eSourceModeHidden);
            for (const DuplicateCopy& copy : copies) {
                const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, copy.path);
                bool authored = bool(spec);
                if (authored) {
                    spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
                    if (referenceType == (int)eReferenceTypeInherits) {
                        spec->GetInheritPathList().Prepend(copy.source);
                    } else if (referenceType == (int)eReferenceTypeSpecializes) {
                        spec->GetSpecializesList().Prepend(copy.source);
                    } else {
                        spec->GetReferenceList().Prepend(PXR_NS::SdfReference(std::string(), copy.source));
                    }
                    if (instanceable) {
                        spec->SetInstanceable(true);
                    }
                    if (activate) {
                        spec->SetActive(true);
                    }
                    if (reveal) {
                        authored = authorVisibility(spec, PXR_NS::UsdGeomTokens->inherited);
                    }
                    if (authored && (copy.power > 0)) {
                        authored = authorDuplicateTransform(spec, copy, edit, animatedTransform, [this, &pivot, &copy](double frame) {
                            return matrixPower(SceneNodeAuthoring::getTransformMatrixAt(_transform, pivot, frame), copy.power);
                        });
                    }
                }
                if (!authored) {
                    *error = EffectInstance::tr("USD could not author the copy %1.").arg(QString::fromStdString(copy.path.GetString())).toStdString();

                    return false;
                }
            }

            return true;
        };
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = animatedTransform;
        if (!emitSceneLayer(inputs.upstream, reads, author, outputScene, errorMessage)) {
            return fail();
        }
    }

    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDRestructure::renderDuplicates

NATRON_NAMESPACE_EXIT
