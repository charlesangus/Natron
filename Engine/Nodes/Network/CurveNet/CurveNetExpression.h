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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetExpression_h
#define Engine_Nodes_Network_CurveNet_CurveNetExpression_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelCook.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_EXPRESSION "curve_Expression"

#define kCurveNetExpressionParamCurvesPerExpression "curvesPerExpression"
#define kCurveNetExpressionParamExpressionCount "expressionCount"
// expression1 to expression6.
#define kCurveNetExpressionParamExpressionPrefix "expression"

// How many expressions the node holds.
#define kCurveNetExpressionMaxCount 6

NATRON_NAMESPACE_ENTER

/**
 * @brief Sets every sample of each scoped curve to a kernel expression, the scoped curves taking
 * the expressions in turn. Each expression is compiled once, as the snippet `@V = <expression>;`.
 **/
class CurveNetExpression
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetExpression(NodePtr node);

    virtual ~CurveNetExpression();

    /**
     * @brief Also compiles the expressions in use against the user parameters they read, for the
     * cook that follows to run. Main thread.
     **/
    virtual bool resolveCookSettings(CurveNetCookSettings* settings,
                                     std::string* error) const OVERRIDE FINAL;

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // What resolveCookSettings() publishes for the cook, which may not read the knob list.
    struct Setup {
        int curvesPerExpression = 1;
        // One per expression in use; a blank expression has none and leaves its curves as they are.
        std::vector<std::shared_ptr<const CurveKernelCook::Compiled>> compiled;
        std::vector<KnobIPtr> parameterKnobs;
    };

    void refreshExpressionsEnabled();

    CurveKernelCook _cook;
    mutable std::mutex _setupLock;
    mutable std::shared_ptr<const Setup> _setup;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetExpressionPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetExpression_h
