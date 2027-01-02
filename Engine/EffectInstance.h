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

#ifndef NATRON_ENGINE_EFFECTINSTANCE_H
#define NATRON_ENGINE_EFFECTINSTANCE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <bitset>
#include <functional>
#include <list>
#include <mutex>
#include <optional>

#include "Global/GlobalDefines.h"
#include "Global/KeySymbols.h"

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/ImageLocker.h"
#include "Engine/InverseWarpChain.h"
#include "Engine/Knob.h" // for KnobHolder
#include "Engine/NodeMetadata.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/PluginActionShortcut.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/RenderStats.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewportSelection.h"

#include "Serialization/SerializationFwd.h"

// Various useful plugin IDs, @see EffectInstance::getPluginID()
#define PLUGINID_OFX_TRACKERPM    "net.sf.openfx.TrackerPM"
#define PLUGINID_OFX_DOTEXAMPLE "net.sf.openfx.dotexample"
#define PLUGINID_OFX_SENOISE      "net.sf.openfx.SeNoise"
#define PLUGINID_OFX_READOIIO     "fr.inria.openfx.ReadOIIO"
#define PLUGINID_OFX_WRITEOIIO    "fr.inria.openfx.WriteOIIO"
#define PLUGINID_OFX_ROTO         "net.sf.openfx.RotoPlugin"
#define CLIP_OFX_ROTO "Roto" // The Roto input clip from the Roto plugin
#define PLUGINID_OFX_RUNSCRIPT "fr.inria.openfx.RunScript"

#define PLUGINID_NATRON_VIEWER "Viewer"
#define PLUGINID_NATRON_DISKCACHE "DiskCache"
#define PLUGINID_NATRON_DOT "Dot"
#define PLUGINID_NATRON_ANCHOR "fr.inria.built-in.Anchor"
#define PLUGINID_NATRON_LINK "fr.inria.built-in.Link"
#define PLUGINID_NATRON_LOCALLINK "fr.inria.built-in.LocalLink"
#define PLUGINID_NATRON_READQT "ReadQt"
#define PLUGINID_NATRON_WRITEQT "WriteQt"
#define PLUGINID_NATRON_GROUP "Group"
#define PLUGINID_NATRON_INPUT "Input"
#define PLUGINID_NATRON_OUTPUT "Output"
#define PLUGINID_NATRON_BACKDROP "Backdrop"
#define PLUGINID_NATRON_ROTOPAINT "RotoPaint"
#define PLUGINID_NATRON_ROTO "Roto"
#define PLUGINID_NATRON_ROTOSMEAR "RotoSmear"
#define PLUGINID_NATRON_PRECOMP "Precomp"
#define PLUGINID_NATRON_TRACKER "Tracker"
#define PLUGINID_NATRON_JOINVIEWS "JoinViews"
#define PLUGINID_NATRON_READ "Read"
#define PLUGINID_NATRON_WRITE "Write"
#define PLUGINID_NATRON_MISSING_PLUGIN "MissingPlugin"
#define PLUGINID_NATRON_ONEVIEW "OneView"
#define PLUGINID_NATRON_TEMPLATE "Template"

#define kReaderParamNameOriginalFrameRange "originalFrameRange"

NATRON_NAMESPACE_ENTER

class ContentHasher;

/**
 * @brief Which layer/channel knob, if any, the host creates on a node's main page, and
 * where that knob's layer list comes from.
 **/
struct LayerKnobSpec {
    enum KindEnum {
        eKindNone,
        eKindChannelSet,
        eKindLayerSelect
    };

    enum RoleEnum {
        eRoleInputBound,
        eRoleTarget
    };

    KindEnum kind;
    RoleEnum role;
    bool withChannelButtons;

    LayerKnobSpec()
        : kind(eKindNone)
        , role(eRoleInputBound)
        , withChannelButtons(false)
    {
    }

    LayerKnobSpec(KindEnum kind_,
                  RoleEnum role_,
                  bool withChannelButtons_)
        : kind(kind_)
        , role(role_)
        , withChannelButtons(withChannelButtons_)
    {
    }
};

/**
 * @brief This is the base class for visual effects.
 * A live instance is always living throughout the lifetime of a Node and other copies are
 * created on demand when a render is needed.
 **/
class EffectInstance
    : public NamedKnobHolder
      , public LockManagerI<Image>
      , public std::enable_shared_from_this<EffectInstance>
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    typedef std::map<int, std::list<ImagePtr> > InputImagesMap;
    typedef std::map<int, std::list<ImageLayerDesc>> ComponentsNeededMap;
    typedef std::shared_ptr<ComponentsNeededMap> ComponentsNeededMapPtr;

    // Keyed by layer ID (ImageLayerDesc::operator<), so the metadata-mapped Color plane and
    // the input's Color plane look up the same entry.
    typedef std::map<ImageLayerDesc, std::bitset<4>> ProcessChannelsPerPlaneMap;

    // The channels the node processes on the given output plane: its entry in perPlane, else the
    // node-wide bits (planes rendered because the selection resolved to nothing, and every plane
    // of a plug-in that owns its channel mask).
    static std::bitset<4> processChannelsForPlane(const ProcessChannelsPerPlaneMap& perPlane,
                                                  const ImageLayerDesc& plane,
                                                  const std::bitset<4>& defaultChannels);

    // A getComponentsNeededAndProduced_public() answer. The actions cache hands the stored
    // instance to every hit, so a hit costs no copy.
    struct ComponentsNeededResults {
        ComponentsNeededMap neededComps;
        std::bitset<4> processChannels;
        ProcessChannelsPerPlaneMap processChannelsPerPlane;
        std::list<ImageLayerDesc> passThroughLayers;
        int passThroughInputNb;
        double passThroughTime;
        ViewIdx passThroughView;
        // getPresentLayers()'s answer for this effect, Color first.
        std::list<ImageLayerDesc> presentLayers;

        ComponentsNeededResults()
            : neededComps()
            , processChannels()
            , processChannelsPerPlane()
            , passThroughLayers()
            , passThroughInputNb(-1)
            , passThroughTime(0.)
            , passThroughView(0)
            , presentLayers()
        {
        }
    };
    typedef std::shared_ptr<const ComponentsNeededResults> ComponentsNeededResultsPtr;

    struct RenderRoIArgs
    {
        // Developer note: the fields were reordered to optimize packing.
        // see http://www.catb.org/esr/structure-packing/

        double time; //< the time at which to render
        RenderScale scale; //< the scale at which to render
        unsigned int mipmapLevel; //< the mipmap level (redundant with the scale, stored here to avoid refetching it everytimes)
        ViewIdx view; //< the view to render
        RectI roi; //< the renderWindow (in pixel coordinates) , watch out OpenFX action getRegionsOfInterest expects canonical coords!
        RectD preComputedRoD; //<  pre-computed region of definition in canonical coordinates for this effect to speed-up the call to renderRoi
        std::list<ImageLayerDesc> components; //< the requested image components (per layer)

        ///When called from getImage() the calling node  will have already computed input images, hence the image of this node
        ///might already be in this list
        EffectInstance::InputImagesMap inputImagesList;
        const EffectInstance* caller;
        ImageBitDepthEnum bitdepth; //< the requested bit depth
        bool byPassCache;
        bool calledFromGetImage;

        // Request what kind of storage we need images to be in return of renderRoI
        StorageModeEnum returnStorage;

        // Set to false if you don't want the node to render using the GPU at all
        bool allowGPURendering;

        // the time that was passed to the original renderRoI call of the caller node
        double callerRenderTime;

        RenderRoIArgs()
            : time(0)
            , scale()
            , mipmapLevel(0)
            , view(0)
            , roi()
            , preComputedRoD()
            , components()
            , inputImagesList()
            , caller(0)
            , bitdepth(eImageBitDepthFloat)
            , byPassCache(false)
            , calledFromGetImage(false)
            , returnStorage(eStorageModeRAM)
            , allowGPURendering(true)
            , callerRenderTime(0.)
        {
        }

        RenderRoIArgs(double time_,
                      const RenderScale& scale_,
                      unsigned int mipmapLevel_,
                      ViewIdx view_,
                      bool byPassCache_,
                      const RectI& roi_,
                      const RectD& preComputedRoD_,
                      const std::list<ImageLayerDesc>& components_,
                      ImageBitDepthEnum bitdepth_,
                      bool calledFromGetImage,
                      const EffectInstance* caller,
                      StorageModeEnum returnStorage,
                      double callerRenderTime,
                      const EffectInstance::InputImagesMap& inputImages = EffectInstance::InputImagesMap())
            : time(time_)
            , scale(scale_)
            , mipmapLevel(mipmapLevel_)
            , view(view_)
            , roi(roi_)
            , preComputedRoD(preComputedRoD_)
            , components(components_)
            , inputImagesList(inputImages)
            , caller(caller)
            , bitdepth(bitdepth_)
            , byPassCache(byPassCache_)
            , calledFromGetImage(calledFromGetImage)
            , returnStorage(returnStorage)
            , allowGPURendering(true)
            , callerRenderTime(callerRenderTime)
        {
        }
    };

    /**
     * @brief Arguments of renderDeepRoI(), the deep counterpart of RenderRoIArgs. Deep data has
     * no layers, no components and no bit depth -- a DeepImage carries its own arbitrary set of
     * named channels -- so this is RenderRoIArgs minus everything that describes an Image's
     * fixed-stride layout.
     **/
    struct RenderDeepRoIArgs {
        double time;
        RenderScale scale;
        unsigned int mipmapLevel;
        ViewIdx view;
        RectI roi; //< the render window, in pixel coordinates
        RectD preComputedRoD; //< pre-computed region of definition in canonical coordinates, to skip getRegionOfDefinition
        const EffectInstance* caller;
        bool byPassCache;

        // the time that was passed to the original renderDeepRoI call of the caller node
        double callerRenderTime;

        RenderDeepRoIArgs()
            : time(0)
            , scale()
            , mipmapLevel(0)
            , view(0)
            , roi()
            , preComputedRoD()
            , caller(0)
            , byPassCache(false)
            , callerRenderTime(0.)
        {
        }

        RenderDeepRoIArgs(double time_,
                          const RenderScale& scale_,
                          unsigned int mipmapLevel_,
                          ViewIdx view_,
                          bool byPassCache_,
                          const RectI& roi_,
                          const RectD& preComputedRoD_,
                          const EffectInstance* caller_,
                          double callerRenderTime_)
            : time(time_)
            , scale(scale_)
            , mipmapLevel(mipmapLevel_)
            , view(view_)
            , roi(roi_)
            , preComputedRoD(preComputedRoD_)
            , caller(caller_)
            , byPassCache(byPassCache_)
            , callerRenderTime(callerRenderTime_)
        {
        }
    };

    enum SupportsEnum
    {
        eSupportsMaybe = -1,
        eSupportsNo = 0,
        eSupportsYes = 1
    };

public:
    // TODO: enable_shared_from_this
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>

    /**
     * @brief Constructor used once for each node created. Its purpose is to create the "live instance".
     * You shouldn't do any heavy processing here nor lengthy initialization as the constructor is often
     * called just to be able to call a few virtuals functions.
     * The constructor is always called by the main thread of the application.
     **/
    explicit EffectInstance(NodePtr node);

protected:
    EffectInstance(const EffectInstance& other);

public:

    // dtor
    virtual ~EffectInstance();

    /**
     * @brief Sets holder to knob's holder and returns it held when it is an effect. An effect being
     * destroyed sets holder to null. Any other kind of holder is set but not held: the caller's context
     * keeps it alive. An effect's last owner may be a render thread, so a knob's holder read
     * on its own may already be freed by the time it is dereferenced.
     **/
    static EffectInstancePtr lockHolder(const KnobI& knob, KnobHolder** holder);

    virtual std::weak_ptr<KnobHolder> getLifetimeReference() OVERRIDE FINAL
    {
        return weak_from_this();
    }

    virtual bool canHandleEvaluateOnChangeInOtherThread() const OVERRIDE
    {
        return true;
    }

    /**
     * @brief Returns true once the effect has been fully initialized and is ready to have its actions called apart from
     * the createInstanceAction
     **/
    virtual bool isEffectCreated() const
    {
        return true;
    }

    /**
     * @brief Returns a pointer to the node holding this effect.
     **/
    NodePtr getNode() const WARN_UNUSED_RETURN
    {
        return _node.lock();
    }

    /**
     * @brief Returns the "real" hash of the node synchronized with the gui state
     **/
    U64 getHash() const WARN_UNUSED_RETURN;

    /**
     * @brief Returns the hash the node had at the start of renderRoI. This will return the same value
     * at any time during the same render call.
     * @returns This function returns true if case of success, false otherwise.
     **/
    U64 getRenderHash() const WARN_UNUSED_RETURN;

    /**
     * @brief The context the calling thread queries this effect under: while a getMetadata()
     * derivation runs on this thread, the context it derives under; otherwise the one the frame
     * args this thread renders the effect with carry. Null for the empty context.
     **/
    RenderContextPtr getCurrentRenderContext() const WARN_UNUSED_RETURN;

    /**
     * @brief This node's context key under getCurrentRenderContext(), 0 for the empty context:
     * the key a result derived on the calling thread is stored under, folded into the node's hash.
     **/
    U64 getCurrentRenderContextKey() const WARN_UNUSED_RETURN;

    /**
     * @brief getCurrentRenderContext() restricted to what this node reads, whose hash is
     * getCurrentRenderContextKey(); null for the empty context.
     **/
    RenderContextPtr getCurrentRestrictedRenderContext() const WARN_UNUSED_RETURN;

    /**
     * @brief Keeps one more hash state of this effect's action results than the fixed count for as
     * long as the returned token lives, so that a render querying the effect under many contexts
     * keeps the results of each until it is done.
     **/
    std::shared_ptr<void> reserveActionsCacheState() WARN_UNUSED_RETURN;

    /**
     * @brief Appends render-affecting state the effect keeps outside its knobs. Called under no
     * node lock, from any thread; whoever changes that state must follow it with
     * Node::markHashDirty().
     **/
    virtual void appendNodeContentHash(ContentHasher& /*h*/) const
    {
    }

    /**
     * @brief The detail a viewer shows for @p output, this effect's evaluated detail: @p output
     * itself by default. Cheap and callable from any thread.
     **/
    virtual GeoDetailConstPtr getViewerDisplayDetail(const GeoDetailConstPtr& output) const
    {
        return output;
    }

    /**
     * @brief A number that changes whenever getViewerDisplayDetail() would answer differently for
     * the same output; 0 while it returns the output itself. Any thread.
     **/
    virtual U64 getViewerDisplayRevision() const
    {
        return 0;
    }

    /**
     * @brief A version of what the node puts out for UDIM tile at time in view: it changes when an
     * edit can change that tile, and stays put for edits that change only other tiles. The default
     * is the node's content hash with each input folded in by its udimTileVersion() instead of its
     * own hash, so a node that does not tell tiles apart moves every tile on its own edits and
     * passes on its inputs' per-tile changes. A node that knows which tiles an edit touches, such as
     * a painter keeping strokes per tile, overrides it; an override reads its inputs' versions
     * through udimTileVersion(). Any thread.
     **/
    virtual U64 getUdimTileHash(int tile, double time, ViewIdx view) WARN_UNUSED_RETURN;

    /**
     * @brief For an effect with hash-namespaced knobs (KnobI::setHashNamespace()): the path of the
     * render settings prim they author, the renderer it names and whether the node makes it the
     * stage's active one (HashNamespaces). False when the effect authors none. Any thread.
     **/
    virtual bool getHashNamespaceScope(std::string* /*path*/,
                                       std::string* /*defaultRenderer*/,
                                       bool* /*active*/) const
    {
        return false;
    }

    /**
     * @brief True for an effect whose output stage may hold render settings prims that no
     * hash-namespaced knob authors, such as a file's: its HashNamespaces are then uncertain, so a
     * consumer folds every entry. Any thread.
     **/
    virtual bool mayAuthorUntrackedRenderSettings() const
    {
        return false;
    }

    /**
     * @brief False for an effect whose output, wherever its knobs point it, authors nothing a
     * render settings summary reads: no opinion on a render settings prim's resolution, pixel
     * aspect ratio, renderer or renderer settings, no stage metadata, no prim definition and no
     * composition arc. The render settings scope (HashNamespaces::settingsScope) then passes
     * through it without its knobs. True by default: when unsure, an effect keys the scope with
     * its content. Any thread.
     **/
    virtual bool mayAuthorRenderSettingsScope() const
    {
        return true;
    }

    /**
     * @brief True for an effect that folds what it reads of its inputs' HashNamespaces into its
     * hash itself (appendNodeContentHash()) and outputs no stage: the node then neither folds the
     * table nor passes it on. Otherwise the node folds every entry. Any thread.
     **/
    virtual bool consumesHashNamespaces() const
    {
        return false;
    }

    /**
     * @brief Appends nodes whose stored hashes appendNodeContentHash() folds in, besides the
     * node's inputs: they are hashed before it, and it is only clean once they are.
     **/
    virtual void appendExtraHashSources(std::vector<NodePtr>* /*sources*/) const
    {
    }

    /**
     * @brief Appends nodes whose hashes fold this one's state in, besides its outputs: marking
     * this node dirty marks them too.
     **/
    virtual void appendExtraHashDependents(std::vector<NodePtr>* /*dependents*/) const
    {
    }

    /**
     * @brief Appends nodes whose hashes fold in what feeds this one, though nothing folds in
     * theirs but their metadata readers: marking this node marks them and those readers only,
     * whether or not they are dirty already, and the walk goes no further below them.
     **/
    virtual void appendHashLeafDependents(std::vector<NodePtr>* /*leaves*/) const
    {
    }

    /**
     * @brief Appends nodes whose context reads this node's read-set folds in, besides its inputs
     * and the nodes its expressions read, each with the variables it sets on that node.
     **/
    virtual void appendExtraContextReadSuccessors(std::vector<NodePtr>* /*successors*/,
                                                  std::vector<RenderContextReadSet>* /*overridden*/) const
    {
    }

    /**
     * @brief Forwarded to the node's name
     **/
    const std::string & getScriptName() const WARN_UNUSED_RETURN;
    virtual std::string getScriptName_mt_safe() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getFullyQualifiedName() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onScriptNameChanged(const std::string& /*fullyQualifiedName*/) {}

    /**
     * @brief Forwarded to the node's render views count
     **/
    int getRenderViewsCount() const WARN_UNUSED_RETURN;

    /**
     * @brief Returns input n. It might be NULL if the input is not connected.
     * MT-Safe
     **/
    EffectInstancePtr getInput(int n) const WARN_UNUSED_RETURN;

    /**
     * @brief The input number isIdentity() answers for an effect that is an identity of
     * getInternalIdentitySource() rather than of one of its inputs. Only host-side effects answer
     * it; it is never passed to an OpenFX plug-in. Distinct from -1 (no input), -2 (itself) and
     * FrameViewRequest::TaskEdge::kContextRequestInputNb, which task edges carry beside it.
     **/
    static constexpr int kIdentityInternalSource = -4;

    /**
     * @brief The effect an identity answer of identityInputNb passes through: getInput() for an
     * input, getInternalIdentitySource() for kIdentityInternalSource, null otherwise.
     **/
    EffectInstancePtr getIdentitySource(int identityInputNb) const WARN_UNUSED_RETURN;

    /**
     * @brief The effect, not one of this effect's inputs, whose output this effect passes through
     * when it answers kIdentityInternalSource, such as what feeds a group's Output. The render
     * walks it as it walks inputs. Null by default.
     **/
    virtual EffectInstancePtr getInternalIdentitySource() const WARN_UNUSED_RETURN
    {
        return EffectInstancePtr();
    }

    /**
     * @brief Appends the nodes, neither inputs nor getInternalIdentitySource(), that this effect
     * renders under a context of its own through getInputContexts() or getContextNodeRequests():
     * the render walks them as it walks inputs, so they get frame args. Nothing by default.
     **/
    virtual void appendExtraRenderTreeNodes(std::vector<NodePtr>* /*nodes*/) const
    {
    }

    /**
     * @brief Forwarded to the node holding the effect
     **/
    bool hasOutputConnected() const WARN_UNUSED_RETURN;

    /**
     * @brief Must return the plugin's major version.
     **/
    virtual int getMajorVersion() const WARN_UNUSED_RETURN = 0;

    /**
     * @brief Must return the plugin's minor version.
     **/
    virtual int getMinorVersion() const WARN_UNUSED_RETURN = 0;

    /**
     * @brief Is this node an input node ? An input node means
     * it has no input.
     **/
    virtual bool isGenerator() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Is the node a reader ?
     **/
    virtual bool isReader() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Is the node a writer ?
     **/
    virtual bool isWriter() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Returns true for writers that encode video, which cannot be paused mid-sequence
     **/
    virtual bool isVideoWriter() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Is this node an output node ? An output node means
     * it has no output.
     **/
    virtual bool isOutput() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether this output node passes an image on to the nodes below it, so a node created
     * with it selected can be fed by it like by any regular node.
     **/
    virtual bool servesDownstream() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Returns true if this node is a tracker
     **/
    virtual bool isTrackerNodePlugin() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Returns true if this is our tracking node.
     **/
    virtual bool isBuiltinTrackerNode() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Returns true if this node is a tracker
     **/
    virtual bool isRotoPaintNode() const WARN_UNUSED_RETURN
    {
        return false;
    }

    enum CurveContextKindEnum {
        eCurveContextKindNone = 0,
        // Layers and Beziers only: no render nodes, no strokes, no paint pages.
        eCurveContextKindGeometry,
        // A RotoContext: strokes, the paint pages and the internal render tree.
        eCurveContextKindPaint
    };

    /**
     * @brief Which curve context the node holds, created along with the node. Paint for RotoPaint,
     * Roto and the internal OFX Roto plug-in, None otherwise.
     **/
    virtual CurveContextKindEnum getCurveContextKind() const WARN_UNUSED_RETURN;

    /**
     * @brief The node the bottom of a Paint host's stroke tree merges over: input 0 by default.
     * A host painting over an image of its own overrides it. Null for no source.
     **/
    virtual NodePtr getPaintTreeSource() const WARN_UNUSED_RETURN;

    /**
     * @brief The node the bottom of the tree holding item merges over, which an Eraser stroke
     * restores: getPaintTreeSource() by default. A host whose strokes form several trees, each
     * over its own image, overrides it along with isPaintTreeRoot().
     **/
    virtual NodePtr getPaintTreeSourceFor(const RotoDrawableItem& item) const WARN_UNUSED_RETURN;

    /**
     * @brief The node a Clone or Reveal stroke reads when its Source menu entry sourceEntry, 1 or more, names
     * an image rather than the strokes below it: by default input sourceEntry - 1, so "background" is input 0.
     **/
    virtual NodePtr getPaintTreeRevealSource(const RotoDrawableItem& item, int sourceEntry) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether the strokes under layer form a tree of their own, merged over
     * getPaintTreeSourceFor(item) rather than over the strokes below layer. False by default: every
     * stroke of the context is one tree.
     **/
    virtual bool isPaintTreeRoot(const RotoLayer& /*layer*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief The columns and context-menu actions a curve host adds to its panel's curve list, or
     * null for none. Owned by the effect. Only read when getCurveContextKind() is not None.
     **/
    virtual RotoCurvePanelHook* getCurvePanelHook() const WARN_UNUSED_RETURN
    {
        return 0;
    }

    /**
     * @brief Makes the curve context of a Geometry host, which may be a subclass holding the
     * host's own data about its curves. Called once, when the node is created.
     **/
    virtual RotoCurveContextPtr createGeometryCurveContext(const NodePtr& node) const WARN_UNUSED_RETURN;

    /**
     * @brief Called by a geometry curve context when item is built, before it is cloned, loaded
     * or inserted: the host may add per-item knobs with RotoDrawableItem::addHostKnob(), which
     * are then saved, copied and hashed with the item's own. Main thread.
     **/
    virtual void onCurveItemCreated(const RotoDrawableItemPtr& /*item*/)
    {
    }

    /**
     * @brief Called by any curve context when a layer other than its base layer is built, before
     * it is cloned or loaded into: the host may add per-layer knobs with RotoLayer::addHostKnob(),
     * which are then saved, copied and hashed with the layer. Main thread.
     **/
    virtual void onCurveLayerCreated(const RotoLayerPtr& /*layer*/)
    {
    }

    /**
     * @brief Called by the undo steps that add, take off or edit items of a curve context, before
     * they change anything, with those items and the layers they go back into. Main thread.
     **/
    virtual void onCurveItemsAboutToChange(const std::list<RotoItemPtr>& /*items*/)
    {
    }

    virtual bool isPaintingOverItselfEnabled() const WARN_UNUSED_RETURN;

    /**
     * @brief Returns true if the node is capable of processing data from its input
     **/
    virtual bool isFilter() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Is this node an OpenFX node?
     **/
    virtual bool isOpenFX() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief How many input can we have at most. (i.e: how many input arrows)
     * This function should be MT-safe and should never change the value returned.
     **/
    virtual int getNInputs() const WARN_UNUSED_RETURN = 0;

    /**
     * @brief Is inputNb optional ? In which case the render can be made without it.
     **/
    virtual bool isInputOptional(int inputNb) const WARN_UNUSED_RETURN = 0;

    /**
     * @brief The input carrying the stream the node modifies, which it passes through while
     * disabled (Node::getPreferredInput()), or -1 to leave that to the input labels.
     **/
    virtual int getMainInput() const WARN_UNUSED_RETURN
    {
        return -1;
    }

    /**
     * @brief Is inputNb a mask ? In which case the effect will have an additional mask parameter.
     **/
    virtual bool isInputMask(int /*inputNb*/) const WARN_UNUSED_RETURN
    {
        return false;
    };

    /**
     * @brief Whether this node stands for an input of the NodeGroup that contains it: the group
     * gains an input for it, and graph walks step from it to what feeds that input of the group.
     **/
    virtual bool isGroupInputConnector() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief For a group input connector: whether the group's input it stands for is optional.
     **/
    virtual bool isGroupInputOptional() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief For a group input connector: whether the group's input it stands for is a mask.
     **/
    virtual bool isGroupInputMask() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief For a group input connector: the key ordering the group's inputs, lowest first, or -1
     * for none, in which case the input comes after all keyed ones, in activation order. It must be
     * persisted with the node: a project restores a group's nodes in name order, not input order.
     **/
    virtual int getGroupInputOrder() const WARN_UNUSED_RETURN
    {
        return -1;
    }

    /**
     * @brief Stores the key getGroupInputOrder() returns. The group assigns one to a connector that
     * has none, or whose key another of its inputs already holds. A connector that keeps no key
     * ignores it. A change made after activation must call
     * NodeCollection::notifyInputOrderChanged().
     **/
    virtual void setGroupInputOrder(int /*order*/)
    {
    }

    /**
     * @brief Is the input a roto brush ?
     **/
    virtual bool isInputRotoBrush(int /*inputNb*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether the node graph draws inputNb on the node's left side, ahead of its other
     * side inputs, so it can be reached without connecting the inputs that come before it.
     **/
    virtual bool isInputFirstOnSide(int /*inputNb*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual int getRotoBrushInputIndex() const WARN_UNUSED_RETURN
    {
        return -1;
    }

    /**
     * @brief The kind of data (image, deep, scene) this effect produces on its output.
     **/
    virtual DataKindEnum getOutputDataKind() const WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    /**
     * @brief The kind of data (image, deep, scene) inputNb accepts.
     **/
    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const WARN_UNUSED_RETURN
    {
        return eDataKindImage;
    }

    /**
     * @brief Whether inputNb accepts kind through an implicit conversion, even though it declares
     * a different kind in getInputDataKind(). This is only half of the permission: the conversion
     * must also be one Node.cpp's adapter table lists, so neither a node nor that table can widen
     * the system on its own.
     **/
    virtual bool inputAcceptsDataKindViaAdapter(int /*inputNb*/,
                                                DataKindEnum /*kind*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether polymorphic input inputNb refuses kind although it accepts any other, with
     * in *reason what the user should read about it. A refused kind is held to the rules of a
     * mismatched declared kind: the connection is refused, and an edge that comes to carry it
     * puts the node in error.
     **/
    virtual bool canRefuseInputKinds() const WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool inputRefusesDataKind(int /*inputNb*/,
                                      DataKindEnum /*kind*/,
                                      std::string* /*reason*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether input inputNb refuses upstream, the node that would feed it with any Dots
     * passed through, because of what upstream is rather than the kind it carries, with in
     * *reason what the user should read about it. Node::canConnectInput() asks it after the port
     * check, and answers eCanConnectInput_refusedNode when it is true. reason may be null.
     **/
    virtual bool refusesInputNode(int /*inputNb*/,
                                  const Node& /*upstream*/,
                                  std::string* /*reason*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool getMakeSettingsPanel() const { return true; }

    // False for a node that is saved back exactly as it was read, where any change would be lost.
    virtual bool getIsEditable() const { return true; }

    /**
     * @brief The layer/channel knob the host adds to this effect's main page. Image-producing
     * effects that own their planes (multiplanar, readers, writers, Furnace) get none.
     **/
    virtual LayerKnobSpec getLayerKnobSpec() const WARN_UNUSED_RETURN;

    /**
     * @brief The colour bits this effect writes on purpose, resolved against `storage`, the
     * colour storage layout its output would otherwise have (see ResolvedLayer::channelBit). A
     * bit outside colorStorageBits(storage) is a channel the stream lacks, which widens the
     * output and the colour inputs to RGBA (Implementation::checkMetadata). The default reads the
     * layer knob: only a row or selection naming a colour view can yield such a bit, since All
     * and regex rows resolve colour to the storage's own channels.
     **/
    virtual void getColorWriteBits(const ImageLayerDesc& storage, std::bitset<4>* bits) const;

    /**
     * @brief True when this effect moves, filters, selects or retimes pixels without giving any
     * channel a meaning, so its channel-set knob starts on "All" instead of the Color layer.
     **/
    virtual bool defaultProcessesAllLayers() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Returns the index of the channel to use to produce the mask and the components.
     * None = -1
     * R = 0
     * G = 1
     * B = 2
     * A = 3
     **/
    int getMaskChannel(int inputNb, const std::list<ImageLayerDesc>& availableLayers, ImageLayerDesc* comps) const;

    /**
     * @brief Returns whether masking is enabled or not
     **/
    bool isMaskEnabled(int inputNb) const;

    /**
     * @brief The plane of input inputNb that a render of this effect reads, and the channel of it
     * a mask input reads. Inside a render action it is the entry of the input's needed components
     * equivalent to the plane being rendered (the no-shuffle invariant), else the entry the list
     * starts with, else, for an empty list, the input's metadata components. Outside one it is
     * the plane the input's mask selector names, else the non-colour layer the layer knob
     * selects, else the input's metadata components.
     * *maskChannel, when maskChannel is not NULL, is the channel index in *layer the mask
     * selector names, or -1 when inputNb has no mask selector or it does not resolve.
     * Returns false when no plane with any channel could be chosen.
     **/
    bool resolveInputPlaneForRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer,
                                    int* maskChannel);

    /**
     * @brief Same, with fallbackLayer standing in for the input's metadata components: an
     * OpenFX clip passes its own components, which is what a plug-in was told it reads.
     **/
    bool resolveInputPlaneForRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const ImageLayerDesc& fallbackLayer,
                                    ImageLayerDesc* layer,
                                    int* maskChannel);

    /**
     * @brief Routine called after the creation of an effect. This function must
     * fill for the given input what image components we can feed it with.
     * This function is also called to specify what image components this effect can output.
     * In that case inputNb equals -1.
     **/
    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) = 0;
    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const = 0;

    /**
     * @brief Must return the deepest bit depth that this plug-in can support.
     * If 32 float is supported then return eImageBitDepthFloat, otherwise
     * return eImageBitDepthShort if 16 bits is supported, and as a last resort, return
     * eImageBitDepthByte. At least one must be returned.
     **/
    ImageBitDepthEnum getBestSupportedBitDepth() const;

    bool isSupportedBitDepth(ImageBitDepthEnum depth) const;

    /**
     * @brief Returns true if the given input supports the given components. If inputNb equals -1
     * then this function will check whether the effect can produce the given components.
     **/
    bool isSupportedComponent(int inputNb, const ImageLayerDesc& comp) const;

    /**
     * @brief Returns the most appropriate components that can be supported by the inputNb.
     * If inputNb equals -1 then this function will check the output components.
     **/
    ImageLayerDesc findClosestSupportedComponents(int inputNb, const ImageLayerDesc& comp) const WARN_UNUSED_RETURN;

    /**
     * @brief Can be derived to give a more meaningful label to the input 'inputNb'
     **/
    virtual std::string getInputLabel(int inputNb) const WARN_UNUSED_RETURN;

    /**
     * @brief Return a string indicating the purpose of the given input. It is used for the user documentation.
     **/
    virtual std::string getInputHint(int inputNb) const WARN_UNUSED_RETURN;

    /**
     * @brief Must be implemented to give the plugin internal id(i.e: net.sf.openfx:invertPlugin)
     **/
    virtual std::string getPluginID() const WARN_UNUSED_RETURN = 0;

    /**
     * @brief Must be implemented to give the plugin a label that will be used by the graphical
     * user interface.
     **/
    virtual std::string getPluginLabel() const WARN_UNUSED_RETURN = 0;

    /**
     * @brief The grouping of the plug-in. For instance Views/Stereo/MyStuff
     * Each string being one level of the grouping. The first one being the name
     * of one group that will appear in the user interface.
     **/
    virtual void getPluginGrouping(std::list<std::string>* grouping) const = 0;

    /**
     * @brief Must be implemented to give a description of the effect that this node does. This is typically
     * what you'll see displayed when the user clicks the '?' button on the node's panel in the user interface.
     **/
    virtual std::string getPluginDescription() const WARN_UNUSED_RETURN = 0;

    /**
     * @brief Text the node graph shows in parentheses after the node's name, empty for none.
     * An effect that overrides it calls Node::refreshSublabel() whenever it changes. OpenFX
     * plug-ins give theirs through the kNatronOfxParamStringSublabelName knob instead.
     **/
    virtual std::string getSublabel() const WARN_UNUSED_RETURN
    {
        return std::string();
    }

    /**
     * @brief Returns whether the plugin  description is written in markdown or not
     **/
    virtual bool isPluginDescriptionInMarkdown() const
    {
        return false;
    }

    /**
     * @brief Must returns the shortcuts that are going to be used for this plug-in. Each shortcut
     * will be added to the shortcut editor and must have an ID and a description label.
     * Make sure that within the same plug-in there are no conflicting shortcuts.
     * Each shortcut ID can then be set to KnobButton used to indicate they have a shortcut.
     **/
    virtual void getPluginShortcuts(std::list<PluginActionShortcut>* /*shortcuts*/) {}

    /**
     * @brief Other names the Tab menu finds this plug-in by, matched like the start of its label but
     * never shown: the plug-in keeps one entry under its own label.
     **/
    virtual void getPluginSearchAliases(std::vector<std::string>* /*aliases*/) const { }

    /**
     * @bried Returns the effect render order preferences:
     * eSequentialPreferenceNotSequential: The effect does not need to be run in a sequential order
     * eSequentialPreferenceOnlySequential: The effect can only be run in a sequential order (i.e like the background render would do)
     * eSequentialPreferencePreferSequential: This indicates that the effect would work better by rendering sequential. This is merely
     * a hint to Natron but for now we just consider it as eSequentialPreferenceNotSequential.
     **/
    virtual SequentialPreferenceEnum getSequentialPreference() const
    {
        return eSequentialPreferenceNotSequential;
    }

    enum RenderRoIRetCode
    {
        eRenderRoIRetCodeOk = 0,
        eRenderRoIRetCodeAborted,
        eRenderRoIRetCodeFailed
    };

    /**
     * @brief Renders the image layers at the given time,scale and for the given view & render window.
     * This returns a list of all layers requested in the args.
     * @param args See the definition of the class for comments on each argument.
     * The return code indicates whether the render succeeded or failed. Note that this function may succeed
     * and return 0 layer if the RoI does not intersect the RoD of the effect.
     **/
    RenderRoIRetCode renderRoI(const RenderRoIArgs& args,
                               std::map<ImageLayerDesc, ImagePtr>* outputLayers) WARN_UNUSED_RETURN;

    enum RenderCacheStateEnum {
        eRenderCacheStateBypass = 0, // rendered with no entry involved: byPassCache, an unadmitted output nothing was stored for, or nothing to render
        eRenderCacheStateMiss, // the whole RoI was rendered
        eRenderCacheStatePartial, // part of the RoI was already in the cache
        eRenderCacheStateHit // the cache held the whole RoI
    };

    /**
     * @brief The cache state of the last renderRoI that finished on the calling thread, which is reset to
     * eRenderCacheStateBypass. A nested renderRoI finishes before its caller, so the outermost call wins.
     **/
    static RenderCacheStateEnum takeLastRenderCacheState();

    /**
     * @brief Whether the last renderRoI that finished on the calling thread ran the effect's render action on pixels
     * neither a cache nor an identity served, which is reset to false. Published like takeLastRenderCacheState(): an
     * identity or a pass-through computes nothing and leaves it false, whatever its input did.
     **/
    static bool takeLastRenderExecuted();

    /**
     * @brief Whether the output of the last renderRoI(), renderDeepRoI() or evaluateScene() that finished on the
     * calling thread was computed during it, by the effect or by the nodes an identity passed through, rather than
     * taken from a cache or from layers authored earlier; reset to false. Published like takeLastRenderCacheState().
     **/
    static bool takeLastPullFresh();

    /**
     * @brief Whether what this effect puts on its output is deep data, as the graph around it
     * resolves it: eDataKindDeep and unambiguously so. This is the predicate that decides which
     * of renderRoI() and renderDeepRoI() may be asked of it.
     **/
    bool producesDeepData() const WARN_UNUSED_RETURN;

    /**
     * @brief The deep counterpart of renderRoI(): renders this effect's deep data at the given
     * time, scale, view and render window and returns it in *outputDeepImage.
     *
     * It is a pull pipeline of exactly the same shape as renderRoI(), not a side-channel: it
     * consults the deep cache first, walks up the inputs whose effective data kind is
     * eDataKindDeep honouring both getRegionsOfInterest() and getFramesNeeded(), checks the
     * render's abort flag between every step, and only then calls this effect's renderDeep().
     *
     * Caching is at requested-RoI granularity with bounds growth rather than tiling, matching
     * the image path: a cached entry satisfies a request only if its bounds contain the
     * requested RoI, and a request that is not contained re-renders over the union of the
     * requested RoI and every cached entry's bounds.
     *
     * On eRenderRoIRetCodeOk, *outputDeepImage is non-NULL (it may be empty, when the RoI does
     * not intersect this effect's region of definition). On any other return code it is NULL.
     **/
    RenderRoIRetCode renderDeepRoI(const RenderDeepRoIArgs& args,
                                   DeepImagePtr* outputDeepImage) WARN_UNUSED_RETURN;

    /**
     * @brief Renders this effect's deep data through renderDeepRoI() and returns it flattened to
     * a float RGBA Image, cached in the ordinary Cache<Image> under this node's own hash. Called
     * on the deep effect itself, not on whatever consumes the flattened result.
     *
     * This is the implementation of the deep->image adapter: the Viewer shows a deep stream by
     * asking for this rather than by growing a second display path, so scrubbing a deep stream
     * costs one flatten per frame, once.
     *
     * Requires the thread-local frame args a render set up by the scheduler provides: the cache
     * key has to be the hash the scheduler assigned this node, not one derived after the fact.
     *
     * This overload flattens the colour plane as RGBA.
     **/
    RenderRoIRetCode renderDeepRoIFlattened(const RenderDeepRoIArgs& args,
                                            ImagePtr* outputImage) WARN_UNUSED_RETURN;

    /**
     * @brief As above, flattening each of layers into its own float Image: outputImages receives
     * one image per entry of layers, in the same order. A colour view is flattened as the colour
     * storage of its component count. Each layer is cached separately under this node's hash, so
     * a purge of the node removes them all, and the layers that miss the cache are flattened
     * together from a single deep render. A channel the deep stream lacks reads zero, and every
     * layer is composited with the deep "A". An entry of layers with no components gets a NULL
     * image.
     **/
    RenderRoIRetCode renderDeepRoIFlattened(const RenderDeepRoIArgs& args,
                                            const std::list<ImageLayerDesc>& layers,
                                            std::list<ImagePtr>* outputImages) WARN_UNUSED_RETURN;

    /**
     * @brief Whether what this effect puts on its output is a scene, as the graph around it
     * resolves it: eDataKindScene and unambiguously so. Decides whether evaluateScene() may be
     * asked of it.
     **/
    bool producesSceneData() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether this image node has a 3D source for the viewer to show instead of its
     * image; fills *source if so. Cheap, callable from any thread, and never evaluates an input.
     * False by default, leaving *source untouched.
     **/
    virtual bool getSceneDisplaySource(double time, ViewIdx view, SceneDisplaySource* source) const WARN_UNUSED_RETURN;

    struct EvaluateSceneArgs {
        // Only decides identities, such as a node disabled at some frames: the payload itself
        // is the same at every time.
        double time;
        ViewIdx view;
        // Who the scene is for, and which payloads it is matched against.
        SceneEvaluationContext context;
        // Lets a call made outside of a render, which has no abort flag of its own, be aborted:
        // every node it evaluates checks it between steps. Inside a render the render's flag
        // is checked instead.
        AbortableRenderInfoPtr abortInfo;

        EvaluateSceneArgs()
            : time(0)
            , view(0)
            , context()
            , abortInfo()
        {
        }

        EvaluateSceneArgs(double time_,
                          ViewIdx view_,
                          const SceneEvaluationContext& context_ = SceneEvaluationContext(),
                          const AbortableRenderInfoPtr& abortInfo_ = AbortableRenderInfoPtr())
            : time(time_)
            , view(view_)
            , context(context_)
            , abortInfo(abortInfo_)
        {
        }
    };

    /**
     * @brief The scene counterpart of renderDeepRoI(): evaluates this effect's scene and returns
     * it in *outputScene. One payload per layer stack, not per frame: consumers pick the time
     * when they query a stage composing it (SceneStage, SceneQueryPool).
     *
     * The same pull pipeline as renderDeepRoI(): identities (Dot, the NoOps, disabled nodes,
     * group boundaries) hand back their input's payload, every input whose effective data kind
     * is eDataKindScene is evaluated first, the render's abort flag is checked between steps,
     * and only then is this effect's renderScene() called.
     *
     * On eRenderRoIRetCodeOk, *outputScene is set, possibly to an empty scene. On
     * eRenderRoIRetCodeFailed, *errorMessage (if given) carries the message of the node that
     * failed, whichever node upstream that was.
     **/
    RenderRoIRetCode evaluateScene(const EvaluateSceneArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) WARN_UNUSED_RETURN;

    /**
     * @brief Whether what this effect puts on its output is geometry, as the graph around it
     * resolves it: eDataKindGeometry and unambiguously so. Decides whether evaluateGeometry() may
     * be asked of it.
     **/
    bool producesGeometryData() const WARN_UNUSED_RETURN;

    struct EvaluateGeometryArgs {
        double time;
        ViewIdx view;
        bool byPassCache;
        // When set, the effect evaluates under this context instead of the one the actions on
        // this thread answer for, its inputs under what it requests of them in turn.
        RenderContextPtr context;

        EvaluateGeometryArgs()
            : time(0)
            , view(0)
            , byPassCache(false)
        {
        }

        EvaluateGeometryArgs(double time_,
                             ViewIdx view_,
                             bool byPassCache_ = false,
                             const RenderContextPtr& context_ = RenderContextPtr())
            : time(time_)
            , view(view_)
            , byPassCache(byPassCache_)
            , context(context_)
        {
        }
    };

    /**
     * @brief The geometry counterpart of renderDeepRoI(): evaluates this effect's detail at the
     * given time and view and returns it in *outputDetail. A detail is pulled whole: there is
     * no region of interest and no render scale.
     *
     * The same pull pipeline as renderDeepRoI(): identities (Dot, the NoOps, disabled nodes,
     * group boundaries) hand back their input's detail, the geometry cache is consulted, every
     * input whose effective data kind is eDataKindGeometry is evaluated at each time
     * getFramesNeeded() asks for, the render's abort flag is checked between steps, and only
     * then is this effect's renderGeometry() called.
     *
     * The effect evaluates under the render context its knobs read, getCurrentRenderContext(),
     * restricted to what its output reads: its detail is cached under its hash with that
     * context's key mixed in, so a node whose upstream reads no context variable keeps one entry
     * for every context, and one that does renders and caches once per distinct value.
     *
     * On eRenderRoIRetCodeOk, *outputDetail is non-NULL, possibly an empty detail. On any other
     * return code it is NULL; on eRenderRoIRetCodeFailed, *errorMessage (if given) carries the
     * message of the node that failed, whichever node upstream that was.
     **/
    RenderRoIRetCode evaluateGeometry(const EvaluateGeometryArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) WARN_UNUSED_RETURN;

    void getImageFromCacheAndConvertIfNeeded(bool useCache,
                                             StorageModeEnum storage,
                                             StorageModeEnum returnStorage,
                                             const ImageKey& key,
                                             unsigned int mipmapLevel,
                                             const RectI* boundsParam,
                                             const RectD* rodParam,
                                             const RectI& roi,
                                             ImageBitDepthEnum bitdepth,
                                             const ImageLayerDesc& components,
                                             const EffectInstance::InputImagesMap& inputImages,
                                             const RenderStatsPtr& stats,
                                             const OSGLContextAttacherPtr& glContextAttacher,
                                             ImagePtr* image);

    /**
     * @brief Converts the given RAM-stored image to an OpenGL texture.
     * THe resulting texture will not be cached and will destroyed when the shared pointer is released.
     * The OpenGL context should have been made current prior to calling this function.
     **/
    ImagePtr convertRAMImageToOpenGLTexture(const ImagePtr& image);

    /**
     * @brief This function is to be called by getImage() when the plug-ins renders more layers than the ones suggested
     * by the render action. We allocate those extra layers and cache them so they were not rendered for nothing.
     * Note that the plug-ins may call this only while in the render action, and there must be other layers to render.
     **/
    ImagePtr allocateImageLayerAndSetInThreadLocalStorage(const ImageLayerDesc& layer);

    class NotifyRenderingStarted_RAII
    {
        Node* _node;
        bool _didEmit;
        bool _didGroupEmit;

public:

        NotifyRenderingStarted_RAII(Node* node);

        ~NotifyRenderingStarted_RAII();
    };
    typedef std::shared_ptr<NotifyRenderingStarted_RAII> NotifyRenderingStarted_RAIIPtr;

    /**
     * @brief Frame args for the rendering of a frame, to install on the effect with a FrameArgsToken.
     **/
    ParallelRenderArgsPtr createParallelRenderArgs(double time,
                                                   ViewIdx view,
                                                   bool isRenderUserInteraction,
                                                   bool isSequential,
                                                   U64 nodeHash,
                                                   const AbortableRenderInfoPtr& abortInfo,
                                                   const NodePtr& treeRoot,
                                                   int visitsCount,
                                                   const NodeFrameRequestPtr& nodeRequest,
                                                   int textureIndex,
                                                   const TimeLine* timeline,
                                                   bool isAnalysis,
                                                   bool isDuringPaintStrokeCreation,
                                                   const NodesList& rotoPaintNodes,
                                                   RenderSafetyEnum currentThreadSafety,
                                                   PluginOpenGLRenderSupport currentOpenGLSupport,
                                                   bool draftMode,
                                                   const RenderStatsPtr& stats) const;

    /**
     * @brief The holder of this effect's thread-local data, shared with its render clones.
     **/
    const TLSHolderBase* getTLSHolder() const;

    /**
     * @brief A copy of the current thread's frame args of the effect with isDuringPaintStrokeCreation set to
     * duringPaintStroke; null when the thread has none.
     **/
    ParallelRenderArgsPtr copyFrameArgsDuringPaintStroke(bool duringPaintStroke) const;

    /**
     * @brief Pushes copyFrameArgsDuringPaintStroke() for the token's lifetime; the token is empty when the thread
     * has no frame args for the effect.
     **/
    FrameArgsToken setDuringPaintStrokeCreationThreadLocal(bool duringPaintStroke) WARN_UNUSED_RETURN;

    /**
     * @brief The frame args of the effect on the current thread: the innermost a FrameArgsToken pushed for it on the
     * thread's FrameArgsOverlay chain, else those of the frame the thread renders (the scheduler task's frame, or the
     * innermost AppTLS::FrameContextScope's), else none. A lock-free walk of the chain; it creates no thread-local data.
     **/
    ParallelRenderArgsPtr getFrameArgs() const;

    /**
     * @brief The render request of the frame the calling thread renders this effect for when it lets
     * a progressive renderer return a partial frame (AbortableRenderInfo::acceptsRefinement()), else
     * null. An effect that returns one says so with markRefining(getNode().get()), which keeps its
     * output, and the outputs downstream of it, out of the image cache.
     **/
    AbortableRenderInfoPtr getRefinementInfo() const WARN_UNUSED_RETURN;

    /**
     * @brief The hash of the frame args the calling thread renders this effect under that carry no
     * render context: the one evaluateGeometry() mixes a context's key into for the cache key, and
     * the one onNodeHashChanged() reports in. getHash() when the thread has no frame args.
     **/
    U64 getContextFreeRenderHash() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether the calling thread renders this node: its frame args are installed and are not
     * the ones the instance-changed action installs around knobChanged, which renders nothing.
     * Outside a render, expressions read the enclosing loops' preview iterations.
     **/
    bool isRenderingTLS() const;

    /**
     * @brief Whether the frame the calling thread renders belongs to a sequence render started by
     * this node's own RenderEngine. For a writer that is a render to disk (the Render button,
     * Render Selected, app.render, the -w command line); a frame a viewer or another node pulls
     * through this node is not.
     **/
    bool isRenderingOwnSequence() const;

    //Implem in ParallelRenderArgs.cpp
    static StatusEnum getInputsRoIsFunctor(bool useTransforms,
                                           double time,
                                           ViewIdx view,
                                           unsigned originalMipmapLevel,
                                           const NodePtr& node,
                                           const NodePtr& callerNode,
                                           const NodePtr& treeRoot,
                                           const RectD& canonicalRenderWindow,
                                           FrameRequestMap& requests,
                                           const RenderContextPtr& rootContext = RenderContextPtr());

    /**
     * @brief Visit recursively the compositing tree and computes required information about region of interests for each node and
     * for each frame/view pair. This helps to call render a single time per frame/view pair for a node.
     * treeRoot is visited under rootContext restricted to what its output reads, the empty context when null.
     * Implem is in ParallelRenderArgs.cpp
     **/
    static StatusEnum computeRequestPass(double time,
                                         ViewIdx view,
                                         unsigned int mipmapLevel,
                                         const RectD& renderWindow,
                                         const NodePtr& treeRoot,
                                         FrameRequestMap& request,
                                         const RenderContextPtr& rootContext = RenderContextPtr());

    /**
     * @brief Caches the RoD and components of treeRoot at time/view/mipmapLevel and of every input frame/view it needs,
     * inputs first, the way the request pass warms them, so a later query on treeRoot finds its inputs cached instead
     * of recursing the depth of the graph on the calling thread's stack. Implem is in ParallelRenderArgs.cpp
     **/
    static void warmRegionsOfDefinition(double time,
                                        ViewIdx view,
                                        unsigned int mipmapLevel,
                                        const NodePtr& treeRoot);

    /**
     * @brief Computes, each before any node that reads it and each once, the RoD of every node upstream of the input
     * frames/views this effect's RoD query at time/view/mipmapLevel needs that is not known yet (see
     * isRegionOfDefinitionKnown()), so the query and every query it makes go one node deep instead of the depth of the
     * graph. Does nothing when the RoDs of this effect's non-mask inputs at time are already known. Implem is in
     * ParallelRenderArgs.cpp
     **/
    void warmInputRegionsOfDefinition(U64 hash,
                                      double time,
                                      ViewIdx view,
                                      unsigned int mipmapLevel);

    /**
     * @brief Runs the request pass from each of roots in turn against request, which may already hold a pass's
     * entries: an entry reached again has its final pixel RoI grown to the bounding box of the regions requested from
     * it, as the planned pass does, and only what a root adds is walked upstream. When newWork is set, appends to it
     * each level-0 pixel region the pass added to an entry, in the order the pass added them. Not MT-safe on request: run it on a map no
     * other thread reads. Implem is in ParallelRenderArgs.cpp
     **/
    static StatusEnum extendRequestPass(const std::vector<RequestPassRoot>& roots,
                                        FrameRequestMap& request,
                                        std::vector<RequestPassNewWork>* newWork);

    /**
     * @brief Pre-renders the input frames node needs before rendering. Implem is in ParallelRenderArgs.cpp
     **/
    static EffectInstance::RenderRoIRetCode treeRecurseFunctor(const NodePtr& node,
                                                               const FramesNeededMap& framesNeeded,
                                                               const RoIMap& inputRois,
                                                               const InputMatrixMapPtr& reroutesMap,
                                                               StorageModeEnum renderStorageMode, // The storage of the image returned by the current Render
                                                               unsigned int originalMipmapLevel,
                                                               double time,
                                                               ViewIdx view,
                                                               EffectInstance::InputImagesMap* inputImages,
                                                               const EffectInstance::ComponentsNeededMap* neededComps,
                                                               bool useScaleOneInputs,
                                                               bool byPassCache);

    /**
     * @brief Appends to out the images of comps that the task rendering input at time/view/mipmap left in the store of
     * the frame installed on this thread, if they cover pixelRoI. Returns false without looking anything up when no
     * frame is installed.
     **/
    static bool lookupFrameStore(const EffectInstancePtr& input,
                                 double time,
                                 ViewIdx view,
                                 unsigned mipmap,
                                 const std::list<ImageLayerDesc>& comps,
                                 const RectI& pixelRoI,
                                 std::list<ImagePtr>* out,
                                 const InputContextArgs* inputContext = 0);

    /**
     * @brief Whether images from the store are already in the depth and storage renderRoI() would return, so that they
     * can stand in for its result without a conversion.
     **/
    static bool frameStoreImagesMatch(const std::list<ImagePtr>& images,
                                      ImageBitDepthEnum depth,
                                      StorageModeEnum storage);

    /**
     * @brief Calls input->renderRoI(*args, layers) unless the frame installed on this thread stored what it asks for,
     * in which case the stored images are returned in its place. Stored images needing a conversion are passed to
     * renderRoI() in args->inputImagesList under inputNb, where it finds them by key.
     * The input renders under the context consumer pulls it under (see InputContextArgs), which
     * inputContext gives when the caller already resolved it.
     * A render the cache did not serve counts as an execution of the input's node on the CPU and as a fresh output of
     * the frame (see FrameRenderContext::noteFreshOutput()). When freshInput is given, it says whether the pixels
     * returned were computed for this frame rather than taken from a cache.
     **/
    static RenderRoIRetCode renderInputOrTakeFromStore(const EffectInstancePtr& input,
                                                       int inputNb,
                                                       RenderRoIArgs* args,
                                                       std::map<ImageLayerDesc, ImagePtr>* layers,
                                                       const EffectInstance* consumer,
                                                       InputContextArgs* inputContext = 0,
                                                       bool* freshInput = 0);

    /**
     * @brief Count, in the stats of the frame installed on this thread, an input taken from the store or one rendered
     * by pulling it. Nothing is counted when no frame is installed.
     **/
    static void noteFrameStoreHit();
    static void noteUnplannedPull();

    /**
     * @brief Whether input belongs to the internal tree of a RotoPaint node of the frame installed on this thread. The
     * RotoPaint task renders that tree itself, so pulling its nodes is not work the scheduler left unplanned.
     **/
    static bool isRotoPaintTreePull(const EffectInstancePtr& input);

    /**
     * @brief Don't override this one, override onKnobValueChanged instead.
     **/
    virtual bool onKnobValueChanged_public(KnobI* k, ValueChangedReasonEnum reason, double time, ViewSpec view, bool originatedFromMainThread) OVERRIDE FINAL;

    /**
     * @brief Returns a pointer to the first non disabled upstream node.
     * When cycling through the tree, we prefer non optional inputs and we span inputs
     * from last to first.
     * If this not is not disabled, it will return a pointer to this.
     * Disabled means disabled at `time`.
     **/
    EffectInstancePtr getNearestNonDisabled(double time) const;

    /**
     * @brief Same as getNearestNonDisabled() except that it returns the *last* disabled node before the nearest non disabled node.
     * @param inputNb[out] The inputNb of the node that is non disabled.
     **/
    EffectInstancePtr getNearestNonDisabledPrevious(double time, int* inputNb);

    /**
     * @brief Same as getNearestNonDisabled except that it looks for the nearest non identity node.
     * This function calls the action isIdentity and getRegionOfDefinition and can be expensive!
     **/
    EffectInstancePtr getNearestNonIdentity(double time);

    /**
     * @brief What a change that may move this node's metadata refreshes on the main thread: the
     * main-thread side effects of this node's answer at the current frame (an OpenFX node's
     * time-invariant answer pushed to its clips, its identity state, channel selectors and
     * refreshCurrentFrameMetadata()), then those of the nodes downstream whose settings panel is
     * shown (see Node::refreshShownDownstreamInputRelatedData()). A change that leaves the hash
     * alone drops the cached answers first (dropCachedMetadataDownstream()). Main thread only.
     **/
    void refreshMetadataSideEffects();

    /**
     * @brief Refreshes what the GUI shows of this node's metadata at time, the timeline's current
     * frame: the bit-depth, pixel aspect ratio and frame rate warnings, then
     * onCurrentFrameMetadataChanged() when that frame's answer or the node's metadata revision
     * (see Node::onMetadataChangedUnderSameHash()) differs from the last one shown, or always with force, which a change of the node's hash or inputs sets. No render reads
     * what this sets. Main thread only.
     **/
    void refreshCurrentFrameMetadata(double time, bool force);

    virtual void onChannelsSelectorRefreshed() {}

    /**
     * @brief Extra render-readiness check run by Node::checkSelectedChannelsPresent(), after
     * the node's own mask and (un)premult channel selectors. The default accepts; an effect
     * whose own knobs can wire a channel that later goes missing upstream (e.g. Shuffle's
     * mapping) overrides this and fills *message on a miss, using the same "<channel> is not
     * in the <input> input" wording a missing mask channel uses. Layers are read at the given
     * time and view.
     **/
    virtual bool checkExtraChannelsPresent(double /*time*/,
                                           ViewIdx /*view*/,
                                           std::string* /*message*/) WARN_UNUSED_RETURN
    {
        return true;
    }

protected:
    /**
     * @brief The main-thread side effects of the metadata at the timeline's current frame:
     * menus, panel state and the like. Called by refreshCurrentFrameMetadata(); renders never
     * read what an override sets.
     **/
    virtual void onCurrentFrameMetadataChanged(const NodeMetadata& /*metadata*/) { }

    /**
     * @brief Called at the end of every refreshCurrentFrameMetadata(), whatever the metadata: on an
     * edit of this node or of its inputs and on a timeline step, before the viewers are asked to
     * render. An effect whose persistent message follows from its state brings the message up to
     * date here, since a state served from the cache renders nothing. Main thread only.
     **/
    virtual void refreshStateMessage(double /*time*/) { }

    friend class ClipPreferencesRunning_RAII;
    // Returns the previous state, so that the scopes nest.
    bool setClipPreferencesRunning(bool running);

public:


    ///////////////////////Metadatas related////////////////////////

    /**
     * @brief The metadata of this node's output and clips at time and view, cached per (hash,
     * time, view). A node that is an identity there reports, for its output, the metadata of the
     * input it passes through at the identity time and view. Otherwise it is
     * getDefaultMetadataAt(), then getPreferredMetadataAt() unless the node is disabled at time,
     * clamped to what the node supports. An OpenFX node that is not an identity answers its clip
     * preferences for its inputs' metadata widened over the frames it reads there (see
     * getPreferredMetadataForInputs()). Callable from any thread, holding no lock: it reads the
     * node's hash, which may recompute dirty hashes.
     **/
    NodeMetadataConstPtr getMetadata(double time, ViewIdx view) WARN_UNUSED_RETURN;

    /**
     * @brief As getMetadata(), also giving in hash the node hash the answer belongs to, which a
     * caller that read the hash earlier compares to tell whether the node moved meanwhile. An
     * answer whose derivation raced an edit is derived again, a bounded number of times; if none
     * could be told to belong to one hash, hash is 0, which no node hash is. Under an active render
     * context the node reads, the returned hash is the node hash mixed with that context's key
     * (see mixRenderContextKey()), so compare it to a hash mixed the same way, not to the bare
     * node hash.
     **/
    NodeMetadataConstPtr getMetadata(double time, ViewIdx view, U64* hash) WARN_UNUSED_RETURN;

    /**
     * @brief The metadata a render reads at time and view. On a thread rendering a frame set up
     * with a snapshot, that is the answer belonging to the node hash the frame was set up with, so
     * an edit made since does not reach it: the snapshot at the frame's time and view, and at any
     * other the answer first read there in the frame, which then stays for the frame. Should the
     * node have moved before that first read, the frame is aborted, as the edit that moved it
     * aborts it, and the current answer returned. Outside such a frame, getMetadata(time, view).
     * Never null for a node that has one.
     **/
    NodeMetadataConstPtr getRenderMetadata(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief As getRenderMetadata(time, view), at the time and view of the frame this thread
     * renders, or at the current time and view outside a render.
     **/
    NodeMetadataConstPtr getRenderMetadata() const WARN_UNUSED_RETURN;

    /**
     * @brief As getRenderMetadata(time, view), reading the snapshot from frameArgs, this node's
     * args in a frame read without installing them on the calling thread.
     **/
    NodeMetadataConstPtr getRenderMetadata(const ParallelRenderArgsPtr& frameArgs, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief As getRenderMetadata(frameArgs, time, view), without deriving: null unless frameArgs
     * has a snapshot and the answer belonging to its node hash at time and view is already known.
     **/
    NodeMetadataConstPtr findRenderMetadata(const ParallelRenderArgsPtr& frameArgs, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The layers metadata gives for inputNb (-1 for the output, the layout it stores and
     * advertises downstream), its component count, and the layers the plug-in's own output clip
     * renders into, which can be wider than what the output stores.
     **/
    static void getLayersFromMetadata(const NodeMetadata& metadata, int inputNb, ImageLayerDesc* layer, ImageLayerDesc* pairedLayer);
    static int getNCompsFromMetadata(const NodeMetadata& metadata, int inputNb);
    static void getOutputClipLayersFromMetadata(const NodeMetadata& metadata, ImageLayerDesc* layer, ImageLayerDesc* pairedLayer);

    /**
     * @brief The metadata that is the same at every frame, cached per hash, derived from the
     * inputs' own. For an OpenFX node it is the plug-in's clip preferences, run on the main thread
     * where the plug-in may sync its private data and edit its parameters, and pushed to its clips
     * as the answer of actions that have no frame of their own. Asked where that cannot run (off
     * the main thread, or where Node::InputRelatedDataRefreshDeferral defers it), an OpenFX node
     * that has no answer for its hash yet answers its clip preferences at the current frame
     * instead, and caches nothing here.
     **/
    NodeMetadataConstPtr getTimeInvariantMetadata() WARN_UNUSED_RETURN;

    /**
     * @brief What a derivation of this node's metadata at time and view reads for input inputNb:
     * that input's getMetadata(time, view), or null when it is not connected. While this thread
     * derives this node's time-invariant answer, which reads no frame, it is instead the input's
     * answer that derivation's defaults came from, so one answer never mixes the input's
     * time-invariant metadata with its metadata at the current frame.
     **/
    NodeMetadataConstPtr getInputMetadataAt(int inputNb, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Drops every getMetadata() and getTimeInvariantMetadata() result of this node, for a
     * change of its metadata that leaves its hash alone. Callable from any thread.
     **/
    void dropCachedMetadata();

    /**
     * @brief dropCachedMetadata() on this node and every node downstream of it: a change of this
     * node's metadata that leaves its hash alone leaves theirs alone too.
     **/
    void dropCachedMetadataDownstream();

protected:
    /**
     * @brief The metadata this node produces at time and view: metadata holds
     * getDefaultMetadataAt() on entry, and the default leaves it so. Called from any thread,
     * possibly more than once for the same frame, so it must read only this node's knobs at time,
     * its inputs' getInputMetadataAt() and project settings.
     **/
    virtual StatusEnum getPreferredMetadataAt(double /*time*/,
                                              ViewIdx /*view*/,
                                              NodeMetadata& /*metadata*/)
    {
        return eStatusOK;
    }

    /**
     * @brief An OpenFX node's time-invariant clip preferences: metadata holds what its inputs'
     * time-invariant answers give on entry. Main thread only; see getTimeInvariantMetadata().
     **/
    virtual StatusEnum getTimeInvariantClipPreferences(NodeMetadata& /*metadata*/)
    {
        return eStatusOK;
    }

    /**
     * @brief Called on the main thread with an OpenFX node's new time-invariant answer, which it
     * pushes to its clips for the actions that have no frame of their own.
     **/
    virtual void onTimeInvariantMetadataDerived(const NodeMetadata& /*metadata*/) { }

    /**
     * @brief The metadata the inputs give at time and view, read from each input's getMetadata()
     * at that time and view.
     **/
    StatusEnum getDefaultMetadataAt(double time, ViewIdx view, NodeMetadata& metadata);

    /**
     * @brief An OpenFX node's own metadata at time and view, where it is not an identity, for
     * inputs whose metadata are inputsMetadata: each input's answer at time, widened over every
     * frame of it the node reads there. defaults is what the inputs give. Null means the node
     * has no answer of its own there, and the one its last refresh gave stands. Called from any
     * thread, holding no lock.
     **/
    virtual NodeMetadataConstPtr getPreferredMetadataForInputs(U64 /*hash*/,
                                                               double /*time*/,
                                                               ViewIdx /*view*/,
                                                               const std::vector<EffectInstancePtr>& /*inputs*/,
                                                               const std::vector<NodeMetadataConstPtr>& /*inputsMetadata*/,
                                                               const NodeMetadata& /*defaults*/)
    {
        return NodeMetadataConstPtr();
    }

    /**
     * @brief Restricts metadata to the components and depths this node supports, as every
     * derivation does before it answers.
     **/
    void clampMetadataForInputs(const std::vector<EffectInstancePtr>& inputs,
                                const std::vector<NodeMetadataConstPtr>& inputsMetadata,
                                NodeMetadata& metadata);

    /**
     * @brief Each input's metadata at time and view, widened to the most colour components and
     * the deepest depth it has over the frames getFramesNeeded_public() reads from it there.
     **/
    void getInputsMetadataOverFramesNeeded(U64 hash,
                                           double time,
                                           ViewIdx view,
                                           std::vector<EffectInstancePtr>* inputs,
                                           std::vector<NodeMetadataConstPtr>* inputsMetadata);

private:
    StatusEnum getDefaultMetadataFromInputs(const std::vector<EffectInstancePtr>& inputs,
                                            const std::vector<NodeMetadataConstPtr>& inputsMetadata,
                                            NodeMetadata& metadata);

    void getInputsMetadataAt(double time,
                             ViewIdx view,
                             std::vector<EffectInstancePtr>* inputs,
                             std::vector<NodeMetadataConstPtr>* inputsMetadata);

    NodeMetadataConstPtr deriveMetadataAt(U64 hash, double time, ViewIdx view);

    // One getMetadata() lookup or derivation; validated tells whether the answer belongs to hash.
    NodeMetadataConstPtr getMetadataAttempt(double time, ViewIdx view, U64* hash, bool* validated);

    // This node's answers over every frame getFramesNeeded_public() lists in [min, max] in view,
    // one per distinct colour components and depth.
    void getMetadataOverRange(ViewIdx view, double min, double max, std::vector<NodeMetadataConstPtr>* answers);

    NodeMetadataConstPtr deriveTimeInvariantMetadata();

    NodeMetadataConstPtr applyIdentityRule(U64 hash, double time, ViewIdx view, const NodeMetadataConstPtr& own, const NodeMetadata* defaults);

    NodeMetadataConstPtr getOpenFXMetadataAt(U64 hash, double time, ViewIdx view);

    NodeMetadataConstPtr getOpenFXMetadataForInputsAt(U64 hash, double time, ViewIdx view, const NodeMetadataConstPtr& fallback);

    bool mayDeriveOpenFXTimeInvariantMetadata() const;

public:
    /**
     * @brief Returns whether the current node and/or the tree upstream is frame varying or animated.
     * It is frame varying/animated if at least one of the node is animated/varying
     **/
    bool isFrameVaryingOrAnimated_Recursive() const;

    /**
     * @brief Same as above, sharing the memo across calls so that evaluating many nodes of one graph visits each node once.
     **/
    bool isFrameVaryingOrAnimated_Recursive(std::map<const EffectInstance*, bool>* memo) const;

    /**
     * @brief Whether the output stays the same at every frame however the inputs vary, because
     * the effect reads its inputs at a fixed frame. isFrameVaryingOrAnimated_Recursive() then
     * looks at this node's own animation and metadata only, not at its inputs.
     **/
    virtual bool isOutputTimeInvariantWhateverInputs() const
    {
        return false;
    }

    ///////////////////////End Metadatas related////////////////////////


    virtual void lock(const std::shared_ptr<Image> & entry) OVERRIDE FINAL;
    virtual bool tryLock(const std::shared_ptr<Image> & entry) OVERRIDE FINAL;
    virtual void unlock(const std::shared_ptr<Image> & entry) OVERRIDE FINAL;
    virtual bool canSetValue() const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief Makes a background application queue the knob writes made while a node renders, as an
     * interactive one does, so that tests can reproduce what an edit during a render does.
     **/
    static void setQueuesWritesDuringBackgroundRendersForTesting(bool queues);
    virtual void abortViewerRendersForEdit() OVERRIDE FINAL;
    virtual void abortAllRendersReadingThis() OVERRIDE FINAL;
    // abortAllRendersReadingThis() but for the viewers, which are appended to viewers and left to
    // the caller.
    void abortWriterRendersReadingThis(std::list<ViewerInstance*>* viewers);
    virtual void notifyValueQueued() OVERRIDE FINAL;
    virtual double getCurrentTime() const OVERRIDE WARN_UNUSED_RETURN;
    virtual ViewIdx getCurrentView() const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief The time the innermost ActionTimeViewScope on the calling thread set; false outside
     * one, when getCurrentTime() falls back to the render's or the timeline's time.
     **/
    bool getActionScopeTime(double* time) const WARN_UNUSED_RETURN;
    virtual bool getCanTransform() const
    {
        return false;
    }

    RenderScale getOverlayInteractRenderScale() const;

    SequenceTime getFrameRenderArgsCurrentTime() const;

    ViewIdx getFrameRenderArgsCurrentView() const;

    virtual bool getInputsHoldingTransform(std::list<int>* /*inputs*/) const
    {
        return false;
    }

    bool getThreadLocalRegionsOfInterests(RoIMap & roiMap) const;

    /**
     * @brief The calling thread's render context if a render already created it, else null. Never creates one.
     **/
    OSGLContextPtr getThreadLocalOpenGLContext() const;

    /**
     * @brief The OpenGL context a render uses on the calling thread: the thread's own context, created on first use,
     * or null when there is none to give.
     **/
    static OSGLContextPtr getRenderGLContext();

    void getThreadLocalInputImages(InputImagesMap* images) const;

    void addThreadLocalInputImageTempPointer(int inputNb, const ImagePtr & img);

    bool getThreadLocalRotoPaintTreeNodes(NodesList* nodes) const;


    virtual bool isMultiPlanar() const
    {
        return false;
    }

    // A multiplanar effect that only ever writes a subset of its output layers (e.g. Shuffle)
    // overrides this to false so the metadata layer, when not one of those layers, is treated
    // like any other non-produced layer and passes through instead of being force-produced.
    virtual bool producesMetadataLayerImplicitly() const
    {
        return true;
    }

    // True when the colour plane this effect produces implicitly can only be made from its
    // pass-through input's colour, as for an encoder writing that input out: when the input has
    // no colour plane, the effect then produces none either.
    virtual bool producesColorOnlyFromPassThroughInput() const
    {
        return false;
    }

    // True when, at (time, view), this effect's output is its layers pass-through input unchanged,
    // as for a node switching between its inputs: it then presents exactly that input's layers at
    // the input's time, colour layout included, rather than the layout its metadata declares for
    // every frame.
    virtual bool presentsOnlyPassThroughLayers(double /*time*/, ViewIdx /*view*/)
    {
        return false;
    }

    enum PassThroughEnum {
        ePassThroughBlockNonRenderedLayers,
        ePassThroughPassThroughNonRenderedLayers,
        ePassThroughRenderAllRequestedLayers
    };

    virtual EffectInstance::PassThroughEnum isPassThroughForNonRenderedLayers() const
    {
        return ePassThroughPassThroughNonRenderedLayers;
    }

    // Lets a node hide some of the layers it would otherwise pass through from its pass-through
    // input. Called with that input's (time, view) on the list of storage-level layers about to be
    // reported as passed through. An override may drop entries, including the colour storage
    // entry, but must never add or reshape them.
    virtual void filterPassThroughLayers(double /*time*/, ViewIdx /*view*/, std::list<ImageLayerDesc>* /*layers*/)
    {
    }

    /**
     * @brief The storage-level layers of the deep stream this effect outputs at (time, view),
     * computed without rendering; Z and ZBack are sample depths and never appear. Only asked of
     * an effect that producesDeepData(). The default reports the present layers of the input
     * getLayersPassThroughInput() names, at its time and view, or nothing without one: right
     * for any effect that carries its input's channels through unchanged.
     **/
    virtual void getDeepLayers(double time, ViewIdx view, std::list<ImageLayerDesc>* layers);

    virtual bool isViewAware() const
    {
        return false;
    }

    enum ViewInvarianceLevel {
        eViewInvarianceAllViewsVariant,
        eViewInvarianceOnlyPassThroughLayersVariant,
        eViewInvarianceAllViewsInvariant,
    };

    virtual ViewInvarianceLevel isViewInvariant() const
    {
        return eViewInvarianceAllViewsVariant;
    }

    class OpenGLContextEffectData
    {
        // True if we did not unlock the context mutex in attachOpenGLContext()
        bool hasTakenLock;

public:

        OpenGLContextEffectData()
            : hasTakenLock(false)
        {
        }

        void setHasTakenLock(bool b)
        {
            hasTakenLock = b;
        }

        bool getHasTakenLock() const
        {
            return hasTakenLock;
        }

        virtual ~OpenGLContextEffectData()
        {
        }
    };

    typedef std::shared_ptr<OpenGLContextEffectData> OpenGLContextEffectDataPtr;
    typedef std::map<OSGLContextWPtr, OpenGLContextEffectDataPtr, std::owner_less<OSGLContextWPtr>> OpenGLContextEffectsMap;


    struct RenderActionArgs
    {
        double time;
        RenderScale originalScale;
        RenderScale mappedScale;
        RectI roi;
        std::list<std::pair<ImageLayerDesc, ImagePtr>> outputLayers;
        EffectInstance::InputImagesMap inputImages;
        ViewIdx view;
        bool isSequentialRender;
        bool isRenderResponseToUserInteraction;
        bool byPassCache;
        bool draftMode;
        bool useOpenGL;
        EffectInstance::OpenGLContextEffectDataPtr glContextData;
        std::bitset<4> processChannels;
    };

    // A deep input is fetched once per time getFramesNeeded() asked for, so an input's deep
    // images are keyed by time, not by layer the way InputImagesMap keys an image input.
    typedef std::map<double, DeepImagePtr> DeepImagesByTime;
    typedef std::map<int, DeepImagesByTime> DeepInputImagesMap;

    struct DeepRenderActionArgs {
        double time;
        RenderScale scale;
        unsigned int mipmapLevel;
        ViewIdx view;
        RectI roi;
        DeepInputImagesMap inputDeepImages;
        DeepImagePtr outputDeepImage;
        bool isSequentialRender;
        bool isRenderResponseToUserInteraction;
        bool byPassCache;

        DeepRenderActionArgs()
            : time(0)
            , scale()
            , mipmapLevel(0)
            , view(0)
            , roi()
            , inputDeepImages()
            , outputDeepImage()
            , isSequentialRender(false)
            , isRenderResponseToUserInteraction(false)
            , byPassCache(false)
        {
        }

        /**
         * @brief The deep image fetched from inputNb at the given time, or NULL if that input is
         * not connected, is not deep, or was not asked for at that time. The single-argument
         * overload asks for this render's own time, which is what a spatially local op wants.
         **/
        DeepImagePtr getInputDeepImage(int inputNb, double atTime) const;

        DeepImagePtr getInputDeepImage(int inputNb) const
        {
            return getInputDeepImage(inputNb, time);
        }
    };

    struct SceneRenderActionArgs {
        double time;
        ViewIdx view;
        // The payload of each connected input that produces a scene, by input number.
        std::map<int, ScenePayload> inputScenes;
        bool isRenderResponseToUserInteraction;
        SceneEvaluationContext context;
        // The context of each input evaluated on another load set than context's, by input
        // number (see getSceneInputContext()).
        std::map<int, SceneEvaluationContext> inputContexts;

        SceneRenderActionArgs()
            : time(0)
            , view(0)
            , inputScenes()
            , isRenderResponseToUserInteraction(false)
            , context()
            , inputContexts()
        {
        }

        /**
         * @brief The payload of inputNb, or an empty one if that input is not connected or does
         * not produce a scene.
         **/
        ScenePayload getInputScene(int inputNb) const;

        /**
         * @brief The context inputNb was evaluated on, which a node reading that input's scene
         * borrows its stage with and adds the reach of its matches to: context unless the input
         * evaluated on a load set of its own.
         **/
        const SceneEvaluationContext& getInputContext(int inputNb) const;
    };

    // Like a deep input, a geometry input is fetched once per time getFramesNeeded() asked for.
    typedef std::map<double, GeoDetailConstPtr> GeoDetailsByTime;
    typedef std::map<int, GeoDetailsByTime> GeoInputDetailsMap;

    struct GeoRenderActionArgs {
        double time;
        ViewIdx view;
        GeoInputDetailsMap inputDetails;
        bool isSequentialRender;
        bool isRenderResponseToUserInteraction;
        bool byPassCache;

        GeoRenderActionArgs()
            : time(0)
            , view(0)
            , inputDetails()
            , isSequentialRender(false)
            , isRenderResponseToUserInteraction(false)
            , byPassCache(false)
        {
        }

        /**
         * @brief The detail fetched from inputNb at the given time, or NULL if that input is not
         * connected, does not produce geometry, or was not asked for at that time. The
         * single-argument overload asks for this render's own time.
         **/
        GeoDetailConstPtr getInputDetail(int inputNb, double atTime) const;

        GeoDetailConstPtr getInputDetail(int inputNb) const
        {
            return getInputDetail(inputNb, time);
        }
    };

protected:
    /**
     * @brief Must fill the image 'output' for the region of interest 'roi' at the given time and
     * at the given scale.
     * Pre-condition: render() has been called for all inputs so the portion of the image contained
     * in output corresponding to the roi is valid.
     * Note that this function can be called concurrently for the same output image but with different
     * rois, depending on the threading-affinity of the plug-in.
     **/
    virtual StatusEnum render(const RenderActionArgs & /*args*/) WARN_UNUSED_RETURN
    {
        return eStatusOK;
    }

    /**
     * @brief The deep counterpart of render(): must fill args.outputDeepImage over args.roi.
     * Pre-condition: renderDeepRoI() has already pulled every deep input this effect declared it
     * needs, so args.getInputDeepImage() returns data valid over this effect's input RoIs.
     *
     * The default returns eStatusReplyDefault, meaning "this effect does not render deep data";
     * renderDeepRoI() turns that into a failed render. Deep-capable nodes override it. Nodes
     * built on NativeEffectBase should implement it by delegating to renderDeepTwoPass(), which
     * is what keeps sample-count computation and sample filling as two separate parallel passes
     * over a single allocation.
     **/
    virtual StatusEnum renderDeep(const DeepRenderActionArgs& /*args*/) WARN_UNUSED_RETURN
    {
        return eStatusReplyDefault;
    }

    /**
     * @brief The scene counterpart of render(): must set *outputScene to this effect's scene,
     * typically args.getInputScene(0) with this node's layer on top (see
     * NativeEffectBase::emitSceneLayer()). Pre-condition: evaluateScene() has already evaluated
     * every scene input. Must not edit any layer an input's payload holds.
     *
     * On failure returns eStatusFailed with *errorMessage set to what the user should read. The
     * default returns eStatusReplyDefault, meaning "this effect does not produce a scene", which
     * evaluateScene() turns into a failure.
     **/
    virtual StatusEnum renderScene(const SceneRenderActionArgs& /*args*/,
                                   ScenePayload* /*outputScene*/,
                                   std::string* /*errorMessage*/) WARN_UNUSED_RETURN
    {
        return eStatusReplyDefault;
    }

    /**
     * @brief Called by the outermost evaluateScene() of a thread on every node upstream of it,
     * inputs first, before that evaluation takes its SceneWriteBarrier::ReadScope: the one point
     * of a scene evaluation where a node may edit a layer it owns in place, through
     * SceneWriteBarrier::runExclusive(). Only called while at least one effect has registered
     * through setPreparesSceneSources(). Must return eRenderRoIRetCodeAborted soon after
     * aborted() turns true. The default does nothing.
     **/
    virtual RenderRoIRetCode prepareSceneSources(const EvaluateSceneArgs& /*args*/,
                                                 std::string* /*errorMessage*/) WARN_UNUSED_RETURN
    {
        return eRenderRoIRetCodeOk;
    }

    /**
     * @brief Counts this effect among those overriding prepareSceneSources(), so evaluateScene()
     * walks the graph only while one exists. Pair every true with a false, at the latest in the
     * destructor. MT-safe.
     **/
    static void setPreparesSceneSources(bool prepares);

    /**
     * @brief The geometry counterpart of render(): must set *outputDetail to this effect's detail
     * at args.time. Pre-condition: evaluateGeometry() has already evaluated every geometry input
     * at every time getFramesNeeded() asked for. An input's detail is shared with the cache and
     * with every other consumer: change a copy through GeoDetailBuilder, never the input (see
     * NativeEffectBase::renderGeometryFromInput()).
     *
     * On failure returns eStatusFailed with *errorMessage set to what the user should read. The
     * default returns eStatusReplyDefault, meaning "this effect does not produce geometry",
     * which evaluateGeometry() turns into a failure.
     **/
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& /*args*/,
                                      GeoDetailConstPtr* /*outputDetail*/,
                                      std::string* /*errorMessage*/) WARN_UNUSED_RETURN
    {
        return eStatusReplyDefault;
    }

    /**
     * @brief The context scene input inputNb evaluates on when this node evaluates on ctx: ctx
     * itself by default. Load sets are on the paths of the node's output, so a node showing an
     * input's prims at other paths (a graft, a wrap, a reference) maps ctx's set onto the
     * input's paths, erring towards loading more, null when it cannot tell.
     *
     * Only the load set of the result counts, and whether its reach is ctx's: a node whose input
     * paths differ from its output's returns another reach (null will do), so that the input's
     * reach is mapped even where the two sets happen to include the same payloads. When the set or
     * the reach differs from ctx's, evaluateScene() gives the input an id kept for this node,
     * inputNb and ctx's id, so that a node reached both through the mapping and directly memoizes
     * each apart, and a reach of its own that mapSceneInputReach() brings back to ctx.
     **/
    virtual SceneEvaluationContext getSceneInputContext(int /*inputNb*/,
                                                        const SceneEvaluationContext& ctx,
                                                        double /*time*/,
                                                        ViewIdx /*view*/) const
    {
        return ctx;
    }

    /**
     * @brief Sets *out to the reach in, gathered on input inputNb's paths when the node evaluated
     * at time and view, as paths of this node's output; *out starts empty. Called by evaluateScene() for an input that evaluated on a load
     * set of its own, after renderScene() and with the node's own context current
     * (SceneEvaluationContext::current()), so that it may map through what renderScene() memoized
     * for that context. A path it cannot map should become a prefix above every place the input's
     * prims can land, "/" at worst. The default copies in.
     **/
    virtual void mapSceneInputReach(int /*inputNb*/,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    const std::vector<std::string>& in,
                                    std::vector<std::string>* out) const
    {
        *out = in;
    }

    virtual StatusEnum getTransform(double /*time*/,
                                    const RenderScale & /*renderScale*/,
                                    bool /*draftRender*/,
                                    ViewIdx /*view*/,
                                    EffectInstancePtr* /*inputToTransform*/,
                                    Transform::Matrix3x3* /*transform*/) WARN_UNUSED_RETURN
    {
        return eStatusReplyDefault;
    }

    /**
     * @brief The matrix an overlay drawn upstream follows through this node, in the form
     * getTransform answers. getTransform refuses wherever the matrix alone would not reproduce the
     * render, a partial mix for one, since concatenation would drop what it leaves out; an overlay
     * follows the matrix whenever the node moves the image at all. The default is getTransform.
     **/
    virtual StatusEnum getOverlayTransform(double time,
                                           const RenderScale& renderScale,
                                           bool draftRender,
                                           ViewIdx view,
                                           EffectInstancePtr* inputToTransform,
                                           Transform::Matrix3x3* transform) WARN_UNUSED_RETURN
    {
        return getTransform(time, renderScale, draftRender, view, inputToTransform, transform);
    }

    /**
     * @brief Maps an overlay point between input inputNb and the output, in canonical coordinates
     * at scale 1. On entry *out holds a seed for numeric inverses. The default maps through
     * prepareOverlayMap.
     **/
    virtual OverlayPointMap::Result mapOverlayPoint(double time,
                                                    ViewIdx view,
                                                    int inputNb,
                                                    OverlayPointMap::Direction direction,
                                                    const Point& in,
                                                    Point* out) WARN_UNUSED_RETURN;

    /**
     * @brief The map mapOverlayPoint applies at time and view, with every knob read, image fetch
     * and model built up front, so that mapping a point through it touches nothing else and is safe
     * from several threads. Null when the node has none, and then the point goes to
     * mapOverlayPoint. The default answers the draft-mode getOverlayTransform matrix, and the
     * identity for an input the matrix does not apply to or a node with no matrix, so a node
     * overriding mapOverlayPoint overrides this too.
     **/
    virtual OverlayPointMap::PreparedLegConstPtr prepareOverlayMap(double time,
                                                                   ViewIdx view,
                                                                   int inputNb) WARN_UNUSED_RETURN;

    /**
     * @brief Whether mapOverlayPoint is the identity, a matrix or a non-linear map. The default
     * answers matrix when getOverlayTransform gives one in draft mode.
     **/
    virtual OverlayPointMap::Kind overlayMapKind(double time,
                                                 ViewIdx view) WARN_UNUSED_RETURN;

public:


    StatusEnum render_public(const RenderActionArgs & args) WARN_UNUSED_RETURN;
    StatusEnum getTransform_public(double time,
                                   const RenderScale & renderScale,
                                   bool draftRender,
                                   ViewIdx view,
                                   EffectInstancePtr* inputToTransform,
                                   Transform::Matrix3x3* transform) WARN_UNUSED_RETURN;
    StatusEnum getOverlayTransform_public(double time,
                                          const RenderScale& renderScale,
                                          bool draftRender,
                                          ViewIdx view,
                                          EffectInstancePtr* inputToTransform,
                                          Transform::Matrix3x3* transform) WARN_UNUSED_RETURN;

    /**
     * @brief mapOverlayPoint, with a disabled node mapping every point to itself. The seed, when
     * given, starts numeric inverses; otherwise they start at in.
     **/
    OverlayPointMap::Result mapOverlayPoint_public(double time,
                                                   ViewIdx view,
                                                   int inputNb,
                                                   OverlayPointMap::Direction direction,
                                                   const Point& in,
                                                   Point* out,
                                                   const Point* seed = 0) WARN_UNUSED_RETURN;
    OverlayPointMap::Kind overlayMapKind_public(double time,
                                                ViewIdx view) WARN_UNUSED_RETURN;

    // prepareOverlayMap, with a disabled node mapping every point to itself.
    OverlayPointMap::PreparedLegConstPtr prepareOverlayMap_public(double time,
                                                                  ViewIdx view,
                                                                  int inputNb) WARN_UNUSED_RETURN;

    /**
     * @brief The canonical forward matrix getOverlayTransform gives at scale 1 in draft mode when
     * it applies to input inputNb. The pixel matrix is converted with the input's pixel aspect ratio
     * on the source side and the output's on the destination side.
     **/
    bool getOverlayCanonicalMatrix(double time,
                                   ViewIdx view,
                                   int inputNb,
                                   Transform::Matrix3x3* forward) WARN_UNUSED_RETURN;

    // getSceneInputContext() for a caller that maps a context through this node outside evaluateScene().
    SceneEvaluationContext getSceneInputContext_public(int inputNb,
                                                       const SceneEvaluationContext& ctx,
                                                       double time,
                                                       ViewIdx view) const
    {
        return getSceneInputContext(inputNb, ctx, time, view);
    }

    /**
     * @brief The context input inputNb evaluates on when this node evaluates on ctx, with the id
     * evaluateScene() gives it, so that a caller outside an evaluation finds what that evaluation
     * stored for the input. Its reach is ctx's when the input shares ctx's, else null.
     **/
    SceneEvaluationContext getEvaluatedSceneInputContext(int inputNb,
                                                         const SceneEvaluationContext& ctx,
                                                         double time,
                                                         ViewIdx view) const;

    /**
     * @brief Whether evaluateScene() at time and view passes a scene through instead of rendering
     * one, as isIdentity_public() tells it: *identityInputNb, *identityTime and *identityView are
     * then what it evaluates instead, on the same context. False when it cannot tell.
     **/
    bool getSceneIdentity(double time,
                          ViewIdx view,
                          double* identityTime,
                          ViewIdx* identityView,
                          int* identityInputNb) const;

    /**
     * @brief Called by the owner of a context id when it stops evaluating with it: the ids every
     * node gave its inputs for it, and those mapped from them in turn, are forgotten.
     **/
    static void retireSceneContextId(U64 id);

private:
    /**
     * @brief The id evaluateScene() gives input inputNb when it maps ctxId's context onto another
     * load set. A miss makes a new id, kept for later calls only with registerMiss.
     **/
    U64 getSceneInputContextId(U64 ctxId,
                               int inputNb,
                               bool registerMiss) const;

    // Forgets the ids this node gave its inputs, on its destruction.
    void retireSceneInputContextIds();

public:
protected:
/**
 * @brief Can be overloaded to indicates whether the effect is an identity, i.e it doesn't produce
 * any change in output.
 * @param time The time of interest
 * @param scale The scale of interest
 * @param rod The image region of definition, in canonical coordinates
 * @param view The view we 're interested in
 * @param inputTime[out] the input time to which this plugin is identity of
 * @param inputNb[out] the input number of the effect that is identity of.
 * The special value of -2 indicates that the plugin is identity of itself at another time
 **/
    virtual bool isIdentity(double /*time*/,
                            const RenderScale & /*scale*/,
                            const RectI & /*roi*/,
                            ViewIdx /*view*/,
                            double* /*inputTime*/,
                            ViewIdx* /*inputView*/,
                            int* /*inputNb*/) WARN_UNUSED_RETURN
    {
        return false;
    }

public:


    bool isIdentity_public(bool useIdentityCache, // only set to true when calling for the whole image (not for a subrect)
                           U64 hash,
                           double time,
                           const RenderScale & scale,
                           const RectI & renderWindow,
                           ViewIdx view,
                           double* inputTime,
                           ViewIdx* inputView,
                           int* inputNb) WARN_UNUSED_RETURN;

    /**
     * @brief Indicates how many simultaneous renders the plugin can deal with.
     * RenderSafetyEnum::eRenderSafetyUnsafe - indicating that only a single 'render' call can be made at any time among all instances,
     * RenderSafetyEnum::eRenderSafetyInstanceSafe - indicating that any instance can have a single 'render' call at any one time,
     * RenderSafetyEnum::eRenderSafetyFullySafe - indicating that any instance of a plugin can have multiple renders running simultaneously
     * RenderSafetyEnum::eRenderSafetyFullySafeFrame - Same as eRenderSafetyFullySafe but the plug-in also flagged  kOfxImageEffectPluginPropHostFrameThreading to true.
     **/
    virtual RenderSafetyEnum renderThreadSafety() const WARN_UNUSED_RETURN = 0;

    /*@brief The derived class should query this to abort any long process
       in the engine function.*/
    bool aborted() const WARN_UNUSED_RETURN;

    /**
     * @brief The render state aborted() decides from on this thread: the AbortableThread's, else
     * this effect's frame args, else what an InheritedAbortScope lent the thread. False when
     * none of those exists.
     **/
    bool getAbortState(bool* isRenderResponseToUserInteraction,
                       AbortableRenderInfoPtr* abortInfo,
                       EffectInstancePtr* treeRoot) const WARN_UNUSED_RETURN;

    /**
     * @brief Lends a pool thread the abort state of the render it works for, read with
     * getAbortState() on the thread running that render. A pool thread is no AbortableThread
     * and the effects it evaluates have no frame args of that render on it, so without this
     * aborted() there is false until the work returns, however long it runs. A scope opened
     * inside another that lent a different render keeps that render too: aborted() is true when
     * either has aborted.
     **/
    class InheritedAbortScope {
    public:
        InheritedAbortScope(bool isRenderResponseToUserInteraction,
                            const AbortableRenderInfoPtr& abortInfo,
                            const EffectInstancePtr& treeRoot);
        ~InheritedAbortScope();

        InheritedAbortScope(const InheritedAbortScope&) = delete;
        InheritedAbortScope& operator=(const InheritedAbortScope&) = delete;

    private:
        bool _previousUserInteraction;
        AbortableRenderInfoPtr _previousAbortInfo;
        EffectInstancePtr _previousTreeRoot;
    };

    /**
     * @brief When the render running on this thread can be aborted and a newer request has
     * replaced it (AbortableRenderInfo::isSuperseded()), aborts it and returns true. For a wait
     * the render would spend on a result that the newer request asks for itself: the render
     * then leaves its thread to that request instead of finishing for feedback.
     **/
    bool abortIfSuperseded() const WARN_UNUSED_RETURN;

    /** @brief Returns the image computed by the input 'inputNb' at the given time and scale for the given view.
     * @param dontUpscale If the image is retrieved is downscaled but the plug-in doesn't support the user of
     * downscaled images by default we upscale the image. If dontUpscale is true then we don't do this upscaling.
     *
     * @param roiPixel If non NULL will be set to the render window used to render the image, that is, either the
     * region of interest of this effect on the input effect we want to render or the optionalBounds if set, but
     * converted to pixel coordinates
     */
    ImagePtr getImage(int inputNb,
                      const double time,
                      const RenderScale& scale,
                      const ViewIdx view,
                      const RectD* optionalBounds, //!< optional region in canonical coordinates
                      const ImageLayerDesc* layer, //< if set, fetch this specific layer, otherwise use what's in the clip pref
                      const bool mapToClipPrefs,
                      const bool dontUpscale,
                      const StorageModeEnum returnStorage,
                      const ImageBitDepthEnum* textureDepth,
                      RectI* roiPixel,
                      Transform::Matrix3x3Ptr* transform = 0) WARN_UNUSED_RETURN;
    virtual bool shouldCacheOutput(bool isFrameVaryingOrAnimated, double time, ViewIdx view, int visitsCount) const;

    /**
     * @brief Whether this frame stores the effect's output in the cache. The one question renderRoI and the scheduler ask,
     * so that a planned reuse never assumes an entry that renderRoI would not store. caller is the effect pulling this one,
     * and may be null where nothing pulls it yet. Says nothing of a lookup: an entry stored earlier serves regardless.
     **/
    bool admitsOutputToCache(const RenderContextPtr& context,
                             const ParallelRenderArgs& frameArgs,
                             bool isFrameVaryingOrAnimated,
                             double time,
                             ViewIdx view,
                             const EffectInstance* caller) const;

    enum class OutputCacheCoverage {
        // Nothing can be counted on, including a region another render is working on right now.
        None,
        Partial,
        Full
    };

    // Where a probe found the entries it counted on.
    enum class OutputCacheTier {
        Memory,
        // At least one layer is a stub of a file, whose pixels are not read until renderRoI promotes it.
        Disk,
        // Every layer is held by a device tier only.
        Device
    };

    /**
     * @brief Of entries a cache lookup returned for one key, the one leaving the least of atLevel, in pixels at level,
     * still to render. An entry another render is working on loses to any other. Between entries leaving as much, a
     * device entry comes first, as it is read in place, then a RAM entry, then a disk stub, whose file is only read once
     * promoted. Null for no entries.
     **/
    static ImagePtr mostCompleteCacheEntry(const std::list<ImagePtr>& entries,
                                           unsigned int level,
                                           const RectI& atLevel,
                                           const RectD& rod,
                                           double par);

    /**
     * @brief What the cache holds of this effect's output for region, in pixels at mipmapLevel, asking what renderRoI's
     * lookup would: the same keys in the same order and the same bitmap and being-rendered state. Nothing is counted as a
     * use, so a plan can ask without changing the eviction order.
     *
     * The answer is only a forecast, since the entries found aren't held: a later renderRoI may find less and renders
     * what is then missing.
     *
     * @param rendersFullScale Whether renderRoI renders at level 0 and downscales: an entry at mipmapLevel then only
     * counts in full, as there.
     * @param probesDraft Whether renderRoI would also accept a draft entry.
     * @param acceptsPartial Whether the effect can render a part of its output.
     * @param missing Set for OutputCacheCoverage::Partial: an enclosing rectangle of what is missing, in canonical
     * coordinates.
     * @param servedBy Set, when not null, to where the entries counted on were found. A device entry is only counted at
     * the exact level, as it has no pixels to downscale from.
     **/
    OutputCacheCoverage probeOutputInCache(U64 nodeHash,
                                           bool isFrameVaryingOrAnimated,
                                           double time,
                                           ViewIdx view,
                                           unsigned int mipmapLevel,
                                           bool rendersFullScale,
                                           bool probesDraft,
                                           bool acceptsPartial,
                                           const RectI& region,
                                           const RectD& rod,
                                           double par,
                                           const std::list<ImageLayerDesc>& layers,
                                           ImageBitDepthEnum bitdepth,
                                           RectD* missing,
                                           OutputCacheTier* servedBy = nullptr);

    /**
     * @brief Whether renderRoI pulls this effect's inputs at level 0 whatever level it is asked for. The request pass,
     * renderRoI and getImage all ask the inputs at the level this returns.
     *
     * An effect that renders at full scale below 100% overrides this when its inputs must not be downscaled at all,
     * such as a stage reading camera photosites, which a downscale would mix across colour filters.
     **/
    virtual bool pullsInputsAtScaleOne() const WARN_UNUSED_RETURN;

    /**
     * @brief The key renderRoI caches this effect's output under when it renders at renderMappedMipmapLevel, before
     * layer, depth and level are bound by ImageKey::forEachServingKey.
     **/
    ImageKey outputCacheKey(U64 nodeHash,
                            bool isFrameVaryingOrAnimated,
                            double time,
                            ViewIdx view,
                            bool draft,
                            unsigned int renderMappedMipmapLevel) const;

    /**
     * @brief Can be derived to get the region that the plugin is capable of filling.
     * This is meaningful for plugins that generate images or transform images.
     * By default it returns in rod the union of all inputs RoD and eStatusReplyDefault is returned.
     * @param isProjectFormat[out] If set to true, then rod is taken to be equal to the current project format.
     * In case of failure the plugin should return eStatusFailed.
     * @returns eStatusOK, eStatusReplyDefault, or eStatusFailed. rod is set except if return value is eStatusOK or eStatusReplyDefault.
     **/
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD* rod) WARN_UNUSED_RETURN;

protected:


    virtual void calcDefaultRegionOfDefinition(U64 hash, double time, const RenderScale & scale, ViewIdx view, RectD *rod);

    /**
     * @brief If the instance rod is infinite, returns the union of all connected inputs. If there's no input this returns the
     * project format.
     * @returns true if the rod is set to the project format.
     **/
    bool ifInfiniteApplyHeuristic(U64 hash,
                                  double time,
                                  const RenderScale & scale,
                                  ViewIdx view,
                                  RectD* rod); //!< input/output

    /**
     * @brief Can be derived to indicate for each input node what is the region of interest
     * of the node at time 'time' and render scale 'scale' given a render window.
     * For example a blur plugin would specify what it needs
     * from inputs in order to do a blur taking into account the size of the blurring kernel.
     * By default, it returns renderWindow for each input.
     **/
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale & scale,
                                      const RectD & outputRoD,   //!< the RoD of the effect, in canonical coordinates
                                      const RectD & renderWindow,   //!< the region to be rendered in the output image, in Canonical Coordinates
                                      ViewIdx view,
                                      RoIMap* ret);

    /**
     * @brief Called by getRegionsOfInterest_public() on what getRegionsOfInterest() returned, so
     * a node can adjust every input's region whatever its subclasses' getRegionsOfInterest() do.
     * When transforms is set, ret is already keyed by the effects the concatenated inputs fetch
     * from, in their space, as transformInputRois() leaves it. Does nothing by default.
     **/
    virtual void adjustInputRegionsOfInterest(double /*time*/,
                                              const RenderScale& /*scale*/,
                                              ViewIdx /*view*/,
                                              const InputMatrixMap* /*transforms*/,
                                              RoIMap* /*ret*/)
    {
    }

public:
    /**
     * @brief The edge mode this node resamples its concatenated chain under at time and view,
     * when it offers its transform; none when it has no say. tryConcatenateTransforms() stops at
     * an upstream node whose mode differs from this node's, since a chain samples its source under
     * one mode.
     **/
    virtual std::optional<EdgeMode> getConcatenationEdgeMode(double /*time*/,
                                                             ViewIdx /*view*/) const WARN_UNUSED_RETURN
    {
        return std::nullopt;
    }

    /**
     * @brief Whether this kind of node can ever offer an inverse warp map, cached by the node as
     * getCanTransform() is.
     **/
    virtual bool getCanInverseWarp() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether this node offers its inverse warp to a consumer downstream at time and view,
     * decided from its knobs only, before any window is known. A node that masks or mixes its
     * output declines, since the chain skips its render. When it offers, *inputNb is the input
     * its map samples.
     **/
    virtual bool canOfferInverseWarp(double /*time*/,
                                     ViewIdx /*view*/,
                                     bool /*draftRender*/,
                                     int* /*inputNb*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief The map canOfferInverseWarp() offered, covering window, a canonical region of this
     * node's output, at scale. Null when it has none.
     **/
    virtual InverseWarpMapConstPtr getInverseWarpMap(double /*time*/,
                                                     ViewIdx /*view*/,
                                                     const RenderScale& /*scale*/,
                                                     bool /*draftRender*/,
                                                     const RectD& /*window*/) WARN_UNUSED_RETURN
    {
        return InverseWarpMapConstPtr();
    }

    /**
     * @brief What builds the map canOfferInverseWarp() offered, over the window a chain's
     * prepare() gives it, asked as the chain is put together. An empty factory declines the step
     * after all. By default it asks getInverseWarpMap() when the chain is prepared.
     **/
    virtual InverseWarpChain::MapFactory getInverseWarpMapFactory(double time,
                                                                  ViewIdx view,
                                                                  const RenderScale& scale,
                                                                  bool draftRender) WARN_UNUSED_RETURN;

    /**
     * @brief Whether this node samples inputNb through an InverseWarpChain, and so lets
     * tryConcatenateTransforms() go through upstream map providers on that input.
     **/
    virtual bool acceptsInverseWarpChain(int /*inputNb*/,
                                         double /*time*/,
                                         ViewIdx /*view*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief The InverseWarpChain::GpuStep bit of the maps getInverseWarpMap() builds.
     **/
    virtual unsigned getInverseWarpGpuStep() const WARN_UNUSED_RETURN
    {
        return InverseWarpChain::eGpuStepUnsupported;
    }

    /**
     * @brief The radius, in source pixels before the chain's stretch, of the filter this node
     * samples a chain on inputNb with; transformInputRois() grows each map's pullback by it.
     **/
    virtual double getInverseWarpChainFilterSupport(int /*inputNb*/,
                                                    double /*time*/,
                                                    ViewIdx /*view*/) const WARN_UNUSED_RETURN
    {
        return 0.;
    }

    /**
     * @brief The chain the current render concatenated on inputNb, from the thread's transform
     * redirections; null outside a render or when the input concatenated matrices only.
     **/
    InverseWarpChainConstPtr getConcatenatedWarpChain(int inputNb) const WARN_UNUSED_RETURN;

    /**
     * @brief getConcatenatedWarpChain() prepared over this node's region of interest on inputNb
     * for renderWindow, a canonical region of its output, as transformInputRois() prepares it.
     * Null when the input concatenated no map. With no such region, every map gives no source.
     * Every call of one render whose region of interest is the same, and the request pass's
     * transformInputRois() over it, share one prepared chain, whatever thread they are on.
     * A chain with an error (InverseWarpChain::hasError()) is posted as the node's
     * persistent error, which the consumer's render then fails with; a later call without one
     * withdraws it.
     **/
    InverseWarpChainConstPtr getPreparedWarpChain(int inputNb,
                                                  double time,
                                                  ViewIdx view,
                                                  const RenderScale& scale,
                                                  const RectD& renderWindow) WARN_UNUSED_RETURN;

    /**
     * @brief getPreparedWarpChain() for chain, the warpChain of inputNb's InputMatrix, which a
     * GPU render takes from its frame's request rather than the thread's redirections.
     **/
    InverseWarpChainConstPtr getPreparedWarpChain(const InverseWarpChainConstPtr& chain,
                                                  int inputNb,
                                                  double time,
                                                  ViewIdx view,
                                                  const RenderScale& scale,
                                                  const RectD& renderWindow) WARN_UNUSED_RETURN;

private:
    /**
     * @brief Posts chain's error as the node's persistent error, or, with none, withdraws the one
     * an earlier call posted.
     **/
    void postWarpChainError(const InverseWarpChainConstPtr& chain);

protected:
    /**
     * @brief Can be derived to indicate for each input node what is the frame range(s) (which can be discontinuous)
     * that this effects need in order to render the frame at the given time.
     **/
    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) WARN_UNUSED_RETURN;


    /**
     * @brief Can be derived to get the frame range wherein the plugin is capable of producing frames.
     * By default it merges the frame range of the inputs.
     * In case of failure the plugin should return eStatusFailed.
     **/
    virtual void getFrameRange(double *first, double *last);

    /**
     * @brief Returns true if the value of renderScale is supported for the given the value of supportsRS.
     **/
    static bool isSupportedRenderScale(SupportsEnum supportsRS, const RenderScale renderScale)
    {
        return (supportsRS != eSupportsNo) || (renderScale == RenderScale::identity);
    }

public:

    StatusEnum getRegionOfDefinition_public(U64 hash,
                                            double time,
                                            const RenderScale & scale,
                                            ViewIdx view,
                                            RectD* rod,
                                            bool* isProjectFormat) WARN_UNUSED_RETURN;

    /**
     * @brief Whether this effect's region of definition at identity scale is infinite as the
     * effect answers it, before getRegionOfDefinition_public() clips an infinite region to its
     * inputs and the format. A disabled effect answers for its preferred input. Not cached.
     **/
    bool isRegionOfDefinitionInfinite(double time, ViewIdx view) WARN_UNUSED_RETURN;

    StatusEnum getRegionOfDefinitionFromCache(U64 hash,
                                              double time,
                                              const RenderScale & scale,
                                              ViewIdx view,
                                              RectD* rod,
                                              bool* isProjectFormat) WARN_UNUSED_RETURN;

    bool hasComponentsNeededInCache(U64 hash, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether getRegionOfDefinition_public() answers at hash/time/scale/view without computing: the RoD, empty
     * or not, is cached, or it failed within this thread's RegionOfDefinitionFailureScope.
     **/
    bool isRegionOfDefinitionKnown(U64 hash, double time, const RenderScale& scale, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief While the outermost one on its thread is alive, a RoD query that fails is answered with that failure again
     * on this thread instead of computing again. A failure is not cached, so without this every consumer above a
     * failing node, each failing uncached in turn, would compute the whole failing chain again.
     **/
    class RegionOfDefinitionFailureScope {
    public:
        RegionOfDefinitionFailureScope();
        ~RegionOfDefinitionFailureScope();

        RegionOfDefinitionFailureScope(const RegionOfDefinitionFailureScope&) = delete;
        RegionOfDefinitionFailureScope& operator=(const RegionOfDefinitionFailureScope&) = delete;

    private:
        bool _outermost;
    };

public:
    /**
     * @brief getRegionsOfInterest(), then, when transforms and reroutesMap are set,
     * transformInputRois(), then adjustInputRegionsOfInterest().
     **/
    void getRegionsOfInterest_public(double time,
                                     const RenderScale& scale,
                                     const RectD& outputRoD,
                                     const RectD& renderWindow, //!< the region to be rendered in the output image, in Canonical Coordinates
                                     ViewIdx view,
                                     RoIMap* ret,
                                     const InputMatrixMapPtr& transforms = InputMatrixMapPtr(),
                                     std::map<int, EffectInstancePtr>* reroutesMap = nullptr);

    // bypassCache neither reads nor fills the actions cache, for a hash that is never asked for again.
    FramesNeededMap getFramesNeeded_public(U64 hash, double time, ViewIdx view, unsigned int mipmapLevel, bool bypassCache = false) WARN_UNUSED_RETURN;

    void getFrameRange_public(U64 hash, double *first, double *last, bool bypasscache = false);

    /**
     * @brief True when the project frame range can reach what this effect renders or reports from
     * its actions. Those results are cached under the node hash, which then has to include the range.
     **/
    virtual bool dependsOnProjectFrameRange() const
    {
        return false;
    }

    /**
     * @brief Render context variables this effect reads that no knob source reports. Call
     * invalidateRenderContextReads() when the answer changes.
     **/
    virtual RenderContextReadSet getExtraContextReads() const;

    /**
     * @brief The context variables every context getInputContexts() names for input inputNb sets,
     * whatever the context this effect renders under: what the input reads of them does not reach
     * this effect's output, so they are left out of its read-set. Names only; empty, the default,
     * leaves the input's reads whole. Call invalidateRenderContextReads() when the answer changes.
     **/
    virtual RenderContextReadSet getOverriddenContextVariables(int inputNb) const;

    /**
     * @brief The context input inputNb is requested under, whatever the time, when this effect
     * renders under base (null for the empty context): what keys this effect's output, and every
     * output below it, by the files that input reads under it (see restrictContextToNode()). A
     * value that varies with the time is set as a binding. With out null, only whether this effect
     * gives one for that input. Return false, the default, when it gives none, as for an effect
     * whose input contexts do depend on the time.
     **/
    virtual bool getInputContextForKey(int inputNb,
                                       const RenderContextPtr& base,
                                       RenderContextPtr* out) const;

    /**
     * @brief The contexts to request input inputNb under when this effect renders under context
     * (null for the empty context) at time/view. Return false, the default, to request it under
     * context alone. An effect returning several contexts pulls the input once per context in its
     * render action, each with getImage() under an InputContextScope; the host does not pre-render it.
     **/
    virtual bool getInputContexts(int /*inputNb*/,
                                  double /*time*/,
                                  ViewIdx /*view*/,
                                  const RenderContextPtr& /*context*/,
                                  std::vector<RenderContextPtr>* /*contexts*/) const
    {
        return false;
    }

    /**
     * @brief True when this effect's render action pulls input inputNb itself at time/view under
     * context, so the host does not pre-render it: what the request pass planned for it is then
     * rendered once by the action, not once per rectangle the action renders.
     **/
    virtual bool pullsInputInRender(int /*inputNb*/,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    const RenderContextPtr& /*context*/) const
    {
        return false;
    }

    /**
     * @brief Images rendered elsewhere that this effect outputs unchanged for layers at args'
     * time, view, mipmap level and depth, each covering roi (args.roi clipped to the region of
     * definition). Returning true, renderRoI() returns code and, when it is eRenderRoIRetCodeOk,
     * the images in outputLayers, as for an identity. False, the default, renders.
     **/
    virtual bool forwardsOutput(const RenderRoIArgs& /*args*/,
                                const std::list<ImageLayerDesc>& /*layers*/,
                                const RectI& /*roi*/,
                                std::map<ImageLayerDesc, ImagePtr>* /*outputLayers*/,
                                RenderRoIRetCode* /*code*/)
    {
        return false;
    }

    /**
     * @brief Whether getInputContexts() names contexts for input inputNb at time/view under the
     * context this effect's actions answer for on this thread, and if so the last of them: the one
     * the input's region of definition, metadata and layers are read under, through an
     * ActionContextScope, as the input renders under it.
     **/
    bool getInputActionContext(int inputNb,
                               double time,
                               ViewIdx view,
                               RenderContextPtr* context) const;

    /**
     * @brief The output of a node, possibly this effect's own, under a context the effect names.
     * comps defaults to RGBA; roi is in canonical coordinates.
     **/
    struct ContextNodeRequest {
        NodePtr node;
        RenderContextPtr context;
        double time = 0.;
        ViewIdx view;
        RectD roi;
        std::list<ImageLayerDesc> comps;
        // Planned once every consumer of this frame/view is: the request is asked again then,
        // with roi the whole region they request, rather than once per region a consumer adds.
        bool afterConsumers = false;
    };

    /**
     * @brief Nodes whose output this effect needs under a context it names when rendering roi under
     * context at time/view, besides its inputs: the request pass plans each one as a dependency of
     * this frame/view. A request for this effect's own output under the context key it renders under
     * fails the request pass.
     **/
    virtual void getContextNodeRequests(double /*time*/,
                                        ViewIdx /*view*/,
                                        const RenderContextPtr& /*context*/,
                                        const RectD& /*roi*/,
                                        std::vector<ContextNodeRequest>* /*requests*/) const
    {
    }

    /**
     * @brief Outputs a native effect asks for once part of its render is known, and what to run when they are
     * rendered. See getRenderContinuation().
     **/
    struct RenderContinuationRequest {
        NodePtr node;
        // Restricted to what node's output reads before the request is planned; null for the empty context.
        RenderContextPtr context;
        double time = 0.;
        ViewIdx view;
        // In canonical coordinates.
        RectD roi;
        // Defaults to RGBA.
        std::list<ImageLayerDesc> comps;
    };

    struct RenderContinuationArgs {
        double time = 0.;
        ViewIdx view;
        unsigned int mipmapLevel = 0;
        // The pixel region the effect is about to render.
        RectI roi;
        // The context the effect renders under, null for the empty one.
        RenderContextPtr context;
        // 0 for a render the frame planned; n for one an extension n levels deep asked for.
        int depth = 0;
    };

    struct RenderContinuation {
        std::vector<RenderContinuationRequest> requests;
        // Run once, on the thread about to render the effect, after every request is rendered and before the render
        // action; may be null. A status other than eStatusOK fails the render.
        std::function<StatusEnum()> continuation;
        // Host state the probe hands its GPU path, which reads it from GpuRenderArgs::continuationState; may be null.
        std::shared_ptr<const void> state;
    };

    /**
     * @brief The deepest extension a probe may ask for: a probe at this depth that names requests fails its frame.
     **/
    static constexpr int kMaxRenderContinuationDepth = 8;

    /**
     * @brief The probe of a render continuation, called before the effect renders args.roi with its planned inputs
     * rendered: returns true and fills continuation to have more outputs rendered first. Under the task-graph
     * scheduler the requests are planned by an incremental request pass, rendered as tasks in parallel under the
     * frame's budget, and continuation runs on the thread that then renders the effect, where it and the render
     * read the requested outputs with pullRenderContinuationRequest() as store hits. A request for an output the
     * frame already holds over the region is served from it without a task. On a frame
     * the task graph does not take, and for an effect pulled unplanned, the requests are rendered one after the
     * other on the probing thread, then continuation runs inline.
     *
     * Called on a render thread with the effect's frame args installed, possibly on several threads at once for
     * different regions, times or contexts. The probe must not keep the images it reads past its return; whatever
     * continuation captures lives until it has run or the render is dropped. An aborted frame drops its extension
     * and never runs continuation. A request naming an extension deeper than kMaxRenderContinuationDepth fails the
     * frame with a message on the effect. Public to native effects only: neither OpenFX nor Python reach it.
     **/
    virtual bool getRenderContinuation(const RenderContinuationArgs& /*args*/,
                                       RenderContinuation* /*continuation*/)
    {
        return false;
    }

    /**
     * @brief Whether getRenderContinuation() may return true for some frame. GPU placement keeps such an effect on the
     * CPU unless supportsRenderContinuationOnGpu() says otherwise, since the answer depends on pixels placement cannot
     * read.
     *
     * This, supportsRenderContinuationOnGpu() and renderContinuationReadsInput() take no time: placement and the
     * scheduler ask them for a task at any time and view, so they follow the graph (which inputs are connected) and
     * never parameter values. A probe whose parameters at its time need nothing from it still runs, and says so in what
     * it returns.
     **/
    virtual bool offersRenderContinuation() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether the effect's GPU path renders after its render continuation: GPU placement then puts it in a region
     * holding none of the tasks its probe reads (renderContinuationReadsInput()), the scheduler probes it on the CPU
     * before the region runs, and renderGpu() reads the outputs the probe requested from
     * GpuRenderArgs::continuationInputs and the probe's RenderContinuation::state from
     * GpuRenderArgs::continuationState. The probe still reads its inputs on the CPU, so an input rendered on the GPU is
     * downloaded for it.
     **/
    virtual bool supportsRenderContinuationOnGpu() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether the probe of getRenderContinuation() reads input inputNb. GPU placement keeps the task feeding an
     * input the probe reads out of the effect's region, and may fuse the others into it; a probe that pulls an input
     * it declares unread fails its frame when that input renders in its region. An input the GPU path does not need
     * either should also be unread by NativeEffectBase::readsGpuInput(), so that the region does not upload it.
     **/
    virtual bool renderContinuationReadsInput(int /*inputNb*/) const WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief Pulls the output request names from the render the calling thread runs for this effect: a store hit
     * when the frame or an extension holds it, otherwise rendered on this thread. For the probe and continuation
     * of getRenderContinuation(), and the render action after them.
     **/
    RenderRoIRetCode pullRenderContinuationRequest(const RenderContinuationRequest& request,
                                                   unsigned int mipmapLevel,
                                                   std::map<ImageLayerDesc, ImagePtr>* planes);

    /**
     * @brief Marks, for its lifetime, the render of node at time/view under contextKey the calling thread runs as one whose render
     * continuation the scheduler already ran, so that renderRoI() does not probe it again, and the renders it pulls
     * as belonging to an extension depth levels deep. state is the RenderContinuation::state the probe returned, which
     * the render reads with renderContinuationState().
     **/
    class RenderContinuationHandledScope {
    public:
        RenderContinuationHandledScope(const Node* node,
                                       double time,
                                       ViewIdx view,
                                       U64 contextKey,
                                       int depth,
                                       std::shared_ptr<const void> state = std::shared_ptr<const void>());
        ~RenderContinuationHandledScope();

        RenderContinuationHandledScope(const RenderContinuationHandledScope&) = delete;
        RenderContinuationHandledScope& operator=(const RenderContinuationHandledScope&) = delete;

        static bool isHandled(const Node* node,
                              double time,
                              ViewIdx view,
                              U64 contextKey);

        // The depth the calling thread's renders run at.
        static int currentDepth();

    private:
        const Node* _previousNode;
        double _previousTime;
        ViewIdx _previousView;
        U64 _previousContextKey;
        int _previousDepth;
        std::shared_ptr<const void> _previousState;
    };

    /**
     * @brief The RenderContinuation::state the probe returned for the render of this effect at time/view the calling
     * thread runs, so that its CPU render uses what the probe read rather than reading it again; null when the probe
     * returned none or did not run.
     **/
    std::shared_ptr<const void> renderContinuationState(double time,
                                                        ViewIdx view) const WARN_UNUSED_RETURN;

    struct RenderContinuationGuardedOutput {
        const Node* node = 0;
        double time = 0.;
        ViewIdx view;
        U64 contextKey = 0;
    };

    /**
     * @brief Refuses, for its lifetime, every pull on the calling thread of one of outputs, which a region renders only
     * after the probe running under the scope: the pull fails without rendering, and refusedNode() names the first
     * node refused. Threads the probe starts are not covered.
     **/
    class RenderContinuationProbeGuardScope {
    public:
        explicit RenderContinuationProbeGuardScope(std::vector<RenderContinuationGuardedOutput> outputs);
        ~RenderContinuationProbeGuardScope();

        RenderContinuationProbeGuardScope(const RenderContinuationProbeGuardScope&) = delete;
        RenderContinuationProbeGuardScope& operator=(const RenderContinuationProbeGuardScope&) = delete;

        const Node* refusedNode() const WARN_UNUSED_RETURN
        {
            return _refused;
        }

        // Whether a guard on the calling thread refuses the output, which it then records as refused.
        static bool refuses(const Node* node,
                            double time,
                            ViewIdx view,
                            U64 contextKey);

    private:
        std::vector<RenderContinuationGuardedOutput> _outputs;
        const Node* _refused;
        RenderContinuationProbeGuardScope* _previous;
    };

    /**
     * @brief Whether renderRoI() runs the render continuation of this effect at time/view on the calling thread: the
     * effect offers one and the scheduler did not already run it.
     **/
    bool probesRenderContinuationInline(double time,
                                        ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Holds, for its lifetime, every output consumer pulls on the calling thread through the frame store or a
     * render, from the pre-render of its planned inputs through its probe, continuation and render, so that a later
     * pullRenderContinuationRequest() of the same output reads the same image, as the task graph reads one stored
     * image. A null consumer holds nothing, and keeps a consumer that an enclosing scope names from holding the pulls
     * of the inputs it renders.
     **/
    class RenderContinuationHoldScope {
    public:
        explicit RenderContinuationHoldScope(const EffectInstance* consumer);
        ~RenderContinuationHoldScope();

        RenderContinuationHoldScope(const RenderContinuationHoldScope&) = delete;
        RenderContinuationHoldScope& operator=(const RenderContinuationHoldScope&) = delete;

    private:
        std::size_t _heldBegin;
        const Node* _previousConsumer;
    };

    /**
     * @brief Runs the render continuation of this effect at time/view over roi on the calling thread: the probe, each
     * request pulled in turn, then the continuation. For when probesRenderContinuationInline(), under a
     * RenderContinuationHoldScope naming this effect. state receives the probe's RenderContinuation::state.
     **/
    RenderRoIRetCode runRenderContinuationInline(double time,
                                                 ViewIdx view,
                                                 unsigned int mipmapLevel,
                                                 const RectI& roi,
                                                 std::shared_ptr<const void>* state);

    /**
     * @brief Sets the error a probe asking for an extension deeper than kMaxRenderContinuationDepth leaves on this
     * effect.
     **/
    void failRenderContinuationTooDeep();

    /**
     * @brief Sets the error a probe that pulled nodeName, which its region renders after the probe, leaves on this
     * effect: an input the probe declares unread when directInput, a node further upstream otherwise.
     **/
    void failRenderContinuationUndeclaredRead(const std::string& nodeName,
                                              bool directInput);

    /**
     * @brief Override to initialize the overlay interact. It is called only on the
     * live instance.
     **/
    virtual void initializeOverlayInteract()
    {
    }

    void setCurrentViewportForOverlays_public(OverlaySupport* viewport);
    OverlaySupport* getCurrentViewportForOverlays() const;

    /**
     * @brief True while the viewer draws this effect's overlay without sending it pen, key or focus
     * events, because another node owns the viewer tool slot. The overlay should then leave out
     * feedback for the tool in use, such as a brush cursor.
     **/
    void setDrawingPassiveOverlay(bool passive);
    bool isDrawingPassiveOverlay() const;

protected:

    virtual void setCurrentViewportForOverlays(OverlaySupport* /*viewport*/)
    {
    }

public:


    /**
     * @brief Overload this and return true if your operator should display a preview image by default.
     **/
    virtual bool makePreviewByDefault() const WARN_UNUSED_RETURN
    {
        return isReader();
    }

    /**
     * @brief Called on generator effects upon creation if they have an image input file field.
     **/
    void openImageFileKnob();


    /**
     * @brief Used to bracket a series of call to onKnobValueChanged(...) in case many complex changes are done
     * at once. If not called, onKnobValueChanged() will call automatically bracket its call be a begin/end
     * but this can lead to worse performance. You can overload this to make all changes to params at once.
     **/
    virtual void beginKnobsValuesChanged(ValueChangedReasonEnum /*reason*/) OVERRIDE
    {
    }

    /**
     * @brief Used to bracket a series of call to onKnobValueChanged(...) in case many complex changes are done
     * at once. If not called, onKnobValueChanged() will call automatically bracket its call be a begin/end
     * but this can lead to worse performance. You can overload this to make all changes to params at once.
     **/
    virtual void endKnobsValuesChanged(ValueChangedReasonEnum /*reason*/) OVERRIDE
    {
    }

    /**
     * @brief Can be overloaded to clear any cache the plugin might be
     * handling on his side.
     **/
    virtual void purgeCaches()
    {
    };

    /**
     * @brief Clear All Caches: drops what the node decoded, but the files it reads stay pinned as
     * they were loaded or reloaded, so a file changed on disk since fails until Reload.
     **/
    virtual void purgeCachesKeepingFileStamps()
    {
        purgeCaches();
    }

    /**
     * @brief Called after files were reloaded and their stamps dropped, for an effect none of whose
     * file knobs names them: one reading any of paths through another file re-keys on their new
     * stamps, drops what it read from them, and returns true; the caller then marks its hash.
     * Main thread only.
     **/
    virtual bool refreshFileDependencies(const std::vector<std::string>& /*paths*/)
    {
        return false;
    }

    /**
     * @brief Called after files one of the effect's file knobs names were reloaded and their stamps
     * dropped, once its caches are purged: one that lists the files, such as their frame range,
     * lists them again. Main thread only.
     **/
    virtual void onFilesReloaded()
    {
    }
    virtual void clearLastRenderedImage();

    /**
     * @brief Stops threads the effect runs on its own, outside renders: asks them to stop and,
     * blocking, waits for them. Called when the node is deactivated or its processing quits.
     **/
    virtual void quitBackgroundWork(bool /*blocking*/) { }

    void clearActionsCache();

    /**
     * @brief Whether the actions cache holds a frame range under hash. For tests.
     **/
    bool hasCachedFrameRange(U64 hash) const;

    /**
     * @brief Whether the actions cache holds a region of definition under hash. For tests.
     **/
    bool hasCachedRoD(U64 hash, double time, ViewIdx view, unsigned int mipmapLevel) const;

    /**
     * @brief Use this function to post a transient message to the user. It will be displayed using
     * a dialog. The message can be of 4 types...
     * INFORMATION_MESSAGE : you just want to inform the user about something.
     * eMessageTypeWarning : you want to inform the user that something important happened.
     * eMessageTypeError : you want to inform the user an error occurred.
     * eMessageTypeQuestion : you want to ask the user about something.
     * The function will return true always except for a message of type eMessageTypeQuestion, in which
     * case the function may return false if the user pressed the 'No' button.
     * @param content The message you want to pass.
     **/
    bool message(MessageTypeEnum type, const std::string & content) const;

    /**
     * @brief Use this function to post a persistent message to the user. It will be displayed on the
     * node's graphical interface and on any connected viewer. The message can be of 3 types...
     * INFORMATION_MESSAGE : you just want to inform the user about something.
     * eMessageTypeWarning : you want to inform the user that something important happened.
     * eMessageTypeError : you want to inform the user an error occurred.
     * @param content The message you want to pass.
     * @return False when the message was not posted: while the identity rule asks its metadata
     * question, or once the node is gone.
     **/
    bool setPersistentMessage(MessageTypeEnum type, const std::string& content);

    /**
     * @brief Test if a persistent message is set.
     **/
    bool hasPersistentMessage();

    /**
     * @brief Clears any message posted previously by setPersistentMessage.
     **/
    void clearPersistentMessage(bool recurse);

    /**
     * @brief Does this effect supports tiling ?
     * http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxImageEffectPropSupportsTiles
     * If a clip or plugin does not support tiled images, then the host should supply
     * full RoD images to the effect whenever it fetches one.
     **/
    virtual bool supportsTiles() const
    {
        return false;
    }

    /**
     * @brief Does this effect supports multiresolution ?
     * http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxImageEffectPropSupportsMultiResolution
     * Multiple resolution images mean...
     * input and output images can be of any size
     * input and output images can be offset from the origin
     **/
    virtual bool supportsMultiResolution() const
    {
        return true;
    }

    /**
     * @brief Does this effect supports rendering at a different scale than 1 ?
     * There is no OFX property for this purpose. The only solution found for OFX is that if a render
     * or isIdentity with renderscale != 1 fails, the host retries with renderscale = 1 (and upscaled images).
     * If the renderScale support was not set, this throws an exception.
     **/
    bool supportsRenderScale() const;

    SupportsEnum supportsRenderScaleMaybe() const;

    /// should be set during effect initialization, but may also be set by the first getRegionOfDefinition with scale != 1 that succeeds
    void setSupportsRenderScaleMaybe(EffectInstance::SupportsEnum s) const;

    virtual bool supportsRenderQuality() const { return false; }

    /**
     * @brief Whether each output pixel depends only on the input pixels at the same place. Drafting such a node
     * gains little, since it costs about as much per pixel at any level, so editing it never drafts. False unless
     * the node declares it: an OFX plug-in cannot.
     **/
    virtual bool isPointOp() const { return false; }

    /**
     * @brief Does this effect can support multiple clips PAR ?
     * http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxImageEffectPropSupportsMultipleClipPARs
     * If a plugin does not accept clips of differing PARs, then the host must resample all images fed to that effect to agree with the output's PAR.
     * If a plugin does accept clips of differing PARs, it will need to specify the output clip's PAR in the kOfxImageEffectActionGetClipPreferences action.
     **/
    virtual bool supportsMultipleClipPARs() const
    {
        return false;
    }

    virtual bool supportsMultipleClipDepths() const
    {
        return false;
    }

    virtual bool supportsMultipleClipFPSs() const
    {
        return false;
    }

    virtual bool doesTemporalClipAccess() const
    {
        return false;
    }

    virtual PluginOpenGLRenderSupport supportsOpenGLRender() const
    {
        return ePluginOpenGLRenderSupportNone;
    }

    /**
     * @brief If this effect is a writer then the file path corresponding to the output images path will be fed
     * with the content of pattern.
     **/
    void setOutputFilesForWriter(const std::string & pattern);

    /**
     * @brief Constructs a new memory holder, with nBytes allocated. If the allocation failed, bad_alloc is thrown
     **/
    PluginMemoryPtr newMemoryInstance(size_t nBytes) WARN_UNUSED_RETURN;

    /// used to count the memory used by a plugin
    /// Don't call these, they're called by PluginMemory automatically
    void registerPluginMemory(size_t nBytes);
    void unregisterPluginMemory(size_t nBytes);

    void addPluginMemoryPointer(const PluginMemoryPtr& mem);
    void removePluginMemoryPointer(const PluginMemory* mem);

    void clearPluginMemoryChunks();

    /**
     * @brief Called right away when the user first opens the settings panel of the node.
     * This is called after each params had its default value set.
     **/
    virtual void beginEditKnobs()
    {
    }

    /**
     * @brief Called on the main thread when the node's settings panel is shown or hidden, closed,
     * minimized or the node deleted, with Node::isSettingsPanelVisible()'s new answer. It may
     * repeat the last one.
     **/
    virtual void onSettingsPanelVisibilityChanged(bool /*visible*/)
    {
    }

    /**
     * @brief Called everytimes an input connection is changed
     **/
    virtual void onInputChanged(int inputNo);

    /**
     * @brief Called every time an input connection is changed, including while a project or node
     * tree is loading, when onInputChanged() is not called.
     **/
    virtual void onInputConnectionChanged(int /*inputNo*/) { }

    /**
     * @brief Called when deleting the node named sourceName left input inputNo empty. Disconnecting
     * the input, and deleting a node whose input takes its place, do not call it.
     **/
    virtual void onInputSourceDeleted(int /*inputNo*/,
                                      const std::string& /*sourceName*/)
    {
    }

    /**
     * @brief If the plug-in calls timelineGoTo and we're during a render/instance changed action,
     * then all the knobs will retrieve the current time as being the one in the last render args thread-storage.
     * This function is here to update the last render args thread storage.
     **/
    void updateThreadLocalRenderTime(double time);

    bool isDuringPaintStrokeCreationThreadLocal() const;

    struct LayerToRender {
        //Points to the fullscale image if render scale is not supported by the plug-in, or downscaleImage otherwise
        ImagePtr fullscaleImage;

        //Points to the image to be rendered
        ImagePtr downscaleImage;

        //Points to the image that the plug-in can render (either fullScale or downscale)
        ImagePtr renderMappedImage;

        //Points to a temporary image that the plug-in will render
        ImagePtr tmpImage;

        /*
           In the event where the fullScaleImage is in the cache but we must resize it to render a portion unallocated yet and
           if the render is issues directly from getImage() we swap image in cache instead of taking the write lock of fullScaleImage
         */
        void* originalCachedImage;

        /**
         * This is set to true if this layer is allocated with allocateImageLayerAndSetInThreadLocalStorage()
         **/
        bool isAllocatedOnTheFly;

        // The cached image a render completes. The render writes into a private fullscaleImage instead, so the
        // entry only ever shows finished pixels: they are pasted into it once the render has succeeded.
        ImagePtr cacheEntry;

        // fullscaleImage was made for the cache but is not in it yet: it goes in once the render has succeeded.
        bool publishOnSuccess;

        LayerToRender()
            : fullscaleImage()
            , downscaleImage()
            , renderMappedImage()
            , tmpImage()
            , originalCachedImage(0)
            , isAllocatedOnTheFly(false)
            , cacheEntry()
            , publishOnSuccess(false)
        {
        }
    };

    struct RectToRender
    {
        EffectInstancePtr identityInput;
        RectI rect;
        RoIMap inputRois;
        EffectInstance::InputImagesMap imgs;
        double identityTime;
        bool isIdentity;
        ViewIdx identityView;
        // The context identityInput is pulled under when a node on the walk to it requests its
        // input under a context of its own; identityContextSet is false when none does.
        RenderContextPtr identityContext;
        bool identityContextSet = false;
    };

    // A plane a plug-in allocated on the fly during one renderRoI(): every render thread and tile pastes its window
    // into the one private image, which is cached only once the whole render has succeeded.
    struct OnTheFlyPlane {
        ImagePtr image;
        std::list<RectI> renderedRects;
    };

    struct OnTheFlyCachedPlanes {
        std::mutex lock;
        std::map<ImageLayerDesc, OnTheFlyPlane> planes;
    };

    typedef std::shared_ptr<OnTheFlyCachedPlanes> OnTheFlyCachedPlanesPtr;

    struct ImageLayersToRender {
        std::list<RectToRender> rectsToRender;
        std::map<ImageLayerDesc, LayerToRender> layers;
        ProcessChannelsPerPlaneMap processChannelsPerPlane;
        bool useOpenGL;
        EffectInstance::OpenGLContextEffectDataPtr glContextData;
        OnTheFlyCachedPlanesPtr onTheFlyPlanes;

        ImageLayersToRender()
            : rectsToRender()
            , layers()
            , processChannelsPerPlane()
            , useOpenGL(false)
            , glContextData()
            , onTheFlyPlanes(std::make_shared<OnTheFlyCachedPlanes>())
        {
        }
    };

    typedef std::shared_ptr<ImageLayersToRender> ImageLayersToRenderPtr;

    /**
     * @brief If the caller thread is currently rendering an image, it will return a pointer to it
     * otherwise it will return NULL.
     * This function also returns the current renderWindow that is being rendered on that image
     * To be called exclusively on a render thread.
     *
     * WARNING: This call isexpensive and this function should not be called many times.
     **/
    bool getThreadLocalRenderedLayers(std::map<ImageLayerDesc, EffectInstance::LayerToRender>* layers,
                                      ImageLayerDesc* layerBeingRendered,
                                      RectI* renderWindow) const;

    bool getThreadLocalNeededComponents(ComponentsNeededMapPtr* neededComps) const;

    /**
     * @brief The plane the on-going render action of a non-multiplanar effect is writing,
     * or an empty descriptor when the effect renders all its planes at once. Returns false
     * outside a render action.
     **/
    bool getThreadLocalOutputLayerBeingRendered(ImageLayerDesc* layer) const;

    /**
     * @brief The source image the host unpremultiplied for this render action, so the result the
     * plug-in renders from it can be multiplied back by the same channel. See
     * Node::createUnPremultSelector().
     **/
    void setThreadLocalUnPremultDivisor(const ImagePtr& image, const ImageLayerDesc& layer, int channelIndex);

    bool getThreadLocalUnPremultDivisor(ImagePtr* image, ImageLayerDesc* layer, int* channelIndex) const;

    /**
     * @brief Called when the associated node's hash has changed, on the thread that recomputed
     * it, after the hashes of its inputs and with no node lock held.
     **/
    virtual void onNodeHashChanged(U64 hash);

    /**
     * @brief Called for an edit of this node or of any node upstream of it made while that node
     * renders (Node::abortCooksStaleAfterEditDownstream()). Such an edit is queued until the
     * renders reading the edited node end, so it moves no hash while they run and
     * onNodeHashChanged() does not hear of it. An effect whose own cooks outlast edits aborts the
     * ones the edit leaves stale. Called on the editing thread, possibly while cooks run. MT-safe.
     **/
    virtual void abortCooksStaleAfterEdit() { }

    /**
     * @brief Drops every output metadata result this effect cached, its inputs' included, with no
     * other effect touched. Called when metadata upstream changed under an unchanged hash, which
     * the caches are otherwise keyed on. Takes no lock but the caches' own; callable from any thread.
     **/
    virtual void dropCachedOutputMetadata()
    {
    }

    virtual void initializeData()
    {
    }

#ifdef DEBUG
    void checkCanSetValueAndWarn() const;
#endif

protected:


#ifdef DEBUG

    /*
       Debug helper to track plug-in that do setValue calls that are forbidden

       http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#SettingParams
       Officially, setValue calls are allowed during the following actions:

       The Create Instance Action
       The The Begin Instance Changed Action
       The The Instance Changed Action
       The The End Instance Changed Action
       The The Sync Private Data Action


     */

    void setCanSetValue(bool can);

    void invalidateCanSetValueFlag();


    bool isDuringActionThatCanSetValue() const;

    class CanSetSetValueFlag_RAII
    {
        EffectInstance* effect;

public:

        CanSetSetValueFlag_RAII(EffectInstance* effect,
                                bool canSetValue)
            : effect(effect)
        {
            effect->setCanSetValue(canSetValue);
        }

        ~CanSetSetValueFlag_RAII()
        {
            effect->invalidateCanSetValueFlag();
        }
    };

    bool checkCanSetValue() const
    {
        return isDuringActionThatCanSetValue();
    }

#define SET_CAN_SET_VALUE(canSetValue) EffectInstance::CanSetSetValueFlag_RAII canSetValueSetter(this, canSetValue)
#else
#define SET_CAN_SET_VALUE(canSetValue) ( (void)0 )
#endif // DEBUG

    /**
     * @brief Called whenever a param changes. It calls the virtual
     * portion paramChangedByUser(...) and brackets the call by a begin/end if it was
     * not done already.
     **/
    virtual bool knobChanged(KnobI* /*k*/,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
    {
        return false;
    }

    virtual StatusEnum beginSequenceRender(double /*first*/,
                                           double /*last*/,
                                           double /*step*/,
                                           bool /*interactive*/,
                                           const RenderScale & /*scale*/,
                                           bool /*isSequentialRender*/,
                                           bool /*isRenderResponseToUserInteraction*/,
                                           bool /*draftMode*/,
                                           ViewIdx /*view*/,
                                           bool /*isOpenGLRender*/,
                                           const EffectInstance::OpenGLContextEffectDataPtr& /*glContextData*/)
    {
        return eStatusOK;
    }

    virtual StatusEnum endSequenceRender(double /*first*/,
                                         double /*last*/,
                                         double /*step*/,
                                         bool /*interactive*/,
                                         const RenderScale & /*scale*/,
                                         bool /*isSequentialRender*/,
                                         bool /*isRenderResponseToUserInteraction*/,
                                         bool /*draftMode*/,
                                         ViewIdx /*view*/,
                                         bool /*isOpenGLRender*/,
                                         const EffectInstance::OpenGLContextEffectDataPtr& /*glContextData*/)
    {
        return eStatusOK;
    }

public:

    /**
     * @brief Push a new undo command to the undo/redo stack associated to this node.
     * The stack takes ownership of the shared pointer, so you should not hold a strong reference to the passed pointer.
     * If no undo/redo stack is present, the command will just be redone once then destroyed.
     **/
    void pushUndoCommand(const UndoCommandPtr& command);

    // Same as the version above, do NOT dereference command after this call as it will be destroyed already, usually this call is
    // made as such: pushUndoCommand(new MyCommand(...))
    void pushUndoCommand(UndoCommand* command);

    /**
     * @brief Set the cursor to be one of the default cursor.
     * @returns True if it successfully set the cursor, false otherwise.
     * Note: this can only be called during an overlay interact action.
     **/
    bool setCurrentCursor(CursorEnum defaultCursor);
    bool setCurrentCursor(const QString& customCursorFilePath);

    ///Doesn't do anything, instead we overridden onKnobValueChanged_public
    virtual bool onKnobValueChanged(KnobI* k,
                                    ValueChangedReasonEnum reason,
                                    double time,
                                    ViewSpec view,
                                    bool originatedFromMainThread) OVERRIDE FINAL;
    StatusEnum beginSequenceRender_public(double first, double last,
                                          double step, bool interactive, const RenderScale & scale,
                                          bool isSequentialRender, bool isRenderResponseToUserInteraction,
                                          bool draftMode,
                                          ViewIdx view,
                                          bool isOpenGLRender,
                                          const EffectInstance::OpenGLContextEffectDataPtr& glContextData);
    StatusEnum endSequenceRender_public(double first, double last,
                                        double step, bool interactive, const RenderScale & scale,
                                        bool isSequentialRender, bool isRenderResponseToUserInteraction,
                                        bool draftMode,
                                        ViewIdx view,
                                        bool isOpenGLRender,
                                        const EffectInstance::OpenGLContextEffectDataPtr& glContextData);

    virtual bool canHandleRenderScaleForOverlays() const { return true; }


    void drawOverlay_public(double time, const RenderScale & renderScale, ViewIdx view);

    bool onOverlayPenDown_public(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp, PenType pen) WARN_UNUSED_RETURN;

    /**
     * @brief Whether this effect's overlay wants an Alt+left press at pos, which the viewer
     * otherwise keeps for panning. When true the press is sent through onOverlayPenDown_public.
     **/
    virtual bool onOverlayClaimsAltPenDown(double /*time*/,
                                           const QPointF& /*pos*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether a press at pos lands on something this overlay draws and its current tool
     * would pick (a point, a tangent handle, a shape) without making anything new. An overlay drawn
     * while another node holds its viewer slot is offered a press that slot's holder declined only
     * where this is true: a drawing tool would otherwise take every press on empty space.
     **/
    virtual bool onOverlayPressPicksDrawnItem(double /*time*/,
                                              const QPointF& /*pos*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief The keyboard modifiers held at a pen press in the viewer. An overlay that tracks
     * modifiers from key events matches its state to these, since a key release can be lost.
     **/
    virtual void onOverlayPenDownModifiers(KeyboardModifiers /*modifiers*/)
    {
    }

    bool onOverlayPenMotion_public(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp) WARN_UNUSED_RETURN;

    bool onOverlayPenDoubleClicked_public(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos) WARN_UNUSED_RETURN;

    bool onOverlayPenUp_public(double time, const RenderScale & renderScale, ViewIdx view, const QPointF & viewportPos, const QPointF & pos, double pressure, double timestamp) WARN_UNUSED_RETURN;

    bool onOverlayWheel_public(double time, const RenderScale& renderScale, ViewIdx view, const QPointF& viewportPos, const QPointF& pos, double delta, KeyboardModifiers modifiers) WARN_UNUSED_RETURN;

    bool onOverlayKeyDown_public(double time, const RenderScale & renderScale, ViewIdx view, Key key, KeyboardModifiers modifiers) WARN_UNUSED_RETURN;

    bool onOverlayKeyUp_public(double time, const RenderScale & renderScale, ViewIdx view, Key key, KeyboardModifiers modifiers) WARN_UNUSED_RETURN;

    bool onOverlayKeyRepeat_public(double time, const RenderScale & renderScale, ViewIdx view, Key key, KeyboardModifiers modifiers) WARN_UNUSED_RETURN;

    bool onOverlayFocusGained_public(double time, const RenderScale & renderScale, ViewIdx view) WARN_UNUSED_RETURN;

    bool onOverlayFocusLost_public(double time, const RenderScale & renderScale, ViewIdx view) WARN_UNUSED_RETURN;

    /**
     * @brief Returns the overlay draw list, rebuilding it with buildOverlay() unless the node caches
     * its list (isOverlayDrawListCached()) and the content version, time, view, render scale,
     * viewer, passive state, zoom bucket and appendOverlayDrawListSignature() are those of the last
     * build. The list is kept for the pen's handle hit-tests
     * until the next rebuild. Main thread only.
     **/
    const OverlayDrawList& buildOverlay_public(double time, const RenderScale& renderScale, ViewIdx view);

    const OverlayDrawList& getOverlayDrawList() const;

    /**
     * @brief Rebuilds and returns the hover list, drawn over the main list and never cached, with
     * buildOverlayHover(). Main thread only.
     **/
    const OverlayDrawList& buildOverlayHover_public(double time, const RenderScale& renderScale, ViewIdx view);

    /**
     * @brief Marks the cached overlay draw list out of date. Knob changes do this on their own;
     * nodes call it when anything else they draw changes (selection, hover, tool, drag state).
     * Any thread.
     **/
    void invalidateOverlayDrawList();

    unsigned long long getOverlayContentVersion() const;

    /**
     * @brief How many times buildOverlay() has been called, for tests.
     **/
    unsigned long long getOverlayBuildCount() const;

    /**
     * @brief The zoom bucket of a pixel scale: lists cached in one bucket are reused for zooms that
     * differ by less than an eighth of an octave.
     **/
    static int overlayZoomBucket(double pixelScale);

    /**
     * @brief The hovered and pressed handles and the node's overlay colour, as the viewer draws
     * the list with them.
     **/
    OverlayDrawState getOverlayDrawState() const;

    /**
     * @brief True when the viewer should show this node's overlay images: its view knob is on and
     * its panel is open.
     **/
    bool isOverlayImageRequested() const;

    /**
     * @brief True while the render running on this thread is the node's overlay image pass, the
     * only render in which addOverlayImageTile() does anything; a pass that reads planes is no
     * render, so this stays false during it until addOverlayImagesFromPlanes(). Whatever the answer,
     * the render must write the same pixels to its output: the pass can fill the cache.
     **/
    bool isOverlayImageRender() const;

    /**
     * @brief True while the render running on this thread is an overlay image pass that
     * refreshOverlayImages() has overtaken: nothing it adds will be published.
     **/
    bool isOverlayImagePassSuperseded() const;

    /**
     * @brief Publishes values, a byte of coverage per pixel of bounds (see
     * overlayImageCoverageByte()) and row by row from y1, as part of the named overlay plane. bounds
     * is in pixels at mipmapLevel. Render threads may call it concurrently. The tint of the first
     * tile added to a plane is the plane's.
     **/
    void addOverlayImageTile(const std::string& plane,
                             const OverlayColor& tint,
                             const RectI& bounds,
                             unsigned int mipmapLevel,
                             std::vector<unsigned char>&& values);

    /**
     * @brief True if a pass is needed for the viewer to have what request asks for.
     **/
    bool overlayImagesStale(const OverlayImageRequest& request) const;

    /**
     * @brief Runs the node's render action over the part of request.visibleCanonical in its region
     * of definition, or requests the planes overlayImageSourcePlanes() names over it and hands them
     * to addOverlayImagesFromPlanes(), and publishes the tiles added, all at once, on success. A
     * failed pass publishes an empty frame, so that the node's last mask does not pass for this state and the failure is not
     * retried until the state changes. An aborted pass publishes nothing, nor does one that
     * refreshOverlayImages() overtook while it ran: it may have rendered the view before. Returns
     * whether the pass published what it rendered. Must not be called under another render's frame
     * args.
     **/
    bool renderOverlayImages(const OverlayImageRequest& request, const AbortableRenderInfoPtr& abortInfo);

    /**
     * @brief What the viewer should draw for this node at time and view: null when no overlay image
     * is requested or the last pass is not of this state of the node, time and view.
     **/
    OverlayImageFrameConstPtr getOverlayImages(double time, ViewIdx view) const;

    /**
     * @brief Brings the viewers up to date after the view knob or the panel changed: neither moves
     * the node's hash, so nothing else would. Main thread only.
     **/
    void refreshOverlayImages();

    /**
     * @brief Ends the undo step a Viewer gesture opened when its press was taken, if one is open.
     * Every Viewer release calls it, so a release that does not reach the owner of the step, or
     * reaches no overlay at all, still ends it. Main thread only.
     **/
    static void closeOverlayEditStep();

    /**
     * @brief closeOverlayEditStep() when the open step belongs to this effect, for instance when
     * its settings panel closes mid-gesture. Main thread only.
     **/
    void closeOverlayEditStepIfOwner() const;

    void setInteractColourPicker_public(const OfxRGBAColourD& color, bool setColor, bool hasColor);

    virtual bool isDoingInteractAction() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onInteractViewportSelectionCleared() {}

    virtual void onInteractViewportSelectionUpdated(const ViewportSelection& /*selection*/,
                                                    bool /*onRelease*/) { }

    void setDoingInteractAction(bool doing);

    /* @brief Overlay support:
     * Just overload this function in your operator.
     * No need to include any OpenGL related header.
     * The coordinate space is  defined by the displayWindow
     * (i.e: (0,0) = bottomLeft and  width() and height() being
     * respectively the width and height of the frame.)
     */
    virtual bool hasOverlay() const
    {
        return false;
    }

    /**
     * @brief Returns the value of the knob that turns the node's overlay images on. That knob must
     * stay out of the node's hash (Knob::setHashExempt) and its knobChanged must call
     * refreshOverlayImages().
     **/
    virtual bool isOverlayImageViewOn() const
    {
        return false;
    }

    /**
     * @brief Called by refreshOverlayImages() when the viewer no longer wants the node's overlay
     * images, to free what the node keeps only to produce them. A pass already running can still be
     * computing: check isOverlayImagePassSuperseded() before keeping anything.
     **/
    virtual void releaseOverlayImageResources()
    {
    }

    /**
     * @brief The planes of this node its overlay images are read from. Empty, the default, means
     * that the render action adds the tiles itself and has to run on every pass, cached or not. For
     * any other answer the pass requests these planes as any render does, so that the cache answers
     * it when it can, then calls addOverlayImagesFromPlanes(). This suits an overlay that is a
     * reading of the node's own output: a view knob that only changes the reading costs no render.
     **/
    virtual std::list<ImageLayerDesc> overlayImageSourcePlanes(double /*time*/,
                                                               ViewIdx /*view*/)
    {
        return std::list<ImageLayerDesc>();
    }

    /**
     * @brief Adds the pass's tiles with addOverlayImageTile(), from the planes overlayImageSourcePlanes()
     * named. Runs on the pass's thread once the planes are rendered, outside the render action.
     * canonicalWindow is the part of the node the pass covers; only that part of each image is
     * sure to be rendered.
     **/
    virtual void addOverlayImagesFromPlanes(const std::map<ImageLayerDesc, ImagePtr>& /*planes*/,
                                            double /*time*/,
                                            ViewIdx /*view*/,
                                            const RectD& /*canonicalWindow*/)
    {
    }

    /**
     * @brief Return true to have the viewer draw the list buildOverlay() fills.
     **/
    virtual bool hasOverlayDrawList() const
    {
        return false;
    }

    /**
     * @brief Return true when buildOverlay() draws only from the knobs, the time, the view, the
     * render scale, what appendOverlayDrawListSignature() digests and state the node reports
     * through invalidateOverlayDrawList(), so that the list can be reused until one of them changes. Sizes in screen pixels belong in the list's
     * screen-sized primitives, since the list is reused across zooms within a bucket.
     **/
    virtual bool isOverlayDrawListCached() const
    {
        return false;
    }

    virtual void redrawOverlayInteract();

    /**
     * @brief Flag that the overlays should be redrawn when this knob changes.
     **/
    void addOverlaySlaveParam(const KnobIPtr& knob);

    bool isOverlaySlaveParam(const KnobI* knob) const;


    /**
     * @brief Reimplement to control how the host adds the RGBA checkboxes.
     * @returns True if you want the host to add the RGBA checkboxes, false otherwise.
     **/
    virtual bool isHostChannelSelectorSupported(bool* defaultR,
                                                bool* defaultG,
                                                bool* defaultB,
                                                bool* defaultA) const
    {
        *defaultR = true;
        *defaultG = true;
        *defaultB = true;
        *defaultA = true;

        return true;
    }

    /**
     * @brief Reimplement to activate host masking
     * Note that in this case this is expected that getNInputs returns the number of inputs *with* the mask.
     * The function getInputLabel should also return the appropriate label for the mask.
     * The function isInputMask should also return true for this mask index.
     * The mask is the input getHostMaskInputNb() returns.
     **/
    virtual bool isHostMaskingEnabled() const
    {
        return false;
    }

    /**
     * @brief The input host masking reads: the last one unless reimplemented.
     **/
    virtual int getHostMaskInputNb() const
    {
        return getNInputs() - 1;
    }

    /**
     * @brief Reimplement to activate host mixing
     **/
    virtual bool isHostMixingEnabled() const
    {
        return false;
    }

    /**
     * @brief Reimplement to return true to get the host "(Un)premult by" channel selector
     * (kUnPremultByKnobName) without declaring the plug-in unPremultBy/unPremultByChannel pair
     * it otherwise stands in for. The effect then reads the selector and does the divide and the
     * multiply itself.
     **/
    virtual bool wantsHostUnPremultSelector() const
    {
        return false;
    }

    /**
     * @brief Reimplement to return true when render() writes every channel of every output plane,
     * the channels it does not process included. The host then neither copies the unprocessed
     * channels from the source after render() nor multiplies back by the "(Un)premult by"
     * channel, both of which would overwrite what the effect wrote.
     **/
    virtual bool rendersUnprocessedChannels() const
    {
        return false;
    }

    /**
     * @brief Reimplement to return true when render() writes no pixel outside args.roi. The host
     * may then hand render() the cached output image itself instead of a temporary image the size
     * of the render window, which it would otherwise copy into the cached image afterwards.
     **/
    virtual bool rendersOnlyInsideRenderWindow() const
    {
        return false;
    }

    /**
     * @brief Reimplement to return false at a time and view where the output does not come from
     * the planes the layer knob selects, such as a Write showing the file it wrote. A layer knob
     * that selects no channel there then does not make the effect an identity of its input.
     **/
    virtual bool outputFollowsLayerKnob(double /*time*/,
                                        ViewIdx /*view*/) const
    {
        return true;
    }

    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& /*serialization*/) { }

    virtual void onKnobsLoaded() {}

    /**
     * @brief Called after all knobs have been loaded and the nod ehas been created
     **/
    virtual void onEffectCreated(bool /*mayCreateFileDialog*/,
                                 const CreateNodeArgs& /*args*/) {}

    virtual void onKnobSlaved(const KnobIPtr& slave, const KnobIPtr& master,
                              int dimension,
                              bool isSlave,
                              bool isExpression) OVERRIDE FINAL;

    /**
     * @brief This function calls the implementation specific attachOpenGLContext()
     **/
    StatusEnum attachOpenGLContext_public(const OSGLContextPtr& glContext, EffectInstance::OpenGLContextEffectDataPtr* data);

    /**
     * @brief This function calls the implementation specific dettachOpenGLContext()
     **/
    StatusEnum dettachOpenGLContext_public(const OSGLContextPtr& glContext, const EffectInstance::OpenGLContextEffectDataPtr& data);

    /**
     * @brief Called for plug-ins that support concurrent OpenGL renders when the effect is about to be destroyed to release all contexts data.
     **/
    void dettachAllOpenGLContexts();

    /**
     * @brief Must return whether the plug-in handles concurrent OpenGL renders or not.
     * By default the OpenFX OpenGL render suite cannot support concurrent OpenGL renders, but version 2 specified by Natron allows for this.
     **/
    virtual bool supportsConcurrentOpenGLRenders() const { return true; }


    void clearRenderInstances();

protected:


    /**
     * @brief Plug-ins that are flagged eRenderSafetyInstanceSafe or lower can implement this function to make a copy
     * of the effect that will be used to render. The copy should be as fast as possible, meaning any clip or parameter should
     * share pointers (since internally these classes are thread-safe) and ensure that any private data member is copied.
     **/
    virtual EffectInstancePtr createRenderClone() { return EffectInstancePtr(); }


    /**
    * @brief Must be implemented to evaluate a value change
    * made to a knob(e.g: force a new render).
    * @param knob[in] The knob whose value changed.
    **/
    virtual void evaluate(bool isSignificant, bool refreshMetadatas) OVERRIDE;

private:

    EffectInstancePtr getOrCreateRenderInstance();


    void releaseRenderInstance(const EffectInstancePtr& instance);

    /**
     * @brief This function must initialize all OpenGL context related data such as shaders, LUTs, etc...
     * This function will be called once per context. The function dettachOpenGLContext() will be called
     * on the value returned by this function to deinitialize all context related data.
     *
     * If the function supportsConcurrentOpenGLRenders() returns false, each call to attachOpenGLContext must be followed by
     * a call to dettachOpenGLContext before attaching a DIFFERENT context, meaning the plug-in thread-safety is instance safe at most.
     *
     * Possible return status code:
     * eStatusOK , the action was trapped and all was well
     * eStatusReplyDefault , the action was ignored, but all was well anyway
     * eStatusOutOfMemory , in which case this may be called again after a memory purge
     * eStatusFailed , something went wrong, but no error code appropriate, the plugin should to post a message if possible and the host should not attempt to run the plugin in OpenGL render mode.
     **/
    virtual StatusEnum attachOpenGLContext(EffectInstance::OpenGLContextEffectDataPtr* /*data*/) { return eStatusReplyDefault; }

    /**
     * @brief This function must free all OpenGL context related data that were allocated previously in a call to attachOpenGLContext().
     * Possible return status code:
     * eStatusOK , the action was trapped and all was well
     * eStatusReplyDefault , the action was ignored, but all was well anyway
     * eStatusOutOfMemory , in which case this may be called again after a memory purge
     * eStatusFailed , something went wrong, but no error code appropriate, the plugin should to post a message if possible and the host should not attempt to run the plugin in OpenGL render mode.
     **/
    virtual StatusEnum dettachOpenGLContext(const OpenGLContextEffectDataPtr& /*data*/) { return eStatusReplyDefault; }

public:
    /**
     * @brief The planes this effect renders (comps[-1]) and reads from each input (comps[i]),
     * with the pass-through planes of the preferred input.
     *
     * processChannelsPerPlane holds, for every plane of comps[-1] the node's layer knob
     * selected and every plane addProducedPlanes() adds, the channels it processes (every
     * channel for a produced plane addProducedPlanesChannels() leaves out); the render path
     * masks each plane with its own
     * entry. processChannels is what a plane absent from the map gets: the node's channel
     * checkboxes for a node without a layer knob, all channels otherwise (for a layer-knob
     * node it is the Color entry, or the union of all entries when no Color plane is selected).
     **/
    void getComponentsNeededAndProduced_public(U64 hash,
                                               double time, ViewIdx view,
                                               EffectInstance::ComponentsNeededMap* comps,
                                               std::list<ImageLayerDesc>* passThroughLayers,
                                               double* passThroughTime,
                                               int* passThroughView,
                                               std::bitset<4>* processChannels,
                                               ProcessChannelsPerPlaneMap* processChannelsPerPlane,
                                               int* passThroughInput);

    /**
     * @brief The channels this effect processes on the given plane at (hash, time, view), per
     * the map documented on getComponentsNeededAndProduced_public(). All-true for a node
     * without a layer knob or for a plane its knob did not select.
     **/
    std::bitset<4> getProcessChannelsForPlane(U64 hash, double time, ViewIdx view, const ImageLayerDesc& plane);

    /**
     * @brief getComponentsNeededAndProduced_public()'s answer as the cached, immutable instance.
     **/
    ComponentsNeededResultsPtr getComponentsNeededAndProducedShared(U64 hash, double time, ViewIdx view);

    // Produced union pass-through layers only: what the stream actually carries.
    void getPresentLayers(double time, ViewIdx view, int inputNb, std::list<ImageLayerDesc>* presentLayers);

    /**
     * @brief getPresentLayers() into an empty list, shared with the cache; null with no such input.
     **/
    std::shared_ptr<const std::list<ImageLayerDesc>> getPresentLayersShared(double time, ViewIdx view, int inputNb);

    // getPresentLayers() plus, for inputNb == -1 only, every layer registered at the project level.
    void getAvailableLayers(double time, ViewIdx view, int inputNb, std::list<ImageLayerDesc>* availableLayers);

    /**
     * @brief The project's registered layers, each one through encode(), into a per-thread vector.
     **/
    const std::vector<std::string>& getUserLayers(std::string (*encode)(const ImageLayerDesc&)) const;

    /**
     * @brief The input whose layers pass through this effect at (time, view), and the time and
     * view they are read at: the input this effect is an identity of there, otherwise the
     * preferred input at (time, view). Called again while its own identity query is running,
     * it answers the preferred input at (time, view) without asking isIdentity() again.
     * `isIdentity`, when given, tells whether the input was chosen because this effect is an
     * identity of it, in which case no other input contributes at (time, view).
     **/
    void getLayersPassThroughInput(double time, ViewIdx view,
                                   int* inputNb, double* inputTime, ViewIdx* inputView,
                                   bool* isIdentity = NULL);

private:
    void getDownstreamOutputs(std::list<OutputEffectInstance*>* outputNodes) const;

    bool isResolvingLayersPassThrough() const;

    /**
     * @brief Whether the output follows the layer knob and its selection processes no channel,
     * which makes the effect an identity of its pass-through input (see isIdentity_public()).
     **/
    bool processesNoChannel(double time, ViewIdx view) const;

    /**
     * @brief Whether the output follows the layer knob and its selection resolves to at least one
     * layer but to no channel on any of them. Unlike processesNoChannel(), a selection resolving
     * to no layer is excluded: it falls back to the metadata planes, processed on every channel.
     **/
    bool selectsOnlyLayersWithNoChannel(double time, ViewIdx view) const;

    ComponentsNeededResultsPtr getPresentLayersResults(double time, ViewIdx view, int inputNb);

    void computeComponentsNeededAndProduced(double time, ViewIdx view,
                                            EffectInstance::ComponentsNeededMap* comps,
                                            std::list<ImageLayerDesc>* passThroughLayers,
                                            double* passThroughTime,
                                            int* passThroughView,
                                            std::bitset<4>* processChannels,
                                            ProcessChannelsPerPlaneMap* processChannelsPerPlane,
                                            int* passThroughInput);

    void getComponentsNeededDefault(double time, ViewIdx view,
                                    EffectInstance::ComponentsNeededMap* comps,
                                    std::list<ImageLayerDesc>* passThroughLayers,
                                    double* passThroughTime,
                                    int* passThroughView,
                                    std::bitset<4>* processChannels,
                                    ProcessChannelsPerPlaneMap* processChannelsPerPlane,
                                    int* passThroughInput);

public:


    /**
     * @brief Check if Transform effects concatenation is possible on the current node and node upstream.
     **/
    void tryConcatenateTransforms(double time,
                                  bool draftRender,
                                  ViewIdx view,
                                  const RenderScale & scale,
                                  InputMatrixMap* inputTransforms);

    static void transformInputRois(const EffectInstance* self,
                                   const InputMatrixMapPtr& inputTransforms,
                                   double time,
                                   ViewIdx view,
                                   const RenderScale& scale,
                                   RoIMap* inputRois,
                                   std::map<int, EffectInstancePtr>* reroutesMap);
    struct RenderArgs
    {
        RectD rod; //!< the effect's RoD in CANONICAL coordinates
        RoIMap regionOfInterestResults; //< the input RoI's in CANONICAL coordinates
        RectI renderWindowPixel; //< the current renderWindow in PIXEL coordinates
        double time; //< the time to render
        ViewIdx view; //< the view to render
        bool validArgs; //< are the args valid ?
        bool isIdentity;
        double identityTime;
        ViewIdx identityView; //< the view of identityInput the identity area is taken from
        EffectInstancePtr identityInput;
        RenderContextPtr identityContext; //< see RectToRender::identityContext
        bool identityContextSet;
        EffectInstance::InputImagesMap inputImages;
        std::map<ImageLayerDesc, LayerToRender> outputLayers;

        // This is set only when the plug-in has set ePassThroughRenderAllRequestedLayers
        ImageLayerDesc outputLayerBeingRendered;

        // The image the host divided the plug-in's source by for the node-level "(Un)premult
        // by" selection, and which layer and channel of it. Written when the plug-in fetches
        // its source and read back when its result is re-multiplied, so the two halves cannot
        // disagree about what was divided -- the divisor plane is often not the plane being
        // rendered, and a node rendering several planes divides each of them by this one.
        ImagePtr unPremultDivisorImage;
        ImageLayerDesc unPremultDivisorLayer;
        int unPremultDivisorChannel;
        ComponentsNeededMapPtr  compsNeeded;
        double firstFrame, lastFrame;
        InputMatrixMapPtr transformRedirections;
        bool isDoingOpenGLRender;
        OnTheFlyCachedPlanesPtr onTheFlyPlanes;

        RenderArgs();

        RenderArgs(const RenderArgs & o);

        RenderArgs& operator=(const RenderArgs& other); // copy assignment
    };

    //these are per-node thread-local data
    struct EffectTLSData
    {
        //Used to count the begin/endRenderAction recursion
        int beginEndRenderCount;


        ///Used to count the recursion in the function calls
        /* The image effect actions which may trigger a recursive action call on a single instance are...

           kOfxActionBeginInstanceChanged
           kOfxActionInstanceChanged
           kOfxActionEndInstanceChanged
           The interact actions which may trigger a recursive action to be called on the associated plugin instance are...

           kOfxInteractActionGainFocus
           kOfxInteractActionKeyDown
           kOfxInteractActionKeyRepeat
           kOfxInteractActionKeyUp
           kOfxInteractActionLoseFocus
           kOfxInteractActionPenDown
           kOfxInteractActionPenMotion
           kOfxInteractActionPenUp

           The image effect actions which may be called recursively are...

           kOfxActionBeginInstanceChanged
           kOfxActionInstanceChanged
           kOfxActionEndInstanceChanged
           kOfxImageEffectActionGetClipPreferences
           The interact actions which may be called recursively are...

           kOfxInteractActionDraw

         */
        int actionRecursionLevel;
#ifdef DEBUG
        std::list<bool> canSetValue;
#endif

        EffectInstance::RenderArgs currentRenderArgs;

        std::vector<std::string> userLayerStrings;

        // Set while isIdentity() runs to pick the input whose layers pass through: an identity
        // test that asks for this effect's own layers must not re-enter that choice.
        bool resolvingLayersPassThrough;

        // Set while this thread derives the effect's time-invariant metadata: the inputs' answers
        // that derivation started from, which getInputMetadataAt() then returns.
        const std::vector<NodeMetadataConstPtr>* timeInvariantInputsMetadata;

        // Set while this thread derives the effect's time-invariant metadata: what
        // getTimeInvariantMetadata() answers until that derivation ends.
        NodeMetadataConstPtr timeInvariantInProgress;

        // The time and view an ActionTimeViewScope set, innermost last.
        std::list<std::pair<double, ViewIdx>> actionTimeView;

        EffectTLSData()
            : beginEndRenderCount(0)
            , actionRecursionLevel(0)
#ifdef DEBUG
            , canSetValue()
#endif
            , currentRenderArgs()
            , userLayerStrings()
            , resolvingLayersPassThrough(false)
            , timeInvariantInputsMetadata(NULL)
            , timeInvariantInProgress()
            , actionTimeView()
        {
        }
    };

    typedef std::shared_ptr<EffectTLSData> EffectTLSDataPtr;

    /**
     * @brief While one lives, getCurrentTime() and getCurrentView() answer time and view on the
     * calling thread, ahead of the frame it renders: for an action run at another frame than that
     * one, whose plug-in reads its parameters at the current time.
     **/
    class ActionTimeViewScope {
    public:
        ActionTimeViewScope(EffectInstance* effect, double time, ViewIdx view);
        ~ActionTimeViewScope();

    private:
        ActionTimeViewScope(const ActionTimeViewScope&);
        ActionTimeViewScope& operator=(const ActionTimeViewScope&);

        EffectTLSDataPtr _tls;
    };

protected:

    /**
     * @brief Equivalent to assert(actionsRecursionLevel == 0).
     * In release mode an exception is thrown instead.
     * This should be called in all actions except in the following recursive actions...
     *
     * kOfxActionBeginInstanceChanged
     * kOfxActionInstanceChanged
     * kOfxActionEndInstanceChanged
     * kOfxImageEffectActionGetClipPreferences
     * kOfxInteractActionDraw
     *
     * We also allow recursion in some other actions such as getRegionOfDefinition or isIdentity
     **/
    virtual void assertActionIsNotRecursive() const OVERRIDE FINAL;

    /**
     * @brief Should be called in the beginning of an action.
     * Right after assertActionIsNotRecursive() for non recursive actions.
     **/
    virtual void incrementRecursionLevel() OVERRIDE FINAL;

    /**
     * @brief Should be called at the end of an action.
     **/
    virtual void decrementRecursionLevel() OVERRIDE FINAL;

public:

    virtual int getRecursionLevel() const OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:

    virtual void refreshExtraStateAfterTimeChanged(bool isPlayback, double time)  OVERRIDE;

    /**
     * @brief Must be implemented to initialize any knob using the
     * KnobFactory.
     **/
    virtual void initializeKnobs() OVERRIDE
    {
    };


    /**
     * @brief Returns a map of the components produced by this effect and the components needed by the inputs of this effect.
     * The output is mapped against -1. For all components not produced and if this effect is passthrough, it should use the
     * passThroughInput to fetch the components needed.
     **/
    virtual void getComponentsNeededAndProduced(double time, ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInput);

    /**
     * @brief Called from getComponentsNeededAndProduced() when its answer is incomplete for now:
     * neither it nor the answers of the nodes downstream computed from it in the same call are
     * cached. The node drops the cached answers (refreshMetadataSideEffects()) once the complete
     * one is available, so that the readers given the incomplete one ask again.
     **/
    void markComponentsProvisional();

    /**
     * @brief Whether a non-multiplanar effect reads input inputNb in layers its own selectors
     * pick, rather than in the ones planned for every non-mask input. When true, layers holds
     * them, and they replace that input's planes in the default components needed, so the
     * request pass renders them upstream for the CPU and GPU paths alike.
     **/
    virtual bool getInputLayersRead(int /*inputNb*/,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    std::list<ImageLayerDesc>* /*layers*/)
    {
        return false;
    }

    /**
     * @brief Adds to comps the layers the effect reads from its inputs beside those
     * getComponentsNeededDefault() plans from the layer knob, mask and divisor, so that the request
     * pass plans them upstream. Called at the end of getComponentsNeededDefault(), which is all a
     * non-multi-planar effect gets: getComponentsNeededAndProduced() is only called on a
     * multi-planar one. producedPlanes are the planes addProducedPlanes() added to the output.
     **/
    virtual void addInputLayersNeeded(double /*time*/,
                                      ViewIdx /*view*/,
                                      const std::list<ImageLayerDesc>& /*producedPlanes*/,
                                      EffectInstance::ComponentsNeededMap* /*comps*/)
    {
    }

    /**
     * @brief Adds to planes the planes a non-multi-planar effect renders beside those its layer
     * knob selects. getComponentsNeededDefault() makes each one an output plane and a plane of
     * every non-mask input, so that the effect renders it alone, reading it from those inputs,
     * as it renders a selected plane. None by default.
     **/
    virtual void addProducedPlanes(double /*time*/,
                                   ViewIdx /*view*/,
                                   std::list<ImageLayerDesc>* /*planes*/)
    {
    }

    /**
     * @brief Sets the channels the effect processes on output planes its layer knob's channel
     * buttons do not choose: every other channel of such a plane passes through from the
     * pass-through input. An effect without a layer knob that chooses its planes and channels
     * with a knob of its own sets them for every plane; one with a layer knob finds the selected
     * planes already in the map and may set those addProducedPlanes() adds. outputPlanes are
     * every plane the effect renders, addProducedPlanes()' among them. A plane addProducedPlanes()
     * adds that is left out of the map is processed on every channel, on the CPU and the GPU
     * alike; override this only to narrow one. Nothing by default.
     **/
    virtual void addProducedPlanesChannels(double /*time*/,
                                           ViewIdx /*view*/,
                                           const std::list<ImageLayerDesc>& /*outputPlanes*/,
                                           ProcessChannelsPerPlaneMap* /*processChannelsPerPlane*/)
    {
    }

    virtual void setInteractColourPicker(const OfxRGBAColourD& /*color*/, bool /*setColor*/, bool /*hasColor*/)
    {

    }

    virtual bool shouldPreferPluginOverlayOverHostOverlay() const
    {
        return true;
    }

    virtual bool shouldDrawHostOverlay() const
    {
        return true;
    }

    virtual void drawOverlay(double /*time*/,
                             const RenderScale & /*renderScale*/,
                             ViewIdx /*view*/)
    {
    }

    /**
     * @brief Fills list, which arrives empty, with what to draw over the viewer. Called on the
     * main thread for each viewer redraw while the overlay shows; it must not render or change
     * knobs. Only called when hasOverlayDrawList() returns true. The list is drawn before
     * drawOverlay(), so that raw OpenGL drawing there lands over it.
     **/
    virtual void buildOverlay(double /*time*/,
                              const RenderScale& /*renderScale*/,
                              ViewIdx /*view*/,
                              OverlayDrawList* /*list*/)
    {
    }

    /**
     * @brief Appends to hasher what a cached buildOverlay() reads that neither a knob of this
     * node nor invalidateOverlayDrawList() reports, such as items owned outside the knobs or
     * the interact's own state. Called right before each buildOverlay(), on every redraw of a
     * cached list, so it must cost far less than the build.
     **/
    virtual void appendOverlayDrawListSignature(double /*time*/,
                                                ViewIdx /*view*/,
                                                ContentHasher* /*hasher*/)
    {
    }

    /**
     * @brief Fills list, which arrives empty, with drawing that follows the pen's hover, rebuilt
     * on every redraw so that hovering does not invalidate the main list. Only called when
     * hasOverlayDrawList() returns true.
     **/
    virtual void buildOverlayHover(double /*time*/,
                                   const RenderScale& /*renderScale*/,
                                   ViewIdx /*view*/,
                                   OverlayDrawList* /*list*/)
    {
    }

    /**
     * @brief The pen went down on the handle id. Return false to let the press through to what is
     * under it. Knob edits made from these three callbacks with eValueChangedReasonPluginEdited
     * go on the undo stack, merged as the host interacts' edits are.
     **/
    virtual bool onOverlayHandlePressed(int /*id*/,
                                        double /*time*/,
                                        ViewIdx /*view*/,
                                        const QPointF& /*pos*/)
    {
        return false;
    }

    /**
     * @brief The pen moved while holding the handle id, to pos, delta from where it was.
     **/
    virtual void onOverlayHandleDragged(int /*id*/,
                                        double /*time*/,
                                        ViewIdx /*view*/,
                                        const QPointF& /*pos*/,
                                        const QPointF& /*delta*/)
    {
    }

    virtual void onOverlayHandleReleased(int /*id*/,
                                         double /*time*/,
                                         ViewIdx /*view*/,
                                         const QPointF& /*pos*/)
    {
    }

    virtual bool onOverlayPenDown(double /*time*/,
                                  const RenderScale & /*renderScale*/,
                                  ViewIdx /*view*/,
                                  const QPointF & /*viewportPos*/,
                                  const QPointF & /*pos*/,
                                  double /*pressure*/,
                                  double /*timestamp*/,
                                  PenType /*pen*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayPenDoubleClicked(double /*time*/,
                                           const RenderScale & /*renderScale*/,
                                           ViewIdx /*view*/,
                                           const QPointF & /*viewportPos*/,
                                           const QPointF & /*pos*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayPenMotion(double /*time*/,
                                    const RenderScale & /*renderScale*/,
                                    ViewIdx /*view*/,
                                    const QPointF & /*viewportPos*/,
                                    const QPointF & /*pos*/,
                                    double /*pressure*/,
                                    double /*timestamp*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayPenUp(double /*time*/,
                                const RenderScale & /*renderScale*/,
                                ViewIdx /*view*/,
                                const QPointF & /*viewportPos*/,
                                const QPointF & /*pos*/,
                                double /*pressure*/,
                                double /*timestamp*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief A mouse wheel turn over the viewer, delta in notches, positive away from the user.
     * Returning true consumes it, so the viewer does not zoom. OpenFX has no wheel action.
     **/
    virtual bool onOverlayWheel(double /*time*/,
                                const RenderScale& /*renderScale*/,
                                ViewIdx /*view*/,
                                const QPointF& /*viewportPos*/,
                                const QPointF& /*pos*/,
                                double /*delta*/,
                                KeyboardModifiers /*modifiers*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayKeyDown(double /*time*/,
                                  const RenderScale & /*renderScale*/,
                                  ViewIdx /*view*/,
                                  Key /*key*/,
                                  KeyboardModifiers /*modifiers*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayKeyUp(double /*time*/,
                                const RenderScale & /*renderScale*/,
                                ViewIdx /*view*/,
                                Key /*key*/,
                                KeyboardModifiers /*modifiers*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayKeyRepeat(double /*time*/,
                                    const RenderScale & /*renderScale*/,
                                    ViewIdx /*view*/,
                                    Key /*key*/,
                                    KeyboardModifiers /*modifiers*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayFocusGained(double /*time*/,
                                      const RenderScale & /*renderScale*/,
                                      ViewIdx /*view*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool onOverlayFocusLost(double /*time*/,
                                    const RenderScale & /*renderScale*/,
                                    ViewIdx /*view*/) WARN_UNUSED_RETURN
    {
        return false;
    }

    NodeWPtr _node; //< the node holding this effect

private:
    bool hasAnyOverlay() const;

    RenderRoIRetCode evaluateGeometryUnrecorded(const EvaluateGeometryArgs& args,
                                                GeoDetailConstPtr* outputDetail,
                                                std::string* errorMessage) WARN_UNUSED_RETURN;
    // evaluateGeometryUnrecorded() once frameArgs, with the context the output is rendered under,
    // are installed. actionCaches is false when this answer is not asked for again.
    RenderRoIRetCode evaluateGeometryUnderArgs(const EvaluateGeometryArgs& args,
                                               const ParallelRenderArgsPtr& frameArgs,
                                               bool actionCaches,
                                               GeoDetailConstPtr* outputDetail,
                                               std::string* errorMessage) WARN_UNUSED_RETURN;

    bool onOverlayDrawListPenDown(double time, ViewIdx view, const QPointF& pos);
    bool onOverlayDrawListPenMotion(double time, ViewIdx view, const QPointF& pos);
    bool onOverlayDrawListPenUp(double time, ViewIdx view, const QPointF& pos);

    class Implementation;
    std::unique_ptr<Implementation> _imp; // PIMPL: hide implementation details

    friend class ImageBitMapMarker_RAII;

    enum RenderRoIStatusEnum
    {
        eRenderRoIStatusImageAlreadyRendered = 0, // there was nothing left to render
        eRenderRoIStatusImageRendered, // we rendered what was missing
        eRenderRoIStatusRenderFailed, // render failed
        eRenderRoIStatusRenderOutOfGPUMemory, // The render failed because the GPU did not have enough memory
    };


    /**
     * @brief The internal of renderRoI, mainly it calls render and handles the thread safety of the effect.
     * @param time The time at which to render
     * @param scale The scale at which to render
     * @param mipmapLevel Redundant with scale
     * @param view The view on which to render
     * @param renderWindow The rectangle to render of the image, in pixel coordinates
     * @param cachedImgParams The parameters of the image to render as they are in the cache.
     * @param image This is the "full-scale" image, if the effect does support the render scale, then
     * image and downscaledImage are pointing to the SAME image.
     * @param downscaledImage If the effect doesn't support the render scale, then this is a pointer to the
     * downscaled image. If the effect doesn't support render scale then it will render in the "image" parameter
     * and then downscale the results into downscaledImage.
     * @param isSequentialRender True when the render is sequential
     * @param isRenderMadeInResponseToUserInteraction True when the render is made due to user interaction
     * @param byPassCache Cache look-ups have been already handled by renderRoI(...) but we pass it here because
     * we need to call renderRoI() on the input effects with this parameter too.
     * @param nodeHash The hash of the node used to render. This might no longer be equal to the value returned by
     * getHash() because the user might have changed something in the project (parameters...links..)
     * @param channelForAlpha This is passed here so that we can remember it later when converting the mask
     * which channel we wanted for the alpha channel.
     * @param renderFullScaleThenDownscale means that rendering should be done at full resolution and then
     * downscaled, because the plugin does not support render scale.
     * @returns True if the render call succeeded, false otherwise.
     **/
    static RenderRoIStatusEnum renderRoIInternal(EffectInstance* self,
                                                 double time,
                                                 const ParallelRenderArgsPtr& frameArgs,
                                                 RenderSafetyEnum safety,
                                                 unsigned int mipmapLevel,
                                                 ViewIdx view,
                                                 const RectD& rod, //!< rod in canonical coordinates
                                                 const double par,
                                                 const ImageLayersToRenderPtr& layers,
                                                 bool isSequentialRender,
                                                 bool isRenderMadeInResponseToUserInteraction,
                                                 U64 nodeHash,
                                                 bool renderFullScaleThenDownscale,
                                                 bool byPassCache,
                                                 ImageBitDepthEnum outputClipPrefDepth,
                                                 const ImageLayerDesc& outputClipPrefsComps,
                                                 const ComponentsNeededMapPtr& compsNeeded,
                                                 std::bitset<4> processChannels);

    /// \returns false if rendering was aborted
    RenderRoIRetCode renderInputImagesForRoI(const FrameViewRequest* request,
                                             bool useTransforms,
                                             StorageModeEnum renderStorageMode,
                                             double time,
                                             ViewIdx view,
                                             const RectD& rod,
                                             const RectD& canonicalRenderWindow,
                                             const InputMatrixMapPtr& transformMatrix,
                                             unsigned int mipmapLevel,
                                             const RenderScale& renderMappedScale,
                                             bool useScaleOneInputImages,
                                             bool byPassCache,
                                             bool renderWindowIsPartOfRoI,
                                             const FramesNeededMap& framesNeeded,
                                             const EffectInstance::ComponentsNeededMap& compsNeeded,
                                             EffectInstance::InputImagesMap* inputImages,
                                             RoIMap* inputsRoI);

    static ImagePtr convertLayersFormatsIfNeeded(const ImagePtr& inputImage,
                                                 const RectI& roi,
                                                 const ImageLayerDesc& targetComponents,
                                                 ImageBitDepthEnum targetDepth,
                                                 int channelForAlpha);

    /**
     * @brief Called by getImage when the thread-storage was not set by the caller thread (mostly because this is a thread that is not
     * a thread controlled by Natron).
     **/
    // TODO: shouldn't this be documented a bit more? (parameters?)
    bool retrieveGetImageDataUponFailure(const double time,
                                         const ViewIdx view,
                                         const RenderScale & scale,
                                         const RectD* optionalBoundsParam,
                                         U64* nodeHash_p,
                                         bool* isIdentity_p,
                                         EffectInstancePtr* identityInput_p,
                                         bool* duringPaintStroke_p,
                                         RectD* rod_p,
                                         RoIMap* inputRois_p, //!< output, only set if optionalBoundsParam != NULL
                                         RectD* optionalBounds_p); //!< output, only set if optionalBoundsParam != NULL

    // With unpublished, an image made for the cache stays out of it, for renderRoI() to publish once rendered.
    bool allocateImageLayer(const ImageKey& key,
                            const RectD& rod,
                            const RectI& downscaleImageBounds,
                            const RectI& fullScaleImageBounds,
                            bool isProjectFormat,
                            const ImageLayerDesc& components,
                            ImageBitDepthEnum depth,
                            ImageFieldingOrderEnum fielding,
                            double par,
                            unsigned int mipmapLevel,
                            bool renderFullScaleThenDownscale,
                            StorageModeEnum storage,
                            bool createInCache,
                            ImagePtr* fullScaleImage,
                            ImagePtr* downscaleImage,
                            bool unpublished = false);

    virtual void onSignificantEvaluateAboutToBeCalled(KnobI* knob) OVERRIDE FINAL;

public:
    virtual void onKnobContentChanged(const KnobI* knob) OVERRIDE FINAL;

private:
    enum RenderingFunctorRetEnum
    {
        eRenderingFunctorRetFailed, //< must stop rendering
        eRenderingFunctorRetOK, //< ok, move on
        eRenderingFunctorRetAborted, // we were aborted
        eRenderingFunctorRetOutOfGPUMemory
    };


    /**
     * @brief Returns the index of the input if inputEffect is a valid input connected to this effect, otherwise returns -1.
     **/
    int getInputNumber(const EffectInstance* inputEffect) const;
};

class ClipPreferencesRunning_RAII
{
    EffectInstance* _effect;
    bool _previous;

public:
    ClipPreferencesRunning_RAII(EffectInstance* effect)
        : _effect(effect)
        , _previous(effect->setClipPreferencesRunning(true))
    {
    }

    ~ClipPreferencesRunning_RAII()
    {
        _effect->setClipPreferencesRunning(_previous);
    }
};

/**
 * @brief node's EffectInstance::getUdimTileHash() for tile at time in view, 0 for a null node or
 * effect. One top-level call memoizes every (node, tile, time, view) it reaches, so a subgraph
 * shared by several paths is walked once; the nested calls an implementation of the hook makes
 * on the same thread share that memo. A node reached again while its own version is computed,
 * which only a cycle causes, answers with its stored content hash. Any thread.
 **/
U64 udimTileVersion(const NodePtr& node, int tile, double time, ViewIdx view) WARN_UNUSED_RETURN;

/**
 * @typedef Any plug-in should have a static function called BuildEffect with the following signature.
 * It is used to build a new instance of an effect. Basically it should just call the constructor.
 **/
typedef EffectInstance* (*EffectBuilder)(NodePtr);

/**
 * @brief Whether effect is a group input connector (EffectInstance::isGroupInputConnector()),
 * the stock Input node or any other. Null is none.
 **/
inline bool
actsAsGroupInput(const EffectInstance* effect)
{
    return effect && effect->isGroupInputConnector();
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_EFFECTINSTANCE_H
