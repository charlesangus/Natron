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

#ifndef Engine_AppInstanceWrapper_h
#define Engine_AppInstanceWrapper_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

/**
 * @brief Simple wrap for the AppInstance class that is the API we want to expose to the Python
 * Engine module.
 **/

#include <map>
#include <memory>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/PyNode.h"
#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER;

class UndoStepGuard;
class UndoSuppressGuard;

NATRON_PYTHON_NAMESPACE_ENTER;

class AppSettings
{
public:

    AppSettings(const SettingsPtr& settings);

    Param* getParam(const QString& scriptName) const;
    std::list<Param*> getParams() const;

    void saveSettings();

    void restoreDefaultSettings();

private:

    SettingsPtr _settings;
};


class NodeCreationProperty
{


public:

    NodeCreationProperty()
    {

    }

    virtual ~NodeCreationProperty()
    {

    }

};

typedef std::map<QString, NodeCreationProperty*> NodeCreationPropertyMap;

class IntNodeCreationProperty : public NodeCreationProperty
{
    std::vector<int> values;

public:

    IntNodeCreationProperty(int value)
    : NodeCreationProperty()
    , values()
    {
        values.push_back(value);
    }

    IntNodeCreationProperty(const std::vector<int>& values = std::vector<int>())
    : NodeCreationProperty()
    , values(values)
    {

    }

    void setValue(int value, int index = 0)
    {
        if (index < 0) {
            return;
        }
        if (index >= (int)values.size()) {
            values.resize(index + 1);
        }
        values[index] = value;
    }

    const std::vector<int>& getValues() const
    {
        return values;
    }

    virtual ~IntNodeCreationProperty()
    {
    }
};

class BoolNodeCreationProperty : public NodeCreationProperty
{
    std::vector<bool> values;

public:

    BoolNodeCreationProperty(bool value)
    : NodeCreationProperty()
    , values()
    {
        values.push_back(value);
    }

    BoolNodeCreationProperty(const std::vector<bool>& values = std::vector<bool>())
    : NodeCreationProperty()
    , values(values)
    {

    }

    void setValue(bool value, int index = 0)
    {
        if (index < 0) {
            return;
        }
        if (index >= (int)values.size()) {
            values.resize(index + 1);
        }
        values[index] = value;
    }

    const std::vector<bool>& getValues() const
    {
        return values;
    }


    virtual ~BoolNodeCreationProperty()
    {
    }
};

class FloatNodeCreationProperty : public NodeCreationProperty
{
    std::vector<double> values;

public:

    FloatNodeCreationProperty(double value)
    : NodeCreationProperty()
    , values()
    {
        values.push_back(value);
    }

    FloatNodeCreationProperty(const std::vector<double>& values = std::vector<double>())
    : NodeCreationProperty()
    , values(values)
    {

    }

    void setValue(double value, int index = 0)
    {
        if (index < 0) {
            return;
        }
        if (index >= (int)values.size()) {
            values.resize(index + 1);
        }
        values[index] = value;
    }

    const std::vector<double>& getValues() const
    {
        return values;
    }


    virtual ~FloatNodeCreationProperty()
    {
    }
};

class StringNodeCreationProperty : public NodeCreationProperty
{
    std::vector<std::string> values;

public:

    StringNodeCreationProperty(const std::string& value)
    : NodeCreationProperty()
    , values()
    {
        values.push_back(value);
    }

    StringNodeCreationProperty(const std::vector<std::string>& values = std::vector<std::string>())
    : NodeCreationProperty()
    , values(values)
    {

    }

    void setValue(const std::string& value, int index = 0)
    {
        if (index < 0) {
            return;
        }
        if (index >= (int)values.size()) {
            values.resize(index + 1);
        }
        values[index] = value;
    }

    const std::vector<std::string>& getValues() const
    {
        return values;
    }


    virtual ~StringNodeCreationProperty()
    {
    }
};

/**
 * @brief The context manager App.newUndoStep() returns. Python API edits made inside its with
 * block are one undo entry, labelled by the outermost step when steps nest. Leaving the block
 * through an exception keeps the edits already made and lets the exception propagate. Without
 * an undo history (background, command line) or off the main thread it does nothing.
 **/
class UndoStepContext {
public:
    ~UndoStepContext();

    void enter();

    void exit();

private:
    friend class App;

    UndoStepContext(const AppInstancePtr& app,
                    const std::string& label);

    UndoStepContext(const UndoStepContext&) = delete;
    UndoStepContext& operator=(const UndoStepContext&) = delete;

    AppInstanceWPtr _app;
    std::string _label;
    // One guard per enter() still open, so that a context re-entered while open closes in order.
    std::vector<std::shared_ptr<UndoStepGuard>> _steps;
};

/**
 * @brief The context manager App.noUndoStep() returns. Python API edits made inside its with
 * block are not recorded, even inside a step; steps opened inside it record nothing. Without an
 * undo history or off the main thread it does nothing.
 **/
class NoUndoStepContext {
public:
    ~NoUndoStepContext();

    void enter();

    void exit();

private:
    friend class App;

    explicit NoUndoStepContext(const AppInstancePtr& app);

    NoUndoStepContext(const NoUndoStepContext&) = delete;
    NoUndoStepContext& operator=(const NoUndoStepContext&) = delete;

    AppInstanceWPtr _app;
    std::vector<std::shared_ptr<UndoSuppressGuard>> _suppressions;
};

class App
    : public Group,
      public UserParamHolder {
    Q_DECLARE_TR_FUNCTIONS(App)

private:
    AppInstanceWPtr _instance;

public:


    App(const AppInstancePtr& instance);

    virtual ~App() {}

    int getAppID() const;

    AppInstancePtr getInternalApp() const;

    /**
     * @brief Returns the node of the project, at any depth, whose persistent ID is id, see
     * Effect.getNodeId(), or None when no active node has it.
     **/
    Effect* getNodeById(const QString& id) const;

    /**
     * @brief Creates a new instance of the plugin identified by the given pluginID.
     * @param majorVersion If different than -1, it will try to load a specific major version
     * of the plug-in, otherwise it will default to the greatest major version found for that plug-in.
     * @param group If not NULL, this should be a pointer to a group node where-in to insert the newly created effect.
     * If NULL, the newly created node will be inserted in the project's root.
     **/
    Effect* createNode(const QString& pluginID,
                       int majorVersion = -1,
                       Group* group = 0,
                       const NodeCreationPropertyMap& props = NodeCreationPropertyMap()) const;
    /**
     * @brief Creates a loop's begin and end nodes together, the end fed by the begin and placed
     * below it, or to its right for a kernel graph's "ForLoop" and "WhileLoop", all selected, as
     * one undo step. kind is one of "GeoForEach", "GeoSolver", "Loop"
     * and "ParticleSolver", or, in a kernel graph, "ForLoop" and "WhileLoop". A "ParticleSolver" also gets a ParticleEmit between its begin and end,
     * with source on the emitter's Source, or a ParticleEmitImage and a 2D Space when source
     * outputs an image. Returns [begin, end, then the nodes the kind built between them], or an
     * empty list when kind names no loop pair or a node could not be created. group is as for
     * createNode(); source must be in that group and is otherwise ignored.
     **/
    std::list<Effect*> createLoopPair(const QString& kind,
                                      Group* group = 0,
                                      Effect* source = 0) const;

    Effect* createReader(const QString& filename,
                         Group* group = 0,
                         const NodeCreationPropertyMap& props = NodeCreationPropertyMap()) const;
    Effect* createWriter(const QString& filename,
                         Group* group = 0,
                         const NodeCreationPropertyMap& props = NodeCreationPropertyMap()) const;

    int timelineGetTime() const;

    int timelineGetLeftBound() const;

    int timelineGetRightBound() const;

    void addFormat(const QString& formatSpec);

    /**
     * @brief Waits, processing events, until every Reload of a scene file requested so far has
     * read its files again and asked its node's viewers to render the new content, or timeoutMs milliseconds passed
     * (no limit when negative). A Reload pressed while a viewer renders returns before the files
     * are read: the viewer stops its render first, without holding up the interface. Returns
     * whether no Reload is still pending. Call it from the main thread after pressing a scene
     * node's Reload, before reading what the node outputs or waiting for its viewer's frame. A
     * timeoutMs of 0 only asks, so a script that polls from its own event loop steps can wait
     * with it too.
     **/
    bool waitForReloads(int timeoutMs = 60000);

    /**
     * @brief Processes events until the scene reads that expressions started on the main thread
     * have finished and their knobs have refreshed, or until timeoutMs milliseconds have passed
     * (no limit when negative). Returns whether none is still running. An expression evaluated
     * on the main thread does not wait for a scene read: it uses the read's default until the read
     * is done, so a script calls this before getting a knob whose expression reads a scene.
     **/
    bool waitForSceneQueries(int timeoutMs = 60000);

    /**
     * @brief Runs the overlay warp bench of Engine/OverlayWarpBench.h in this app's project, which
     * it resets, printing its OVERLAY_WARP_BENCH lines on stdout. With full, every approach is
     * timed within a budget at 1, 100 and 500 shapes; otherwise each runs once over a single shape.
     * The GPU approach uses the render context pool as the preferences configure it and falls back
     * to c_emulated without one. Returns whether every accuracy and consistency check passed. Call
     * it from the main thread.
     **/
    bool runOverlayWarpBench(bool full = true);

    void render(Effect* writeNode, int firstFrame, int lastFrame, int frameStep = 1);
    void render(const std::list<Effect*>& effects, const std::list<int>& firstFrames, const std::list<int>& lastFrames, const std::list<int>& frameSteps);

    Param* getProjectParam(const QString& name) const;

    void writeToScriptEditor(const QString& message);

    /**
     * @brief Posts a notification to the status bar's notification history without blocking,
     * from any thread; it is also written to the error log. severity is "info", "warning" or
     * "error"; any other value raises ValueError. In background mode it is printed to the console.
     * From Python an optional fourth argument, a list of (label, callable) tuples, adds a button
     * per tuple to the notification that calls the callable with no arguments on the main thread;
     * a malformed list raises TypeError.
     **/
    void notify(const QString& severity, const QString& title, const QString& message);

    /**
     * @brief Saves the project as a .ntpz project bundle. A project already saved by the user is
     * saved again to its own file and filename is ignored; otherwise this is saveProjectAs().
     * Project path variables such as [Project] in filename are expanded. Returns false when the
     * project could not be saved.
     **/
    bool saveProject(const QString& filename);

    /**
     * @brief Saves the project as a .ntpz project bundle at filename, which becomes the project's
     * file. Project path variables in filename are expanded. Returns false when the project could
     * not be saved.
     **/
    bool saveProjectAs(const QString& filename);
    bool saveTempProject(const QString& filename);

    /**
     * @brief Loads the .ntpz project bundle at filename, or the unzipped bundle folder (or its
     * project.yaml) there. In background mode it replaces the current project and returns this
     * application; in the GUI it is opened the way the Open Project menu entry opens one.
     * Returns None, without raising, when the path does not exist or cannot be loaded; the
     * reason is reported as an error: a damaged file, one that is not a Natron project, a
     * project saved by a newer Natron, or a project in the old XML .ntp format, which this
     * version cannot open. A path that is refused before loading leaves the current project
     * as it was. Problems the load worked around, such as a missing input node, are
     * reported as warnings and the project still loads.
     **/
    App* loadProject(const QString& filename);

    /**
     * @brief Imports the nodes of the .ntpz project bundle (or unzipped bundle folder) at filename
     * into group, or into the project's root when group is None, and returns the created top-level
     * nodes. Unlike createNode(), a None group means the project root, never the node-creation
     * context. They get new names and new persistent IDs, keep their connections among themselves,
     * and remember the template they came from. Each created node is recorded in the script's
     * undo step. Raises RuntimeError with the loader's message when the file is missing,
     * unreadable or not a project (no node is created), when only part of the template could be
     * imported (the nodes that were created stay in place, and the message lists the problems),
     * and when called from a thread other than the main one. Raises ValueError when group is not
     * a group of this application, is a node that is not a group, or is a PyPlug that is not
     * unlocked for editing.
     **/
    std::list<Effect*> importTemplate(const QString& filename, Group* group = 0);

    enum ImportTemplateError {
        eImportTemplateErrorNone,
        eImportTemplateErrorFailed,
        eImportTemplateErrorBadGroup
    };

    /**
     * @brief Internal variant of importTemplate() that reports a failure instead of raising it.
     * errorKind is set to eImportTemplateErrorNone on success, eImportTemplateErrorFailed when the
     * import failed in whole or in part (error holds the message) and eImportTemplateErrorBadGroup
     * when group cannot take the nodes. The list is empty on any failure.
     **/
    std::list<Effect*> importTemplateChecked(const QString& filename, Group* group, QString* error, ImportTemplateError* errorKind);

    /**
     * @brief The project's unresolved merge conflicts, in order, as a list of dicts: "index" (what
     * resolveMergeConflict() takes), "node" (the fully qualified name of the node, empty when it
     * is gone or the conflict is on the project), "nodeId", "kind", "label" and "choices", the
     * names resolveMergeConflict() takes ("mine", "theirs", "base" or an option's name), with
     * their labels in "choiceLabels".
     **/
    PyObject* getMergeConflicts() const;

    /**
     * @brief Resolves the merge conflict at index with the choice getMergeConflicts() names choice.
     * Returns false, with the reason in the script editor, when there is no such conflict or
     * choice or it could not be applied; the graph is then left as it was.
     **/
    virtual bool resolveMergeConflict(int index, const QString& choice);

    /**
     * @brief Makes a template named name of nodes, which must all be in group (the project's root
     * when group is None), or of all the group's nodes without an origin when nodes is empty, and
     * returns its template node. It is version 0 until published, and its publish folder is the
     * project's folder. One undo step in the GUI. Raises RuntimeError when a node already belongs
     * to a template, is a template node or is not in group, and when called from a thread other
     * than the main one.
     **/
    Effect* defineTemplate(const std::list<Effect*>& nodes, const QString& name, Group* group = 0);

    /**
     * @brief Writes the template import templateKey as its next version, <name>_v<NNN>.ntpz in
     * its publish folder, and returns the written path. Raises RuntimeError, writing nothing,
     * when the folder is missing or not writable, when that version or a newer one is already
     * there, when a file of another template has the same name, and when called from a thread
     * other than the main one. Like a save, it is not an undo step.
     **/
    QString publishTemplate(const QString& templateKey);

    /**
     * @brief Merges the newest version with the template's ID in its publish folder into the
     * project, as one undo step in the GUI, and returns the status: "updated", "upToDate" or
     * "lowMatch", the last when too few of the base's nodes are in the file and nothing was
     * merged. Raises RuntimeError when no version is published there, when the merge failed and
     * when called from a thread other than the main one.
     **/
    QString updateTemplateToLatest(const QString& templateKey);

    // Internal variants of the three above that report a failure in error instead of raising it.
    Effect* defineTemplateChecked(const std::list<Effect*>& nodes, const QString& name, Group* group, QString* error);
    QString publishTemplateChecked(const QString& templateKey, QString* error);
    QString updateTemplateToLatestChecked(const QString& templateKey, QString* error);

    ///Close the current project but keep the window
    bool resetProject();

    ///Reset + close window, quit if last window
    bool closeProject();

    ///Opens a new window
    App* newProject();
    std::list<QString> getViewNames() const;

    std::list<ImageLayer> getProjectLayers() const;

    ImageLayer* getProjectLayer(const QString& id) const;

    void addProjectLayer(const ImageLayer& layer);

    ImageLayer* addProjectLayer(const QString& id, const QStringList& channels);

    bool removeProjectLayer(const QString& id);

    /**
     * @brief Returns a context manager whose with block is one undo entry named label, see
     * UndoStepContext.
     **/
    UndoStepContext* newUndoStep(const QString& label);

    /**
     * @brief Returns a context manager whose with block is not recorded for undo, see
     * NoUndoStepContext.
     **/
    NoUndoStepContext* noUndoStep();

protected:

    void renderInternal(bool forceBlocking, Effect* writeNode, int firstFrame, int lastFrame, int frameStep);
    void renderInternal(bool forceBlocking, const std::list<Effect*>& effects, const std::list<int>& firstFrames, const std::list<int>& lastFrames,
                        const std::list<int>& frameSteps);

    /**
     * @brief Null, with a RuntimeError raised, when group is a deleted node.
     **/
    NodeCollectionPtr getCollectionFromGroup(Group* group) const;

    /**
     * @brief Creates the node in collection. A script creation is silent, unconnected and has no undo
     * command of its own; an interactive one keeps the defaults a node graph creation has.
     **/
    Effect* createNodeInCollection(const QString& pluginID,
                                   int majorVersion,
                                   const NodeCollectionPtr& collection,
                                   const NodeCreationPropertyMap& props,
                                   bool interactive) const;
};

NATRON_PYTHON_NAMESPACE_EXIT;
NATRON_NAMESPACE_EXIT;

#endif // Engine_AppInstanceWrapper_h
