/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetExport_h
#define Engine_Nodes_Network_CurveNet_CurveNetExport_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <set>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_EXPORT "curve_Export"
#define kCurveNetExportParamIn "in"
#define kCurveNetExportParamActive "active"
#define kCurveNetExportParamMode "exportMode"
#define kCurveNetExportParamTargets "targets"
#define kCurveNetExportParamCurves "curves"
#define kCurveNetExportParamMatch "match"

NATRON_NAMESPACE_ENTER

// The choices of match, in order.
enum class CurveNetExportMatch {
    ByName,
    InOrder,
};

/**
 * @brief Gives parameters of other nodes the values of the curves connected to it, through
 * CurveNetExports. Its own set is its input's.
 *
 * Targets holds paths in the syntax of Fetch Knob, wildcards allowed in the parameter part, and
 * follows renames of what they name. Curves selects curves of the input by name pattern. By Name
 * pairs each target dimension with the curve named as Fetch Knob would name it (translate_x); In
 * Order pairs the selected curves with the target dimensions in order, and is an error when their
 * counts differ. Export Mode Add adds each curve to its target's own value instead of replacing it,
 * as the Curve page's Export Mode does (CurveNetExportMode). None of its knobs counts towards its content hash: they change what is driven,
 * not what is cooked, and the targets' hashes cover the export.
 **/
class CurveNetExport
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetExport(NodePtr node);

    virtual ~CurveNetExport();

    virtual bool passesFirstInputThrough() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// What the export makes of published, the set of this node. Main thread.
    CurveNetExports::Binding bind(const CurveNetSampleSet* published) const;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onReadDependenciesChanged(const KnobIPtr& reader,
                                           int dimension,
                                           KnobReadDependencyChangeEnum change,
                                           const std::string& oldName,
                                           const std::string& newName) OVERRIDE FINAL;

    virtual void onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                               const NodesList& pasted) OVERRIDE FINAL;

private:
    void resolve(const std::set<const KnobI*>& ignored = std::set<const KnobI*>());
    void refresh();
    void followRenames(const CurveNetExports::StandIns& standIns = CurveNetExports::StandIns());
    void onNodesChanged(const CurveNetExports::StandIns& standIns);
    void registerBinding();
    void watchShapes();
    bool isProjectOpen() const;

    // Main thread only.
    std::string _text;
    std::string _textError;
    std::vector<CurveNetKnobPath> _paths;
    std::vector<QMetaObject::Connection> _shapeConnections;
    CurveNetExports::NodesSubscription _nodesSubscription;
};

void registerCurveNetExportPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetExport_h
