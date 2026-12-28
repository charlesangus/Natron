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

#include "USDConfigureStage.h"

#include <algorithm>
#include <list>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kRuleAll = "all";
const char* const kRuleOnly = "only";
const char* const kRuleNone = "none";
const char* const kEnableOn = "on";
const char* const kEnableOff = "off";

// The identifier tag of the anonymous layers stages author their variant fallbacks in.
const char* const kFallbackLayerTag = "natron-scene-fallbacks";

std::vector<std::string>
splitWords(const std::string& text)
{
    std::vector<std::string> words;

    for (const QString& word : QString::fromStdString(text).split(QRegularExpression(QString::fromUtf8("[\\s,]+")), Qt::SkipEmptyParts)) {
        words.push_back(word.toStdString());
    }

    return words;
}

// File paths may hold spaces and commas, so one per line.
std::vector<std::string>
splitLines(const std::string& text)
{
    std::vector<std::string> lines;

    for (const QString& line : QString::fromStdString(text).split(QChar::fromLatin1('\n'), Qt::SkipEmptyParts)) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            lines.push_back(trimmed.toStdString());
        }
    }

    return lines;
}

std::string
joinLines(const std::vector<std::string>& lines)
{
    std::string text;

    for (const std::string& line : lines) {
        if (!text.empty()) {
            text += '\n';
        }
        text += line;
    }

    return text;
}

bool
isPrimPath(const std::string& path)
{
    if (!PXR_NS::SdfPath::IsValidPathString(path)) {
        return false;
    }
    const PXR_NS::SdfPath sdfPath(path);

    return sdfPath.IsAbsolutePath() && (sdfPath.IsAbsoluteRootPath() || sdfPath.IsPrimPath());
}

// The prim paths of text, or false with *error naming the first that is not one.
bool
parsePrimPaths(const std::string& text,
               const QString& knobLabel,
               std::vector<std::string>* paths,
               std::string* error)
{
    for (const std::string& path : splitWords(text)) {
        if (!isPrimPath(path)) {
            *error = USDConfigureStage::tr("%1: \"%2\" is not an absolute prim path.").arg(knobLabel).arg(QString::fromStdString(path)).toStdString();

            return false;
        }
        paths->push_back(path);
    }

    return true;
}

bool
isAtOrBelow(const std::string& path,
            const std::string& root)
{
    if (root == "/") {
        return true;
    }

    return (path == root) || ((path.size() > root.size()) && (path.compare(0, root.size(), root) == 0) && (path[root.size()] == '/'));
}

USDConfigureStage::ModeEnum
modeOf(const KnobChoiceWPtr& weak)
{
    const KnobChoicePtr knob = weak.lock();

    return knob ? (USDConfigureStage::ModeEnum)knob->getValue() : USDConfigureStage::eModeDontChange;
}

std::vector<ChoiceOption>
modeOptions(const QString& clearLabel,
            const QString& clearId,
            const QString& addHelp,
            const QString& setHelp,
            const QString& clearHelp)
{
    return {
        ChoiceOption("dontChange", USDConfigureStage::tr("Don't Change").toStdString(),
                     USDConfigureStage::tr("Keeps what the input scene's configuration sets.").toStdString()),
        ChoiceOption("addAndRemove", USDConfigureStage::tr("Add and Remove").toStdString(), addHelp.toStdString()),
        ChoiceOption("set", USDConfigureStage::tr("Set").toStdString(), setHelp.toStdString()),
        ChoiceOption(clearId.toStdString(), clearLabel.toStdString(), clearHelp.toStdString()),
    };
}

// Whether a spec of prim's composition selects a variant of setName, fallback layers left out. An
// empty selection blocks the set on purpose and counts too.
bool
hasAuthoredSelection(const PXR_NS::UsdPrim& prim,
                     const std::string& setName)
{
    for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
        if (!spec || SceneOps::isFallbackLayer(spec->GetLayer())) {
            continue;
        }
        const PXR_NS::SdfVariantSelectionMap selections = spec->GetVariantSelections();
        if (selections.find(setName) != selections.end()) {
            return true;
        }
    }

    return false;
}

// Whether an upstream node's fallback layer selects a variant of setName on prim. The stage's
// own fallback layer is left out: it holds what this evaluation's configuration falls back on.
bool
hasUpstreamFallback(const PXR_NS::UsdPrim& prim,
                    const std::string& setName)
{
    for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
        if (!spec) {
            continue;
        }
        const PXR_NS::SdfLayerHandle layer = spec->GetLayer();
        if (!SceneOps::isFallbackLayer(layer) || (layer->IsAnonymous() && (layer->GetIdentifier().find(kFallbackLayerTag) != std::string::npos))) {
            continue;
        }
        const PXR_NS::SdfVariantSelectionMap selections = spec->GetVariantSelections();
        const PXR_NS::SdfVariantSelectionMap::const_iterator found = selections.find(setName);
        if ((found != selections.end()) && !found->second.empty()) {
            return true;
        }
    }

    return false;
}

typedef std::map<PXR_NS::SdfPath, std::map<std::string, std::string>> Selections;

// For each prim of stage with a set of fallbacks and no authored selection for it, the first
// variant of the set's fallbacks the prim has. Where it has none, an empty selection blocks the
// one an upstream node fell back on, so this node's fallbacks replace or withdraw it.
Selections
findFallbackSelections(const PXR_NS::UsdStageRefPtr& stage,
                       const SceneLoadSet::VariantFallbacks& fallbacks)
{
    Selections selections;

    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (!prim.HasVariantSets()) {
            continue;
        }
        const PXR_NS::UsdVariantSets sets = prim.GetVariantSets();
        for (const std::string& setName : sets.GetNames()) {
            const SceneLoadSet::VariantFallbacks::const_iterator fallback = fallbacks.find(setName);
            if ((fallback == fallbacks.end()) || hasAuthoredSelection(prim, setName)) {
                continue;
            }
            const std::vector<std::string> variants = sets.GetVariantSet(setName).GetVariantNames();
            bool found = false;
            for (const std::string& variant : fallback->second) {
                if (std::find(variants.begin(), variants.end(), variant) != variants.end()) {
                    selections[prim.GetPath()][setName] = variant;
                    found = true;
                    break;
                }
            }
            if (!found && hasUpstreamFallback(prim, setName)) {
                selections[prim.GetPath()][setName] = std::string();
            }
        }
    }

    return selections;
}
} // anonymous namespace

USDConfigureStage::USDConfigureStage(NodePtr node)
    : NativeEffectBase(node)
{
}

USDConfigureStage::~USDConfigureStage()
{
}

const NodeSpec*
USDConfigureStage::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDConfigureStage::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    const auto createMode = [this, &page](const QString& label,
                                          const char* name,
                                          const QString& toolTip,
                                          const std::vector<ChoiceOption>& options) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->populateChoices(options);
        knob->setDefaultValue((int)eModeDontChange);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto createPaths = [this, &page](const QString& label,
                                           const char* name,
                                           const QString& toolTip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setAsMultiLine();
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto createTable = [this, &page](const QString& label,
                                           const char* name,
                                           const QString& toolTip,
                                           const std::vector<KnobRowTable::Column>& columns) {
        KnobRowTablePtr knob = createKnob<KnobRowTable>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setColumns(columns);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    _populateMode = createMode(tr("Populate Mode"), kUSDConfigureStageParamPopulateMode,
                               tr("How the prims the stage populates change from the input scene's. A prim left "
                                  "unpopulated is not on the stage at all, with its descendants."),
                               modeOptions(tr("Populate All"), QString::fromUtf8("populateAll"),
                                           tr("Adds Populate Paths to the prims the input populates and removes "
                                              "Remove Populate Paths."),
                                           tr("Populates Populate Paths only, whatever the input populates. Empty "
                                              "populates nothing."),
                                           tr("Populates every prim.")));
    _populatePaths = createPaths(tr("Populate Paths"), kUSDConfigureStageParamPopulatePaths,
                                 tr("Prim paths, one per line, populated with their ancestors and descendants. A path "
                                    "that names no prim is kept for when one comes."));
    _removePopulatePaths = createPaths(tr("Remove Populate Paths"), kUSDConfigureStageParamRemovePopulatePaths,
                                       tr("Prim paths, one per line, that Add and Remove takes out of the population, "
                                          "with the populated paths below them. A path below a populated one cannot "
                                          "be taken out of it, and is reported."));

    _loadMode = createMode(tr("Load Mode"), kUSDConfigureStageParamLoadMode,
                           tr("How the payloads the stage loads change from the input scene's."),
                           modeOptions(tr("Load All"), QString::fromUtf8("loadAll"),
                                       tr("Applies Load Rules and unloads Remove Load Paths over the payloads the "
                                          "input loads."),
                                       tr("Loads no payload but those Load Rules name, and unloads Remove Load Paths."),
                                       tr("Loads every payload.")));
    _loadRules = createTable(tr("Load Rules"), kUSDConfigureStageParamLoadRules,
                             tr("Prim paths and the payloads loaded there: All loads the payload at the path and every "
                                "one below it, Only the one at the path, None none at or below it. The rule of the "
                                "nearest path at or above a prim decides. A later row for a path replaces an "
                                "earlier one."),
                             { KnobRowTable::Column { "Path", "path", "" },
                               KnobRowTable::Column { "Rule", "rule", kRuleAll, { ChoiceOption(kRuleAll, tr("All").toStdString(), tr("The payload at the path and every one below it.").toStdString()), ChoiceOption(kRuleOnly, tr("Only").toStdString(), tr("The payload at the path, none below it.").toStdString()), ChoiceOption(kRuleNone, tr("None").toStdString(), tr("No payload at or below the path.").toStdString()) } } });
    _removeLoadPaths = createPaths(tr("Remove Load Paths"), kUSDConfigureStageParamRemoveLoadPaths,
                                   tr("Prim paths, one per line, where no payload at or below is loaded."));

    _muteMode = createMode(tr("Mute Mode"), kUSDConfigureStageParamMuteMode,
                           tr("How the file layers the stage mutes change from the input scene's. A muted layer "
                              "composes as if it were not there."),
                           modeOptions(tr("Unmute All"), QString::fromUtf8("unmuteAll"),
                                       tr("Mutes Mute Paths along with the layers the input mutes, and unmutes "
                                          "Unmute Paths."),
                                       tr("Mutes Mute Paths only."),
                                       tr("Mutes no layer.")));
    _mutePaths = createPaths(tr("Mute Paths"), kUSDConfigureStageParamMutePaths,
                             tr("File layers to mute, one per line, by the identifier the stage uses: the resolved "
                                "path the Load Masks popup of the Scene Graph lists."));
    _unmutePaths = createPaths(tr("Unmute Paths"), kUSDConfigureStageParamUnmutePaths,
                               tr("File layers, one per line, that Add and Remove unmutes."));

    _variantFallbacks = createTable(tr("Variant Fallbacks"), kUSDConfigureStageParamVariantFallbacks,
                                    tr("Variant selections to fall back on, for a prim that has the variant set and no "
                                       "selection for it anywhere in its composition. Fallback Selections lists "
                                       "variant names, the first one the prim's set has winning. A row replaces the "
                                       "input's fallbacks for its set; one with no selections removes them."),
                                    { KnobRowTable::Column { "Enable", "enable", kEnableOn, { ChoiceOption(kEnableOn, tr("On").toStdString(), ""), ChoiceOption(kEnableOff, tr("Off").toStdString(), "") } },
                                      KnobRowTable::Column { "Variant Set Name", "variantSet", "" },
                                      KnobRowTable::Column { "Fallback Selections", "selections", "" } });
} // USDConfigureStage::initializeKnobs

SceneLoadSetPtr
USDConfigureStage::configure(const SceneLoadSetPtr& input,
                             std::vector<std::string>* warnings,
                             std::string* error) const
{
    SceneLoadSet::Masks masks = input ? input->getMasks() : SceneLoadSet::Masks();
    std::vector<SceneLoadSet::Entry> entries = input ? input->getEntries() : std::vector<SceneLoadSet::Entry>();
    std::vector<std::string> warned;
    const auto readString = [](const KnobStringWPtr& weak) {
        const KnobStringPtr knob = weak.lock();

        return knob ? knob->getValue() : std::string();
    };
    const auto readTable = [](const KnobRowTableWPtr& weak) {
        std::list<std::vector<std::string>> rows;
        const KnobRowTablePtr knob = weak.lock();
        if (knob) {
            knob->getTable(&rows);
        }

        return rows;
    };

    const ModeEnum populate = modeOf(_populateMode);
    if (populate == eModeAddAndRemove) {
        std::vector<std::string> added;
        std::vector<std::string> removed;
        if (!parsePrimPaths(readString(_populatePaths), tr("Populate Paths"), &added, error) || !parsePrimPaths(readString(_removePopulatePaths), tr("Remove Populate Paths"), &removed, error)) {
            return input;
        }
        if (masks.populationMasked) {
            masks.populationPaths.insert(masks.populationPaths.end(), added.begin(), added.end());
            for (const std::string& path : removed) {
                std::vector<std::string> kept;
                for (const std::string& populated : masks.populationPaths) {
                    if (!isAtOrBelow(populated, path)) {
                        kept.push_back(populated);
                    }
                }
                masks.populationPaths.swap(kept);
                for (const std::string& populated : masks.populationPaths) {
                    if (isAtOrBelow(path, populated)) {
                        warned.push_back(tr("%1 stays populated: it lies under %2, which is populated with every prim below it.")
                                             .arg(QString::fromStdString(path))
                                             .arg(QString::fromStdString(populated))
                                             .toStdString());
                        break;
                    }
                }
            }
        } else if (!removed.empty()) {
            warned.push_back(tr("The input populates every prim, which Remove Populate Paths cannot take prims out of: "
                                "set Populate Mode to Set and list the prims to keep.")
                                 .toStdString());
        }
    } else if (populate == eModeSet) {
        std::vector<std::string> paths;
        if (!parsePrimPaths(readString(_populatePaths), tr("Populate Paths"), &paths, error)) {
            return input;
        }
        masks.populationMasked = true;
        masks.populationPaths = paths;
    } else if (populate == eModeClear) {
        masks.populationMasked = false;
        masks.populationPaths.clear();
    }

    const ModeEnum load = modeOf(_loadMode);
    if ((load == eModeAddAndRemove) || (load == eModeSet)) {
        std::vector<SceneLoadSet::Entry> rules;
        if (load == eModeSet) {
            rules = SceneLoadSet::none().getEntries();
        } else {
            rules = entries;
        }
        int row = 0;
        for (const std::vector<std::string>& cells : readTable(_loadRules)) {
            ++row;
            const std::string path = cells.empty() ? std::string() : QString::fromStdString(cells[0]).trimmed().toStdString();
            if (path.empty()) {
                continue;
            }
            if (!isPrimPath(path)) {
                *error = tr("Load Rules, row %1: \"%2\" is not an absolute prim path.").arg(row).arg(QString::fromStdString(path)).toStdString();

                return input;
            }
            const std::string rule = (cells.size() > 1) ? cells[1] : std::string(kRuleAll);
            SceneLoadSet::Entry entry;
            entry.path = path;
            if (rule == kRuleOnly) {
                entry.rule = SceneLoadSet::eRuleOnly;
            } else if (rule == kRuleNone) {
                entry.rule = SceneLoadSet::eRuleNone;
            } else {
                entry.rule = SceneLoadSet::eRuleAll;
            }
            rules.push_back(entry);
        }
        std::vector<std::string> unloaded;
        if (!parsePrimPaths(readString(_removeLoadPaths), tr("Remove Load Paths"), &unloaded, error)) {
            return input;
        }
        for (const std::string& path : unloaded) {
            SceneLoadSet::Entry entry;
            entry.path = path;
            entry.rule = SceneLoadSet::eRuleNone;
            rules.push_back(entry);
        }
        entries = rules;
    } else if (load == eModeClear) {
        entries.clear();
    }

    const ModeEnum mute = modeOf(_muteMode);
    if (mute == eModeAddAndRemove) {
        const std::vector<std::string> added = splitLines(readString(_mutePaths));
        const std::vector<std::string> removed = splitLines(readString(_unmutePaths));
        std::set<std::string> muted(masks.mutedLayers.begin(), masks.mutedLayers.end());
        muted.insert(added.begin(), added.end());
        for (const std::string& layer : removed) {
            muted.erase(layer);
        }
        masks.mutedLayers.assign(muted.begin(), muted.end());
    } else if (mute == eModeSet) {
        masks.mutedLayers = splitLines(readString(_mutePaths));
    } else if (mute == eModeClear) {
        masks.mutedLayers.clear();
    }

    int row = 0;
    for (const std::vector<std::string>& cells : readTable(_variantFallbacks)) {
        ++row;
        if (cells.empty() || (cells[0] == kEnableOff)) {
            continue;
        }
        const std::string setName = (cells.size() > 1) ? QString::fromStdString(cells[1]).trimmed().toStdString() : std::string();
        if (setName.empty()) {
            continue;
        }
        std::string whyNot;
        if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(setName).IsAllowed(&whyNot)) {
            *error = tr("Variant Fallbacks, row %1: \"%2\" is not a valid variant set name: %3")
                         .arg(row)
                         .arg(QString::fromStdString(setName))
                         .arg(QString::fromStdString(whyNot))
                         .toStdString();

            return input;
        }
        const std::vector<std::string> selections = (cells.size() > 2) ? splitWords(cells[2]) : std::vector<std::string>();
        if (selections.empty()) {
            masks.variantFallbacks.erase(setName);
        } else {
            masks.variantFallbacks[setName] = selections;
        }
    }

    if (warnings) {
        warnings->insert(warnings->end(), warned.begin(), warned.end());
    }

    return SceneLoadSet::withMasks(SceneLoadSet::minimal(entries), masks);
} // USDConfigureStage::configure

void
USDConfigureStage::setFromLoadSet(const SceneLoadSet& loadSet)
{
    const SceneLoadSet::Masks& masks = loadSet.getMasks();
    KnobChoicePtr populateMode = _populateMode.lock();
    KnobStringPtr populatePaths = _populatePaths.lock();
    KnobStringPtr removePopulatePaths = _removePopulatePaths.lock();
    KnobChoicePtr loadMode = _loadMode.lock();
    KnobRowTablePtr loadRules = _loadRules.lock();
    KnobStringPtr removeLoadPaths = _removeLoadPaths.lock();
    KnobChoicePtr muteMode = _muteMode.lock();
    KnobStringPtr mutePaths = _mutePaths.lock();
    KnobStringPtr unmutePaths = _unmutePaths.lock();
    KnobRowTablePtr variantFallbacks = _variantFallbacks.lock();
    if (!populateMode || !populatePaths || !removePopulatePaths || !loadMode || !loadRules || !removeLoadPaths || !muteMode || !mutePaths || !unmutePaths || !variantFallbacks) {
        return;
    }

    populateMode->setValue(masks.populationMasked ? (int)eModeSet : (int)eModeClear);
    populatePaths->setValue(joinLines(masks.populationPaths));
    removePopulatePaths->setValue(std::string());

    std::list<std::vector<std::string>> rules;
    for (const SceneLoadSet::Entry& entry : loadSet.getEntries()) {
        const char* rule = (entry.rule == SceneLoadSet::eRuleOnly) ? kRuleOnly : (entry.rule == SceneLoadSet::eRuleNone) ? kRuleNone
                                                                                                                         : kRuleAll;
        rules.push_back({ entry.path, rule });
    }
    loadMode->setValue(rules.empty() ? (int)eModeClear : (int)eModeSet);
    loadRules->setTable(rules);
    removeLoadPaths->setValue(std::string());

    muteMode->setValue((int)eModeSet);
    mutePaths->setValue(joinLines(masks.mutedLayers));
    unmutePaths->setValue(std::string());

    std::list<std::vector<std::string>> fallbacks;
    for (const std::pair<const std::string, std::vector<std::string>>& fallback : masks.variantFallbacks) {
        std::string selections;
        for (const std::string& variant : fallback.second) {
            if (!selections.empty()) {
                selections += ' ';
            }
            selections += variant;
        }
        fallbacks.push_back({ kEnableOn, fallback.first, selections });
    }
    variantFallbacks->setTable(fallbacks);
} // USDConfigureStage::setFromLoadSet

StatusEnum
USDConfigureStage::renderScene(const SceneRenderActionArgs& args,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);

    if (upstream.isEmpty()) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    std::vector<std::string> warnings;
    const SceneLoadSetPtr config = configure(SceneOps::getStageConfig(upstream), &warnings, errorMessage);
    if (!errorMessage->empty()) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const ScenePayload configured = SceneOps::withStageConfig(upstream, config);

    // Only the sets this node's rows name, those it removes holding no selections: an upstream
    // node authored its own.
    SceneLoadSet::VariantFallbacks own;
    {
        std::list<std::vector<std::string>> rows;
        if (const KnobRowTablePtr table = _variantFallbacks.lock()) {
            table->getTable(&rows);
        }
        for (const std::vector<std::string>& cells : rows) {
            if ((cells.size() < 2) || (cells[0] == kEnableOff)) {
                continue;
            }
            const std::string setName = QString::fromStdString(cells[1]).trimmed().toStdString();
            if (setName.empty()) {
                continue;
            }
            std::vector<std::string>& selections = own[setName];
            if (config) {
                const SceneLoadSet::VariantFallbacks::const_iterator fallback = config->getVariantFallbacks().find(setName);
                selections = (fallback != config->getVariantFallbacks().end()) ? fallback->second : std::vector<std::string>();
            }
        }
    }
    Selections selections;
    if (!own.empty()) {
        // Within what the evaluation loads, so a viewer's unloaded payloads stay unread; the
        // stages composing the scene fall back inside them once they load.
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(configured, args.context.loadSet, errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        selections = findFallbackSelections(stage, own);
    }

    if (selections.empty()) {
        *outputScene = configured;
    } else {
        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
        for (const Selections::value_type& prim : selections) {
            facts.appendString(prim.first.GetString());
            for (const std::pair<const std::string, std::string>& selection : prim.second) {
                facts.appendString(selection.first);
                facts.appendString(selection.second);
            }
        }
        SceneLayerMemo::AuthorFunc author = [selections](const SceneLayerEdit& edit,
                                                         std::string* error) {
            SceneNodeAuthoring::authorLayerMetadata(edit);
            SceneOps::markFallbackLayer(edit.layer);
            for (const Selections::value_type& prim : selections) {
                PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, prim.first);
                if (!spec) {
                    *error = tr("USD could not author over %1.").arg(QString::fromStdString(prim.first.GetString())).toStdString();

                    return false;
                }
                for (const std::pair<const std::string, std::string>& selection : prim.second) {
                    if (selection.second.empty()) {
                        spec->BlockVariantSelection(selection.first);
                    } else {
                        spec->SetVariantSelection(selection.first, selection.second);
                    }
                }
            }

            return true;
        };
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = false;
        ScenePayload layered;
        if (!emitSceneLayer(configured, reads, author, &layered, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        *outputScene = SceneOps::withStageConfig(layered, config);
    }

    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        QStringList lines;
        for (const std::string& warning : warnings) {
            lines.push_back(QString::fromStdString(warning));
        }
        setPersistentMessage(eMessageTypeWarning, lines.join(QString::fromUtf8("\n")).toStdString());
    }

    return eStatusOK;
} // USDConfigureStage::renderScene

NATRON_NAMESPACE_EXIT
