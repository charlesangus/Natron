/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "CurveNetExportFlag.h"

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kExportHint = "Drive parameters of the node Export Prefix names with the curves of this node: each curve "
                                "drives the dimension named as Fetch Knob names it, so translate_x drives translate.x.";
const char* const kExportPrefixHint = "The node whose parameters Export drives, found as the node of a Fetch Knob path: beside "
                                      "this node first, then in each group around it; app. in front looks in the project only. "
                                      "The path is kept as written: after renaming that node or a group around it, update it.";
const char* const kProjectPrefix = "app.";

bool
onMainThread()
{
    const QCoreApplication* const app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}

std::string
trimmed(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return std::string();
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");

    return text.substr(first, last - first + 1);
}

// Through the effect, not Node::getKnobByName(): watch() runs from initializeKnobs(), before the
// node marks its knobs initialized.
KnobIPtr
knobOf(const NodePtr& node,
       const char* name)
{
    const EffectInstancePtr effect = node->getEffectInstance();

    return effect ? effect->getKnobByName(name) : KnobIPtr();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace CurveNetExportFlag {
std::vector<NetworkAttribute>
attributes(const std::string& page)
{
    NetworkAttribute flag;
    flag.name = kCurveNetNodeParamExport;
    flag.label = "Export";
    flag.hint = kExportHint;
    flag.page = page;
    flag.knob = NetworkKnobKind::Bool;
    flag.defaults = { 0. };

    NetworkAttribute prefix;
    prefix.name = kCurveNetNodeParamExportPrefix;
    prefix.label = "Export Prefix";
    prefix.hint = kExportPrefixHint;
    prefix.page = page;
    prefix.knob = NetworkKnobKind::String;

    return { flag, prefix };
}

void
createKnobs(KnobHolder* holder,
            const KnobPagePtr& page)
{
    KnobBoolPtr flag = AppManager::createKnob<KnobBool>(holder, std::string("Export"));
    flag->setName(kCurveNetNodeParamExport);
    flag->setHintToolTip(std::string(kExportHint));
    flag->setDefaultValue(false);
    page->addKnob(flag);

    KnobStringPtr prefix = AppManager::createKnob<KnobString>(holder, std::string("Export Prefix"));
    prefix->setName(kCurveNetNodeParamExportPrefix);
    prefix->setHintToolTip(std::string(kExportPrefixHint));
    page->addKnob(prefix);
}

void
watch(const NodePtr& node)
{
    if (!node) {
        return;
    }
    const NodeWPtr weak = node;
    for (const char* const name : { kCurveNetNodeParamExport, kCurveNetNodeParamExportPrefix }) {
        const KnobIPtr knob = knobOf(node, name);
        if (!knob) {
            continue;
        }
        knob->setAnimationEnabled(false);
        knob->setHashExempt(true);
        if (KnobSignalSlotHandler* const handler = knob->getSignalSlotHandler().get()) {
            QObject::connect(handler, &KnobSignalSlotHandler::valueChanged, handler, [weak](ViewSpec, int, int) {
                if (const NodePtr locked = weak.lock()) {
                    refresh(locked);
                }
            });
        }
    }
}

void
refresh(const NodePtr& node)
{
    if (!node || !onMainThread()) {
        return;
    }
    const AppInstancePtr app = node->getApp();
    CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr;
    KnobBool* const flag = dynamic_cast<KnobBool*>(knobOf(node, kCurveNetNodeParamExport).get());
    if (!exports || !flag) {
        return;
    }
    if (!flag->getValue()) {
        exports->removeExporter(node);

        return;
    }
    const NodeWPtr weak = node;
    exports->setExporter(node, [weak](const CurveNetSampleSet* published) {
        const NodePtr locked = weak.lock();

        return locked ? bind(locked, published) : CurveNetExports::Binding();
    });
}

CurveNetExports::Binding
bind(const NodePtr& node,
     const CurveNetSampleSet* published)
{
    CurveNetExports::Binding binding;
    KnobString* const prefixKnob = dynamic_cast<KnobString*>(knobOf(node, kCurveNetNodeParamExportPrefix).get());
    std::string prefix = prefixKnob ? trimmed(prefixKnob->getValue()) : std::string();
    const std::string written = prefix;
    const bool projectOnly = (prefix.compare(0, std::char_traits<char>::length(kProjectPrefix), kProjectPrefix) == 0);
    if (projectOnly) {
        prefix.erase(0, std::char_traits<char>::length(kProjectPrefix));
    }
    if (prefix.empty()) {
        binding.error = "Export is on, but Export Prefix names no node";

        return binding;
    }
    const NodePtr target = CurveNetKnobPaths::findNode(node, prefix, projectOnly);
    if (!target) {
        binding.error = "There is no node \"" + written + "\" to export to";

        return binding;
    }
    if (!published) {
        return binding;
    }

    const KnobsVec knobs = target->getEffectInstance()->getKnobs_mt_safe();
    std::string unmatched;
    for (std::size_t i = 0; i < published->curveCount(); ++i) {
        const std::string& name = published->curve(i).name();
        bool found = false;
        for (const KnobIPtr& knob : knobs) {
            if (!CurveNetKnobPaths::isNumber(knob.get())) {
                continue;
            }
            for (int dimension = 0; dimension < knob->getDimension(); ++dimension) {
                if (CurveNetKnobPaths::curveName(*knob, dimension) != name) {
                    continue;
                }
                CurveNetExports::Target exported;
                exported.curve = name;
                exported.knob = knob;
                exported.dimension = dimension;
                binding.targets.push_back(exported);
                found = true;
            }
        }
        if (!found) {
            unmatched += (unmatched.empty() ? "" : ", ") + name;
        }
    }
    if (!unmatched.empty()) {
        binding.warning = "No parameter of " + written + " is named for the curves " + unmatched;
    }

    return binding;
}
} // namespace CurveNetExportFlag

NATRON_NAMESPACE_EXIT
