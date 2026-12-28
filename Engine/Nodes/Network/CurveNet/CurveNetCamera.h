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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetCamera_h
#define Engine_Nodes_Network_CurveNet_CurveNetCamera_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <functional>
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
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

#define PLUGINID_CURVE_CAMERA "curve_Camera"

// Shared by every node that reads a scene or geometry node: the node, and the camera in its scene.
#define kCurveNetCameraParamSource "source"
#define kCurveNetCameraParamCamera "camera"

#define kCurveNetCameraParamRotateOrder "rotateOrder"

NATRON_NAMESPACE_ENTER

class GeoDetail;
class ScenePayload;

/**
 * @brief What the nodes that read a scene or geometry node share: the source attribute names the
 * node, found as Image Sample finds its image node. A scene reader's camera attribute picks a
 * camera of its scene, the first one when nothing is picked; the menu is filled on a worker,
 * never on the main thread. A source that depends on this node's network is refused as a cycle;
 * the curve nodes of other networks it depends on are cooked first.
 **/
class CurveNetSourceReader
    : public CurveNetNode {
public:
    /// What the source must put on its output.
    enum class SourceKind {
        Scene,
        Geometry,
    };

    CurveNetSourceReader(NodePtr node,
                         SourceKind kind);

    virtual ~CurveNetSourceReader();

    /// The source and camera attributes of a scene reader's layout.
    static NetworkAttribute sourceAttribute(const std::string& page);
    static NetworkAttribute cameraAttribute(const std::string& page);

    /// Covers the resolution error, the source and camera names, and the source's hash.
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE FINAL;
    virtual void appendCookDependencies(std::vector<NodePtr>* nodes) const OVERRIDE FINAL;
    /// The node source names, refused or not.
    virtual void appendToldReads(const KnobI& knob,
                                 std::vector<std::pair<KnobIPtr, int>>* dimensions,
                                 std::vector<NodePtr>* nodes) const OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    /**
     * @brief Lists the cameras of the source's scene on a worker; applyCameraMenu() fills the
     * menu from the job, which is queued to the main thread when the job ends. Null without a
     * camera attribute. Main thread.
     **/
    std::shared_ptr<SceneMenuJob> refreshCameraMenu();

    /// Fills the camera menu from job, unless a later refresh superseded it. Main thread.
    bool applyCameraMenu(const std::shared_ptr<SceneMenuJob>& job);

protected:
    virtual void initializeKnobs() OVERRIDE;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;
    virtual void onReadDependenciesChanged(const KnobIPtr& reader,
                                           int dimension,
                                           KnobReadDependencyChangeEnum change,
                                           const std::string& oldName,
                                           const std::string& newName) OVERRIDE FINAL;

    virtual void onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                               const NodesList& pasted) OVERRIDE FINAL;

    /**
     * @brief False, with *error set, when the source cannot be read; otherwise *named tells
     * whether the source names a node at all. Any thread.
     **/
    bool checkSource(bool* named,
                     std::string* error) const;

    /// Reads one frame of the camera: the source's scene evaluated at frame and the camera's path, empty for the first one.
    typedef std::function<bool(std::size_t index,
                               double frame,
                               const ScenePayload& scene,
                               const std::string& cameraPath,
                               std::string* error)>
        FrameRead;

    /**
     * @brief Evaluates the source's scene at each of frames, on a thread of its own, and calls
     * read on that thread for each. False when cancelled, with *error empty, or with *error set.
     * checkSource() must have succeeded with a named source.
     **/
    bool readCameraFrames(const CurveNetCookContext& context,
                          const std::vector<double>& frames,
                          const FrameRead& read,
                          std::string* error);

    /// Reads one frame of the geometry, polling abortInfo in long loops.
    typedef std::function<bool(std::size_t index,
                               double frame,
                               const GeoDetail& detail,
                               const AbortableRenderInfoPtr& abortInfo,
                               std::string* error)>
        GeometryRead;

    /// As readCameraFrames(), for the source's geometry.
    bool readGeometryFrames(const CurveNetCookContext& context,
                            const std::vector<double>& frames,
                            const GeometryRead& read,
                            std::string* error);

private:
    struct Resolved;
    struct Pins;

    // Reads on a thread of its own what source gives, keeping it alive meanwhile.
    typedef std::function<bool(const NodePtr& source,
                               const std::string& cameraPath,
                               const AbortableRenderInfoPtr& abortInfo,
                               std::string* error)>
        SourceWork;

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

    bool runOnSource(const CurveNetCookContext& context,
                     const SourceWork& work,
                     std::string* error);
    bool hasCameraMenu() const;
    // "the camera of" or "the geometry of", for errors.
    const char* readWhat() const;

    void resolve();
    void publish();
    void readFrom(const NodePtr& source);
    void followSource();
    void onDriversChanged();
    bool isProjectOpen() const;
    bool isStale() const;
    void refresh();
    void followRename();
    // Queues a menu refresh when the source or its hash moved since the last one.
    void scheduleCameraMenuRefresh(bool force);
    std::string chosenCamera() const;
    std::shared_ptr<const Resolved> getResolved() const;

    const SourceKind _kind;

    // Main thread only: what the published object was made from.
    std::string _text;
    bool _hasExpression;
    NodeWPtr _found;
    std::string _resolveError;
    NodeWPtr _readSource; //< whose metadata reader source is
    bool _populating;
    GraphStamp _searchedAt;
    std::set<CurveNetKnobDrivers::Dimension> _searched; //< what the last look for a cycle reached
    std::vector<QMetaObject::Connection> _sourceConnections;
    CurveNetKnobDrivers::Subscription _drivers;
    std::unique_ptr<Node::HashMarkObserver> _observer;
    NodeWPtr _menuSource;
    U64 _menuHash;
    std::atomic<bool> _menuRefreshPending;
    SceneMenuRefresh _cameraMenu;

    mutable std::mutex _mutex;
    std::shared_ptr<const Resolved> _resolved;
    std::vector<std::weak_ptr<Pins>> _pins;
};

/**
 * @brief Makes curves of a scene camera over time, as seen in world space: translate_x/y/z,
 * rotate_x/y/z in Rotate Order, scale_x/y/z, the lens in millimetres and the clipping range.
 * Rotations are unwrapped from frame to frame, so they never jump by a full turn.
 **/
class CurveNetCamera
    : public CurveNetSourceReader {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetCamera(NodePtr node);

    virtual ~CurveNetCamera();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The angles in degrees, about X, Y and Z, that rotation (row-major, for row vectors,
     * without scale) is made of in rotateOrder (a SceneRotateOrderEnum), closest to hint.
     **/
    static std::array<double, 3> decomposeRotation(const std::array<double, 9>& rotation,
                                                   int rotateOrder,
                                                   const std::array<double, 3>& hint);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetCameraPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetCamera_h
