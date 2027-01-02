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

#ifndef Engine_PyScene_h
#define Engine_PyScene_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include <QString>
#include <QStringList>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER;
NATRON_PYTHON_NAMESPACE_ENTER;

class Effect;
class Param;
class ScenePrim;
class SceneAttribute;
class SceneRelationship;

// The node, view and load paths a Scene and everything taken from it read with.
struct SceneSource;

/**
 * @brief The scene a node puts out, as Effect.scene() returns it. Holding one reads nothing:
 * every getter evaluates the node's scene with the payloads its load() calls named, and nothing
 * else, loaded. Off the main thread and in scripts a getter waits for its answer; inside an
 * expression on the main thread a getter not answered yet returns its default and the expression
 * is evaluated again once the answer is in.
 **/
class Scene {
public:
    Scene();

    // Scene.load(*paths, descendants=True) calls it with the paths as a list.
    Scene _load(const QStringList& paths,
                bool descendants = true) const;

    PyObject* loadedPaths() const;

    PyObject* upAxis() const;
    PyObject* metersPerUnit() const;
    PyObject* timeCodesPerSecond() const;
    PyObject* defaultPrim() const;

    // Paths, made into ScenePrims by the binding.
    PyObject* renderSettings() const;
    PyObject* renderCamera(PyObject* frame = nullptr) const;

    ScenePrim prim(const QString& path) const;

    ScenePrim primAt(const std::string& path) const;

private:
    friend class Effect;
    friend class ScenePrim;

    static Scene ofNode(const NodePtr& node,
                        int view);

    std::shared_ptr<const SceneSource> _source;
};

/**
 * @brief A prim path of a Scene. Holding one reads nothing.
 **/
class ScenePrim {
public:
    ScenePrim();

    QString path() const;
    QString name() const;

    // Paths, made into ScenePrims by the binding.
    PyObject* parent() const;
    PyObject* closestAncestor(PyObject* frame = nullptr) const;
    PyObject* children(PyObject* frame = nullptr) const;

    PyObject* exists(PyObject* frame = nullptr) const;
    PyObject* typeName() const;
    PyObject* kind() const;
    PyObject* isActive() const;
    PyObject* purpose() const;
    PyObject* isVisible(PyObject* frame = nullptr) const;
    PyObject* invisibleAncestors(PyObject* frame = nullptr) const;

    PyObject* worldTransform(PyObject* frame = nullptr,
                             bool invert = false) const;
    PyObject* localTransform(PyObject* frame = nullptr,
                             bool invert = false) const;
    PyObject* relativeTransform(PyObject* other,
                                PyObject* frame = nullptr,
                                bool invert = false) const;
    PyObject* translate(PyObject* frame = nullptr,
                        const QString& space = QString::fromUtf8("world"),
                        PyObject* relativeTo = nullptr) const;
    PyObject* rotate(PyObject* frame = nullptr,
                     const QString& space = QString::fromUtf8("world"),
                     PyObject* relativeTo = nullptr,
                     const QString& order = QString::fromUtf8("XYZ")) const;
    PyObject* scale(PyObject* frame = nullptr,
                    const QString& space = QString::fromUtf8("world"),
                    PyObject* relativeTo = nullptr) const;

    PyObject* bound(PyObject* frame = nullptr,
                    const QString& space = QString::fromUtf8("world"),
                    PyObject* relativeTo = nullptr,
                    PyObject* purposes = nullptr) const;
    PyObject* boundCenter(PyObject* frame = nullptr,
                          const QString& space = QString::fromUtf8("world"),
                          PyObject* relativeTo = nullptr,
                          PyObject* purposes = nullptr) const;
    PyObject* boundSize(PyObject* frame = nullptr,
                        const QString& space = QString::fromUtf8("world"),
                        PyObject* relativeTo = nullptr,
                        PyObject* purposes = nullptr) const;

    PyObject* material(const QString& purpose = QString()) const;
    PyObject* metadata(const QString& key) const;

    PyObject* fieldOfView(PyObject* frame = nullptr,
                          const QString& axis = QString::fromUtf8("horizontal")) const;
    PyObject* apertureAspectRatio(PyObject* frame = nullptr) const;
    PyObject* frustum(PyObject* frame = nullptr) const;
    PyObject* projectPoint(PyObject* point,
                           PyObject* frame = nullptr) const;

    SceneAttribute attribute(const QString& name) const;
    SceneAttribute primvar(const QString& name,
                           bool inherit = true) const;
    SceneRelationship relationship(const QString& name) const;

    ScenePrim primAt(const std::string& path) const;

private:
    friend class Scene;

    std::shared_ptr<const SceneSource> _source;
    std::string _path;
};

/**
 * @brief An attribute or primvar of a ScenePrim. Holding one reads nothing.
 **/
class SceneAttribute {
public:
    SceneAttribute();

    PyObject* exists(PyObject* frame = nullptr) const;
    PyObject* get(PyObject* frame = nullptr,
                  PyObject* defaultValue = nullptr) const;
    PyObject* typeName() const;
    PyObject* isAuthored() const;
    PyObject* timeSamples() const;
    PyObject* source(PyObject* frame = nullptr) const;

    /**
     * @brief Records that the expression at fromExprDimension of param reads the scene this
     * attribute belongs to. Called by the expression dependency scan for get() calls.
     **/
    void addAsDependencyOf(int fromExprDimension,
                           Param* param,
                           int dimension);

private:
    friend class ScenePrim;

    std::shared_ptr<const SceneSource> _source;
    std::string _path;
    std::string _name;
    bool _primvar;
    bool _inherit;
};

/**
 * @brief A relationship of a ScenePrim. Holding one reads nothing.
 **/
class SceneRelationship {
public:
    SceneRelationship();

    PyObject* targets() const;

private:
    friend class ScenePrim;

    std::shared_ptr<const SceneSource> _source;
    std::string _path;
    std::string _name;
};

NATRON_PYTHON_NAMESPACE_EXIT;
NATRON_NAMESPACE_EXIT;

#endif // Engine_PyScene_h
