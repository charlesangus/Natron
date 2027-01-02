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

#ifndef Engine_RotoCurveContext_h
#define Engine_RotoCurveContext_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QObject>
#include <QMutex>
#include <QMetaType>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "Global/GlobalDefines.h"

#include "Engine/EngineFwd.h"
#include "Engine/RippleEditKeys.h"
#include "Engine/RotoItem.h"
#include "Engine/ViewIdx.h"

// The mime type of curves on the system clipboard: the text of serializeItems().
#define kRotoCurvesMimeType "application/x-natron-curves"

// #define NATRON_ROTO_INVERTIBLE
// #define NATRON_ROTO_ENABLE_MOTION_BLUR

NATRON_NAMESPACE_ENTER

struct RotoContextPrivate;
struct VectorFollowParams;
struct VectorFollowReport;
class ContentHasher;
class OverlayHitLookups;

/**
 * @brief Host data a subclass keeps about its curves (links, roles), saved by undo commands that
 * edit curves so undoing the edit also restores what the hooks below changed.
 **/
class RotoCurveContextHostState {
public:
    virtual ~RotoCurveContextHostState() { }
};

typedef std::shared_ptr<RotoCurveContextHostState> RotoCurveContextHostStatePtr;

/**
 * @class The curves of a node that hosts Roto shapes: layers, Beziers, their animation, the
 * selection, the feather and the serialization. It builds no render node; RotoContext adds the
 * RotoPaint render tree, the strokes and the paint pages on top of it.
 **/
class RotoCurveContext
    : public QObject,
      public std::enable_shared_from_this<RotoCurveContext> {
    Q_OBJECT

    struct MakeSharedEnabler;

protected:
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>

    /**
     * @param isPaintNode True when items default to paint behaviour (RotoPaint, not Roto): see
     * isRotoPaint().
     **/
    RotoCurveContext(const NodePtr& node, bool isPaintNode);

public:
    /**
     * @brief Makes a geometry-only context: only the General and Shape pages are created on the node.
     **/
    static RotoCurveContextPtr create(const NodePtr& node);

    virtual ~RotoCurveContext();

    /**
     * @brief We have chosen to disable rotopainting and roto shapes from the same RotoContext because the rendering techniques are
     * very much different. The rotopainting systems requires an entire compositing tree held inside whereas the rotoshapes
     * are rendered and optimized by Cairo internally.
     **/
    bool isRotoPaint() const;

    void createBaseLayer();

    RotoLayerPtr getOrCreateBaseLayer();

    /**
     * @brief Returns true when the context is empty (it has no shapes)
     **/
    bool isEmpty() const;

    /**
     * @brief Turn on/off auto-keying
     **/
    void setAutoKeyingEnabled(bool enabled);
    bool isAutoKeyingEnabled() const;

    /**
     * @brief Turn on/off feather link. When enabled the feather point will move by the same delta as the corresponding spline point
     * is moved by.
     **/
    void setFeatherLinkEnabled(bool enabled);
    bool isFeatherLinkEnabled() const;

    /**
     * @brief Turn on/off ripple edit. When enabled moving a point at a given keyframe will move it to the same position
     * at all keyframes.
     **/
    void setRippleEditEnabled(bool enabled);
    bool isRippleEditEnabled() const;

    /**
     * @brief Which keyframes ripple edit carries an edit to: all, the ones up to or from the edited
     * time, or a fixed frame range.
     **/
    void setRippleEditMode(RippleEditModeEnum mode);
    RippleEditModeEnum getRippleEditMode() const;
    void setRippleEditRange(double first, double last);

    /**
     * @brief The ripple edit state in one read, for the edits that walk every keyframe.
     **/
    RippleEditKeys getRippleEditKeys() const;

    /**
     * @brief The timeline's frame, or inside an action time scope on this node the scope's frame,
     * which the viewer opens at the held frame around the draw and events of an overlay a hold
     * reads.
     **/
    int getTimelineCurrentTime() const;

    /**
     * @brief Create a new layer to the currently selected layer.
     **/
    RotoLayerPtr addLayer();

private:
    RotoLayerPtr addLayerInternal(bool declarePython, bool selectLayer);

public:
    /**
     * @brief Add an existing layer to the layers
     **/
    void addLayer(const RotoLayerPtr& layer);

    /**
     * @brief Make a new bezier curve and append it into the currently selected layer.
     * @param baseName A hint to name the item. It can be something like "Bezier", "Ellipse", "Rectangle" , etc...
     **/
    BezierPtr makeBezier(double x, double y, const std::string& baseName, double time, bool isOpenBezier);
    BezierPtr makeEllipse(double x, double y, double diameter, bool fromCenter, double time);
    BezierPtr makeSquare(double x, double y, double initialSize, double time);
    std::string generateUniqueName(const std::string& baseName);

    /**
     * @brief Follows the given shapes along the vectors of a node, here and now: the keys are written
     * on the main thread between reads of the source. The whole follow is one undo step, pushed on
     * the node or handed over in undo when given. A refused source only sets the report's error.
     **/
    VectorFollowReport followVectors(const VectorFollowParams& params, UndoCommandPtr* undo = 0);

    /**
     * @brief Called on every drawable item made for this context, by creation, copy or load,
     * before it is used. The paint context builds the item's render nodes here.
     * @param connectNodes False while loading: the render tree is connected once loading ends.
     **/
    virtual void onItemCreated(const RotoDrawableItemPtr& item, bool connectNodes);

    /**
     * @brief Called on every layer made for this context other than the base layer, by creation,
     * copy or load, before it is loaded or cloned into: the host adds its layer knobs here.
     **/
    void onLayerCreated(const RotoLayerPtr& layer);

    // Tells the node's effect, through EffectInstance::onCurveItemsAboutToChange(), that an undo step is about to change items.
    void notifyItemsAboutToChange(const std::list<RotoItemPtr>& items);

    /**
     * @brief Registers a node knob that edits the per-item host knob of the same name: like the
     * Shape page knobs it shows the last-selected item's knob, and its edits reach every selected
     * item's knob.
     **/
    void addHostItemKnob(const KnobIPtr& knob);

    /**
     * @brief True while the undo history undoes or redoes an entry: the entry restores the selected
     * items' own knobs itself, so an edit it makes on the node's knobs is not forwarded.
     **/
    bool isReplayingUndo() const;

    /**
     * @brief Records the state of targets before an edit is forwarded to them, so that the undo step
     * that records the edit on the node's knob restores each item's own knob.
     **/
    void recordForwardedEdit(const std::list<KnobIPtr>& targets) const;

    /**
     * @brief Copies a Bezier or stroke of this context under the given name, through onItemCreated(),
     * for the curve panel's paste and duplicate. A Bezier copy is not inserted in any layer; a stroke
     * copy is inserted at the top of the source's layer.
     **/
    RotoDrawableItemPtr makeDrawableCopy(const RotoDrawableItemPtr& source, const std::string& name);

    /**
     * @brief Copies a layer of this context, with all its children, for the curve panel's paste
     * and duplicate. The children's drawables are made through onItemCreated(). The copy keeps the
     * source's names, which the caller makes unique, and is not inserted in any layer.
     **/
    RotoLayerPtr makeLayerCopy(const RotoLayerPtr& source);

    /**
     * @brief Called whenever an item is inserted, removed or moved in the hierarchy, or when
     * its compositing changes. The paint context rebuilds its render tree here.
     **/
    virtual void onStructureChanged();

    /**
     * @brief Called instead of onStructureChanged() when an insertion or removal changed only
     * where the given drawables link in the render tree; the default runs onStructureChanged().
     * relinked may hold items no longer in the hierarchy.
     **/
    virtual void onStructureChangedLocally(const std::list<RotoDrawableItemPtr>& relinked);

    /**
     * @brief Tells readers of the items' knobs that the item tree changed: an insertion,
     * removal, move or new name. Inside a RotoTreeRefreshScope they are told once, when the
     * outermost scope ends. Main thread only.
     **/
    void onItemsChanged();

    /**
     * @brief Called after addControlPointAfterIndex(afterIndex, t) split a segment of curve, on the
     * main thread, outside the curve's lock.
     **/
    virtual void onControlPointInserted(const BezierPtr& /*curve*/,
                                        int /*afterIndex*/,
                                        double /*t*/)
    {
    }

    /**
     * @brief Called by removeControlPointByIndex() before it removes the point at index, on the
     * main thread, outside the curve's lock. index may be out of range, in which case nothing is
     * removed.
     **/
    virtual void onControlPointAboutToBeRemoved(const BezierPtr& /*curve*/,
                                                int /*index*/)
    {
    }

    /**
     * @brief Called after setCurveFinished() opened or closed curve.
     **/
    virtual void onCurveFinishedChanged(const BezierPtr& /*curve*/)
    {
    }

    /**
     * @brief Called for the item and each of its descendants when removeItem() deletes it.
     **/
    virtual void onItemRemoved(const RotoItemPtr& /*item*/)
    {
    }

    /**
     * @brief Returns null when the context keeps no host data.
     **/
    virtual RotoCurveContextHostStatePtr saveHostState() const
    {
        return RotoCurveContextHostStatePtr();
    }

    virtual void restoreHostState(const RotoCurveContextHostStatePtr& /*state*/)
    {
    }

    /**
     * @brief Removes the given item from the context. This also removes the item from the selection
     * if it was selected. If the item has children, this will also remove all the children.
     **/
    void removeItem(const RotoItemPtr& item, RotoItem::SelectionReasonEnum reason = RotoItem::eSelectionReasonOther);

    /**
     * @brief Removes the items as removeItem() does each, in order, with one render tree refresh,
     * one selection refresh and one selectionChanged() for all; itemRemoved() is still emitted
     * for each item and descendant.
     **/
    void removeItems(const std::list<RotoItemPtr>& items, RotoItem::SelectionReasonEnum reason = RotoItem::eSelectionReasonOther);

    /// This is here for undo/redo purpose. Do not call this
    void addItem(const RotoLayerPtr& layer, int indexInLayer, const RotoItemPtr& item, RotoItem::SelectionReasonEnum reason);
    /**
     * @brief Returns a const ref to the layers list. This can only be called from
     * the main thread.
     **/
    const std::list<RotoLayerPtr>& getLayers() const;

    /**
     * @brief The base layer every other layer is nested in, or null before it is made. Unlike
     * getOrCreateBaseLayer() it never creates it. MT-safe.
     **/
    RotoLayerPtr getBaseLayer() const;

    /**
     * @brief Returns a bezier curves nearby the point (x,y) and the parametric value
     * which would be used to find the exact Bezier point lying on the curve. When accept is
     * given, curves it refuses are skipped. lookups as for Bezier::isPointOnCurve().
     **/
    BezierPtr isNearbyBezier(double x, double y, double acceptance, int* index, double* t, bool* feather,
                             const std::function<bool(const BezierPtr&)>& accept = std::function<bool(const BezierPtr&)>(),
                             OverlayHitLookups* lookups = nullptr) const;

    /**
     * @brief Returns the region of definition of the shape unioned to the region of definition of the node
     * or the project format.
     **/
    void getMaskRegionOfDefinition(double time,
                                   ViewIdx view,
                                   RectD* rod) const; //!< rod in canonical coordinates

    void getGlobalMotionBlurSettings(const double time,
                                     double* startTime,
                                     double* endTime,
                                     double* timeStep) const;

public:
    /**
     * @brief The knobs of the Transform page, which edit the selected items' transforms like the
     * other context knobs. Members are null until createTransformKnobs() is called.
     **/
    struct TransformKnobs {
        KnobDoublePtr translate;
        KnobDoublePtr rotate;
        KnobDoublePtr scale;
        KnobBoolPtr scaleUniform;
        KnobDoublePtr skewX;
        KnobDoublePtr skewY;
        KnobChoicePtr skewOrder;
        KnobDoublePtr center;
        KnobDoublePtr extraMatrix;
        KnobButtonPtr resetCenter;
        KnobButtonPtr resetTransform;
    };

    /**
     * @brief Creates the Transform page's knobs on page. The paint context makes them itself; any
     * other host calls this once, from its initializeKnobs(). Such a host gets no Interactive
     * knob: its transform handle follows the global "Refresh viewer only when editing is
     * finished" preference.
     **/
    void createTransformKnobs(const KnobPagePtr& page);
    TransformKnobs getTransformKnobs() const;
    bool isTransformKnob(const KnobI* knob) const;

    /**
     * @brief While one is alive no item's transform knobs are tied to the Transform page, so the
     * page neither shows nor edits any item's transform. Main thread only.
     **/
    class TransformTieSuspension {
    public:
        explicit TransformTieSuspension(const RotoCurveContextPtr& context);
        ~TransformTieSuspension();

        TransformTieSuspension(const TransformTieSuspension&) = delete;
        TransformTieSuspension& operator=(const TransformTieSuspension&) = delete;

    private:
        RotoCurveContextWPtr _context;
    };

    /**
     * @brief The item whose transform knobs the Transform page shows and edits, or null.
     **/
    RotoDrawableItemPtr getTransformTiedItem() const;

    /**
     * @brief Sets center to getDefaultTransformCenter(), or else to the centre of the selected
     * items' bounding box, at the current time.
     **/
    void resetTransformCenter();

    /**
     * @brief Resets the transform knobs, except Interactive, to their defaults.
     **/
    void resetTransform();

    /**
     * @brief Runs the reset buttons of the Transform page. Returns false when k is not one of them.
     **/
    bool onTransformButtonPressed(const KnobI* k);

    /**
     * @brief The center an item's transform starts at, when the host has one; otherwise the item
     * takes the centre of its bounding box. MT-safe.
     **/
    virtual bool getDefaultTransformCenter(double /*time*/, double* /*x*/, double* /*y*/) const
    {
        return false;
    }

    /**
     * @brief The transform item is drawn and rendered with, from local, the one its own knobs
     * make. The host may replace local or compose it with transforms it holds. MT-safe.
     **/
    virtual void composeItemTransform(const RotoDrawableItem& item, double time, const Transform::Matrix3x3& local, Transform::Matrix3x3* matrix) const;

    /**
     * @brief Whether composeItemTransform() reads nothing but the ancestor layers' transform
     * knobs, which lets the overlay memoize item transforms over their knob generations.
     **/
    virtual bool composesOnlyLayerTransforms() const
    {
        return true;
    }

    /**
     * @brief Whether a layer's transform knobs move what is inside it, and the node's transform
     * knobs edit a selected layer's. False for a host that keeps layer transforms of its own.
     **/
    virtual bool layersOwnTransforms() const
    {
        return true;
    }

    /**
     * @brief The frame item's own transform applies in: the transforms of its ancestor layers,
     * outermost first. The identity when there are none or layersOwnTransforms() is false.
     **/
    void getParentLayersTransformAtTime(const RotoItem& item, double time, Transform::Matrix3x3* matrix) const;

    /**
     * @brief The frame the node's transform knobs edit in: the ancestor layers' transform of the
     * layer or item they show. Returns false, with the identity, when there is no such frame.
     * Main thread.
     **/
    bool getTransformKnobsFrameAtTime(double time, Transform::Matrix3x3* matrix) const;

    /**
     * @brief Whether a follow's fit may key item's own transform knobs. They only move item while no
     * other item's transform takes their place; when one does, the fit is keyed on item's points.
     **/
    virtual bool fitKeysOwnTransform(const RotoDrawableItem& /*item*/) const
    {
        return true;
    }

    /**
     * @brief The other items whose own transform knobs make up item's transform, such as a
     * transform link target. A follow keys them before item, so item's keys are converted through
     * the transform they end up with.
     **/
    virtual std::list<RotoItemPtr> getTransformSources(const RotoDrawableItem& /*item*/) const
    {
        return std::list<RotoItemPtr>();
    }

protected:
    /**
     * @brief False when the Transform page must not edit owner's transform, so selecting owner
     * leaves the page untied and disabled. See refreshTransformKnobTies().
     **/
    virtual bool pageEditsTransform(const RotoItem& /*owner*/) const
    {
        return true;
    }

    /**
     * @brief Ties the Transform page to the selection's one transform: the node's transform knobs
     * show the item's own knobs and edits on them reach those alone, when the selection holds
     * exactly one transform and it is one that pageEditsTransform() allows. A selected layer is
     * one transform, and an item inside it does not count. Where layersOwnTransforms(), a tied
     * layer's own knobs are shown and edited; otherwise the host edits it through the page. With
     * more than one transform selected, none, or one the page must not edit, nothing is tied and
     * the page is disabled, which hides the transform handle too. Main thread only.
     **/
    void refreshTransformKnobTies();

    void resetTransformInternal(const KnobDoublePtr& translate,
                                const KnobDoublePtr& scale,
                                const KnobDoublePtr& center,
                                const KnobDoublePtr& rotate,
                                const KnobDoublePtr& skewX,
                                const KnobDoublePtr& skewY,
                                const KnobBoolPtr& scaleUniform,
                                const KnobChoicePtr& skewOrder,
                                const KnobDoublePtr& extraMatrix);

    static void setCenterKnob(const KnobDoublePtr& center, double x, double y);

protected:
    void getItemsRegionOfDefinition(const std::list<RotoItemPtr>& items, double time, ViewIdx view, bool useGuiCurves, RectD* rod) const;

public:
    /**
     * @brief To be called when a change was made to trigger a new render.
     **/
    void evaluateChange();
    void evaluateChange_noIncrement();

    void incrementAge();

    /**
     *@brief Returns the age of the roto context
     **/
    U64 getAge();

    /**
     * @brief Hash of every item of the context, as rendered: the base layer, which folds its
     * children in order (see RotoItem::getContentHash()). Equal trees hash equal. Never 0.
     * MT-safe.
     **/
    U64 getContentHash() const;

    /**
     * @brief As getContentHash(), but blind to skipped, an item of the base layer. MT-safe.
     **/
    U64 getContentHashWithout(const RotoItem* skipped) const;

    virtual void toSerialization(Serialization::RotoContextSerialization* serialization) const;

    /**
     * @brief Must be called on a context that holds nothing but its base layer.
     **/
    virtual void fromSerialization(const Serialization::RotoContextSerialization& serialization);

    /**
     * @brief A self-contained text holding items, for pasting into any curve host. Each item is
     * written once: an item inside a layer that is also given comes with that layer, and the base
     * layer stands for its children. Throws std::runtime_error when encoding fails.
     **/
    virtual std::string serializeItems(const std::list<RotoItemPtr>& items) const;

    /**
     * @brief Inserts the items of a serializeItems() text at the top of layer, the base layer when
     * null, in their order, on the main thread. A name already used here gets a "_copy" suffix.
     * Strokes are dropped unless this is a paint host, and counted in droppedStrokes. Track links
     * are resolved by tracker and track names, and stay where they were when those are not found.
     * Returns the inserted items. Throws std::invalid_argument when blob cannot be read.
     **/
    virtual std::list<RotoItemPtr> pasteItems(const std::string& blob,
                                              const RotoLayerPtr& layer,
                                              int* droppedStrokes = nullptr);

    /**
     * @brief How many items pasteItems(blob) would insert at the top level, and in droppedStrokes
     * how many strokes it would drop. Returns 0 when blob cannot be read.
     **/
    int countPastableItems(const std::string& blob, int* droppedStrokes = nullptr) const;

protected:
    void itemsToSerialization(const std::list<RotoItemPtr>& items,
                              Serialization::RotoContextSerialization* serialization) const;

    /**
     * @brief The text of serialization, with its blobs inlined.
     **/
    std::string encodeItems(const Serialization::RotoContextSerialization& serialization) const;

    /**
     * @brief Throws std::invalid_argument when blob cannot be read.
     **/
    static Serialization::RotoContextSerialization decodeItems(const std::string& blob);

    /**
     * @brief The work of pasteItems() on a decoded text, without the render. names maps each
     * pasted item's name in the text to its name here.
     **/
    std::list<RotoItemPtr> pasteSerialization(const Serialization::RotoContextSerialization& serialization,
                                              const RotoLayerPtr& layer,
                                              std::map<std::string, std::string>* names,
                                              int* droppedStrokes);

    /**
     * @brief Appends what a subclass holds beside the items to getContentHash(). MT-safe.
     **/
    virtual void appendHostContentHash(ContentHasher& /*h*/) const
    {
    }

public:
    /**
     * @brief This must be called by the GUI whenever an item is selected. This is recursive for layers.
     **/
    void select(const RotoItemPtr& b, RotoItem::SelectionReasonEnum reason);
    void selectFromLayer(const RotoItemPtr& b, RotoItem::SelectionReasonEnum reason);

    /// for convenience
    void select(const std::list<RotoDrawableItemPtr>& beziers, RotoItem::SelectionReasonEnum reason);
    void select(const std::list<RotoItemPtr>& items, RotoItem::SelectionReasonEnum reason);

    /**
     * @brief This must be called by the GUI whenever an item is deselected. This is recursive for layers.
     **/
    void deselect(const RotoItemPtr& b, RotoItem::SelectionReasonEnum reason);

    /// for convenience
    void deselect(const std::list<BezierPtr>& beziers, RotoItem::SelectionReasonEnum reason);
    void deselect(const std::list<RotoItemPtr>& items, RotoItem::SelectionReasonEnum reason);

    void clearAndSelectPreviousItem(const RotoItemPtr& item, RotoItem::SelectionReasonEnum reason);

    void clearSelection(RotoItem::SelectionReasonEnum reason);

    /// only callable on main-thread
    void setKeyframeOnSelectedCurves();

    /// only callable on main-thread
    void removeKeyframeOnSelectedCurves();

    void removeAnimationOnSelectedCurves();

    /// only callable on main-thread
    void goToPreviousKeyframe();

    /// only callable on main-thread
    void goToNextKeyframe();

    /**
     * @brief Returns a list of the currently selected curves. Can only be called on the main-thread.
     **/
    std::list<RotoDrawableItemPtr> getSelectedCurves() const;

    /**
     * @brief Returns a const ref to the selected items. This can only be called on the main thread.
     **/
    const std::list<RotoItemPtr>& getSelectedItems() const;

    /**
     * @brief The selected items that are selected because a layer holding them is. MT-safe.
     **/
    std::list<RotoItemPtr> getItemsSelectedThroughLayer() const;

    /**
     * @brief Returns a list of all the curves in the order in which they should be rendered.
     * Non-active curves will not be inserted into the list.
     * MT-safe; reads getRenderOrder(), so it never waits on the context mutex.
     **/
    std::list<RotoDrawableItemPtr> getCurvesByRenderOrder(bool onlyActivated = true) const;

    /**
     * @brief Every drawable item under the base layer and its globally activated layers, in
     * render order, whatever the items' own activation, published at one value of
     * RotoItem::getStructureGeneration(). Weak, so a published order keeps no removed item alive.
     **/
    struct RenderOrder {
        U64 generation = 0;
        std::vector<RotoDrawableItemWPtr> items;
    };
    typedef std::shared_ptr<const RenderOrder> RenderOrderConstPtr;

    /**
     * @brief The published render order, rebuilt first when an item list or an activation changed
     * since it was published. A viewer paint reads it while render and mapper threads hold the
     * context mutex, so it takes only a lock around the pointer and the layers' own item locks.
     * MT-safe.
     **/
    RenderOrderConstPtr getRenderOrder() const;

    /**
     * @brief Locks the context mutex until the returned object is destroyed, as a render thread
     * holding it would. The object must be destroyed on the thread that called this.
     **/
    std::shared_ptr<void> holdContextMutexForTests() const;

    /**
     * @brief A digest of what the layers pass down into the content hashes of the items below
     * them: where each layer is, whether it is activated and its transform. MT-safe.
     **/
    U64 getLayersInheritedContentHash() const;

    int getNCurves() const;

    /**
     * @brief Whether the items' lifetime knobs are left out of RotoDrawableItem::isActivated(),
     * for a host whose strokes belong to no frame in particular. Not saved. MT-safe.
     **/
    void setIgnoreItemLifetimes(bool ignore)
    {
        _ignoreItemLifetimes.store(ignore);
    }

    bool getIgnoreItemLifetimes() const
    {
        return _ignoreItemLifetimes.load();
    }

    /**
     * @brief True for a node knob that mirrors the selected item's knob of the same name; its
     * animation belongs to the item, so the editors list it under the item instead.
     **/
    bool isItemProxyKnob(const KnobIPtr& knob) const;
    bool isItemProxyKnob(const KnobI* knob) const;

    NodePtr getNode() const;

    RotoLayerPtr getLayerByName(const std::string& n) const;

    /**
     * @brief The item of that script name in the subtree of any layer of getLayers(), or null.
     * Does not depend on how many items there are.
     **/
    RotoItemPtr getItemByName(const std::string& n) const;

    /**
     * @brief Keep getItemByName() in step with the item tree: RotoLayer calls the first two after
     * an item joins or leaves its list, and RotoItem the third after writing an item's script
     * name. Main thread, with no item mutex held.
     **/
    void onLayerItemAdded(const RotoLayer* layer, const RotoItemPtr& item);
    void onLayerItemRemoved(const RotoLayer* layer, const RotoItemPtr& item);
    void onItemScriptNameWritten(RotoItem* item);
    RotoItemPtr getLastInsertedItem() const;

#ifdef NATRON_ROTO_INVERTIBLE
    KnobBoolPtr getInvertedKnob() const;
#endif

    KnobColorPtr getColorKnob() const;

    KnobChoicePtr getMotionBlurTypeKnob() const;
    RotoItemPtr getLastItemLocked() const;
    RotoLayerPtr getDeepestSelectedLayer() const;

    void onItemLockedChanged(const RotoItemPtr& item, RotoItem::SelectionReasonEnum reason);

    void emitRefreshViewerOverlays();

    /**
     * @brief Tells the panel to re-read the columns the host's RotoCurvePanelHook adds for item,
     * or for every item if item is null.
     **/
    void emitItemPanelColumnsChanged(const RotoItemPtr& item);

    void getBeziersKeyframeTimes(std::list<double>* times) const;

    /**
     * @brief Returns the name of the node holding this item
     **/
    std::string getRotoNodeName() const;

    void onItemGloballyActivatedChanged(const RotoItemPtr& item);
    void onItemScriptNameChanged(const RotoItemPtr& item);
    void onItemLabelChanged(const RotoItemPtr& item);

    void onItemKnobChanged();

    void declarePythonFields();

    void changeItemScriptName(const std::string& oldFullyQualifiedName, const std::string& newFullyQUalifiedName);

    void declareItemAsPythonField(const RotoItemPtr& item);
    void removeItemAsPythonField(const RotoItemPtr& item);

    /**
     * @brief First searches through the selected layer which one is the deepest in the hierarchy.
     * If nothing is found, it searches through the selected items and find the deepest selected item's layer
     **/
    RotoLayerPtr findDeepestSelectedLayer() const;

    void dequeueGuiActions();

    /**
     * @brief Watches the tracks the linked points follow, their trackers and tracker nodes, so
     * edits re-render the node; refreshes the links' state and the warning naming missing
     * tracks. Called whenever links or items change, on the main thread.
     **/
    void refreshTrackLinkListeners();

    /**
     * @brief Tells the user that an edit of a point that follows a track was refused because ripple
     * edit is limited to some keyframes. The warning lasts until the ripple settings or the links
     * change. Main thread only.
     **/
    void warnBoundedRippleOnLinkedPoint();

    /**
     * @brief Records that an edit of a point was checked against the bounded ripple modes, and
     * whether it was refused. Main thread only.
     **/
    void noteRippleEditCheck(bool refused);

    /**
     * @brief How many edits noteRippleEditCheck() has seen refused and let through so far.
     **/
    void getRippleEditCheckCounts(quint64* refused,
                                  quint64* allowed) const;

    /**
     * @brief Points loaded links whose track object is unknown at their tracks, found by the
     * tracker node's fully qualified name and the track's script name. Called once every node
     * of a load or paste exists. Links that do not resolve keep their last centre.
     **/
    void resolveTrackLinks();

Q_SIGNALS:

    /**
     * Emitted when the selection is changed. The integer corresponds to the
     * RotoItem::SelectionReasonEnum enum.
     **/
    void selectionChanged(int);

    void restorationComplete();

    void itemInserted(int, int);

    void itemRemoved(const RotoItemPtr&, int);

    void refreshViewerOverlays();

    void itemLockedChanged(int reason);

    void itemGloballyActivatedChanged(const RotoItemPtr&);
    void itemScriptNameChanged(const RotoItemPtr&);
    void itemLabelChanged(const RotoItemPtr&);
    void itemPanelColumnsChanged(const RotoItemPtr&);

public Q_SLOTS:

    void onAutoKeyingChanged(bool enabled);

    void onFeatherLinkChanged(bool enabled);

    void onRippleEditChanged(bool enabled);

    void onProxyKnobValueChanged(ViewSpec view, int dimension, int reason);

    void onProxyKeyFrameMoved(ViewSpec view, int dimension, double oldTime, double newTime);

    void onProxyKeyFrameInterpolationChanged(double time, ViewSpec view, int dimension);

    void onProxyDerivativeMoved(double time, ViewSpec view, int dimension);

    void onProxyExpressionChanged(int dimension);

    void onProxyCurveChanged();

    void onMirroredItemKnobChanged();

    void onLifeTimeKnobValueChanged(ViewSpec, int, int);

private:
    std::list<BezierPtr> getTrackLinkedCurves() const;

    // Refreshes every link's state and the warning; with redraw, also invalidates the linked
    // curves and re-renders.
    void updateTrackLinks(bool redraw);

    /**
     * @brief With forwardEdits false, as for the children of a selected layer, edits on the node's
     * item knobs do not reach the item.
     **/
    // Change the selection only, and return whether they did: the caller then calls
    // refreshSelectionKnobs() once.
    bool selectInternal(const RotoItemPtr& b, bool forwardEdits = true);
    // As selectInternal() on each item in turn, with the node's item knobs made to show the
    // items in one pass at the end.
    bool selectItemsInternal(const std::list<RotoItemPtr>& items, bool forwardEdits);
    bool deselectInternal(RotoItemPtr b);
    void refreshSelectionKnobs();

    /**
     * @brief Makes the node's item knobs show item's own knobs, and follow them while it stays the
     * item they show. A null item stops the following.
     **/
    void mirrorItem(const RotoDrawableItemPtr& item);

    /**
     * @brief Leaves the node's item knobs as mirrorItem() on each of items in turn would, without
     * the work on the items whose shows a later item replaces.
     **/
    void mirrorItems(const std::vector<RotoDrawableItemPtr>& items);

    /**
     * @brief Makes the node's transform knobs show layer's, and follow them, instead of the
     * mirrored item's. A null layer gives them back to the mirrored item.
     **/
    void mirrorLayer(const RotoLayerPtr& layer);
    bool mirrorsKnob(const RotoDrawableItem& item, const KnobI* proxy) const;
    bool forwardsKnob(const RotoDrawableItem& item, const KnobI* proxy) const;

    /**
     * @brief The own knobs, of the selected items, that an edit on the node's item knob proxy is
     * replayed on.
     **/
    std::list<KnobIPtr> forwardTargets(const KnobIPtr& proxy) const;
    KnobIPtr proxyKnobNamed(const std::string& name) const;
    void connectProxyKnobs();
    void snapshotProxy(const KnobIPtr& proxy);
    void forwardDimensionEdit(const KnobIPtr& proxy, int dimension, ValueChangedReasonEnum reason, const std::list<KnobIPtr>& targets);
    void forwardProxyChange(const KnobIPtr& proxy, int reason);
    bool proxyDiffersFromBaseline(const KnobIPtr& proxy) const;

    /**
     * @brief Shows the mirrored item's knob in proxy again, then takes proxy's state as what has
     * been forwarded.
     **/
    void remirrorProxy(const KnobIPtr& proxy);

    /**
     * @brief Enables, and marks dirty, the node's item knobs from every selected item.
     **/
    void refreshProxyKnobStates();

    void restoreSavedSelection(const std::list<std::string>& selectedItemNames);

    void removeItemRecursively(const RotoItemPtr& item, RotoItem::SelectionReasonEnum reason);

    // Deselects item and every selected descendant; returns whether anything was selected.
    bool deselectRecursively(const RotoItemPtr& item);

    friend class RotoTreeRefreshScope;
    void beginTreeRefreshScope();
    void endTreeRefreshScope();

protected:
    // Inside a RotoTreeRefreshScope, records that the render tree needs a refresh, of the
    // relinked drawables alone if given, and returns true: the outermost scope then calls
    // onStructureChangedLocally() or onStructureChanged() once.
    bool deferTreeRefresh(const std::list<RotoDrawableItemPtr>* relinked);

private:
    // The getItemByName() index, with rotoContextMutex held.
    void indexItemNamesLocked(RotoItem* item);
    void unindexItemNamesLocked(RotoItem* item);
    void releaseIndexedNameLocked(const std::string& name, RotoItem* item);
    void addToLayersLocked(const RotoLayerPtr& layer);

    std::atomic<bool> _ignoreItemLifetimes { false };

protected:
    std::unique_ptr<RotoContextPrivate> _imp;
};

/**
 * @brief While one is alive, changes to the item hierarchy of context do not refresh its render
 * tree; when the outermost one is destroyed, by return or by exception, the tree is refreshed
 * once if anything changed. A refresh asked for while the context loads stays skipped. Main
 * thread only.
 **/
class RotoTreeRefreshScope {
public:
    explicit RotoTreeRefreshScope(const RotoCurveContextPtr& context);
    ~RotoTreeRefreshScope();

    RotoTreeRefreshScope(const RotoTreeRefreshScope&) = delete;
    RotoTreeRefreshScope& operator=(const RotoTreeRefreshScope&) = delete;

private:
    RotoCurveContextPtr _context;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoCurveContext_h
