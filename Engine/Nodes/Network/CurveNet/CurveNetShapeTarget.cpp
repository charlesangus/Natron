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

#include "CurveNetShapeTarget.h"

#include <cstdlib>

#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// "p2_y" as index 2, component 1.
bool
parsePart(const std::string& dimension,
          int* index,
          int* component)
{
    if ((dimension.size() < 4) || (dimension[0] != 'p')) {
        return false;
    }
    const std::size_t underscore = dimension.rfind('_');
    if ((underscore == std::string::npos) || (underscore < 2) || (underscore + 2 != dimension.size())) {
        return false;
    }
    const std::string number = dimension.substr(1, underscore - 1);
    if ((number.find_first_not_of("0123456789") != std::string::npos) || ((number.size() > 1) && (number[0] == '0'))) {
        return false;
    }
    const char axis = dimension[underscore + 1];
    if ((axis != 'x') && (axis != 'y')) {
        return false;
    }
    *index = std::atoi(number.c_str());
    *component = (axis == 'x') ? 0 : 1;

    return true;
}

CurveNetExportTarget::Identity
identityOf(const Bezier* shape,
           bool feather,
           int index,
           int component)
{
    return CurveNetExportTarget::Identity::ofObject(shape, ((index * 2) + component) * 2 + (feather ? 1 : 0));
}

std::string
partName(int index,
         int component)
{
    return "p" + std::to_string(index) + ((component == 0) ? "_x" : "_y");
}

class ShapeTarget
    : public CurveNetExportTarget {
public:
    ShapeTarget(const BezierPtr& shape,
                bool feather,
                int index,
                int component)
        : _shape(shape)
        , _address(shape.get())
        , _feather(feather)
        , _index(index)
        , _component(component)
    {
    }

    virtual Identity getIdentity() const OVERRIDE FINAL
    {
        return identityOf(_address, _feather, _index, _component);
    }

    virtual Identity getGroupIdentity() const OVERRIDE FINAL
    {
        return CurveNetShapeTarget::groupIdentity(_address);
    }

    virtual std::shared_ptr<const void> lock() const OVERRIDE FINAL
    {
        return _shape.lock();
    }

    // A deleted shape is kept by its undo step, which can put it back.
    virtual bool isGone() const OVERRIDE FINAL
    {
        return _shape.expired();
    }

    virtual bool isValid() const OVERRIDE FINAL
    {
        const BezierPtr shape = _shape.lock();

        return shape && shape->isItemInNode() && (_index >= 0) && (_index < shape->getControlPointsCount()) && (!_feather || shape->useFeatherPoints());
    }

    virtual NodePtr getOwnerNode() const OVERRIDE FINAL
    {
        const BezierPtr shape = _shape.lock();

        return shape ? shape->getItemNode() : NodePtr();
    }

    virtual QObject* getLifetimeObject() const OVERRIDE FINAL
    {
        return _shape.lock().get();
    }

    virtual std::string getPath() const OVERRIDE FINAL
    {
        const BezierPtr shape = _shape.lock();
        const NodePtr node = shape ? shape->getItemNode() : NodePtr();
        if (!node) {
            return std::string();
        }

        return node->getFullyQualifiedName() + "." + shape->getItemPath() + "." + (_feather ? kCurveNetShapeTargetFeather : kCurveNetShapeTargetPoints) + "." + partName(_index, _component);
    }

    // The names a Shape node gives the same points, so that its curves export back by name.
    virtual std::string getCurveName() const OVERRIDE FINAL
    {
        const BezierPtr shape = _shape.lock();
        if (!shape) {
            return std::string();
        }

        return shape->getScriptName() + (_feather ? "_f" : "_p") + std::to_string(_index) + ((_component == 0) ? "_x" : "_y");
    }

    virtual KnobIPtr getKnob(int* dimension) const OVERRIDE FINAL
    {
        *dimension = -1;

        return KnobIPtr();
    }

    virtual bool install(const KnobValueOverridePtr& valueOverride) const OVERRIDE FINAL
    {
        const BezierPtr shape = _shape.lock();

        return shape && shape->setPointOverride(_index, _feather, _component, valueOverride);
    }

private:
    const BezierWPtr _shape;
    const Bezier* const _address;
    const bool _feather;
    const int _index;
    const int _component;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace CurveNetShapeTarget {
bool
isPartName(const std::string& name)
{
    return (name == kCurveNetShapeTargetPoints) || (name == kCurveNetShapeTargetFeather);
}

bool
hasParts(const Bezier& shape,
         const std::string& name)
{
    return (name == kCurveNetShapeTargetPoints) || ((name == kCurveNetShapeTargetFeather) && shape.useFeatherPoints());
}

bool
hasPart(const Bezier& shape,
        const std::string& dimension)
{
    if (dimension.empty()) {
        return true;
    }
    int index, component;

    return parsePart(dimension, &index, &component) && (index < shape.getControlPointsCount());
}

std::vector<CurveNetExportTargetPtr>
targetsOf(const BezierPtr& shape,
          const std::string& name,
          const std::string& dimension)
{
    std::vector<CurveNetExportTargetPtr> targets;
    if (!shape || !hasParts(*shape, name)) {
        return targets;
    }
    const bool feather = (name == kCurveNetShapeTargetFeather);
    if (!dimension.empty()) {
        int index, component;
        if (parsePart(dimension, &index, &component) && (index < shape->getControlPointsCount())) {
            targets.push_back(target(shape, feather, index, component));
        }

        return targets;
    }
    const int count = shape->getControlPointsCount();
    for (int i = 0; i < count; ++i) {
        for (int component = 0; component < 2; ++component) {
            targets.push_back(target(shape, feather, i, component));
        }
    }

    return targets;
}

CurveNetExportTarget::Identity
groupIdentity(const Bezier* shape)
{
    return CurveNetExportTarget::Identity::ofObject(shape, -1);
}

CurveNetExportTargetPtr
target(const BezierPtr& shape,
       bool feather,
       int index,
       int component)
{
    return shape ? std::make_shared<const ShapeTarget>(shape, feather, index, component) : CurveNetExportTargetPtr();
}

void
reinstall(CurveNetExports& exports,
          const BezierPtr& shape)
{
    if (!shape) {
        return;
    }
    shape->clearPointOverrides();
    exports.reinstallGroup(groupIdentity(shape.get()));
}

NodePtr
exporterOf(const CurveNetExports& exports,
           const BezierCPPtr& point)
{
    const BezierPtr shape = point ? point->getBezier() : BezierPtr();
    if (!shape) {
        return NodePtr();
    }
    const bool feather = point->isFeatherPoint();
    const int index = feather ? shape->getFeatherPointIndex(point) : shape->getControlPointIndex(point);
    if (index < 0) {
        return NodePtr();
    }
    for (int component = 0; component < 2; ++component) {
        if (const NodePtr exporter = exports.getExporter(identityOf(shape.get(), feather, index, component))) {
            return exporter;
        }
    }

    return NodePtr();
}
} // namespace CurveNetShapeTarget

NATRON_NAMESPACE_EXIT
