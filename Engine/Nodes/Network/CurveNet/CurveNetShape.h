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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetShape_h
#define Engine_Nodes_Network_CurveNet_CurveNetShape_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_SHAPE "curve_Shape"

#define kCurveNetShapeParamSource "source"
#define kCurveNetShapeParamShapes "shapes"
#define kCurveNetShapeParamPoints "points"
#define kCurveNetShapeParamTangents "tangents"
#define kCurveNetShapeParamFeather "feather"
#define kCurveNetShapeParamCenter "center"
#define kCurveNetShapeParamSpace "space"

NATRON_NAMESPACE_ENTER

// The choices of space, in order.
enum class CurveNetShapeSpace {
    Local,
    Transformed,
};

/**
 * @brief Makes curves of the shapes of a Roto, RotoPaint or SplineWarp node: the positions of their
 * control points, of their tangent handles and of their feather points, and their centre, the mean
 * of their control points.
 *
 * source is a node path, looked up as a Fetch Knob looks up its nodes, and follows renames. shapes
 * is a wildcard pattern (matchCurveNames()) of the shapes' script names, in the node's render order.
 *
 * Curves are named <shape>_p<i>_x and _y for control point i, counted from 0, <shape>_lt<i>_ and
 * <shape>_rt<i>_ for its left and right tangent handles, <shape>_f<i>_ for its feather point, and
 * <shape>_center_. Per shape, every point's curves come before every tangent's, then the feather
 * points', then the centre's. Local space is the coordinates the points are keyed in; Transformed
 * applies the shape's transform, its layers' and its node's, as the viewer draws the shape. Either
 * is in canonical coordinates. A point linked to a track reads where the track puts it.
 *
 * The cook reads the shapes as the render does, and the source's hash folds into this node's.
 *
 * Cycles: a source whose shapes depend on a dimension this node's network drives, or on what reads
 * this network through curveNet(), is refused with an error naming that dimension.
 *
 * Threads: source and the shapes it matches are resolved on the main thread and published as an
 * immutable object. A cook keeps the source and the shapes alive, and lets go of them on the main
 * thread.
 **/
class CurveNetShape
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetShape(NodePtr node);

    virtual ~CurveNetShape();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Covers the resolution error, the names of the source and of its shapes, and the source's hash.
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE FINAL;

    virtual void appendCookDependencies(std::vector<NodePtr>* nodes) const OVERRIDE FINAL;

    /// The node source names, refused or not.
    virtual void appendToldReads(const KnobI& knob,
                                 std::vector<std::pair<KnobIPtr, int>>* dimensions,
                                 std::vector<NodePtr>* nodes) const OVERRIDE FINAL;

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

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
    struct Resolved;
    struct Pins;

    // Moves with everything that can make or break a cycle, except the drivers of knobs.
    struct GraphStamp {
        U64 knobs = 0;
        U64 nodes = 0;
        U64 toldReads = 0;

        bool operator==(const GraphStamp& other) const
        {
            return (knobs == other.knobs) && (nodes == other.nodes) && (toldReads == other.toldReads);
        }
    };

    static GraphStamp currentGraphStamp();

    // Finds the source again, then publish().
    void resolve();

    // Matches the shapes and looks for a cycle again, and publishes the result.
    void publish();
    void readFrom(const NodePtr& source);
    void followSource();
    void onDriversChanged();
    bool isProjectOpen() const;

    // Whether source may name another node than the one it was resolved to.
    bool isStale() const;

    // resolve(), if something that is not announced may have changed the result.
    void refresh();

    // Rewrites source if it no longer names the node it was resolved to.
    void followRename();
    std::shared_ptr<const Resolved> getResolved() const;

    // Main thread only: what the published object was made from.
    std::string _text;
    bool _hasExpression;
    NodeWPtr _found;
    std::string _resolveError;
    NodeWPtr _readSource; //< whose metadata reader source is
    GraphStamp _searchedAt;
    std::set<CurveNetKnobDrivers::Dimension> _searched; //< what the last look for a cycle reached
    std::vector<QMetaObject::Connection> _sourceConnections;
    CurveNetKnobDrivers::Subscription _drivers;
    std::unique_ptr<Node::HashMarkObserver> _observer;

    mutable std::mutex _mutex;
    std::shared_ptr<const Resolved> _resolved;
    std::vector<std::weak_ptr<Pins>> _pins;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetShapePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetShape_h
