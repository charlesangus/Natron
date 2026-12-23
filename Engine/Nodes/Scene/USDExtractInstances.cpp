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

#include "USDExtractInstances.h"

#include <algorithm>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/InstanceExtraction.h"
#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

namespace {
// The viewers and renders whose reads are kept at once.
const std::size_t kReadCacheEntries = 4;

struct InstancesRead {
    InstanceExtraction::Extraction extraction;
    // What SceneEvaluationContext::reach takes.
    std::vector<std::string> loadReach;
};

typedef std::shared_ptr<const InstancesRead> InstancesReadPtr;
} // anonymous namespace

struct USDExtractInstances::ReadCache {
    std::mutex mutex;
    // Most recently used first.
    std::list<std::pair<U64, InstancesReadPtr>> entries;
    U64 readCount = 0;

    InstancesReadPtr find(U64 key)
    {
        std::lock_guard<std::mutex> lock(mutex);

        for (std::list<std::pair<U64, InstancesReadPtr>>::iterator it = entries.begin(); it != entries.end(); ++it) {
            if (it->first == key) {
                entries.splice(entries.begin(), entries, it);

                return entries.front().second;
            }
        }
        ++readCount;

        return InstancesReadPtr();
    }

    void store(U64 key,
               const InstancesReadPtr& read)
    {
        std::lock_guard<std::mutex> lock(mutex);

        entries.push_front(std::make_pair(key, read));
        if (entries.size() > kReadCacheEntries) {
            entries.pop_back();
        }
    }
};

USDExtractInstances::USDExtractInstances(NodePtr node)
    : NativeEffectBase(node)
    , _readCache(new ReadCache)
{
}

USDExtractInstances::~USDExtractInstances()
{
}

U64
USDExtractInstances::getReadCount() const
{
    std::lock_guard<std::mutex> lock(_readCache->mutex);

    return _readCache->readCount;
}

const NodeSpec*
USDExtractInstances::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDExtractInstances::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    const auto addChoice = [this, &page](const QString& label,
                                         const char* name,
                                         const std::vector<ChoiceOption>& options,
                                         int defaultValue,
                                         const QString& toolTip) {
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
    const auto addString = [this, &page](const QString& label,
                                         const char* name,
                                         const std::string& defaultValue,
                                         KnobString::PrimPathHintEnum hint,
                                         const QString& toolTip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setPrimPathHint(hint);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    _type = addChoice(tr("Type"), kUSDExtractInstancesParamType,
                      { ChoiceOption("pointInstancer", tr("Point Instancer").toStdString(),
                                     tr("Extracts instances of point instancers, named by index.").toStdString()),
                        ChoiceOption("nativeInstances", tr("Native Instances").toStdString(),
                                     tr("Extracts instanceable prims, named by path.").toStdString()) },
                      (int)eTypePointInstancer,
                      tr("The kind of instances to extract."));
    _instances.create(this, page, kUSDExtractInstancesParamInstances, tr("Instances"),
                      tr("The instances to extract. For point instances, write the path of the instancer, then their indices in "
                         "angle brackets: /World/inst<3> is one instance, /World/inst<0 2-5> several, and /World/inst<*> every one. The "
                         "first instance is 0, counted at the first frame of the project's frame range, or at Frame when Freeze "
                         "Extraction is on, and followed by its id at other frames. An instancer without angle brackets gives all of its instances. For native instances, "
                         "write the paths of the instanceable prims, or a pattern such as /World/tree*; other prims are "
                         "skipped with a warning."));
    _instances.getKnob()->setInstanceSelectorHint(true);
    _primPath = addString(tr("Prim Path"), kUSDExtractInstancesParamPrimPath, "/extracted", KnobString::ePrimPathHintPath,
                          tr("The prim the extracted prims go under. It is created when the scene does not have it. Point "
                             "instances go under it in a prim named after their instancer, such as "
                             "/extracted/inst/instance_3, and native instances right under it with their own names."));
    _primName = addString(tr("Prim Name"), kUSDExtractInstancesParamPrimName, "", KnobString::ePrimPathHintNone,
                          tr("What the extracted prims' names start with, before an underscore and their index. Instances that "
                             "appear later are numbered on from those of the first frame. Leave it empty for \"instance\". Native "
                             "instances keep their own names when it is empty, and are otherwise numbered from 0 in the order "
                             "of their paths."));
    _flattenHierarchy = addBool(tr("Flatten Hierarchy"), kUSDExtractInstancesParamFlattenHierarchy, false,
                                tr("Puts the extracted prims right under Prim Path, without a prim for each instancer. "
                                   "Extracting the same index from several instancers is then an error. Native instances always go "
                                   "right under Prim Path."));
    _prototype = addChoice(tr("Prototype"), kUSDExtractInstancesParamPrototype,
                           { ChoiceOption("fromInstances", tr("From Instances").toStdString(),
                                          tr("What each instance draws: its prototype, or the native instance itself.").toStdString()),
                             ChoiceOption("fromExistingPrimitives", tr("From Existing Primitives").toStdString(),
                                          tr("The prim at Prototype Prim, for every instance.").toStdString()) },
                           (int)ePrototypeFromInstances,
                           tr("What the extracted prims are copies of."));
    _prototypePrim = addString(tr("Prototype Prim"), kUSDExtractInstancesParamPrototypePrim, "", KnobString::ePrimPathHintPath,
                               tr("The prim to put in the place of each instance when Prototype is From Existing Primitives, such "
                                  "as a more detailed model. Its own transform is replaced by that of the instance. Prim Path "
                                  "cannot be at or inside it."));
    _modifySource = addChoice(tr("Modify Source"), kUSDExtractInstancesParamModifySource,
                              { ChoiceOption("doNotModify", tr("Do Not Modify").toStdString(),
                                             tr("Leaves it as it is.").toStdString()),
                                ChoiceOption("hideSourcePrimitive", tr("Hide Source Primitive").toStdString(),
                                             tr("Makes it invisible, so that only its copies are drawn. Instances left in the scene "
                                                "that draw it are hidden too.")
                                                 .toStdString()) },
                              (int)eModifySourceDoNotModify,
                              tr("What happens to the prim at Prototype Prim when Prototype is From Existing Primitives."));
    _makeInstanceable = addBool(tr("Make Instanceable"), kUSDExtractInstancesParamMakeInstanceable, false,
                                tr("Makes the extracted prims native instances: they draw faster when many share a prototype, but "
                                   "the prims below them cannot be edited. Copies of native instances only share a prototype "
                                   "when Prototype is From Existing Primitives."));
    _bindMaterials = addBool(tr("Bind Materials"), kUSDExtractInstancesParamBindMaterials, false,
                             tr("Binds the material that applies to the source instance to its extracted prim. Turn it on when "
                                "the material is bound on or above the instancer, or above the native instance; one bound inside "
                                "what is copied follows by itself."));
    _deactivateExtractedInstancers = addBool(tr("Deactivate Extracted Instancers"), kUSDExtractInstancesParamDeactivateExtractedInstancers, false,
                                             tr("Makes a point instancer inactive when all of its instances are extracted, unless something inside it is "
                                                "still used elsewhere."));
    _scalarPrimvars = addBool(tr("Scalar Primvars"), kUSDExtractInstancesParamScalarPrimvars, true,
                              tr("Gives an extracted prim a single value, instead of an array of one, for each primvar of the "
                                 "instancer that has one value per instance and no authored element size. Primvars that USD defines as arrays, "
                                 "such as displayColor and displayOpacity, always stay arrays."));
    _sourceMode = addChoice(tr("Source Mode"), kUSDExtractInstancesParamSourceMode,
                            { ChoiceOption("hide", tr("Hide").toStdString(),
                                           tr("Makes them invisible: point instances through invisibleIds, native instances through "
                                              "visibility.")
                                               .toStdString()),
                              ChoiceOption("deactivate", tr("Deactivate").toStdString(),
                                           tr("Makes them inactive: point instances through inactiveIds, native instances through "
                                              "active.")
                                               .toStdString()) },
                            (int)eSourceModeHide,
                            tr("How the source instances are removed, so that they are not drawn along with the extracted prims."));
    _freezeExtraction = addBool(tr("Freeze Extraction"), kUSDExtractInstancesParamFreezeExtraction, false,
                                tr("Extracts the instances once, as they are at Frame, and leaves the extracted prims still. When "
                                   "off, the extracted prims follow the motion of their instances. What moves inside a prototype "
                                   "moves either way."));

    KnobDoublePtr frame = createKnob<KnobDouble>(tr("Frame"));
    frame->setName(kUSDExtractInstancesParamFrame);
    frame->setHintToolTip(tr("The project frame the instances are extracted at when Freeze Extraction is on. An animated Frame is read at the project's first frame."));
    frame->setDefaultValue(1.);
    page->addKnob(frame);
    _frame = frame;

    refreshEnabledKnobs();
} // USDExtractInstances::initializeKnobs

void
USDExtractInstances::refreshEnabledKnobs()
{
    KnobChoicePtr type = _type.lock();
    KnobChoicePtr prototype = _prototype.lock();
    KnobBoolPtr freezeExtraction = _freezeExtraction.lock();
    const bool pointInstances = type && (type->getValue() == (int)eTypePointInstancer);
    const bool existingPrototype = prototype && (prototype->getValue() == (int)ePrototypeFromExistingPrimitives);
    const bool frozen = freezeExtraction && freezeExtraction->getValue();
    const std::pair<KnobIPtr, bool> states[] = {
        { _prototypePrim.lock(), existingPrototype },
        { _modifySource.lock(), existingPrototype },
        { _flattenHierarchy.lock(), pointInstances },
        { _deactivateExtractedInstancers.lock(), pointInstances },
        { _scalarPrimvars.lock(), pointInstances },
        { _frame.lock(), frozen },
    };

    for (const std::pair<KnobIPtr, bool>& state : states) {
        if (state.first) {
            state.first->setAllDimensionsEnabled(state.second);
        }
    }
}

void
USDExtractInstances::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

bool
USDExtractInstances::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum /*reason*/,
                                 ViewSpec /*view*/,
                                 double /*time*/,
                                 bool /*originatedFromMainThread*/)
{
    if ((k == _type.lock().get()) || (k == _prototype.lock().get()) || (k == _freezeExtraction.lock().get())) {
        refreshEnabledKnobs();

        return true;
    }

    return false;
}

StatusEnum
USDExtractInstances::renderScene(const SceneRenderActionArgs& args,
                                 ScenePayload* outputScene,
                                 std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const auto fail = [this, errorMessage]() {
        // Aborted reads and authoring leave it empty.
        if (!errorMessage->empty()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
    };
    const auto passThrough = [this, &upstream, outputScene](const std::string& warning) {
        *outputScene = upstream;
        if (warning.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warning);
        }

        return eStatusOK;
    };

    // Taken before any knob is read, so that an edit meanwhile leaves the layer unmemoized.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return fail();
    }
    KnobChoicePtr typeKnob = _type.lock();
    KnobStringPtr primPathKnob = _primPath.lock();
    KnobStringPtr primNameKnob = _primName.lock();
    KnobBoolPtr flattenKnob = _flattenHierarchy.lock();
    KnobChoicePtr prototypeKnob = _prototype.lock();
    KnobStringPtr prototypePrimKnob = _prototypePrim.lock();
    KnobChoicePtr modifySourceKnob = _modifySource.lock();
    KnobChoicePtr sourceModeKnob = _sourceMode.lock();
    KnobBoolPtr makeInstanceableKnob = _makeInstanceable.lock();
    KnobBoolPtr bindMaterialsKnob = _bindMaterials.lock();
    KnobBoolPtr deactivateExtractedKnob = _deactivateExtractedInstancers.lock();
    KnobBoolPtr scalarPrimvarsKnob = _scalarPrimvars.lock();
    KnobBoolPtr freezeExtractionKnob = _freezeExtraction.lock();
    KnobDoublePtr frameKnob = _frame.lock();
    if (!typeKnob || !primPathKnob || !primNameKnob || !flattenKnob || !prototypeKnob || !prototypePrimKnob || !modifySourceKnob
        || !sourceModeKnob || !makeInstanceableKnob || !bindMaterialsKnob || !deactivateExtractedKnob || !scalarPrimvarsKnob || !freezeExtractionKnob || !frameKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    const std::string text = _instances.getExpression();
    const bool native = typeKnob->getValue() == (int)eTypeNativeInstances;

    std::string pattern;
    std::vector<InstanceSelector::Entry> bracketed;
    PrimSelector::Reach patternReach;
    if (native) {
        pattern = text;
    } else if (!InstanceSelector::split(text, &pattern, &bracketed, errorMessage)) {
        return fail();
    }
    if (!PrimSelector::getReach(pattern, &patternReach, errorMessage)) {
        return fail();
    }
    const bool hasPattern = !PrimSelector::isBlank(pattern);
    InstanceExtraction::Settings settings;
    if (!SceneNodeAuthoring::getPrimPath(primPathKnob, &settings.primPath, errorMessage)) {
        return fail();
    }
    if (upstream.isEmpty() || (!hasPattern && bracketed.empty())) {
        return passThrough(std::string());
    }
    if (prototypeKnob->getValue() == (int)ePrototypeFromExistingPrimitives) {
        if (prototypePrimKnob->getValue().empty()) {
            *errorMessage = tr("Prototype Prim is empty. Set it to the prim that replaces the instances.").toStdString();

            return fail();
        }
        if (!SceneNodeAuthoring::getPrimPath(prototypePrimKnob, &settings.prototypePrim, errorMessage)) {
            return fail();
        }
        settings.hidesPrototypePrim = modifySourceKnob->getValue() == (int)eModifySourceHide;
    }
    settings.primName = primNameKnob->getValue();
    settings.flatten = flattenKnob->getValue();
    settings.removal = (sourceModeKnob->getValue() == (int)eSourceModeDeactivate) ? InstanceAuthoring::eRemovalDeactivate : InstanceAuthoring::eRemovalHide;
    settings.makeInstanceable = makeInstanceableKnob->getValue();
    settings.bindMaterials = bindMaterialsKnob->getValue();
    settings.deactivateExtracted = deactivateExtractedKnob->getValue();
    settings.scalarPrimvars = scalarPrimvarsKnob->getValue();
    std::vector<double> frames;
    const bool frozen = freezeExtractionKnob->getValue();
    if (frozen) {
        frames.push_back(frameKnob->getValueAtTime(layerKey.firstFrame));
    } else {
        SceneLayerEdit range;
        range.firstFrame = layerKey.firstFrame;
        range.lastFrame = layerKey.lastFrame;
        frames = SceneNodeAuthoring::getSampleFrames(range);
    }
    const std::function<bool()> abortedFunc = [this]() {
        return aborted();
    };

    ContentHasher keyHasher;
    keyHasher.appendU64(layerKey.nodeDigest);
    keyHasher.appendDouble(layerKey.firstFrame);
    keyHasher.appendDouble(layerKey.lastFrame);
    keyHasher.appendBool(frozen);
    keyHasher.appendDouble(frames.front());
    keyHasher.appendDouble(layerKey.framesPerSecond);
    keyHasher.appendU64(upstream.getContentHash());
    keyHasher.appendDouble(upstream.getMetadata().timeCodesPerSecond);
    keyHasher.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        keyHasher.appendU64(args.context.loadSet->getHash());
    }
    const U64 readKey = keyHasher.finalize();
    InstancesReadPtr read = _readCache->find(readKey);
    if (read) {
        if (args.context.reach) {
            args.context.reach->add(read->loadReach);
        }
    } else {
        SceneQueryPool::Lease lease;
        std::vector<PXR_NS::SdfPath> nativePaths;
        std::map<std::string, InstanceSelector::Entry> entries;
        for (const InstanceSelector::Entry& entry : bracketed) {
            entries[entry.path] = entry;
        }
        const auto addWhole = [&entries, &nativePaths, native](const std::string& path) {
            if (native) {
                nativePaths.push_back(PXR_NS::SdfPath(path));

                return;
            }
            InstanceSelector::Entry& entry = entries[path];
            entry.path = path;
            entry.all = true;
        };
        std::string patternWarning;
        if (patternReach.literalOnly) {
            // Not matched as a pattern, so that a path to what cannot be extracted is reported.
            for (const std::string& path : patternReach.literals) {
                addWhole(path);
            }
        } else if (hasPattern) {
            SceneNodeAuthoring::PatternMatches found;
            // Of a pattern for native instances, all other matches are reported.
            const SceneNodeAuthoring::PatternFilter filter = native ? SceneNodeAuthoring::PatternFilter() : [](const PXR_NS::UsdPrim& prim) {
                return prim.IsA<PXR_NS::UsdGeomPointInstancer>();
            };
            if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, native ? 1 : 0, filter, &lease, &found, errorMessage)) {
                return fail();
            }
            for (const PXR_NS::SdfPath& path : found.paths) {
                addWhole(path.GetString());
            }
            if (found.paths.empty()) {
                patternWarning = (native ? tr("The pattern \"%1\" selects no loaded prim.") : tr("The pattern \"%1\" selects no loaded point instancer."))
                                     .arg(QString::fromStdString(pattern))
                                     .toStdString();
            }
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }

            return fail();
        }

        std::vector<InstanceSelector::Entry> selected;
        for (const std::pair<const std::string, InstanceSelector::Entry>& entry : entries) {
            selected.push_back(entry.second);
        }
        const double framesPerSecond = layerKey.framesPerSecond;
        const std::function<double(double)> frameToTime = [&upstream, framesPerSecond](double frame) {
            return SceneOps::frameToTimeCode(upstream, frame, framesPerSecond);
        };
        std::shared_ptr<InstancesRead> fresh = std::make_shared<InstancesRead>();
        std::sort(nativePaths.begin(), nativePaths.end());
        nativePaths.erase(std::unique(nativePaths.begin(), nativePaths.end()), nativePaths.end());
        const bool ok = native
            ? InstanceExtraction::readNativeInstances(stage, nativePaths, settings, frames, frameToTime, abortedFunc, &fresh->extraction, errorMessage)
            : InstanceExtraction::readPointInstances(stage, selected, settings, frames, frameToTime, abortedFunc, &fresh->extraction, errorMessage);
        if (!patternWarning.empty()) {
            fresh->extraction.warnings.push_back(patternWarning);
        }
        std::vector<std::string> readPaths = fresh->extraction.readPaths;
        if (hasPattern) {
            readPaths.insert(readPaths.end(), patternReach.prefixes.begin(), patternReach.prefixes.end());
        }
        std::sort(readPaths.begin(), readPaths.end());
        readPaths.erase(std::unique(readPaths.begin(), readPaths.end()), readPaths.end());
        fresh->loadReach = SceneOps::getLoadReach(stage, readPaths);
        // Loading what a failed read did not find can be what makes the next one work.
        if (args.context.reach) {
            args.context.reach->add(fresh->loadReach);
        }
        if (!ok) {
            return fail();
        }
        read = fresh;
        SceneLayerMemo::Key keyNow;
        std::string ignored;
        if (getSceneLayerKey(SceneLayerReads(), &keyNow, &ignored) && (keyNow == layerKey)) {
            _readCache->store(readKey, read);
        }
    }

    const InstanceExtraction::Extraction& extraction = read->extraction;
    std::string warning;
    for (const std::string& sentence : extraction.warnings) {
        if (!warning.empty()) {
            warning += '\n';
        }
        warning += sentence;
    }
    if (extraction.prims.empty()) {
        return passThrough(warning + '\n' + tr("No instance is extracted, and the scene is passed through unchanged.").toStdString());
    }

    const SceneLayerMemo::AuthorFunc author = [read, abortedFunc](const SceneLayerEdit& edit,
                                                                  std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);

        return InstanceExtraction::authorExtraction(edit, read->extraction, abortedFunc, error);
    };
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(extraction.digest);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = !extraction.frames.empty();
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        return fail();
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    return eStatusOK;
} // USDExtractInstances::renderScene

NATRON_NAMESPACE_EXIT
