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

#ifndef Engine_RotoLayer_h
#define Engine_RotoLayer_h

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
#include "Engine/RotoItem.h"
#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @class A base class for all items made by the roto context
 **/

/**
 * @class A RotoLayer is a group of RotoItem. This allows the context to sort
 * and build hierarchies of layers.
 * Children items are rendered in reverse order of their ordering in the children list
 * i.e: the last item will be rendered first, etc...
 * Visually, in the GUI the top-most item of a layer corresponds to the first item in the children list
 **/
struct RotoLayerPrivate;
class RotoLayer
    : public RotoItem
{
public:
    RotoLayer(const RotoCurveContextPtr& context,
              const std::string& name,
              const RotoLayerPtr& parent);

    RotoLayer(const RotoLayer& other) = delete;
    RotoLayer& operator=(const RotoLayer& other) = delete;

    virtual ~RotoLayer();

    virtual void clone(const RotoItem* other) OVERRIDE;

    void toSerialization(Serialization::RotoLayerSerialization* serialization) const;

    /**
     * @brief Creates the saved children, beziers, strokes and layers, inside this layer.
     **/
    void fromSerialization(const Serialization::RotoLayerSerialization& serialization);

    ///only callable on the main-thread
    ///No check is done to figure out if the item already exists in this layer
    ///this is up to the caller responsibility
    void addItem(const RotoItemPtr& item, bool declareToPython = true);

    ///Inserts the item into the layer before the indicated index.
    ///The same restrictions as addItem are applied.
    void insertItem(const RotoItemPtr& item, int index);

    ///only callable on the main-thread
    void removeItem(const RotoItemPtr& item);

    ///Returns the index of the given item in the layer, or -1 if not found
    int getChildIndex(const RotoItemPtr& item) const;

    ///only callable on the main-thread
    const std::list<RotoItemPtr>& getItems() const;

    ///MT-safe
    std::list<RotoItemPtr> getItems_mt_safe() const;

    /// MT-safe; no copy of the list
    bool hasItems_mt_safe() const;

    /**
     * @brief The first drawable after item in this layer's list, skipping layers, or null when
     * there is none or item is not in this layer. MT-safe; does not depend on the list's length.
     **/
    RotoDrawableItem* findDrawableBelow(const RotoItem* item) const;

    /**
     * @brief The item after item in this layer's list, or null when item is the last or not in
     * this layer. MT-safe; does not depend on the list's length.
     **/
    RotoItemPtr getItemBelow(const RotoItem* item) const;

    /**
     * @brief Adds a knob the hosting effect owns on this layer: it is saved, copied and hashed
     * with the layer, and a change to it re-renders the host. Call from
     * EffectInstance::onCurveLayerCreated() only, before the layer is loaded or cloned into.
     **/
    void addHostKnob(const KnobIPtr& knob);

    // Only added by addHostKnob(), before the layer is shared, so reading them is MT-safe.
    const std::list<KnobIPtr>& getHostKnobs() const;

    KnobIPtr getHostKnobByName(const std::string& name) const;

    /**
     * @brief The layer's transform knobs, named like a shape's. They move everything inside the
     * layer.
     **/
    virtual const std::list<KnobIPtr>& getKnobs() const OVERRIDE FINAL;

    /**
     * @brief The transform the layer's own knobs make.
     **/
    void getLocalTransformAtTime(double time, Transform::Matrix3x3* matrix) const;

    /**
     * @brief The layer's own transform after those of its ancestor layers, when the context
     * composes layer transforms; otherwise the identity.
     **/
    void getTransformAtTime(double time, Transform::Matrix3x3* matrix) const;

    /**
     * @brief Moves with every content change of the layer's transform knobs: values, keys,
     * expressions, links and drivers. MT-safe.
     **/
    U64 getKnobsGeneration() const;

    /**
     * @brief Whether the layer's own transform at a time follows from its knobs' content and that
     * time alone, for the knobs generation given: false when a knob has an expression, a link, a
     * driver or any other read outside itself. Main thread.
     **/
    bool transformFollowsKnobsContent(U64 knobsGeneration) const;

    /**
     * @brief Appends the hash of the layer's transform knobs.
     **/
    void appendTransformContentHash(ContentHasher& h) const;

    /**
     * @brief As getContentHash(), but blind to skipped, one of the layer's items. MT-safe.
     **/
    U64 getContentHashWithout(const RotoItem* skipped) const;

protected:
    virtual void appendLiveContentHash(ContentHasher& h) const OVERRIDE;

private:
    void appendLiveContentHashWithout(ContentHasher& h,
                                      const RotoItem* skipped) const;
    void onTransformKnobChanged();

private:

    std::unique_ptr<RotoLayerPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoLayer_h
