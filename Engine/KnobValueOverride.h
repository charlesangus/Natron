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

#ifndef Engine_KnobValueOverride_h
#define Engine_KnobValueOverride_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <memory>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

class ContentHasher;
class CurveNetSampleSet;

/**
 * @brief A value that replaces a knob dimension's own at every time, while it is set on the
 * dimension (KnobHelper::setValueOverride()): keys, expression, driver, link and static value stay
 * as they are and stop having any effect. The knob is never written.
 *
 * An additive override (isAdditive()) instead adds its value to what the dimension would read
 * without it, so its keys, expression, driver, link and static value keep their effect.
 *
 * Immutable and MT-safe: renders read it from any thread. To change what it gives, set a new one.
 **/
class KnobValueOverride {
public:
    virtual ~KnobValueOverride() { }

    /**
     * @brief The value at time, and true; false when there is none yet, in which case the knob
     * reads as it would without the override. Any thread.
     **/
    virtual bool valueAt(double time, double* out) const = 0;

    /**
     * @brief Everything valueAt() depends on, including whether it has a value at all. Two
     * overrides appending the same give the same values. Any thread.
     **/
    virtual void appendContentHash(ContentHasher& h) const = 0;

    /**
     * @brief False only when valueAt() gives a value, the same one, at every time, so the knob
     * needs no refresh when the frame changes. Any thread.
     **/
    virtual bool variesOverTime() const
    {
        return true;
    }

    /**
     * @brief True when valueAt() is an offset added to the dimension's own value rather than a
     * value replacing it. Any thread.
     **/
    virtual bool isAdditive() const
    {
        return false;
    }

    /**
     * @brief For a plot of the values: the set of curves they are read from and the index of the
     * curve read in it, and true; false when they come from no such set. Main thread.
     **/
    virtual bool getSampledCurve(std::shared_ptr<const CurveNetSampleSet>* /*set*/,
                                 std::size_t* /*index*/) const
    {
        return false;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_KnobValueOverride_h
