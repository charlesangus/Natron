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

#include "CurveNetWrangle.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelBinding.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelCook.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kWranglePage = "Controls";

NetworkNodeLayout
wrangleLayout()
{
    NetworkNodeLayout layout;
    layout.pluginId = PLUGINID_CURVE_WRANGLE;
    layout.label = "Wrangle";
    layout.description = "Runs a snippet of kernel code once for every sample of each curve, with @V the sample's value. "
                         "Its user parameters are read with ch and its relatives, at every sample when they are "
                         "animated. Kernel arithmetic is single precision: a sample the snippet changes comes out within "
                         "float rounding of its result (about 7 significant digits); a sample it leaves unchanged "
                         "keeps its full precision.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetWrangle.png";
    layout.category = "Kernels";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kWranglePage };
    layout.searchAliases = { "kernel", "snippet", "code", "script" };
    layout.buildEffect = &CurveNetWrangle::BuildEffect;
    const std::string page = kWranglePage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::curveNameAttribute(kCurveNetWrangleParamSnippet, page, std::string(),
                                              "The kernel code to run for every sample. @V is the sample's value, @I its "
                                              "index, @C the curve's index, @Frame and @Time where the sample is, "
                                              "@NumSamples and @NumCurves the counts, and @opinput1_V the value of the "
                                              "curve of the same name on the second input there. An empty snippet passes "
                                              "the curves through."),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 2, 2);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

bool
isBlank(const std::string& source)
{
    return std::all_of(source.begin(), source.end(), [](char c) { return std::isspace((unsigned char)c) != 0; });
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetWrangle::BuildEffect(NodePtr node)
{
    return new CurveNetWrangle(node);
}

CurveNetWrangle::CurveNetWrangle(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetWrangle::~CurveNetWrangle()
{
}

void
CurveNetWrangle::initializeKnobs()
{
    CurveNetNode::initializeKnobs();

    const KnobIPtr snippetKnob = getAttributeKnob(kCurveNetWrangleParamSnippet);
    if (KnobString* snippet = dynamic_cast<KnobString*>(snippetKnob.get())) {
        snippet->setAsMultiLine();
    }

    KnobButtonPtr createParameters = AppManager::createKnob<KnobButton>(this, tr("Create Parameters").toStdString());
    createParameters->setName(kCurveNetWrangleParamCreateParameters);
    createParameters->setHintToolTip(tr("Add a user parameter for each name the snippet reads with ch, chf, chi, chv, chs "
                                        "or chramp that the node does not have yet: a float for ch and chf, an integer "
                                        "for chi, a 3D float for chv, a string for chs and a curve for chramp.")
                                         .toStdString());
    createParameters->setEvaluateOnChange(false);
    if (const KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(snippetKnob ? snippetKnob->getParentKnob() : KnobIPtr())) {
        const std::vector<KnobIPtr> children = page->getChildren();
        const std::vector<KnobIPtr>::const_iterator it = std::find(children.begin(), children.end(), snippetKnob);
        page->insertKnob(std::min((int)(it - children.begin()) + 1, (int)children.size()), createParameters);
    }
    _createParameters = createParameters;
}

bool
CurveNetWrangle::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if (k && (k == _createParameters.lock().get())) {
        (void)createParameters();

        return true;
    }

    return handled;
}

std::vector<std::string>
CurveNetWrangle::createParameters()
{
    std::string snippet;
    if (!readText(kCurveNetWrangleParamSnippet, &snippet, nullptr)) {
        return std::vector<std::string>();
    }

    return geoWrangleCreateParameters(*this, snippet);
}

bool
CurveNetWrangle::resolveCookSettings(CurveNetCookSettings* settings,
                                     std::string* error) const
{
    if (!CurveNetNode::resolveCookSettings(settings, error)) {
        return false;
    }
    std::string snippet;
    if (!readText(kCurveNetWrangleParamSnippet, &snippet, error)) {
        return false;
    }

    std::shared_ptr<Setup> setup = std::make_shared<Setup>();
    setup->blank = isBlank(snippet);
    if (!setup->blank) {
        std::set<std::string> names;
        for (const GeoWrangleParameterCall& call : geoWrangleParameterCalls(snippet)) {
            names.insert(call.name);
        }
        for (const KnobIPtr& knob : CurveKernelCook::userKnobsOf(*this)) {
            if (names.count(knob->getName())) {
                setup->parameterKnobs.push_back(knob);
            }
        }
        setup->compiled = _cook.compile(this, snippet, CurveKernelCook::parameterKinds(setup->parameterKnobs));
    }

    std::lock_guard<std::mutex> lock(_setupLock);
    _setup = std::move(setup);

    return true;
}

bool
CurveNetWrangle::cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error)
{
    std::shared_ptr<const Setup> setup;
    {
        std::lock_guard<std::mutex> lock(_setupLock);
        setup = _setup;
    }
    if (!setup) {
        *error = "the snippet was not compiled before the cook";

        return false;
    }
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), 2);
    const CurveKernelParameters none;
    if (setup->blank) {
        return CurveKernelCook::cook(context, inputs[0], inputs[1], scope, [](std::size_t) { return (const KernelProgram*)nullptr; }, none, out, error);
    }
    if (!setup->compiled || !setup->compiled->program) {
        *error = setup->compiled ? CurveKernelCook::compileErrorText(setup->compiled->error) : std::string("the snippet did not compile");

        return false;
    }

    CurveKernelParameters parameters;
    if (!CurveKernelCook::readUserParameters(setup->parameterKnobs, context, inputs[0], scope, &parameters, error)) {
        return false;
    }
    const KernelProgram* program = setup->compiled->program.get();

    return CurveKernelCook::cook(context, inputs[0], inputs[1], scope, [program](std::size_t) { return program; }, parameters, out, error);
}

void
registerCurveNetWranglePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(wrangleLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
