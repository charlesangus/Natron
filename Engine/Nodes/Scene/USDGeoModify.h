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

#ifndef Engine_Nodes_Scene_USDGeoModify_h
#define Engine_Nodes_Scene_USDGeoModify_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

#define PLUGINID_NATRON_USDGEOMODIFY "USDGeoModify"
#define kUSDGeoModifyParamPrimitives "primitives"
#define kUSDGeoModifyParamUnpackToPolygons "unpackToPolygons"
#define kUSDGeoModifyParamImportPrimvars "importPrimvars"
#define kUSDGeoModifyParamImportAttributes "importAttributes"
#define kUSDGeoModifyParamPromoteConstants "promoteConstants"
#define kUSDGeoModifyParamTimeSample "timeSample"
#define kUSDGeoModifyParamImportFrame "importFrame"
#define kUSDGeoModifyParamApplyInverseUsdTransform "applyInverseUsdTransform"
#define kUSDGeoModifyParamTopologyAttributes "topologyAttributes"
#define kUSDGeoModifyParamDeactivateRemovedPrimitives "deactivateRemovedPrimitives"
#define kUSDGeoModifyParamPathPrefix "pathPrefix"
#define kUSDGeoModifyParamShowStageInGeometry "showStageInGeometry"

// The script names of the fixed nodes inside the group.
#define kUSDGeoModifySceneNodeName "Scene"
#define kUSDGeoModifyInputNodeName "Input"
#define kUSDGeoModifyOutputNodeName "Output"

NATRON_NAMESPACE_ENTER

struct GeoViewerContext;

/**
 * @brief Edits the prims Primitives selects in the Scene input with geometry nodes. Inside, the
 * Input node (a USDToGeo) reads the prims into geometry, and the Output node (a GeoToUSD fixed to
 * Overlay with Edit In Place) writes the geometry that reaches it back as overs at the paths the
 * prims came from, over the Scene input. Prims whose geometry is gone are deactivated, new
 * geometry with a relative path goes beside the prim it came from, and geometry with no source
 * goes under Path Prefix.
 *
 * The outer controls are aliases of the inner nodes' knobs, so they share one value and are
 * saved with the inner graph.
 **/
class USDGeoModify
    : public NodeGroup,
      public GeoToUSDEditHost {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new USDGeoModify(n);
    }

    explicit USDGeoModify(NodePtr node);

    virtual ~USDGeoModify();

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_USDGEOMODIFY;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "USDGeoModify";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual bool hasFixedSubGraph() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void createFixedSubGraph() OVERRIDE FINAL;

    virtual EffectInstancePtr getEditSource(const GeoToUSD* output) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void setEditMessage(MessageTypeEnum type,
                                const std::string& message) OVERRIDE FINAL;

    bool isStageShownInGeometry() const;

    NodePtr getSceneInputNode() const;

    std::string getPrimitivesPattern() const;

    // The innermost USDGeoModify @p node is inside, through nested groups; null for none.
    static std::shared_ptr<USDGeoModify> enclosing(const NodePtr& node);

    /**
     * @brief The stage a viewer shows @p detail, viewed inside, in place over: the Scene input's
     * scene evaluated on @p context, and how the Output node would put @p detail over it, with
     * the prims it would deactivate. Fails without a Scene input, and returns
     * eRenderRoIRetCodeAborted as soon as @p cancel tells the viewer's render was aborted. Takes
     * a ReadScope. The thread that built cancel.
     **/
    RenderRoIRetCode evaluateViewerContext(const GeoDetailConstPtr& detail,
                                           double time,
                                           ViewIdx view,
                                           const SceneEvaluationContext& context,
                                           RenderCancellation& cancel,
                                           GeoViewerContext* out,
                                           std::string* errorMessage);

private:
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;

    // The fixed node of @p pluginID inside: the one created or last found, else the one named
    // @p scriptName, else the only node of that plugin inside, so a rename keeps it.
    NodePtr getInnerNode(const char* scriptName,
                         const char* pluginID,
                         NodeWPtr* found) const;
    NodePtr getInputNode() const;
    NodePtr getOutputNode() const;

    // Gives the inner knob the outer one's value and makes the outer one its alias.
    void aliasInnerKnob(const KnobIPtr& outer,
                        const NodePtr& inner,
                        const std::string& innerName);

    PrimSelector _primitives;
    KnobBoolWPtr _unpackToPolygons;
    KnobStringWPtr _importPrimvars;
    KnobStringWPtr _importAttributes;
    KnobChoiceWPtr _promoteConstants;
    KnobChoiceWPtr _timeSample;
    KnobDoubleWPtr _importFrame;
    KnobBoolWPtr _applyInverseUsdTransform;
    KnobChoiceWPtr _topologyAttributes;
    KnobBoolWPtr _deactivateRemovedPrimitives;
    KnobStringWPtr _pathPrefix;
    KnobBoolWPtr _showStageInGeometry;
    mutable std::mutex _innerNodesMutex;
    mutable NodeWPtr _inputNode;
    mutable NodeWPtr _outputNode;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDGeoModify_h
