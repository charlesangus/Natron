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

#ifndef NATRON_ENGINE_RFV_H
#define NATRON_ENGINE_RFV_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RenderContext.h"
#include "Engine/UndoCommand.h"
#include "Engine/ViewIdx.h"
#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Reverse-Flow Variables (RFVs): declaration. A variable is a direct child of a group knob
 * flagged with KnobGroup::setAsRFVGroup(); its script name is the variable name. Only the
 * RFVSet node and the project carry such a group. These are pure functions over
 * the knobs; they hold no render state.
 **/
namespace RFV {

struct VariableDeclaration {
    std::string name;
    KnobIPtr knob;
};

/**
 * @brief Whether the knob holds a value and can therefore be a variable: groups, pages, buttons
 * and separators cannot.
 **/
bool isVariableKnobType(const KnobIPtr& knob);

/**
 * @brief Whether the knob is one of its plug-in's own controls rather than a parameter a user,
 * a script or a saved project made: declared by the plug-in and not a user knob. Such a knob in
 * an RFV group, like the Set node's existing-variable drop-down, is not a variable.
 **/
bool isPluginControl(const KnobIPtr& knob);

/**
 * @brief Whether the RFV group admits the knob as a child: a plug-in control of the group's own
 * holder when the group too is declared by the plug-in, or any other knob that can be a variable
 * (see isVariableKnobType()).
 **/
bool isAdmittedInRFVGroup(const KnobGroup& group, const KnobIPtr& knob);

/**
 * @brief Whether the name is a valid Python identifier: ASCII letters, digits and underscores,
 * not starting with a digit, and not a Python keyword.
 **/
bool isValidVariableName(const std::string& name);

/**
 * @brief Whether the name is taken on the app's Python object: an attribute of its App class (or
 * its GUI subclass), the script name of a top-level node, or any other attribute the object
 * holds. A project variable is declared as app.<name>, so such a name would hide the attribute.
 * The name of a project parameter declared as app.<name> (see isDeclaredOnApp()) is only reported
 * when the App class has it.
 **/
bool isAppAttributeName(const AppInstancePtr& app, const std::string& name);

/**
 * @brief Whether a knob of the project is declared on the app's Python object as app.<name>: a
 * knob the project itself declares, or any user parameter of the project.
 **/
bool isDeclaredOnApp(const KnobI& knob);

/**
 * @brief Why a new project user parameter cannot be named name, or an empty string when it can:
 * every user parameter of the project is declared as app.<name>, so the name must not be a Python
 * keyword, a built-in project parameter or any other attribute of the app object.
 **/
std::string getProjectParamNameError(const AppInstancePtr& app, const std::string& name);

/**
 * @brief The variables the holder declares, in the order of its RFV groups and of their children.
 * A plug-in control is skipped. A child whose type cannot be a variable, whose name is not a
 * valid identifier, or whose name another knob of the holder also has, is left out and described
 * in errors.
 **/
std::vector<VariableDeclaration> getDeclaredVariables(const KnobHolder* holder, std::vector<std::string>* errors = nullptr);

/**
 * @brief Takes getDeclaredVariables() of the holder as its declaration snapshot (see
 * KnobHolder::getRFVDeclarationSnapshot()), and invalidates the render-context reads when the
 * declarations changed. Called on the thread that edits the holder's RFV groups or renames a
 * variable, after the edit: a change of an RFV group's children, a rename of one of them,
 * KnobGroup::setAsRFVGroup() and KnobHolder::recreateUserKnobs() call it.
 **/
void refreshDeclarationSnapshot(KnobHolder* holder);

/**
 * @brief The holder's declarations as refreshDeclarationSnapshot() last took them, empty before
 * it first ran. Unlike getDeclaredVariables(), safe on a render thread while the main thread
 * edits the holder's variables. MT-safe.
 **/
RFVDeclarationsConstPtr getDeclarationSnapshot(const KnobHolder* holder);

/**
 * @brief Whether the knob is a variable of a node: a direct child of an RFV group of an effect,
 * such as a RFVSet node, rather than of the project's, and not a plug-in control.
 **/
bool isNodeVariable(const KnobIPtr& knob);

/**
 * @brief Has every RFVSet node of the project sort its variables between its
 * Variables and Global Variables groups by the names the project now declares (see
 * RFVSet::refreshVariableGroups()), and rebuilds the user knobs of those whose
 * variables moved.
 **/
void refreshNodeVariableGroups(const Project& project);

/**
 * @brief Has every expression of the project and its nodes that reads a variable the project
 * declares listen to that variable (see KnobHelper::refreshRFVListeners()), so an expression set
 * before the variable was declared, or before it took its name, follows its edits.
 **/
void refreshExpressionListeners(const Project& project);

/**
 * @brief The variables the holder could take over from elsewhere in its project: the project's,
 * then those of every other node with an RFV group. A name declared more than once is listed
 * once, with its first declaration, and a name the holder already has a knob for is left out.
 **/
std::vector<VariableDeclaration> getExistingVariables(const KnobHolder* holder);

/**
 * @brief Adds to the holder's first RFV group a variable named after one getExistingVariables()
 * lists, with the type, dimensions, label, hint and defaults of that declaration, then calls
 * recreateUserKnobs(), which has a RFVSet node move it to its Global Variables
 * group when the project declares the name. It starts with the declaration's value at the
 * current time, without animation, and is not linked to it. This records nothing in the undo
 * history.
 * @returns the new variable, or null with error set when the name is not listed, the holder has
 * no RFV group, or the group refuses the knob.
 **/
KnobIPtr addExistingVariable(KnobHolder* holder, const std::string& name, std::string* error = nullptr);

/**
 * @brief Whether addAsVariable() would move the knob into the holder's RFV group. When it would
 * not, reason says why: the knob is missing or belongs to another holder, the holder has no RFV
 * group, the knob is not a user knob, holds no value (see isVariableKnobType()) or is already a
 * variable, its name is not a valid identifier or another knob of the holder has it, or, for the
 * project, the name is taken on the app object (see isAppAttributeName()).
 **/
bool canAddAsVariable(const KnobHolder* holder, const KnobIPtr& knob, std::string* reason = nullptr);

/**
 * @brief Moves a user knob of the holder, made anywhere on it, into the holder's first RFV group,
 * so that it becomes a variable under its script name, then calls recreateUserKnobs(). A user page
 * the move leaves empty is deleted. A project variable is declared as app.<name>. This records
 * nothing in the undo history.
 * @returns false with error set, moving nothing, when canAddAsVariable() is false or the group
 * refuses the knob.
 **/
bool addAsVariable(KnobHolder* holder, const KnobIPtr& knob, std::string* error = nullptr);

/**
 * @brief Whether promoteToProject() would copy the knob into the project. When it would not,
 * reason says why: the knob is not a node's variable, or the project already has a parameter
 * with its name, or its name is taken on the app object (see isAppAttributeName()).
 **/
bool canPromoteToProject(const KnobIPtr& knob, std::string* reason = nullptr);

/**
 * @brief Copies a node's variable into the project's RFV group, with the same type, dimensions,
 * label, hint, values and animation, and declares it as app.<name>. The copy is not linked to
 * the node's variable, which stays, editable, and goes on overriding the project's. This records
 * nothing in the undo history: PromoteToProjectCommand is the undoable form.
 * @returns the project's new variable, or null with error set when canPromoteToProject() is false
 * or the project's RFV group refuses the copy.
 **/
KnobIPtr promoteToProject(const KnobIPtr& knob, std::string* error = nullptr);

/**
 * @brief The variable the holder declares under name in its declaration snapshot (see
 * getDeclarationSnapshot()), or null. MT-safe.
 **/
KnobIPtr findDeclaredVariable(const KnobHolder* holder, const std::string& name);

/**
 * @brief Adds to reads, transitively, what the expressions of the project variables it names read
 * through rfv: such a variable is the base its readers see, so they read what its expression reads.
 * Each name is expanded once, which also ends a cycle of variables reading each other.
 **/
void appendProjectVariableReads(const Project& project, RenderContextReadSet* reads);

/**
 * @brief Marks the hash of every node of the project whose EffectInstance::getExtraContextReads()
 * names the variable, or names any when name is empty. A node reads such a variable outside any
 * expression, so no listener links it to the project's knob; it hashes the project's value itself
 * (see RFVSwitch::appendNodeContentHash()). With renderAgain, each such node also renders its
 * viewers again, as an edit of a knob it listens to would. Main thread.
 **/
void rehashExtraContextReaders(const Project& project, const std::string& name, bool renderAgain = false);

/**
 * @brief The value of the variable knob at time and view, as a render context holds it: a bool
 * for a boolean, an integer for a one-dimensional integer or choice, a double for a
 * one-dimensional double, a list of either for more dimensions, and a string for a string.
 * Evaluating it runs its expression, if any, on the calling thread.
 * @returns false, leaving value alone, for a knob of another type.
 **/
bool getVariableValue(const KnobIPtr& knob, double time, ViewIdx view, RenderContextValue* value);

/**
 * @brief The labels of a Choice knob's options, in order, an option without a label giving its
 * id; empty for a knob of another type. MT-safe.
 **/
std::vector<std::string> getChoiceLabels(const KnobIPtr& knob);

/**
 * @brief The text a Choice variable stands for: the label of the option its value, an index,
 * selects among labels (see getChoiceLabels()). RFVSwitch matches it and RFVRead lists it, while
 * rfv gives expressions the index.
 * @returns false for a value that is not an integer, or an index out of labels.
 **/
bool choiceLabel(const RenderContextValue& value, const std::vector<std::string>& labels, std::string* label);

/**
 * @brief The context rfv reads an expression of reader's node under on the calling thread: the
 * context of an ActionContextScope, else in a render of the node the render's context, else null.
 **/
RenderContextPtr readerContext(const KnobI* reader);

/**
 * @brief The text of the variable name in context when it is held there as text needs no Python to
 * produce: a string as is, an integer as the label of its option when context holds the
 * RenderContextName::choiceLabels() of name and the index selects one (see choiceLabel()), as a
 * decimal otherwise.
 * @returns false when context is null, lacks name, or holds another kind of value.
 **/
bool contextVariableText(const RenderContextPtr& context, const std::string& name, std::string* text);

/**
 * @brief Whether context holds name as a RenderContextBinding, whose value depends on the time it
 * is read at.
 **/
bool isContextBinding(const RenderContextPtr& context, const std::string& name);

/**
 * @brief The text [name] in a file path expands to under context: contextVariableText(), or for a
 * binding the value its knob has at time and view under the context it captured, turned into text
 * the same way. Never takes the Python GIL. Only a string, an integer and a Choice expand.
 * @returns false when context lacks name, holds a value of another kind, or a binding whose knob
 * is gone or fails to evaluate: the path then keeps [name].
 **/
bool pathVariableText(const RenderContextPtr& context, const std::string& name, double time, ViewIdx view, std::string* text);

/**
 * @brief The variable name as rfv gives it to an expression of reader at time and view, as text: a
 * Choice as the label of its option (see choiceLabel()), a bool as True or False, a whole number
 * without a decimal point, any other number as repr() writes it, a list as its items joined by ", ".
 * Takes the Python GIL only for a bool, a number other than an integer, or a list, a binding's
 * value included.
 * @returns false when the variable is unset; error then receives why, if the read failed.
 **/
bool readVariableText(const KnobI* reader,
                      const std::string& name,
                      double time,
                      ViewIdx view,
                      std::string* text,
                      std::string* error);

/**
 * @brief Whether the variable knob's value may differ between times: it has keyframes or an
 * expression (any, whatever it reads), is linked to a time-varying master, or, unlinked, hashes
 * state outside itself.
 **/
bool isTimeVarying(const KnobIPtr& knob);

/**
 * @brief base, or the empty context when null, with every variable of the holder's declaration
 * snapshot (see getDeclarationSnapshot()) set over it. A time-varying variable (see
 * isTimeVarying()) is set to a RenderContextBinding capturing base restricted to what the knob's
 * value reads, which rfv evaluates at the reading expression's time; any other to its value at
 * time and view (see getVariableValue()), evaluated on the calling thread. A Choice variable also
 * sets RenderContextName::choiceLabels() of its name to its getChoiceLabels(), and any other erases
 * it, so the labels always belong to the knob the nearest declaration of the name supplies.
 **/
RenderContextPtr overlayDeclaredVariables(const KnobHolder* holder, double time, ViewIdx view, const RenderContextPtr& base);

/**
 * @brief The variables a node is reached with from downstream, resolved without rendering (see
 * resolveContextAt()).
 **/
struct ResolvedContext {
    /// Every variable rfv gives the node a value for, as that value at the time resolved for: the
    /// project's variables, with those the Set nodes on the path set over them. Never null.
    RenderContextPtr context;
    /// The option labels (see getChoiceLabels()) of every variable of context a Choice supplies,
    /// by name.
    std::map<std::string, std::vector<std::string>> choiceLabels;
    /// The variables whose value could not be evaluated, with why.
    std::vector<std::pair<std::string, std::string>> errors;
    /// The script name of the output node whose path reaches the node, empty when none does.
    std::string outputName;
    /// The time the node is read at: the time resolved for, moved by every node on the path that
    /// reads its input at another time.
    double time = 0.;
};

/**
 * @brief The viewer whose displayed inputs RFVRead nodes resolve along: the app's active viewer
 * (see AppInstance::getActiveViewerNode()), or null. Main thread.
 **/
NodePtr getActiveViewer(const AppInstancePtr& app);

/**
 * @brief The context target is reached with from output: along the first path found from the
 * inputs output displays (a viewer's A input, and its B input while it composites them) up to
 * target, through only the inputs a render pulls (the input a node passes through when it is an
 * identity under the context it is reached with, as a Switch's selected input; none for an
 * identity of black; every input otherwise), each consumer's EffectInstance::getInputContexts() is
 * applied to the context its own consumer gave it, starting from the empty context of a render's
 * root, so the Set node nearest to target wins. Every node on the path is asked at the time its
 * consumer reads it at: a consumer passing an input through at another time (a time offset or a
 * frame hold) moves it to that time, any other to the first frame its getFramesNeeded() lists for
 * that input. The result is then evaluated at the time and view target is read at: a Set's
 * time-varying variable under the context it captured, and a project variable no Set on the path
 * overrides under the path's context, as rfv reads them. With no output, or no path from it to
 * target, the project's variables alone, at time.
 * Main thread.
 **/
ResolvedContext resolveContextBelow(const NodePtr& output, const NodePtr& target, double time, ViewIdx view);

/**
 * @brief resolveContextBelow() from the active viewer (see getActiveViewer()). Main thread.
 **/
ResolvedContext resolveContextAt(const NodePtr& target, double time, ViewIdx view = ViewIdx(0));

/**
 * @brief The value as Python's repr() writes it: a string quoted, a list as [1, 2, 3], a bool as
 * True or False. A binding, which a ResolvedContext never holds, as <binding>.
 **/
std::string formatValue(const RenderContextValue& value);

/**
 * @brief Has every RFVRead node of the app recompute its Variables once control returns to the
 * event loop, for an edit that may change what reaches one: a connection, the active viewer or
 * its displayed inputs, a Set node or a project variable. Main thread.
 **/
void scheduleReaderRefresh(const AppInstancePtr& app);

/**
 * @brief promoteToProject() as one undo step. The first redo() promotes the node's variable; undo()
 * deletes the project's copy and drops app.<name>; a later redo() recreates the copy as undo()
 * found it, with its definition, values and animation, even once the node's variable is gone.
 **/
class PromoteToProjectCommand
    : public UndoCommand {
public:
    explicit PromoteToProjectCommand(const KnobIPtr& variable);

    virtual ~PromoteToProjectCommand();

    virtual void redo() OVERRIDE FINAL;

    virtual void undo() OVERRIDE FINAL;

    /**
     * @brief The project's copy after a redo(), or null when it failed (see getError()) or after
     * an undo().
     **/
    KnobIPtr getProjectVariable() const;

    /**
     * @brief Why the last redo() or undo() did nothing, or empty.
     **/
    const std::string& getError() const
    {
        return _error;
    }

private:
    /**
     * @brief The project's copy: the knob redo() made while it is still in the project, otherwise
     * the child of the project's RFV group that now has its name.
     **/
    KnobIPtr findProjectVariable(const Project& project) const;

    KnobIWPtr _variable;
    ProjectWPtr _project;
    std::string _name;
    KnobIWPtr _copy;
    std::shared_ptr<Serialization::KnobSerialization> _removed;
    std::string _error;
};

} // namespace RFV

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_RFV_H
