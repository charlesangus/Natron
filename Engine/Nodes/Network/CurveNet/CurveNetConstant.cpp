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

#include "CurveNetConstant.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kConstantPage = "Controls";

NetworkNodeLayout
constantLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_CONSTANT;
    layout.label = "Constant";
    layout.description = "Makes curves that each hold one value, which may be animated. A row names the curves, "
                         "as a pattern, and gives their value. A connected input is added to the curves of the same name.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetConstant.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kConstantPage };
    layout.searchAliases = { "value", "number", "const", "keyframe" };
    layout.buildEffect = &CurveNetConstant::BuildEffect;
    layout.attributes = { CurveNetGenerator::inputAttribute(kCurveNetConstantParamIn, kConstantPage) };
    layout.defaultPorts = { kCurveNetConstantParamIn };
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout);

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetConstant::BuildEffect(NodePtr node)
{
    return new CurveNetConstant(node);
}

CurveNetConstant::CurveNetConstant(NodePtr node)
    : CurveNetNode(node)
    , _rows(rowSpec())
{
}

CurveNetConstant::~CurveNetConstant()
{
}

RepeatedBlockSpec
CurveNetConstant::rowSpec()
{
    RepeatedBlockSpec spec;

    spec.countName = kCurveNetConstantParamRowCount;
    spec.countLabel = "Row Count";
    spec.countHint = "How many rows there are. Each row names curves and gives their value.";
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = 1024;
    spec.groupStem = kCurveNetConstantRowGroup;
    spec.groupLabel = "Row";
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec name;
    name.type = RepeatedKnobSpec::Type::String;
    name.stem = kCurveNetConstantRowName;
    name.label = "Name";
    name.hint = "The names of the curves of this row: a list separated by spaces, where [1-3] counts and [xyz] lists "
                "letters, so t[xyz] makes tx ty tz, which all hold the value. A name that another row or this pattern "
                "makes again is an error.";
    name.animates = false;
    name.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue("curve" + std::to_string(block));
        }
    };
    spec.knobs.push_back(name);

    RepeatedKnobSpec value;
    value.type = RepeatedKnobSpec::Type::Double;
    value.stem = kCurveNetConstantRowValue;
    value.label = "Value";
    value.hint = "The value of the row's curves. With keyframes or an expression it is read at the frame of each sample.";
    value.defaults = { 0. };
    value.displayMinimum = -1.;
    value.displayMaximum = 1.;
    spec.knobs.push_back(value);

    return spec;
}

void
CurveNetConstant::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(std::string(kConstantPage) + "Page"));
    if (page) {
        _rows.create(this, page);
    }
}

void
CurveNetConstant::restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization)
{
    _rows.onKnobsAboutToBeLoaded(serialization);
}

void
CurveNetConstant::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    _rows.onKnobsLoaded();
}

bool
CurveNetConstant::knobChanged(KnobI* k,
                              ValueChangedReasonEnum reason,
                              ViewSpec view,
                              double time,
                              bool originatedFromMainThread)
{
    if (_rows.onKnobChanged(k)) {
        return true;
    }

    return CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);
}

bool
CurveNetConstant::cook(const CurveNetCookContext& context,
                       CurveNetSampleSet* out,
                       std::string* error)
{
    const int rowCount = _rows.getBlockCount();
    std::vector<std::string> names;
    std::vector<std::size_t> rowOfCurve;
    std::vector<CurveNetKnobValues> values((std::size_t)std::max(rowCount, 0));
    std::map<std::string, int> firstRowOfName;

    for (int row = 1; row <= rowCount; ++row) {
        const KnobIPtr nameKnob = _rows.getKnob(row, kCurveNetConstantRowName);
        const KnobIPtr valueKnob = _rows.getKnob(row, kCurveNetConstantRowValue);
        if (!nameKnob || !valueKnob) {
            *error = "Row " + std::to_string(row) + " is missing";

            return false;
        }
        std::string pattern;
        if (!readTextKnob(nameKnob, &pattern, error)) {
            return false;
        }
        std::vector<std::string> expanded;
        std::string expandError;
        if (!CurveNetGenerator::expandNames(pattern, &expanded, &expandError)) {
            *error = "Row " + std::to_string(row) + ": " + expandError;

            return false;
        }
        for (const std::string& name : expanded) {
            const auto inserted = firstRowOfName.insert(std::make_pair(name, row));
            if (!inserted.second) {
                *error = "The curve \"" + name + "\" is made by row " + std::to_string(inserted.first->second) + " and by row " + std::to_string(row);

                return false;
            }
            names.push_back(name);
            rowOfCurve.push_back((std::size_t)(row - 1));
        }
        if (!sampleKnob(context, valueKnob, 0, &values[(std::size_t)(row - 1)], error)) {
            return false;
        }
    }

    const CurveNetGenerator::FillCurve fill = [&](std::size_t curve, std::vector<double>* samples, std::string* /*error*/) {
        const CurveNetKnobValues& row = values[rowOfCurve[curve]];
        for (std::size_t i = 0; i < samples->size(); ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            (*samples)[i] = row[i];
        }

        return true;
    };

    return CurveNetGenerator::cookCurves(context, names, fill, out, error);
}

void
registerCurveNetConstantPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(constantLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
