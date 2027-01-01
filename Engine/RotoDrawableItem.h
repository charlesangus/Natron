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

#ifndef Engine_RotoDrawableItem_h
#define Engine_RotoDrawableItem_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <set>
#include <string>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QObject>
#include <QMutex>
#include <QMetaType>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "Global/GlobalDefines.h"
#include "Engine/FitCurve.h"
#include "Engine/CacheEntryHolder.h"
#include "Engine/RotoItem.h"
#include "Engine/Knob.h"
#include "Engine/ViewIdx.h"
#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @class A base class for all items made by the roto context
 **/

/**
 * @brief Base class for all drawable items
 **/
struct RotoDrawableItemPrivate;
class RotoDrawableItem
    : public RotoItem
      , public CacheEntryHolder
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    RotoDrawableItem(const RotoCurveContextPtr& context,
                     const std::string& name,
                     const RotoLayerPtr& parent,
                     bool isStroke);

    virtual ~RotoDrawableItem();

    /**
     * @brief Routes the item's knob changes to rotoKnobChanged(). createNodes() does it too.
     **/
    void observeKnobChanges();

    void createNodes(bool connectNodes = true);

    void setNodesThreadSafetyForRotopainting();

    void refreshNodesConnections();

    /**
     * @brief The drawable that renders just before this one: the next drawable below it in its
     * layer, else the one below its layer in the parent layer, and so on up to the paint tree
     * root. Layers below the item at the same level are stepped over, not descended into.
     **/
    RotoDrawableItem* findPreviousInHierarchy();

    /**
     * @brief Whether the paint tree last pointed this item's internal nodes at layerID, and the
     * record of it. Main thread only.
     **/
    bool isRenderTreeRetargetedTo(const std::string& layerID) const;
    void setRenderTreeRetargetedTo(const std::string& layerID);

    virtual void clone(const RotoItem*  other) OVERRIDE;

    void toSerialization(Serialization::RotoDrawableItemSerialization* serialization) const;
    void fromSerialization(const Serialization::RotoDrawableItemSerialization& serialization);

    /**
     * @brief When deactivated the spline will not be taken into account when rendering, neither will it be visible on the viewer.
     * If isGloballyActivated() returns false, this function will return false as well.
     **/
    bool isActivated(double time) const;
    void setActivated(bool a, double time);

    /**
     * @brief The opacity of the curve
     **/
    double getOpacity(double time) const;
    void setOpacity(double o, double time);

    /**
     * @brief The distance of the feather is the distance from the control point to the feather point plus
     * the feather distance returned by this function.
     **/
    double getFeatherDistance(double time) const;
    void setFeatherDistance(double d, double time);
    int getNumKeyframesFeatherDistance() const;

    /**
     * @brief The fall-off rate: 0.5 means half color is faded at half distance.
     **/
    double getFeatherFallOff(double time) const;
    void setFeatherFallOff(double f, double time);

    /**
     * @brief The color that the GUI should use to draw the overlay of the shape
     **/
    void getOverlayColor(double* color) const;
    void setOverlayColor(const double* color);
    bool getInverted(double time) const;
    void getColor(double time, double* color) const;
    void setColor(double time, double r, double g, double b);

    int getCompositingOperator() const;

    void setCompositingOperator(int op);

    std::string getCompositingOperatorToolTip() const;
    KnobBoolPtr getActivatedKnob() const;
    KnobDoublePtr getFeatherKnob() const;
    KnobDoublePtr getFeatherFallOffKnob() const;
    KnobDoublePtr getOpacityKnob() const;
    KnobBoolPtr getInvertedKnob() const;
    KnobChoicePtr getOperatorKnob() const;
    KnobColorPtr getColorKnob() const;
    KnobDoublePtr getCenterKnob() const;
    KnobIntPtr getLifeTimeFrameKnob() const;
    KnobDoublePtr getBrushSizeKnob() const;
    KnobDoublePtr getBrushHardnessKnob() const;
    KnobDoublePtr getBrushSpacingKnob() const;
    KnobDoublePtr getBrushEffectKnob() const;
    KnobDoublePtr getBrushVisiblePortionKnob() const;
    KnobBoolPtr getPressureOpacityKnob() const;
    KnobBoolPtr getPressureSizeKnob() const;
    KnobBoolPtr getPressureHardnessKnob() const;
    KnobBoolPtr getBuildupKnob() const;
    KnobIntPtr getTimeOffsetKnob() const;
    KnobChoicePtr getTimeOffsetModeKnob() const;
    KnobChoicePtr getBrushSourceTypeKnob() const;
    KnobDoublePtr getBrushCloneTranslateKnob() const;
    KnobDoublePtr getMotionBlurAmountKnob() const;
    KnobDoublePtr getShutterOffsetKnob() const;
    KnobDoublePtr getShutterKnob() const;
    KnobChoicePtr getShutterTypeKnob() const;

    void setKeyframeOnAllTransformParameters(double time);

    virtual const std::list<KnobIPtr>& getKnobs() const OVERRIDE FINAL;

    /**
     * @brief Adds a knob the hosting effect owns on this item: it is saved, copied and hashed
     * like the item's own knobs. Call from EffectInstance::onCurveItemCreated() only.
     **/
    void addHostKnob(const KnobIPtr& knob);

    /**
     * @brief The item's bounding box at time. Renders pass useGuiCurves false: a shape edited during
     * a render has a GUI side the render must not see until it is written back.
     **/
    virtual RectD getBoundingBox(double time, bool useGuiCurves) const = 0;

    /**
     * @brief The item's transform as drawn and rendered: its own, through the context's
     * composeItemTransform().
     **/
    void getTransformAtTime(double time, Transform::Matrix3x3* matrix) const;

    /**
     * @brief getTransformAtTime() for overlays, memoized while time, the item's knobs generation,
     * its ancestor layers and their knobs generations stay the same. Evaluated in full on every call
     * when one of those transform knobs has an expression, a link, a driver or another read outside
     * itself, or when the context composes more than the layers' transforms.
     * Returns an id of the result: an equal id means the same matrix, and a full evaluation always
     * gets a new id. Main thread.
     **/
    U64 getOverlayTransformAtTime(double time, Transform::Matrix3x3* matrix) const;

    /**
     * @brief The transform the item's own knobs make.
     **/
    void getLocalTransformAtTime(double time, Transform::Matrix3x3* matrix) const;

    /**
     * @brief Set the transform at the given time
     **/
    void setTransform(double time, double tx, double ty, double sx, double sy, double centerX, double centerY, double rot, double skewX, double skewY);

    void setExtraMatrix(bool setKeyframe, double time, const Transform::Matrix3x3& mat);

    /**
     * @brief Keys the translation alone, whatever the auto-key setting, and leaves the item's other
     * transform knobs as they are.
     **/
    void setTranslateKeyframe(double time, double tx, double ty);

    NodePtr getEffectNode() const;
    NodePtr getMergeNode() const;
    NodePtr getTimeOffsetNode() const;
    NodePtr getFrameHoldNode() const;

    /**
     * @brief Whether getContentHash() may have changed since the last call, by the item's own
     * state: geometry, knobs, activation, parent layer and whatever it reads live. What the
     * ancestor layers pass down is not covered. Each call takes in the state it compares, so it
     * answers for the paint tree hash walk alone, which calls it under its mutex.
     **/
    bool takeContentHashChange();

    void resetNodesThreadSafety();
    void deactivateNodes();
    void activateNodes();
    void disconnectNodes();

    virtual std::string getCacheID() const OVERRIDE FINAL;

    void resetTransformCenter();

    ImagePtr renderMaskFromStroke(const ImageLayerDesc& components,
                                  const double time,
                                  const ViewIdx view,
                                  const ImageBitDepthEnum depth,
                                  const unsigned int mipmapLevel,
                                  const RectD& rotoNodeSrcRod);

    /**
     * @brief Whether the mask is the same at every frame: no keyframed point or feather, no
     * animated, expression-driven or linked render-hashed knob, no track link and no per-shape
     * motion blur. Activation and lifetime are left out, since an inactive item renders as an
     * identity. Memoized against getContentHash(). MT-safe.
     **/
    bool isMaskFrameInvariant() const;

    /**
     * @brief Whether the item renders the same at every frame: its mask is frame invariant and it
     * is active at every frame or at none. MT-safe.
     **/
    bool isFrameInvariant() const;

private:
    bool isMaskFrameInvariant(U64 contentHash) const;
    bool computeMaskFrameInvariant() const;

    ImagePtr renderMaskInternal(const RectI& roi,
                                const ImageLayerDesc& components,
                                const double startTime,
                                const double endTime,
                                const double timeStep,
                                const double time,
                                const bool inverted,
                                const ImageBitDepthEnum depth,
                                const unsigned int mipmapLevel,
                                const std::list<std::list<std::pair<Point, double>>>& strokes,
                                const ImagePtr& image);

Q_SIGNALS:

    void invertedStateChanged();

    void overlayColorChanged();

    void shapeColorChanged();

    void compositingOperatorChanged(ViewSpec, int, int);

public Q_SLOTS:


    void onRotoKnobChanged(ViewSpec, int, int);

protected:

    void rotoKnobChanged(const KnobIPtr& knob, ValueChangedReasonEnum reason);

    virtual void onTransformSet(double /*time*/) {}

    void addKnob(const KnobIPtr& knob);

    virtual void appendLiveContentHash(ContentHasher& h) const OVERRIDE;

    /**
     * @brief Whether appendLiveContentHash() reads state no generation of the item covers, so
     * that its hash may change with nothing of the item changing. False by default.
     **/
    virtual bool readsUntrackedContentState() const
    {
        return false;
    }

private:
    void serializeKnobs(std::list<Serialization::KnobSerialization>* knobs) const;

    /**
     * @brief Applies saved knobs and overlay color, then pushes the knob values onto the
     * item's internal nodes.
     **/
    void restoreSavedKnobs(const std::list<Serialization::KnobSerialization>& knobs,
                           const double overlayColor[4]);

    std::unique_ptr<RotoDrawableItemPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoDrawableItem_h
