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

#ifndef NATRON_ENGINE_PYTHONUNDOCOMMANDS_H
#define NATRON_ENGINE_PYTHONUNDOCOMMANDS_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/UndoRecorder.h"
#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

/*
 * How the Python API makes its edits undoable. Each function and guard below does nothing unless
 * the application's recorder is recording (AppInstance::getRecordingUndoRecorder()), so scripts
 * run while loading a project, from hooks or without a window behave as before.
 */

/**
 * @brief Call before the Python API changes knob's values, animation, expression or links. The
 * first call for a knob in a step records the state the step started from; undoing the step
 * restores it with everything the step changed on the knob. Knobs of panels made by Python are
 * not recorded: those panels have no undo of their own and are not part of the project.
 * Returns false, recording nothing and with a Python RuntimeError set, if a running IsolatedJob
 * reads the knob and the calling thread is outside it: the caller then returns to Python without
 * changing the knob. Call with the GIL held.
 **/
bool recordPythonKnobEdit(const KnobIPtr& knob) WARN_UNUSED_RETURN;

/**
 * @brief recordPythonKnobEdit() for a knob that may belong to a roto item, which has no holder:
 * itemNode is the node whose curve context holds the item, or null for any other knob.
 **/
bool recordPythonKnobEdit(const KnobIPtr& knob, const NodePtr& itemNode) WARN_UNUSED_RETURN;

/**
 * @brief The recording recordPythonKnobEdit() does, for edits made outside Python, such as the
 * edits of a Viewer overlay inside its gesture's undo step. Call on the main thread before changing
 * knob; does nothing unless the application's recorder is recording.
 **/
void recordKnobEdit(const KnobIPtr& knob);

/**
 * @brief The recording recordKnobEdit() does, for a knob of a roto item, which has no holder: node
 * is the node whose curve context holds the item, and undoing the record needs it to still exist.
 * Call on the main thread before changing knob.
 **/
void recordRotoItemKnobEdit(const NodePtr& node, const KnobIPtr& knob);

/**
 * @brief Call once a node created from Python exists. Undo removes it, redo brings it back.
 **/
void recordPythonNodeCreated(const NodePtr& node);

/**
 * @brief Call once a template import made from Python has added its entry to project's template
 * list, which held importsBefore until then. Undo puts that list back, redo the one the project
 * holds now. created are the nodes the import made.
 **/
void recordPythonTemplateImport(const ProjectPtr& project,
                                const std::list<Serialization::TemplateImportSerialization>& importsBefore,
                                const NodesList& created);

/**
 * @brief Removes node the way deleting it in the node graph does, so that undo can bring it back
 * with its connections. Destroys it outright when nothing records.
 **/
void destroyNodeFromPython(const NodePtr& node, bool autoReconnect);

/**
 * @brief The command destroyNodeFromPython() records, not yet run: redo removes node, undo brings
 * it back, and destroying the command while node is removed destroys node.
 **/
UndoCommandPtr makeNodeRemovedCommand(const NodePtr& node, bool autoReconnect) WARN_UNUSED_RETURN;

/**
 * @brief Runs command's redo() for a Python call that edits node, recording command so that
 * undoing the step undoes it. When nothing records, it only runs it.
 **/
void runPythonUndoCommand(const NodePtr& node, const UndoCommandPtr& command);

/**
 * @brief Records what a Python call changes on one input of a node.
 **/
class PythonInputUndoGuard {
public:
    PythonInputUndoGuard(const NodePtr& node,
                         int inputNb);

    ~PythonInputUndoGuard();

private:
    PythonInputUndoGuard(const PythonInputUndoGuard&) = delete;
    PythonInputUndoGuard& operator=(const PythonInputUndoGuard&) = delete;

    UndoRecorderPtr _recorder;
    NodePtr _node;
    int _inputNb;
    NodeWPtr _before;
};

/**
 * @brief Records what a Python call changes on a node's script name.
 **/
class PythonNodeNameUndoGuard {
public:
    explicit PythonNodeNameUndoGuard(const NodePtr& node);

    ~PythonNodeNameUndoGuard();

private:
    PythonNodeNameUndoGuard(const PythonNodeNameUndoGuard&) = delete;
    PythonNodeNameUndoGuard& operator=(const PythonNodeNameUndoGuard&) = delete;

    UndoRecorderPtr _recorder;
    NodePtr _node;
    std::string _scriptName;
};

struct PythonNodeLayout;

/**
 * @brief Records what a Python call changes on a node's position, size and colour.
 **/
class PythonNodeLayoutUndoGuard {
public:
    explicit PythonNodeLayoutUndoGuard(const NodePtr& node);

    ~PythonNodeLayoutUndoGuard();

private:
    PythonNodeLayoutUndoGuard(const PythonNodeLayoutUndoGuard&) = delete;
    PythonNodeLayoutUndoGuard& operator=(const PythonNodeLayoutUndoGuard&) = delete;

    UndoRecorderPtr _recorder;
    NodePtr _node;
    std::shared_ptr<PythonNodeLayout> _before;
};

/**
 * @brief A weak reference to a holder whose user knob edits are recorded: a node's effect
 * instance or the project. Any other holder gives a reference to nothing.
 **/
class UndoUserKnobHolderRef {
public:
    UndoUserKnobHolderRef();

    explicit UndoUserKnobHolderRef(KnobHolder* holder);

    /**
     * @brief The holder, or null once its node or project is gone.
     **/
    KnobHolderPtr lock() const;

    NodePtr getNode() const;

    ProjectPtr getProject() const;

    /**
     * @brief The text of an undo entry that edits the holder's user knobs.
     **/
    std::string getEditText() const;

private:
    NodeWPtr _node;
    ProjectWPtr _project;
};

struct PythonUserKnobs;
struct UserKnobDependentStates;

/**
 * @brief Records what a Python call changes on a node's or the project's user knobs and page
 * order, and on the expressions and links of the knobs that depend on them. Other holders are not
 * recorded. The project's variables page and its RFV group stay and are refilled. A guard opened while another
 * one is open on the same holder records nothing: the outer one records it all. A call that
 * leaves all of them as they were records nothing either.
 *
 * Undoing the record rebuilds every user knob of the holder, so the knob objects change: it suits
 * edits that create or remove knobs, not edits of a knob that stays.
 **/
class PythonUserKnobsUndoGuard {
public:
    explicit PythonUserKnobsUndoGuard(KnobHolder* holder);

    ~PythonUserKnobsUndoGuard();

private:
    PythonUserKnobsUndoGuard(const PythonUserKnobsUndoGuard&) = delete;
    PythonUserKnobsUndoGuard& operator=(const PythonUserKnobsUndoGuard&) = delete;

    UndoRecorderPtr _recorder;
    UndoUserKnobHolderRef _holder;
    KnobHolderPtr _locked;
    std::shared_ptr<PythonUserKnobs> _before;
    std::shared_ptr<UserKnobDependentStates> _beforeDependents;
};

/**
 * @brief Makes what is done to a node's or the project's user knobs during its lifetime one undo
 * entry labelled label, on the application's recorder. Within another scope or guard on the same
 * holder it adds to that one's entry. Other holders are not recorded.
 *
 * With snapshot set the entry is a PythonUserKnobsUndoGuard's. Without it the operation records
 * its own command through record(), one that undoes it on the knobs it changed.
 *
 * The holder's user knobs are reported changed to the GraphEditRecorder at the end only when
 * markChanged() or record() was called.
 **/
class UserKnobsUndoScope {
public:
    UserKnobsUndoScope(KnobHolder* holder,
                       const std::string& label,
                       bool snapshot = true);

    ~UserKnobsUndoScope();

    /**
     * @brief Adds command, whose edit is already made, to the entry. Inside a guard on the same
     * holder the guard's snapshot covers the edit and command is dropped.
     **/
    void record(const UndoCommandPtr& command);

    void markChanged();

private:
    UserKnobsUndoScope(const UserKnobsUndoScope&) = delete;
    UserKnobsUndoScope& operator=(const UserKnobsUndoScope&) = delete;

    KnobHolder* _holder;
    bool _changed;
    std::unique_ptr<UndoStepGuard> _step;
    std::unique_ptr<PythonUserKnobsUndoGuard> _guard;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_PYTHONUNDOCOMMANDS_H
