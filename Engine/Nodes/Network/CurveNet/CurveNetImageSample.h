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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetImageSample_h
#define Engine_Nodes_Network_CurveNet_CurveNetImageSample_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_IMAGE_SAMPLE "curve_ImageSample"

#define kCurveNetImageSampleParamSource "source"
#define kCurveNetImageSampleParamLayer "layer"
#define kCurveNetImageSampleParamMode "mode"
#define kCurveNetImageSampleParamPixel "pixel"
#define kCurveNetImageSampleParamBottomLeft "bottomLeft"
#define kCurveNetImageSampleParamSize "size"
#define kCurveNetImageSampleParamStatistic "statistic"
#define kCurveNetImageSampleParamLuminance "luminance"

NATRON_NAMESPACE_ENTER

// The choices of mode, in order.
enum class CurveNetImageSampleMode {
    Pixel,
    Region,
};

// The choices of statistic, in order.
enum class CurveNetImageSampleStatistic {
    Mean,
    Minimum,
    Maximum,
};

/**
 * @brief Makes curves of an image node's output, rendered at each sample's frame: the value of one
 * pixel, or the mean, minimum or maximum over a region, one curve per channel of the layer, or one
 * luminance curve.
 *
 * source is a node path, looked up as a Fetch Knob looks up its nodes: beside this node, then in
 * each group around it, then in the project; "app." in front looks in the project only. It follows
 * renames of the node and of the groups around it, and takes no expression, for the reason a Fetch
 * Knob's knobs takes none.
 *
 * The pixel and the region are in canonical coordinates and may be animated. Pixels of the region
 * outside the image's region of definition read 0 and count toward the mean. The render is at full
 * scale, at view 0, over the sampled window only.
 *
 * Curves are named r g b a for a colour layer, its channels lowercase, and <layer>_<channel>
 * lowercase for any other layer; lum with Luminance on.
 *
 * The source's hash folds into this node's, and an edit upstream of the source marks this node.
 *
 * Cycles: a source whose image depends on a dimension this node's network drives, or on what reads
 * this network through curveNet(), is refused with an error naming that dimension, and is not
 * depended on. The curve nodes of other networks that drive what the source depends on are cook
 * dependencies of this node: a render inside its cook must never wait for another cook.
 *
 * Threads: source is resolved on the main thread and published as an immutable object. A cook
 * keeps the source alive, and lets go of it on the main thread.
 **/
class CurveNetImageSample
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetImageSample(NodePtr node);

    virtual ~CurveNetImageSample();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Covers the resolution error, the layer and the curve names, and the source's hash. The cook
    /// dependencies' hashes are left out: they reach the source's once they publish, through the
    /// knobs they drive.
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

    virtual void onKnobsLoaded() OVERRIDE FINAL;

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

    // Finds the source and its layer again, then publish().
    void resolve();

    // Looks for a cycle again and publishes the result.
    void publish();
    void populateLayers(const NodePtr& source);

    // The layer chosen, false when source does not have it.
    bool chooseLayer(const NodePtr& source, ImageLayerDesc* layer);
    void fillRegionFromFormat(const NodePtr& source);
    void readFrom(const NodePtr& source);
    void followSource();
    void onDriversChanged();
    void refreshModeEnabled();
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
    bool _populating;
    bool _layerMissing;
    GraphStamp _searchedAt;
    std::set<CurveNetKnobDrivers::Dimension> _searched; //< what the last look for a cycle reached
    std::vector<QMetaObject::Connection> _sourceConnections;
    CurveNetKnobDrivers::Subscription _drivers;
    std::unique_ptr<Node::HashMarkObserver> _observer;
    KnobChoiceWPtr _luminanceMath;

    mutable std::mutex _mutex;
    std::shared_ptr<const Resolved> _resolved;
    std::vector<std::weak_ptr<Pins>> _pins;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetImageSamplePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetImageSample_h
