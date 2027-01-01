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

#ifndef NATRON_ENGINE_PYRFV_H
#define NATRON_ENGINE_PYRFV_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The rfv Python object expressions read Reverse-Flow Variables through: rfv.<name>,
 * rfv('<name>') and rfv['<name>'] give the variable's value, and None when it is unset. The value
 * is read when the expression asks for it, on the thread evaluating the expression: the variable
 * of the render context the expression's node acts or renders under (see
 * EffectInstance::getCurrentRenderContext()) when that context sets it, otherwise the project's
 * variable. A context's binding (see RenderContextBinding) and the project's variable are
 * evaluated at the time the expression is evaluated at, and at the view the render started at,
 * or outside a render the view the expression is evaluated at. The project variable's own
 * expression reads rfv for that same render: at its time and view, under its context. Values are
 * Python bools, ints, floats, strings, or lists of them for a variable with several dimensions.
 **/
namespace PyRFV {

/**
 * @brief The __main__ global holding the rfv object; KnobHelper's expression scope binds the name
 * rfv to it.
 **/
extern const char* const kMainGlobalName;

/**
 * @brief The __main__ globals holding the loop and loops objects, which KnobHelper's expression
 * scope binds to the names loop and loops. loop.<variable> is the nearest enclosing loop's
 * variable and loops.<name> a namespace of the variables of the enclosing loop named name, read
 * from the context rfv reads (see getVariable()). Outside a render a body knob reads each enclosing
 * loop at its LoopEnd's singlePassIteration; a variable is None outside its loop.
 **/
extern const char* const kMainLoopGlobalName;
extern const char* const kMainLoopsGlobalName;

/**
 * @brief The __main__ global holding the udim object, which KnobHelper's expression scope binds to
 * the name udim. udim.tile is RenderContextName::udimTile() in the context loop reads from, None
 * when unset.
 **/
extern const char* const kMainUdimGlobalName;

/**
 * @brief Puts the rfv, loop, loops and udim objects in __main__ under their global names unless they
 * are there. The GIL must be held.
 **/
void ensureDeclared();

/**
 * @brief The value of the variable as rfv gives it to the expression being evaluated on this
 * thread (see ExpressionScope): a new reference, Py_None when unset. The GIL must be held.
 * choiceLabels, when given, receives RFV::getChoiceLabels() of the knob that supplied the value:
 * the RFVSet variable the context binds the name to, else the project's variable. It is left
 * empty when that knob is not a Choice or the variable is unset.
 **/
PyObject* getVariable(const std::string& name, std::vector<std::string>* choiceLabels = nullptr);

/**
 * @brief The variable of the loop named loopName, or of the nearest loop when loopName is empty,
 * as loop and loops give it to the expression being evaluated on this thread: a new reference,
 * Py_None outside that loop. The GIL must be held.
 **/
PyObject* getLoopVariable(const std::string& loopName,
                          const std::string& variable);

/**
 * @brief The variable of the udim namespace as udim gives it to the expression being evaluated on
 * this thread: a new reference, Py_None when unset. The GIL must be held.
 **/
PyObject* getUdimVariable(const std::string& variable);

/**
 * @brief The context loop and loops read under for an expression of knob evaluated outside a
 * render, such as for the panel: the preview iteration of every loop enclosing knob's node (see
 * LoopEnd::previewContextOf()) at knob's current time. Null outside every loop.
 **/
RenderContextPtr getLoopPreviewContext(const KnobI* knob);

/**
 * @brief value as a new Python bool, int, float, str or list of them; None for a binding. The GIL
 * must be held.
 **/
PyObject* toPython(const RenderContextValue& value);

/**
 * @brief The context rfv reads under, on the calling thread, for an expression whose knob is not
 * on a node, such as a project variable's: that of the open ActionContextScope, else that of the
 * render a project variable is being read for through rfv, null outside both. A project-held
 * expression keeps its results under this context (see KnobHelper::getExpressionContextKey()).
 **/
RenderContextPtr getProjectExpressionContext();

/**
 * @brief The knob whose expression the calling thread evaluates, from the innermost
 * ExpressionScope, with the view and, when the scope was given one, the time it is evaluated at.
 * False outside every scope, leaving the outputs alone; *hasTime is false for a scope without a
 * time.
 **/
bool getEvaluatingExpression(const KnobI** knob,
                             bool* hasTime,
                             double* time,
                             ViewIdx* view);

/**
 * @brief Marks the knob whose expression the calling thread evaluates, and the time and view it
 * is evaluated at, for as long as the scope lives, so that rfv reads the context of the knob's
 * node and the variables of its project at that time. Without a time, rfv reads them at the
 * current time (see getVariable()). Scopes nest, the innermost winning.
 **/
class ExpressionScope {
public:
    explicit ExpressionScope(const KnobI* knob,
                             ViewIdx view = ViewIdx(0));
    ExpressionScope(const KnobI* knob,
                    double time,
                    ViewIdx view);
    ~ExpressionScope();

    ExpressionScope(const ExpressionScope&) = delete;
    ExpressionScope& operator=(const ExpressionScope&) = delete;
};

} // namespace PyRFV

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_PYRFV_H
