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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "CurveNetExportTarget.h"

#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobItemOwner.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

class KnobTarget
    : public CurveNetExportTarget {
public:
    KnobTarget(const KnobIPtr& knob,
               int dimension)
        : _knob(knob)
        , _identity(knob.get(), dimension)
        , _dimension(dimension)
    {
    }

    virtual Identity getIdentity() const OVERRIDE FINAL
    {
        return _identity;
    }

    virtual std::shared_ptr<const void> lock() const OVERRIDE FINAL
    {
        return _knob.lock();
    }

    // A deleted parameter loses its handler at once, but lives on while anything still holds it.
    virtual bool isGone() const OVERRIDE FINAL
    {
        const KnobIPtr knob = _knob.lock();

        return !knob || !knob->getSignalSlotHandler();
    }

    virtual bool isValid() const OVERRIDE FINAL
    {
        const KnobIPtr knob = _knob.lock();

        return knob && (_dimension >= 0) && (_dimension < knob->getDimension());
    }

    // Null for a knob that is not a node's or one of its items', such as one of the project.
    virtual NodePtr getOwnerNode() const OVERRIDE FINAL
    {
        const KnobIPtr knob = _knob.lock();
        if (!knob) {
            return NodePtr();
        }
        if (const std::shared_ptr<KnobItemOwner> item = KnobHelper::getItemOwner(knob.get())) {
            return item->getItemNode();
        }
        const EffectInstance* const effect = dynamic_cast<const EffectInstance*>(knob->getHolder());

        return effect ? effect->getNode() : NodePtr();
    }

    virtual QObject* getLifetimeObject() const OVERRIDE FINAL
    {
        const KnobIPtr knob = _knob.lock();

        return knob ? knob->getSignalSlotHandler().get() : nullptr;
    }

    virtual std::string getPath() const OVERRIDE FINAL
    {
        const KnobIPtr knob = _knob.lock();

        return knob ? CurveNetKnobPaths::dimensionPath(*knob, _dimension) : std::string();
    }

    virtual std::string getCurveName() const OVERRIDE FINAL
    {
        const KnobIPtr knob = _knob.lock();

        return knob ? CurveNetKnobPaths::curveName(*knob, _dimension) : std::string();
    }

    virtual KnobIPtr getKnob(int* dimension) const OVERRIDE FINAL
    {
        *dimension = _dimension;

        return _knob.lock();
    }

    virtual bool install(const KnobValueOverridePtr& valueOverride) const OVERRIDE FINAL
    {
        const KnobIPtr knob = _knob.lock();
        KnobHelper* const helper = dynamic_cast<KnobHelper*>(knob.get());

        return helper && helper->setValueOverride(_dimension, valueOverride);
    }

private:
    const KnobIWPtr _knob;
    const Identity _identity;
    const int _dimension;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
CurveNetExportTarget::isSameAs(const CurveNetExportTarget& other) const
{
    if (&other == this) {
        return true;
    }
    const std::shared_ptr<const void> object = lock();

    return (getIdentity() == other.getIdentity()) && object && (object == other.lock());
}

CurveNetExportTargetPtr
CurveNetExportTarget::ofKnob(const KnobIPtr& knob,
                             int dimension)
{
    return knob ? std::make_shared<const KnobTarget>(knob, dimension) : CurveNetExportTargetPtr();
}

NATRON_NAMESPACE_EXIT
