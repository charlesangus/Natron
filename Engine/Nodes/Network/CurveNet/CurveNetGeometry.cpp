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

#include "CurveNetGeometry.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <span>
#include <sstream>
#include <utility>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kGeometryPage = "Geometry";

NetworkNodeLayout
geometryLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_GEOMETRY;
    layout.label = "Geometry";
    layout.description = "Makes curves of the point attributes of a geometry node over time, one per component of each "
                         "point, as P_x_12 for the x position of point 12. Points are matched across frames by number.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetGeometry.png";
    layout.category = "Generators";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kGeometryPage };
    layout.searchAliases = { "geometry", "points", "point positions", "attributes" };
    layout.buildEffect = &CurveNetGeometry::BuildEffect;

    layout.attributes = {
        CurveNetGenerator::curveNameAttribute(kCurveNetGeometryParamSource, kGeometryPage, "",
                                              "The geometry node whose points are read: GeoPrimitive1, or Group1.GeoPrimitive1 "
                                              "for a node in a group. A node is looked for beside this one first, then in each "
                                              "group around it, up to the project; app. in front looks in the project only. "
                                              "Renaming the node updates this text, and pasting or duplicating this node "
                                              "together with that node makes the copy name the pasted node. It cannot have an "
                                              "expression."),
        CurveNetGenerator::curveNameAttribute(kCurveNetGeometryParamGroup, kGeometryPage, "",
                                              "The points to read, as a group pattern read at each frame: point numbers such "
                                              "as 0-9, group names, or @attribute comparisons. Blank reads every point. A point "
                                              "that is missing or out of the group at a frame holds its last value there."),
        CurveNetGenerator::curveNameAttribute(kCurveNetGeometryParamAttributes, kGeometryPage, GeoDetail::kPositionName,
                                              "The numeric point attributes to read, separated by spaces. Each component of "
                                              "each point makes a curve named <attribute>_<component>_<point>, as P_x_12; an "
                                              "attribute of one component makes <attribute>_<point>."),
    };
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout);

    return layout;
}

std::string
frameText(double frame)
{
    std::ostringstream text;
    text << frame;

    return text.str();
}

// One point's values of one attribute, tupleSize per sample.
struct PointTrack {
    std::vector<double> values;
    std::vector<char> present;
};

struct AttributeTrack {
    std::string name;
    int tupleSize = -1;
    std::vector<PointTrack> points; //< by point number
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetGeometry::BuildEffect(NodePtr node)
{
    return new CurveNetGeometry(node);
}

CurveNetGeometry::CurveNetGeometry(NodePtr node)
    : CurveNetSourceReader(node, SourceKind::Geometry)
{
}

CurveNetGeometry::~CurveNetGeometry()
{
}

void
CurveNetGeometry::initializeKnobs()
{
    CurveNetSourceReader::initializeKnobs();
    disableAnimation(kCurveNetGeometryParamGroup);
    disableAnimation(kCurveNetGeometryParamAttributes);
}

std::string
CurveNetGeometry::componentName(int component,
                                int tupleSize)
{
    if (tupleSize <= 1) {
        return std::string();
    }
    static const char kAxes[] = { 'x', 'y', 'z', 'w' };
    if ((component >= 0) && (component < 4)) {
        return std::string(1, kAxes[component]);
    }

    return std::to_string(component);
}

std::vector<std::string>
CurveNetGeometry::attributeNames(const std::string& text)
{
    std::vector<std::string> names;
    std::string name;
    const auto flush = [&names, &name]() {
        if (!name.empty() && (std::find(names.begin(), names.end(), name) == names.end())) {
            names.push_back(name);
        }
        name.clear();
    };
    for (const char c : text) {
        if ((c == ' ') || (c == ',') || (c == '\t') || (c == '\n')) {
            flush();
        } else {
            name.push_back(c);
        }
    }
    flush();

    return names;
}

bool
CurveNetGeometry::cook(const CurveNetCookContext& context,
                       CurveNetSampleSet* out,
                       std::string* error)
{
    bool named = false;
    if (!checkSource(&named, error)) {
        return false;
    }
    if (!named) {
        return true;
    }
    std::string group;
    std::string attributesText;
    if (!readText(kCurveNetGeometryParamGroup, &group, error) || !readText(kCurveNetGeometryParamAttributes, &attributesText, error)) {
        return false;
    }
    std::vector<AttributeTrack> attributes;
    for (const std::string& name : attributeNames(attributesText)) {
        AttributeTrack track;
        track.name = name;
        attributes.push_back(std::move(track));
    }
    if (attributes.empty()) {
        return true;
    }

    const std::size_t count = context.sampleCount();
    std::vector<double> frames(count);
    for (std::size_t i = 0; i < count; ++i) {
        frames[i] = context.sampleFrame(i);
    }

    const GeometryRead read = [&](std::size_t i, double frame, const GeoDetail& detail, const AbortableRenderInfoPtr& abortInfo, std::string* readError) {
        GeoElementMask selected;
        if (!geoSelectGroupAs(detail, group, eGeoSelectionClassPoints, &selected, readError)) {
            *readError = "The group does not read at frame " + frameText(frame) + ": " + *readError;

            return false;
        }
        const std::vector<std::size_t> offsets = geoLiveOffsets(detail.pointMap());
        for (AttributeTrack& attribute : attributes) {
            const GeoAttribute* const found = detail.findAttribute(eGeoAttribClassPoint, attribute.name);
            if (!found) {
                *readError = "The geometry has no point attribute " + attribute.name + " at frame " + frameText(frame);

                return false;
            }
            if (!geoIsNumeric(*found)) {
                *readError = "The point attribute " + attribute.name + " is not numeric";

                return false;
            }
            const int tupleSize = found->tupleSize();
            if (attribute.tupleSize < 0) {
                attribute.tupleSize = tupleSize;
            } else if (attribute.tupleSize != tupleSize) {
                *readError = "The point attribute " + attribute.name + " changes from " + std::to_string(attribute.tupleSize) + " to " + std::to_string(tupleSize) + " components at frame " + frameText(frame);

                return false;
            }
            const std::size_t width = (std::size_t)tupleSize;
            if (attribute.points.size() < offsets.size()) {
                attribute.points.resize(offsets.size());
            }
            for (std::size_t number = 0; number < offsets.size(); ++number) {
                if (((number % kCurveNetCookCancelInterval) == 0) && abortInfo->isAborted()) {
                    return false;
                }
                const std::size_t offset = offsets[number];
                if ((offset >= selected.size()) || !selected[offset] || (offset >= found->size())) {
                    continue;
                }
                PointTrack& point = attribute.points[number];
                if (point.present.empty()) {
                    point.values.assign(count * width, 0.);
                    point.present.assign(count, 0);
                }
                geoReadNumeric(*found, offset, std::span<double>(point.values.data() + i * width, width));
                point.present[i] = 1;
            }
        }

        return true;
    };
    if (!readGeometryFrames(context, frames, read, error)) {
        return false;
    }

    std::vector<char> missingNumbers;
    std::size_t firstMissingPoint = 0;
    double firstMissingFrame = 0.;
    for (AttributeTrack& attribute : attributes) {
        const std::size_t width = (std::size_t)std::max(attribute.tupleSize, 0);
        for (std::size_t number = 0; number < attribute.points.size(); ++number) {
            PointTrack& point = attribute.points[number];
            if (point.present.empty()) {
                continue;
            }
            const std::size_t first = (std::size_t)(std::find(point.present.begin(), point.present.end(), char(1)) - point.present.begin());
            for (std::size_t i = 0; i < count; ++i) {
                if (point.present[i]) {
                    continue;
                }
                const std::size_t from = (i < first) ? first : i - 1;
                std::copy_n(point.values.begin() + from * width, width, point.values.begin() + i * width);
                if (missingNumbers.empty()) {
                    firstMissingPoint = number;
                    firstMissingFrame = frames[i];
                }
                if (missingNumbers.size() <= number) {
                    missingNumbers.resize(number + 1, 0);
                }
                missingNumbers[number] = 1;
            }
        }
    }
    const std::size_t missingPoints = (std::size_t)std::count(missingNumbers.begin(), missingNumbers.end(), char(1));
    if (context.isCancelled()) {
        return false;
    }

    for (const AttributeTrack& attribute : attributes) {
        const std::size_t width = (std::size_t)std::max(attribute.tupleSize, 0);
        for (std::size_t number = 0; number < attribute.points.size(); ++number) {
            const PointTrack& point = attribute.points[number];
            if (point.present.empty()) {
                continue;
            }
            for (std::size_t c = 0; c < width; ++c) {
                const std::string component = componentName((int)c, attribute.tupleSize);
                CurveNetDescription curve = context.describeCurve(attribute.name + "_" + (component.empty() ? std::string() : component + "_") + std::to_string(number));
                curve.samples.resize(count);
                for (std::size_t i = 0; i < count; ++i) {
                    curve.samples[i] = point.values[i * width + c];
                }
                if (!out->addCurve(std::move(curve), error)) {
                    return false;
                }
            }
        }
    }
    if (missingPoints != 0) {
        context.addWarning("Point " + std::to_string(firstMissingPoint) + " is missing or out of the group at frame " + frameText(firstMissingFrame) + " and holds its last value" + ((missingPoints > 1) ? ", as " + std::to_string(missingPoints - 1) + " more points do at some frames" : std::string()));
    }

    return !context.isCancelled();
}

void
registerCurveNetGeometryPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(geometryLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
