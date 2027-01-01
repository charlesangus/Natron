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

#ifndef Engine_Nodes_Geometry_GeoCurvePoints_h
#define Engine_Nodes_Geometry_GeoCurvePoints_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

#define PLUGINID_NATRON_GEOCURVEPOINTS "GeoCurvePoints"
#define kGeoCurvePointsParamCurves "curves"
#define kGeoCurvePointsParamAttribute "attribute"

NATRON_NAMESPACE_ENTER

/**
 * @brief Sets a point attribute of its input from the curves of a curve node: the curve
 * <attribute>_<component>_<point>, as P_x_12, sets that component of that point at the frame
 * rendered, and <attribute>_<point> sets an attribute of one component. Components are x, y, z and
 * w, then numbers from 4. Points and components without a curve keep their values.
 *
 * The curves come from the set pinned for the curve node (CurveNetReadPins), which the hash folds:
 * a cook publishing a new set renders again, an edit of the curve node alone does not.
 **/
class GeoCurvePoints
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCURVEPOINTS,
        .label = "GeoCurvePoints",
        .description = "Sets a point attribute from the curves of a curve network: P_x_12 is the x position of point 12.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoCurvePoints.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoCurvePoints(node);
    }

    explicit GeoCurvePoints(NodePtr node);

    virtual ~GeoCurvePoints();

    /**
     * @brief Writes the curves of set named for attribute at frame onto the points of builder.
     * An absent attribute is made, of float storage and as many components as the curves name.
     * False with error set for an attribute that is not numeric.
     **/
    static bool applyCurves(GeoDetailBuilder& builder,
                            const CurveNetSampleSet& set,
                            const std::string& attribute,
                            double frame,
                            std::string* error);

    /// The curve node a path of the curves knob names, "<network>" for its Output or "<network>/<node>".
    static NodePtr findCurveNode(const KnobI* reader,
                                 const std::string& path,
                                 std::string* error);

    /// Why this node does not read, empty when it reads a curve node. Any thread.
    std::string readError() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual void onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                               const NodesList& pasted) OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    struct GraphStamp {
        U64 knobs = 0;
        U64 nodes = 0;
        U64 toldReads = 0;

        bool operator==(const GraphStamp&) const = default;
    };

    static GraphStamp currentGraphStamp();

    // Resolves the curves knob, refuses a cycle and reads the node found. Main thread.
    void refresh(bool force);
    void release();

    /**
     * @brief Points the curves knob at the curve node it resolves to, under that node's and its
     * network's current names. Returns whether it changed the knob. Main thread.
     **/
    bool followRename();

    // Watches the curve node named and the groups around it for renames. Main thread.
    void watchRenames(const NodePtr& named);

    KnobStringWPtr _curves;
    KnobStringWPtr _attribute;

    mutable std::mutex _mutex;
    NodeWPtr _read; //< under _mutex
    std::string _error; //< under _mutex

    // Main thread only.
    std::string _text;
    GraphStamp _resolvedAt;
    NodeWPtr _named; //< the node _text names, refused or not
    std::vector<QMetaObject::Connection> _renameConnections;
    CurveNetReadPins::ReaderPtr _reader;
    std::unique_ptr<CurveNetReadPins::Handle> _handle;
    std::unique_ptr<Node::HashMarkObserver> _observer;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoCurvePoints_h
