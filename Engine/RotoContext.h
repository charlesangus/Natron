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

#ifndef Engine_RotoContext_h
#define Engine_RotoContext_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <list>
#include <set>
#include <string>
#include <utility>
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
#include "Engine/FitCurve.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoStrokeDabs.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

//Small RAII class that properly destroys the cairo image upon destruction
class CairoImageWrapper
{
public:

    CairoImageWrapper()
        : cairoImg(0)
        , ctx(0)
    {
    }

    CairoImageWrapper(cairo_surface_t* img,
                      cairo_t* context)
        : cairoImg(img)
        , ctx(context)
    {
    }

    ~CairoImageWrapper();

    cairo_surface_t* cairoImg;
    cairo_t* ctx;
};

/**
 * @class The curve context of Roto and RotoPaint: on top of the curves, it holds the strokes, the
 * Stroke, Clone and Transform pages, and the internal tree of nodes that renders the items.
 **/
class RotoContext
    : public RotoCurveContext {
    Q_OBJECT

    struct MakeSharedEnabler;

    RotoContext(const NodePtr& node);

public:
    static RotoContextPtr create(const NodePtr& node);

    virtual ~RotoContext();

    RotoStrokeItemPtr makeStroke(RotoStrokeType type,
                                 const std::string& baseName,
                                 bool clearSel);

    virtual void onItemCreated(const RotoDrawableItemPtr& item, bool connectNodes) OVERRIDE;

    virtual void onStructureChanged() OVERRIDE;

    virtual void onStructureChangedLocally(const std::list<RotoDrawableItemPtr>& relinked) OVERRIDE;

    /**
     * @brief Returns true if  all items have the same compositing operator and there are only strokes or bezier (because they
     * are not masked)
     **/
    bool isRotoPaintTreeConcatenatable() const;

    static bool isRotoPaintTreeConcatenatableInternal(const std::list<RotoDrawableItemPtr>& items, int* blendingMode);

    void clearViewersLastRenderedStrokes();

    void resetCloneTransformCenter();

    void resetTransformsCenter(bool doClone, bool doTransform);

    void resetCloneTransform();

public:
    /**
     * @brief Rebuilds the connection between nodes used internally by the rotopaint tree
     * To be called whenever changes position in the hierarchy or when one gets removed/inserted
     **/
    void refreshRotoPaintTree();

    /**
     * @brief Points the layer knob of every node of the rotopaint tree at the layer the
     * RotoPaint node targets, so the tree renders that plane in place.
     **/
    void retargetRotoPaintTree();

    void onRotoPaintInputChanged(const NodePtr& node);

    void getRotoPaintTreeNodes(NodesList* nodes) const;

    /**
     * @brief Appends the paint tree nodes whose content hash may have changed since the last
     * call: every node when all is set or a layer changed what it passes down to the items
     * below it, otherwise only the nodes of the items whose own state changed. Only for the hash
     * mark walk, which calls it under its mutex.
     **/
    void appendPaintTreeHashDependents(NodesList* nodes, bool all);

    NodePtr getRotoPaintBottomMergeNode() const;

    /**
     * @brief The global Merges a concatenated tree of items composites them with, first to
     * bottom, each one's B the one before it; empty when items do not concatenate.
     **/
    NodesList getRotoPaintMergeChain(const std::list<RotoDrawableItemPtr>& items) const;

    void setWhileCreatingPaintStrokeOnMergeNodes(bool b);

    /**
     * @brief When finishing a stroke with the paint brush, we need to re-render it because the interpolation of the curve
     * will be much smoother with more points than what it was during painting.
     * Returns at once; onLanded runs on the main thread once a viewer has uploaded that render's frame, once the render
     * ends without a frame, or at once (queued) when no viewer renders it. Must be called on the main thread.
     **/
    void evaluateNeatStrokeRender(const std::function<void()>& onLanded);

    bool mustDoNeatRender() const;

    /**
     * @brief Called with true by the render that takes the pending neat render, and with false when that render ends.
     * Returns true when the call with true took the neat render.
     **/
    bool setIsDoingNeatRender(bool doing);

    /**
     * @brief Called by the neat render once its frame is handed to the viewer: the render ends, and lands when
     * noteNeatRenderDisplayed() is called, or after a timeout should the frame never reach the screen. Any thread.
     **/
    void notifyNeatRenderFrameProduced();

    /**
     * @brief Called by the viewer once it has uploaded the neat render's frame, so the next paint shows it. Main thread only.
     **/
    void noteNeatRenderDisplayed();

    bool isDoingNeatRender() const;

    void s_breakMultiStroke() { Q_EMIT breakMultiStroke(); }

    /**
     * @brief Records that the viewer now shows the stroke rendered up to point index age of its sub-stroke multiStrokeIndex.
     * Main thread only.
     **/
    void noteStrokeDisplayed(const RotoStrokeItemPtr& stroke, int multiStrokeIndex, int age);

    /**
     * @brief The last point index of the given sub-stroke that a viewer shows, or -1.
     **/
    int getDisplayedStrokeAge(const RotoStrokeItemPtr& stroke, int multiStrokeIndex) const;

private:
    void onNeatRenderLanded();

    // With relinked, only those of the tree's drawables have their connections refreshed and
    // their nodes retargeted; the global Merges are always rewired.
    void refreshRotoPaintTreeInternal(const std::list<RotoDrawableItemPtr>* relinked);

    // Points the nodes of items, and the global Merges, at the layer the node targets; unless
    // force, skips those already pointed at it. When the tree was last pointed at that layer,
    // only the nodes of changed, if given, are looked at.
    void retargetRotoPaintTreeItems(const std::list<RotoDrawableItemPtr>& items,
                                    const std::list<RotoDrawableItemPtr>* changed,
                                    bool force);

public:
    bool knobChanged(KnobI* k,
                     ValueChangedReasonEnum reason,
                     ViewSpec view,
                     double time,
                     bool originatedFromMainThread);

    static bool allocateAndRenderSingleDotStroke(int brushSizePixel, double brushHardness, double alpha, CairoImageWrapper& wrapper);

Q_SIGNALS:

    /**
     * @brief Signalled when the gui should force a new stroke to be added
     **/
    void breakMultiStroke();

private:
    NodePtr createGlobalMergeNode();
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoContext_h
