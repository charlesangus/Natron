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

#include "CurveNetOutput.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kOutputPage = "Controls";

NetworkNodeLayout
outputLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_OUTPUT;
    layout.label = "Output";
    layout.description = "The result of the curve network: the curves connected here are the ones the network "
                         "makes available outside. With nothing connected the network has no curves.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetOutput.png";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kOutputPage };
    layout.builderResult = true;
    layout.searchAliases = { "result", "export", "write" };
    layout.buildEffect = &CurveNetOutput::BuildEffect;

    NetworkAttribute in;
    in.name = kCurveNetOutputParamIn;
    in.label = "In";
    in.hint = "The curves the network makes available.";
    in.page = kOutputPage;
    in.linkable = true;
    in.portOnly = true;
    in.port.attribute = in.name;
    in.port.type = kCurveNetPortType;
    in.port.typeClass = PortTypeClass::Curve;
    in.port.page = kOutputPage;
    layout.attributes = { in };
    layout.defaultPorts = { in.name };

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetOutput::BuildEffect(NodePtr node)
{
    return new CurveNetOutput(node);
}

CurveNetOutput::CurveNetOutput(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetOutput::~CurveNetOutput()
{
}

bool
CurveNetOutput::cook(const CurveNetCookContext& context,
                     CurveNetSampleSet* out,
                     std::string* error)
{
    const CurveNetSampleSetConstPtr in = context.input(0);
    const std::size_t curveCount = in ? in->curveCount() : 0;

    for (std::size_t c = 0; c < curveCount; ++c) {
        const CurveNetSampleSet::SampledCurve& from = in->curve(c);
        const std::vector<double>& samples = from.samples();
        CurveNetDescription curve;
        curve.name = from.name();
        curve.startFrame = from.startFrame();
        curve.sampleRate = from.sampleRate();
        curve.sampleStride = from.sampleStride();
        curve.fps = from.fps();
        curve.interpolation = from.interpolation();
        curve.extendLeft = from.extendLeft();
        curve.extendRight = from.extendRight();
        curve.defaultValue = from.defaultValue();
        curve.unbounded = from.isUnbounded();
        curve.samples.reserve(samples.size());
        for (std::size_t first = 0; first < samples.size(); first += kCurveNetCookCancelInterval) {
            if (context.isCancelled()) {
                return false;
            }
            const std::size_t last = std::min(samples.size(), first + kCurveNetCookCancelInterval);
            curve.samples.insert(curve.samples.end(), samples.begin() + first, samples.begin() + last);
        }
        if (context.isCancelled() || !out->addCurve(std::move(curve), error)) {
            return false;
        }
    }

    return true;
}

void
registerCurveNetOutputPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(outputLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
