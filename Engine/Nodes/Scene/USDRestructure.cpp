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

NATRON_NAMESPACE_ENTER

namespace {
typedef std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> MoveList;
typedef std::vector<std::pair<std::string, std::string>> MoveTextList;

const std::size_t kMoveMemoSlots = 4;

/**
 * @brief Reads New Parent: "/" or an absolute prim path. A blank value sets *path empty, which
 * leaves the scene as it is. False with *errorMessage set for anything else.
 **/
bool
parseNewParent(const std::string& value,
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
    *errorMessage = EffectInstance::tr("New Parent \"%1\" is not / or an absolute prim path such as /World/Group.").arg(QString::fromStdString(value)).toStdString();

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
};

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
    const std::string nameToken = "@name";
    const std::string indexToken = "@index";
    std::string result;
    std::size_t nextCapture = 0;
    for (std::size_t i = 0; i < newPattern.size();) {
        if (newPattern.compare(i, nameToken.size(), nameToken) == 0) {
            result += name;
            i += nameToken.size();
        } else if (newPattern.compare(i, indexToken.size(), indexToken) == 0) {
            result += std::to_string(index);
            i += indexToken.size();
        } else if ((newPattern[i] == '*') && (nextCapture < captures.size())) {
            result += captures[nextCapture++];
            ++i;
        } else {
            result += newPattern[i++];
        }
    }

    return result;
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

    KnobStringPtr newParent = createKnob<KnobString>(tr("New Parent"));
    newParent->setName(kUSDRestructureParamNewParent);
    newParent->setPrimPathHint(KnobString::ePrimPathHintPath);
    newParent->setHintToolTip(tr("The prim the matches move under, keeping their names; / makes them root prims. Left "
                                 "blank, the scene passes through unchanged. It cannot be at or under a match."));
    newParent->setAnimationEnabled(false);
    page->addKnob(newParent);
    _newParent = newParent;

    _createParents = addBool(tr("Create Parents"), kUSDRestructureParamCreateParents, true,
                             tr("Creates New Parent and its missing ancestors as Parent Type prims with Parent Specifier. "
                                "Off, a missing New Parent is an error."));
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
                                 tr("Authors only an override on New Parent and its ancestors where they exist, keeping their "
                                    "type and specifier. Off, Create Parents authors Parent Type and Parent Specifier on them "
                                    "too."));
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
    refreshKnobVisibility();
} // USDRestructure::initializeKnobs

void
USDRestructure::refreshKnobVisibility()
{
    KnobChoicePtr operationKnob = _operation.lock();
    const int operation = operationKnob ? operationKnob->getValue() : (int)eOperationReparent;
    const bool reparent = operation == (int)eOperationReparent;
    const bool rename = operation == (int)eOperationRename;
    const bool moves = reparent || rename;
    KnobBoolPtr createParentsKnob = _createParents.lock();
    const bool createParents = createParentsKnob && createParentsKnob->getValue();
    KnobChoicePtr methodKnob = _method.lock();
    const bool relocate = methodKnob && (methodKnob->getValue() == (int)eMethodRelocate);

    const std::pair<KnobIPtr, bool> visibility[] = {
        { _oldName.lock(), rename },
        { _newName.lock(), rename },
        { _newParent.lock(), reparent },
        { createParentsKnob, reparent },
        { _parentType.lock(), reparent },
        { _parentSpecifier.lock(), reparent },
        { _onlyDefineMissing.lock(), reparent },
        { methodKnob, moves },
        { _invalidRelocate.lock(), moves },
    };
    for (const std::pair<KnobIPtr, bool>& entry : visibility) {
        if (entry.first) {
            entry.first->setSecret(!entry.second);
        }
    }
    const std::pair<KnobIPtr, bool> enabled[] = {
        { _parentType.lock(), createParents },
        { _parentSpecifier.lock(), createParents },
        { _onlyDefineMissing.lock(), createParents },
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
    const KnobIPtr watched[] = { _operation.lock(), _createParents.lock(), _method.lock() };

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
    if (PrimSelector::isBlank(pattern) || !parseNewParent(newParentText, &newParent, &error) || newParent.IsEmpty()) {
        return false;
    }
    PrimSelector::Reach reach;
    if (!PrimSelector::getReach(pattern, &reach, &error)) {
        return false;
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

    return _moveMemo->find(context, pattern, newParentText, moves) && !moves->empty();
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
    const auto fail = [this, errorMessage]() {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    };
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
    if (!rename && (operation != (int)eOperationReparent)) {
        KnobChoicePtr operationKnob = _operation.lock();
        *errorMessage = tr("The %1 operation is not implemented yet.").arg(QString::fromStdString(operationKnob ? operationKnob->getActiveEntry().label : std::string())).toStdString();

        return fail();
    }
    const std::string pattern = _primPattern.getExpression();
    const bool blank = PrimSelector::isBlank(pattern);
    if (!blank && !PrimSelector::validate(pattern, errorMessage)) {
        return fail();
    }
    KnobStringPtr newParentKnob = _newParent.lock();
    const std::string newParentText = newParentKnob ? newParentKnob->getValue() : std::string();
    PXR_NS::SdfPath newParent;
    if (!rename && !parseNewParent(newParentText, &newParent, errorMessage)) {
        return fail();
    }
    KnobStringPtr oldNameKnob = _oldName.lock();
    KnobStringPtr newNameKnob = _newName.lock();
    const std::string oldName = oldNameKnob ? oldNameKnob->getValue() : std::string();
    const std::string newName = newNameKnob ? newNameKnob->getValue() : std::string();
    if (rename && !blank && PrimSelector::isBlank(newName)) {
        *errorMessage = tr("New Name is empty.").toStdString();

        return fail();
    }
    const ScenePayload upstream = args.getInputScene(0);
    if (blank || (!rename && newParent.IsEmpty()) || upstream.isEmpty()) {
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
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning, SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));

        return eStatusOK;
    }
    for (const PXR_NS::SdfPath& source : sources) {
        if (!rename && newParent.HasPrefix(source)) {
            *errorMessage = tr("New Parent %1 is at or under %2, which cannot move into itself.").arg(QString::fromStdString(newParent.GetString()), QString::fromStdString(source.GetString())).toStdString();

            return fail();
        }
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
    if (!rename && !moves.empty() && !newParent.IsAbsoluteRootPath()) {
        // A prim inside a payload that is not loaded is not on the stage at all, so a New Parent
        // there may well exist: it is neither created nor reported missing.
        bool unknown = false;
        if (!stage->GetPrimAtPath(newParent)) {
            for (PXR_NS::SdfPath above = newParent.GetParentPath(); !above.IsEmpty() && !above.IsAbsoluteRootPath(); above = above.GetParentPath()) {
                if (const PXR_NS::UsdPrim ancestor = stage->GetPrimAtPath(above)) {
                    unknown = !ancestor.IsLoaded();
                    break;
                }
            }
            if (!unknown && !createParents) {
                *errorMessage = tr("New Parent %1 does not exist; turn on Create Parents to create it.").arg(QString::fromStdString(newParent.GetString())).toStdString();

                return fail();
            }
        }
        if (createParents && !unknown) {
            for (PXR_NS::SdfPath path = newParent; !path.IsEmpty() && !path.IsAbsoluteRootPath(); path = path.GetParentPath()) {
                ParentSpec parent;
                parent.path = path;
                if (stage->GetPrimAtPath(path) && onlyDefineMissing) {
                    parent.specifier = PXR_NS::SdfSpecifierOver;
                } else {
                    parent.specifier = parentSpecifier;
                    parent.typeName = parentType;
                }
                parents.insert(parents.begin(), parent);
            }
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
        std::vector<SceneMoveRetarget> retargets;
        SceneOps::gatherMoveRetargets(stage, authored, &retargets);

        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
        appendMoves(relocates, &facts);
        appendMoves(references, &facts);
        facts.appendU64(retargets.size());
        for (const SceneMoveRetarget& retarget : retargets) {
            facts.appendString(retarget.property.GetString());
            facts.appendBool(retarget.isConnection);
            facts.appendBool(retarget.custom);
            facts.appendI64((std::int64_t)retarget.variability);
            facts.appendString(retarget.typeName.GetAsToken().GetString());
            facts.appendU64(retarget.targets.size());
            for (const PXR_NS::SdfPath& target : retarget.targets) {
                facts.appendString(target.GetString());
            }
        }
        facts.appendU64(parents.size());
        for (const ParentSpec& parent : parents) {
            facts.appendString(parent.path.GetString());
            facts.appendI64((std::int64_t)parent.specifier);
            facts.appendString(parent.typeName);
        }

        SceneLayerMemo::AuthorFunc author = [relocates, references, retargets, parents](const SceneLayerEdit& edit,
                                                                                        std::string* error) {
            // Sdf calls only: a stage opened on the layer alone would warn about the internal
            // references, whose targets only the upstream layers hold.
            SceneNodeAuthoring::authorLayerMetadata(edit);
            const PXR_NS::SdfLayerRefPtr& layer = edit.layer;
            SceneOps::authorRelocates(layer, relocates);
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
            }

            return SceneOps::authorMoves(layer, references, retargets, true, error);
        };
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = false;
        if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
            return fail();
        }
    }

    MoveMemo::Entry entry;
    entry.context = args.context.id;
    entry.pattern = pattern;
    entry.newParent = rename ? renameMemoKey(oldName, newName) : newParentText;
    entry.moves = toMoveText(authored);
    _moveMemo->store(entry);

    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    } else if (!invalidText.isEmpty() && (invalidRelocate == (int)eInvalidRelocateMessage)) {
        setPersistentMessage(eMessageTypeInfo, invalidText.toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDRestructure::renderScene

NATRON_NAMESPACE_EXIT
