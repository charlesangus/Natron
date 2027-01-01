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

#include "CurveNetKeyed.h"

#include <cctype>
#include <cstddef>
#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kKeyedPage = "Controls";
const char* const kCurveHint = "A curve of this node: its keyframes make the curve, read at the frame of each sample.";

NetworkNodeLayout
keyedLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_KEYED;
    layout.label = "Keyed Curves";
    layout.description = "Makes curves from keyframes it holds, one animated parameter per curve on the Keyed Curves page. "
                         "A connected input is added to the curves of the same name.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetKeyed.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kKeyedPage };
    layout.searchAliases = { "keyed", "keyframes", "animation", "layer" };
    layout.buildEffect = &CurveNetKeyed::BuildEffect;
    layout.attributes = { CurveNetGenerator::inputAttribute(kCurveNetKeyedParamIn, kKeyedPage) };
    layout.defaultPorts = { kCurveNetKeyedParamIn };
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout);

    return layout;
}

bool
isIdentifier(const std::string& name)
{
    if (name.empty() || !(std::isalpha((unsigned char)name[0]) || (name[0] == '_'))) {
        return false;
    }
    for (const char c : name) {
        if (!(std::isalnum((unsigned char)c) || (c == '_'))) {
            return false;
        }
    }

    return true;
}

bool
isCurveKnob(const KnobIPtr& knob)
{
    if (!knob || !knob->isUserKnob() || (knob->getDimension() != 1) || !std::dynamic_pointer_cast<KnobDouble>(knob)) {
        return false;
    }
    const KnobIPtr parent = knob->getParentKnob();

    return parent && (parent->getName() == kCurveNetKeyedPage);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetKeyed::BuildEffect(NodePtr node)
{
    return new CurveNetKeyed(node);
}

CurveNetKeyed::CurveNetKeyed(NodePtr node)
    : CurveNetNode(node)
    , _curves(std::make_shared<const Curves>())
{
}

CurveNetKeyed::~CurveNetKeyed()
{
}

bool
CurveNetKeyed::isValidCurveName(const std::string& name,
                                std::string* error) const
{
    if (!isIdentifier(name)) {
        *error = "\"" + name + "\" is not a curve name: it must start with a letter or _ and hold only letters, digits and _";

        return false;
    }
    const KnobIPtr existing = getKnobByName(name);
    if (existing && !isCurveKnob(existing)) {
        *error = "\"" + name + "\" is the name of a parameter of " + getScriptName_mt_safe();

        return false;
    }

    return true;
}

std::vector<std::string>
CurveNetKeyed::getCurveNames() const
{
    std::vector<std::string> names;
    const KnobsVec knobs = getKnobs_mt_safe();

    for (const KnobIPtr& knob : knobs) {
        if (isCurveKnob(knob)) {
            names.push_back(knob->getName());
        }
    }

    return names;
}

KnobDoublePtr
CurveNetKeyed::getCurveKnob(const std::string& name) const
{
    const KnobIPtr knob = getKnobByName(name);

    return isCurveKnob(knob) ? std::dynamic_pointer_cast<KnobDouble>(knob) : KnobDoublePtr();
}

KnobPagePtr
CurveNetKeyed::curvesPage(bool create)
{
    KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(kCurveNetKeyedPage));

    if (!page && create) {
        page = createPageKnob(kCurveNetKeyedPage, "Keyed Curves", true);
    }

    return page;
}

void
CurveNetKeyed::onCurvesChanged()
{
    recreateUserKnobs(true);
}

void
CurveNetKeyed::publishCurves()
{
    std::shared_ptr<Curves> curves = std::make_shared<Curves>();
    const KnobsVec knobs = getKnobs_mt_safe();

    for (const KnobIPtr& knob : knobs) {
        if (isCurveKnob(knob)) {
            curves->names.push_back(knob->getName());
            curves->knobs.push_back(knob);
        }
    }
    std::lock_guard<std::mutex> lock(_curvesMutex);
    _curves = curves;
}

std::shared_ptr<const CurveNetKeyed::Curves>
CurveNetKeyed::getPublishedCurves() const
{
    std::lock_guard<std::mutex> lock(_curvesMutex);

    return _curves;
}

void
CurveNetKeyed::onUserKnobsChanged()
{
    publishCurves();
    if (const NodePtr node = getNode()) {
        node->markHashDirty();
    }
}

bool
CurveNetKeyed::addCurves(const std::vector<std::string>& names,
                         std::string* error)
{
    std::vector<std::string> missing;
    std::set<std::string> seen;

    for (const std::string& name : names) {
        if (!isValidCurveName(name, error)) {
            return false;
        }
        if (!getCurveKnob(name) && seen.insert(name).second) {
            missing.push_back(name);
        }
    }
    if (missing.empty()) {
        return true;
    }

    UndoStepGuard step(getApp(), "Add Keyed Curves", true);
    {
        PythonUserKnobsUndoGuard undo(this);
        const KnobPagePtr page = curvesPage(true);
        if (!page) {
            *error = "The Keyed Curves page could not be made";

            return false;
        }
        for (const std::string& name : missing) {
            const KnobDoublePtr knob = createDoubleKnob(name, name, 1, true);
            if (!knob) {
                *error = "The curve \"" + name + "\" could not be made";

                return false;
            }
            knob->setHintToolTip(std::string(kCurveHint));
            knob->setDisplayMinimum(-100.);
            knob->setDisplayMaximum(100.);
            page->addKnob(knob);
        }
    }
    onCurvesChanged();

    return true;
}

bool
CurveNetKeyed::setKeys(const CurveKeys& keys,
                       std::string* error)
{
    std::vector<std::string> names;

    names.reserve(keys.size());
    for (const std::pair<std::string, std::vector<Key>>& curve : keys) {
        names.push_back(curve.first);
    }

    UndoStepGuard step(getApp(), "Set Keyed Curves", true);
    if (!addCurves(names, error)) {
        return false;
    }
    for (const std::pair<std::string, std::vector<Key>>& curve : keys) {
        const KnobDoublePtr knob = getCurveKnob(curve.first);
        if (!knob || curve.second.empty()) {
            continue;
        }
        recordKnobEdit(knob);
        knob->beginChanges();
        for (const Key& key : curve.second) {
            (void)knob->setValueAtTime(key.frame, key.value, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
        }
        knob->endChanges();
    }

    return true;
}

bool
CurveNetKeyed::removeKeys(const std::string& name,
                          double first,
                          double last)
{
    const KnobDoublePtr knob = getCurveKnob(name);
    if (!knob) {
        return false;
    }
    const CurvePtr curve = knob->getCurve(ViewIdx(0), 0);
    if (!curve) {
        return true;
    }
    std::list<double> times;
    const KeyFrameSet keys = curve->getKeyFrames_mt_safe();
    for (const KeyFrame& key : keys) {
        if ((key.getTime() >= first) && (key.getTime() <= last)) {
            times.push_back(key.getTime());
        }
    }
    if (times.empty()) {
        return true;
    }
    if (times.size() == keys.size()) {
        return clearCurve(name);
    }

    UndoStepGuard step(getApp(), "Remove Keyed Curve Keys", true);
    recordKnobEdit(knob);
    KnobIPtr(knob)->deleteValuesAtTime(eCurveChangeReasonInternal, times, ViewSpec::all(), 0, false);

    return true;
}

bool
CurveNetKeyed::clearCurve(const std::string& name)
{
    const KnobDoublePtr knob = getCurveKnob(name);
    if (!knob) {
        return false;
    }

    UndoStepGuard step(getApp(), "Clear Keyed Curve", true);
    recordKnobEdit(knob);
    knob->beginChanges();
    knob->removeAnimation(ViewSpec::all(), 0);
    (void)knob->setValue(0., ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    knob->endChanges();

    return true;
}

bool
CurveNetKeyed::removeCurve(const std::string& name)
{
    const KnobDoublePtr knob = getCurveKnob(name);
    if (!knob) {
        return false;
    }

    UndoStepGuard step(getApp(), "Remove Keyed Curve", true);
    {
        PythonUserKnobsUndoGuard undo(this);
        deleteKnob(knob.get(), true);
    }
    onCurvesChanged();

    return true;
}

void
CurveNetKeyed::clear()
{
    const std::vector<std::string> names = getCurveNames();
    if (names.empty()) {
        return;
    }

    UndoStepGuard step(getApp(), "Clear Keyed Curves", true);
    {
        PythonUserKnobsUndoGuard undo(this);
        for (const std::string& name : names) {
            if (const KnobDoublePtr knob = getCurveKnob(name)) {
                deleteKnob(knob.get(), true);
            }
        }
    }
    onCurvesChanged();
}

bool
CurveNetKeyed::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    const std::shared_ptr<const Curves> curves = getPublishedCurves();
    std::vector<CurveNetKnobValues> values(curves->knobs.size());

    for (std::size_t i = 0; i < curves->knobs.size(); ++i) {
        if (!sampleKnob(context, curves->knobs[i], 0, &values[i], error)) {
            return false;
        }
    }

    const CurveNetGenerator::FillCurve fill = [&](std::size_t curve, std::vector<double>* samples, std::string* /*error*/) {
        const CurveNetKnobValues& curveValues = values[curve];
        for (std::size_t i = 0; i < samples->size(); ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            (*samples)[i] = curveValues[i];
        }

        return true;
    };

    return CurveNetGenerator::cookCurves(context, curves->names, fill, out, error);
}

void
registerCurveNetKeyedPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(keyedLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
