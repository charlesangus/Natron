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

#include "PyScene.h"

#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneExpressionQuery.h"
#include "Engine/PyParameter.h"

NATRON_NAMESPACE_ENTER;
NATRON_PYTHON_NAMESPACE_ENTER;

struct SceneSource {
    NodeWPtr node;
    int view = 0;
    std::vector<SceneExpressionQuery::LoadPath> loadPaths;
};

namespace {

using SceneExpressionQuery::KindEnum;
using SceneExpressionQuery::Outcome;
using SceneExpressionQuery::Request;

PyObject*
toPython(const SceneExpressionValue& value,
         PyObject* missing)
{
    switch (value.type) {
    case SceneExpressionValue::eTypeMissing:
        if (missing) {
            Py_INCREF(missing);

            return missing;
        }
        Py_RETURN_NONE;
    case SceneExpressionValue::eTypeNone:
        Py_RETURN_NONE;
    case SceneExpressionValue::eTypeBool:
        return PyBool_FromLong(value.boolValue ? 1 : 0);
    case SceneExpressionValue::eTypeInt:
        return PyLong_FromLongLong(value.intValue);
    case SceneExpressionValue::eTypeUnsignedInt:
        return PyLong_FromUnsignedLongLong(value.uintValue);
    case SceneExpressionValue::eTypeDouble:
        return PyFloat_FromDouble(value.doubleValue);
    case SceneExpressionValue::eTypeString:
        return PyUnicode_FromStringAndSize(value.stringValue.data(), (Py_ssize_t)value.stringValue.size());
    case SceneExpressionValue::eTypeTuple:
    case SceneExpressionValue::eTypeList: {
        const bool tuple = (value.type == SceneExpressionValue::eTypeTuple);
        const Py_ssize_t size = (Py_ssize_t)value.items.size();
        PyObject* sequence = tuple ? PyTuple_New(size) : PyList_New(size);
        if (!sequence) {
            return NULL;
        }
        for (Py_ssize_t i = 0; i < size; ++i) {
            PyObject* item = toPython(value.items[(std::size_t)i], NULL);
            if (!item) {
                Py_DECREF(sequence);

                return NULL;
            }
            if (tuple) {
                PyTuple_SetItem(sequence, i, item);
            } else {
                PyList_SetItem(sequence, i, item);
            }
        }

        return sequence;
    }
    }
    Py_RETURN_NONE;
}

bool
isNone(PyObject* object)
{
    return !object || (object == Py_None);
}

// The frame argument, else the frame the calling expression is evaluated at, else the node's
// current frame.
bool
resolveFrame(const NodePtr& node,
             PyObject* frame,
             double* time)
{
    if (isNone(frame)) {
        if (!KnobHelper::getExpressionEvaluationTime(time)) {
            *time = node->getEffectInstance() ? node->getEffectInstance()->getCurrentTime() : 0.;
        }

        return true;
    }
    if (!PyNumber_Check(frame)) {
        PyErr_SetString(PyExc_TypeError, "frame must be a number or None.");

        return false;
    }
    *time = PyFloat_AsDouble(frame);

    return !PyErr_Occurred();
}

bool
toStdString(PyObject* object,
            std::string* out)
{
    PyObject* bytes = PyUnicode_AsUTF8String(object);
    if (!bytes) {
        return false;
    }
    char* text = NULL;
    Py_ssize_t size = 0;
    if (PyBytes_AsStringAndSize(bytes, &text, &size) != 0) {
        Py_DECREF(bytes);

        return false;
    }
    out->assign(text, (std::size_t)size);
    Py_DECREF(bytes);

    return true;
}

// A prim given as a path string or as anything with a path() method, such as a ScenePrim.
bool
primPathArgument(PyObject* object,
                 const char* what,
                 std::string* path)
{
    if (isNone(object)) {
        path->clear();

        return true;
    }
    if (PyUnicode_Check(object)) {
        return toStdString(object, path);
    }
    PyObject* result = PyObject_CallMethod(object, "path", NULL);
    if (!result) {
        PyErr_Clear();
        PyErr_Format(PyExc_TypeError, "%s must be a ScenePrim or a path string.", what);

        return false;
    }
    const bool ok = PyUnicode_Check(result) && toStdString(result, path);
    Py_DECREF(result);
    if (!ok && !PyErr_Occurred()) {
        PyErr_Format(PyExc_TypeError, "%s must be a ScenePrim or a path string.", what);
    }

    return ok;
}

bool
purposesArgument(PyObject* object,
                 std::vector<std::string>* purposes)
{
    purposes->clear();
    if (isNone(object)) {
        return true;
    }
    if (PyUnicode_Check(object)) {
        std::string purpose;
        if (!toStdString(object, &purpose)) {
            return false;
        }
        purposes->push_back(purpose);

        return true;
    }
    PyObject* sequence = PySequence_List(object);
    if (!sequence) {
        return false;
    }
    const Py_ssize_t size = PySequence_Size(sequence);
    for (Py_ssize_t i = 0; i < size; ++i) {
        PyObject* item = PySequence_GetItem(sequence, i);
        std::string purpose;
        if (!item || !PyUnicode_Check(item) || !toStdString(item, &purpose)) {
            Py_XDECREF(item);
            Py_DECREF(sequence);
            if (!PyErr_Occurred()) {
                PyErr_SetString(PyExc_TypeError, "purposes must be a sequence of str.");
            }

            return false;
        }
        Py_DECREF(item);
        purposes->push_back(purpose);
    }
    Py_DECREF(sequence);

    return true;
}

bool
pointArgument(PyObject* object,
              std::vector<double>* point)
{
    PyObject* sequence = isNone(object) ? NULL : PySequence_List(object);
    if (!sequence) {
        if (!PyErr_Occurred()) {
            PyErr_SetString(PyExc_TypeError, "point must be a sequence of 3 numbers.");
        }

        return false;
    }
    const Py_ssize_t size = PySequence_Size(sequence);
    for (Py_ssize_t i = 0; i < size; ++i) {
        PyObject* item = PySequence_GetItem(sequence, i);
        const double v = item ? PyFloat_AsDouble(item) : -1.0;
        Py_XDECREF(item);
        if (PyErr_Occurred()) {
            Py_DECREF(sequence);

            return false;
        }
        point->push_back(v);
    }
    Py_DECREF(sequence);
    if (point->size() != 3) {
        PyErr_SetString(PyExc_ValueError, "point must have 3 coordinates.");

        return false;
    }

    return true;
}

// The node of source, or NULL with a RuntimeError set.
NodePtr
liveNode(const std::shared_ptr<const SceneSource>& source)
{
    NodePtr node = source ? source->node.lock() : NodePtr();
    if (!node) {
        raiseNoLongerExists("node");
    }

    return node;
}

class Query {
public:
    Query(const std::shared_ptr<const SceneSource>& source,
          const std::string& path,
          KindEnum kind)
        : _node(liveNode(source))
    {
        if (source) {
            _request.node = source->node;
            _request.view = source->view;
            _request.loadPaths = source->loadPaths;
        }
        _request.path = path;
        _request.kind = kind;
    }

    Request& request() { return _request; }

    // Whether the node is there; if not, a RuntimeError is set, which no argument parsing may run under.
    bool isLive() const { return bool(_node); }

    // Whether the query can go on: false with a Python error set when the node is gone or frame
    // is not a number.
    bool start(PyObject* frame)
    {
        return _node && resolveFrame(_node, frame, &_request.frame);
    }

    // Runs it, or on the main thread inside an expression answers from the finished queries
    // or with the default while a worker runs it. missing is what a missing value converts to.
    PyObject* answer(PyObject* missing = NULL)
    {
        Outcome outcome;
        if (SceneExpressionQuery::mayNotBlock()) {
            if (!SceneExpressionQuery::findOrStart(_request, &outcome)) {
                return toPython(SceneExpressionQuery::defaultValue(_request.kind), missing);
            }
        } else {
            // Upstream expressions evaluated by the scene's nodes need the Python lock.
            PythonUnlockedWhileWaiting unlocked;
            outcome = SceneExpressionQuery::run(_request);
        }
        switch (outcome.error) {
        case SceneExpressionQuery::eErrorNone:
            break;
        case SceneExpressionQuery::eErrorValue:
            PyErr_SetString(PyExc_ValueError, outcome.message.c_str());

            return NULL;
        case SceneExpressionQuery::eErrorType:
            PyErr_SetString(PyExc_TypeError, outcome.message.c_str());

            return NULL;
        case SceneExpressionQuery::eErrorRuntime:
            PyErr_SetString(PyExc_RuntimeError, outcome.message.c_str());

            return NULL;
        }

        return toPython(outcome.value, missing);
    }

    PyObject* run(PyObject* frame,
                  PyObject* missing = NULL)
    {
        return start(frame) ? answer(missing) : NULL;
    }

private:
    NodePtr _node;
    Request _request;
};

void
registerSceneRead(const std::shared_ptr<const SceneSource>& source,
                  int fromExprDimension,
                  Param* param)
{
    const NodePtr node = source ? source->node.lock() : NodePtr();
    const KnobIPtr expressionKnob = param ? param->getInternalKnob() : KnobIPtr();

    if (node && expressionKnob) {
        expressionKnob->addMetadataDependency(fromExprDimension, node);
    }
}
} // namespace

Scene::Scene()
{
}

Scene
Scene::ofNode(const NodePtr& node,
              int view)
{
    std::shared_ptr<SceneSource> source = std::make_shared<SceneSource>();
    source->node = node;
    source->view = view;
    Scene scene;
    scene._source = source;

    return scene;
}

Scene
Scene::_load(const QStringList& paths,
             bool descendants) const
{
    std::shared_ptr<SceneSource> source = std::make_shared<SceneSource>();
    if (_source) {
        *source = *_source;
    }
    std::vector<std::string> added;
    for (const QString& path : paths) {
        added.push_back(path.toStdString());
    }
    SceneExpressionQuery::addLoadPaths(&source->loadPaths, added, descendants);
    Scene scene;
    scene._source = source;

    return scene;
}

PyObject*
Scene::loadedPaths() const
{
    const std::size_t size = _source ? _source->loadPaths.size() : 0;
    PyObject* list = PyList_New((Py_ssize_t)size);
    if (!list) {
        return NULL;
    }
    for (std::size_t i = 0; i < size; ++i) {
        const SceneExpressionQuery::LoadPath& p = _source->loadPaths[i];
        PyObject* item = Py_BuildValue("(s#O)", p.path.data(), (Py_ssize_t)p.path.size(), p.descendants ? Py_True : Py_False);
        if (!item) {
            Py_DECREF(list);

            return NULL;
        }
        PyList_SetItem(list, (Py_ssize_t)i, item);
    }

    return list;
}

PyObject*
Scene::upAxis() const
{
    return Query(_source, std::string(), SceneExpressionQuery::eKindUpAxis).run(NULL);
}

PyObject*
Scene::metersPerUnit() const
{
    return Query(_source, std::string(), SceneExpressionQuery::eKindMetersPerUnit).run(NULL);
}

PyObject*
Scene::timeCodesPerSecond() const
{
    return Query(_source, std::string(), SceneExpressionQuery::eKindTimeCodesPerSecond).run(NULL);
}

PyObject*
Scene::defaultPrim() const
{
    return Query(_source, std::string(), SceneExpressionQuery::eKindDefaultPrim).run(NULL);
}

PyObject*
Scene::renderSettings() const
{
    return Query(_source, std::string(), SceneExpressionQuery::eKindRenderSettings).run(NULL);
}

PyObject*
Scene::renderCamera(PyObject* frame) const
{
    return Query(_source, std::string(), SceneExpressionQuery::eKindRenderCamera).run(frame);
}

ScenePrim
Scene::prim(const QString& path) const
{
    return primAt(path.toStdString());
}

ScenePrim
Scene::primAt(const std::string& path) const
{
    ScenePrim prim;
    prim._source = _source;
    prim._path = path;

    return prim;
}

ScenePrim::ScenePrim()
{
}

ScenePrim
ScenePrim::primAt(const std::string& path) const
{
    ScenePrim prim;
    prim._source = _source;
    prim._path = path;

    return prim;
}

QString
ScenePrim::path() const
{
    return QString::fromStdString(_path);
}

QString
ScenePrim::name() const
{
    const std::size_t slash = _path.rfind('/');

    return QString::fromStdString(slash == std::string::npos ? _path : _path.substr(slash + 1));
}

PyObject*
ScenePrim::parent() const
{
    const std::size_t slash = _path.rfind('/');
    if ((slash == std::string::npos) || (_path == "/")) {
        Py_RETURN_NONE;
    }
    const std::string parentPath = (slash == 0) ? std::string("/") : _path.substr(0, slash);

    return PyUnicode_FromStringAndSize(parentPath.data(), (Py_ssize_t)parentPath.size());
}

PyObject*
ScenePrim::closestAncestor(PyObject* frame) const
{
    return Query(_source, _path, SceneExpressionQuery::eKindClosestAncestor).run(frame);
}

PyObject*
ScenePrim::children(PyObject* frame) const
{
    return Query(_source, _path, SceneExpressionQuery::eKindChildren).run(frame);
}

PyObject*
ScenePrim::exists(PyObject* frame) const
{
    return Query(_source, _path, SceneExpressionQuery::eKindExists).run(frame);
}

PyObject*
ScenePrim::typeName() const
{
    return Query(_source, _path, SceneExpressionQuery::eKindTypeName).run(NULL);
}

PyObject*
ScenePrim::kind() const
{
    return Query(_source, _path, SceneExpressionQuery::eKindKind).run(NULL);
}

PyObject*
ScenePrim::isActive() const
{
    return Query(_source, _path, SceneExpressionQuery::eKindIsActive).run(NULL);
}

PyObject*
ScenePrim::purpose() const
{
    return Query(_source, _path, SceneExpressionQuery::eKindPurpose).run(NULL);
}

PyObject*
ScenePrim::isVisible(PyObject* frame) const
{
    return Query(_source, _path, SceneExpressionQuery::eKindIsVisible).run(frame);
}

PyObject*
ScenePrim::invisibleAncestors(PyObject* frame) const
{
    return Query(_source, _path, SceneExpressionQuery::eKindInvisibleAncestors).run(frame);
}

PyObject*
ScenePrim::worldTransform(PyObject* frame,
                          bool invert) const
{
    Query query(_source, _path, SceneExpressionQuery::eKindWorldTransform);
    query.request().invert = invert;

    return query.run(frame);
}

PyObject*
ScenePrim::localTransform(PyObject* frame,
                          bool invert) const
{
    Query query(_source, _path, SceneExpressionQuery::eKindLocalTransform);
    query.request().invert = invert;

    return query.run(frame);
}

PyObject*
ScenePrim::relativeTransform(PyObject* other,
                             PyObject* frame,
                             bool invert) const
{
    Query query(_source, _path, SceneExpressionQuery::eKindRelativeTransform);
    query.request().invert = invert;
    if (!query.isLive() || !primPathArgument(other, "other", &query.request().relativeTo)) {
        return NULL;
    }
    if (query.request().relativeTo.empty()) {
        PyErr_SetString(PyExc_ValueError, "relativeTransform() needs the prim to be relative to.");

        return NULL;
    }

    return query.run(frame);
}

namespace {
PyObject*
spaceQuery(const std::shared_ptr<const SceneSource>& source,
           const std::string& path,
           KindEnum kind,
           PyObject* frame,
           const QString& space,
           PyObject* relativeTo,
           PyObject* purposes,
           const QString* order)
{
    Query query(source, path, kind);
    if (!query.isLive()) {
        return NULL;
    }
    query.request().space = space.toStdString();
    if (order) {
        query.request().order = order->toStdString();
    }
    if (!primPathArgument(relativeTo, "relativeTo", &query.request().relativeTo) || !purposesArgument(purposes, &query.request().purposes)) {
        return NULL;
    }
    // relativeTo only counts in the relative space, so that it does not split the cache otherwise.
    if (query.request().space != "relative") {
        query.request().relativeTo.clear();
    }

    return query.run(frame);
}
} // namespace

PyObject*
ScenePrim::translate(PyObject* frame,
                     const QString& space,
                     PyObject* relativeTo) const
{
    return spaceQuery(_source, _path, SceneExpressionQuery::eKindTranslate, frame, space, relativeTo, NULL, NULL);
}

PyObject*
ScenePrim::rotate(PyObject* frame,
                  const QString& space,
                  PyObject* relativeTo,
                  const QString& order) const
{
    return spaceQuery(_source, _path, SceneExpressionQuery::eKindRotate, frame, space, relativeTo, NULL, &order);
}

PyObject*
ScenePrim::scale(PyObject* frame,
                 const QString& space,
                 PyObject* relativeTo) const
{
    return spaceQuery(_source, _path, SceneExpressionQuery::eKindScale, frame, space, relativeTo, NULL, NULL);
}

PyObject*
ScenePrim::bound(PyObject* frame,
                 const QString& space,
                 PyObject* relativeTo,
                 PyObject* purposes) const
{
    return spaceQuery(_source, _path, SceneExpressionQuery::eKindBound, frame, space, relativeTo, purposes, NULL);
}

PyObject*
ScenePrim::boundCenter(PyObject* frame,
                       const QString& space,
                       PyObject* relativeTo,
                       PyObject* purposes) const
{
    return spaceQuery(_source, _path, SceneExpressionQuery::eKindBoundCenter, frame, space, relativeTo, purposes, NULL);
}

PyObject*
ScenePrim::boundSize(PyObject* frame,
                     const QString& space,
                     PyObject* relativeTo,
                     PyObject* purposes) const
{
    return spaceQuery(_source, _path, SceneExpressionQuery::eKindBoundSize, frame, space, relativeTo, purposes, NULL);
}

PyObject*
ScenePrim::material(const QString& purpose) const
{
    Query query(_source, _path, SceneExpressionQuery::eKindMaterial);
    query.request().name = purpose.toStdString();

    return query.run(NULL);
}

PyObject*
ScenePrim::metadata(const QString& key) const
{
    Query query(_source, _path, SceneExpressionQuery::eKindMetadata);
    query.request().name = key.toStdString();

    return query.run(NULL);
}

PyObject*
ScenePrim::fieldOfView(PyObject* frame,
                       const QString& axis) const
{
    Query query(_source, _path, SceneExpressionQuery::eKindFieldOfView);
    query.request().axis = axis.toStdString();

    return query.run(frame);
}

PyObject*
ScenePrim::apertureAspectRatio(PyObject* frame) const
{
    return Query(_source, _path, SceneExpressionQuery::eKindApertureAspectRatio).run(frame);
}

PyObject*
ScenePrim::frustum(PyObject* frame) const
{
    return Query(_source, _path, SceneExpressionQuery::eKindFrustum).run(frame);
}

PyObject*
ScenePrim::projectPoint(PyObject* point,
                        PyObject* frame) const
{
    Query query(_source, _path, SceneExpressionQuery::eKindProjectPoint);
    if (!query.isLive() || !pointArgument(point, &query.request().point)) {
        return NULL;
    }

    return query.run(frame);
}

SceneAttribute
ScenePrim::attribute(const QString& name) const
{
    SceneAttribute attribute;
    attribute._source = _source;
    attribute._path = _path;
    attribute._name = name.toStdString();

    return attribute;
}

SceneAttribute
ScenePrim::primvar(const QString& name,
                   bool inherit) const
{
    SceneAttribute attribute;
    attribute._source = _source;
    attribute._path = _path;
    attribute._name = name.toStdString();
    attribute._primvar = true;
    attribute._inherit = inherit;

    return attribute;
}

SceneRelationship
ScenePrim::relationship(const QString& name) const
{
    SceneRelationship relationship;
    relationship._source = _source;
    relationship._path = _path;
    relationship._name = name.toStdString();

    return relationship;
}

SceneAttribute::SceneAttribute()
    : _primvar(false)
    , _inherit(true)
{
}

namespace {
PyObject*
attributeQuery(const std::shared_ptr<const SceneSource>& source,
               const std::string& path,
               const std::string& name,
               bool primvar,
               bool inherit,
               KindEnum kind,
               PyObject* frame,
               PyObject* missing)
{
    Query query(source, path, kind);
    query.request().name = name;
    query.request().primvar = primvar;
    query.request().inherit = primvar && inherit;

    return query.run(frame, missing);
}
} // namespace

PyObject*
SceneAttribute::exists(PyObject* frame) const
{
    return attributeQuery(_source, _path, _name, _primvar, _inherit, SceneExpressionQuery::eKindAttributeExists, frame, NULL);
}

PyObject*
SceneAttribute::get(PyObject* frame,
                    PyObject* defaultValue) const
{
    return attributeQuery(_source, _path, _name, _primvar, _inherit, SceneExpressionQuery::eKindAttributeGet, frame, isNone(defaultValue) ? Py_None : defaultValue);
}

PyObject*
SceneAttribute::typeName() const
{
    return attributeQuery(_source, _path, _name, _primvar, _inherit, SceneExpressionQuery::eKindAttributeTypeName, NULL, NULL);
}

PyObject*
SceneAttribute::isAuthored() const
{
    return attributeQuery(_source, _path, _name, _primvar, _inherit, SceneExpressionQuery::eKindAttributeIsAuthored, NULL, NULL);
}

PyObject*
SceneAttribute::timeSamples() const
{
    return attributeQuery(_source, _path, _name, _primvar, _inherit, SceneExpressionQuery::eKindAttributeTimeSamples, NULL, NULL);
}

PyObject*
SceneAttribute::source(PyObject* frame) const
{
    return attributeQuery(_source, _path, _name, _primvar, _inherit, SceneExpressionQuery::eKindAttributeSource, frame, NULL);
}

void
SceneAttribute::addAsDependencyOf(int fromExprDimension,
                                  Param* param,
                                  int /*dimension*/)
{
    registerSceneRead(_source, fromExprDimension, param);
}

SceneRelationship::SceneRelationship()
{
}

PyObject*
SceneRelationship::targets() const
{
    Query query(_source, _path, SceneExpressionQuery::eKindRelationshipTargets);
    query.request().name = _name;

    return query.run(NULL);
}

NATRON_PYTHON_NAMESPACE_EXIT;
NATRON_NAMESPACE_EXIT;
