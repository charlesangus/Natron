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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetExportTarget_h
#define Engine_Nodes_Network_CurveNet_CurveNetExportTarget_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QObject>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One value a curve can drive: a dimension of a knob, or a component of something else that
 * takes a KnobValueOverride, such as a coordinate of a shape's point. CurveNetExports installs
 * overrides through it and CurveNetKnobDrivers records who drives it.
 *
 * Main thread only, except getIdentity().
 **/
class CurveNetExportTarget {
public:
    /// Tells targets apart. The address must not be dereferenced: the object may be gone.
    struct Identity {
        const void* address = nullptr;
        int index = 0;

        Identity() { }

        /// A dimension of a knob.
        Identity(const KnobI* knob,
                 int dimension)
            : address(knob)
            , index(dimension)
        {
        }

        /// A component index of an object that is not a knob.
        static Identity ofObject(const void* object,
                                 int index)
        {
            Identity identity;
            identity.address = object;
            identity.index = index;

            return identity;
        }

        bool operator<(const Identity& other) const
        {
            return (address < other.address) || ((address == other.address) && (index < other.index));
        }

        bool operator==(const Identity& other) const
        {
            return (address == other.address) && (index == other.index);
        }

        bool operator!=(const Identity& other) const
        {
            return !(*this == other);
        }
    };

    virtual ~CurveNetExportTarget() { }

    virtual Identity getIdentity() const = 0;

    /// Named with getIdentity() in driver change notices, so that a search can watch all the
    /// targets of one object, every point of a shape for instance, through one identity.
    virtual Identity getGroupIdentity() const { return getIdentity(); }

    /// The object it is a part of, null once destroyed. Two targets of one identity are the same
    /// only while they lock the same object: an address can be reused.
    virtual std::shared_ptr<const void> lock() const = 0;

    /// Whether it can never take a value again: destroyed, or deleted while something holds it.
    virtual bool isGone() const = 0;

    /// Whether it exists at all, a dimension in range for instance.
    virtual bool isValid() const = 0;

    /// The node it belongs to, null for none, a project parameter for instance.
    virtual NodePtr getOwnerNode() const = 0;

    /// Destroyed when the target goes, null for none.
    virtual QObject* getLifetimeObject() const = 0;

    /// Names it in messages: Node.parameter.x, Node.item.parameter.
    virtual std::string getPath() const = 0;

    /// The name of the curve it takes when curves are matched by name: translate_x.
    virtual std::string getCurveName() const = 0;

    /// The knob it is a dimension of, null for another kind.
    virtual KnobIPtr getKnob(int* dimension) const = 0;

    /// What else it depends on, to look for a cycle through: a knob's own links are followed
    /// already.
    virtual void appendDependencies(std::vector<std::pair<KnobIPtr, int>>* /*dimensions*/) const { }

    /// Makes it give the override's values, null for its own again. False when it cannot.
    virtual bool install(const KnobValueOverridePtr& valueOverride) const = 0;

    /// Whether other is this target.
    bool isSameAs(const CurveNetExportTarget& other) const;

    static std::shared_ptr<const CurveNetExportTarget> ofKnob(const KnobIPtr& knob, int dimension);
};

typedef std::shared_ptr<const CurveNetExportTarget> CurveNetExportTargetPtr;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetExportTarget_h
