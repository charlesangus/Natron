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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetKeyed_h
#define Engine_Nodes_Network_CurveNet_CurveNetKeyed_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_KEYED "curve_Keyed"

#define kCurveNetKeyedParamIn "in"

// The user page holding the curves, one animated double knob each, named after its curve.
#define kCurveNetKeyedPage "keyedCurves"

NATRON_NAMESPACE_ENTER

/**
 * @brief Makes curves from keyframes it holds: each curve is an animated knob of its own, named
 * after the curve, on the Keyed Curves page, so it shows in the Curve Editor and is saved, loaded,
 * copied and undone with the node. A curve's value at a sample is its knob's value at the frame of
 * the sample, and an input, when connected, is added to the curves of the same name.
 *
 * The editing calls below run on the main thread. Each is one undo step, or part of the step its
 * caller has open.
 **/
class CurveNetKeyed
    : public CurveNetNode {
public:
    struct Key {
        double frame;
        double value;
    };

    typedef std::vector<std::pair<std::string, std::vector<Key>>> CurveKeys;

    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetKeyed(NodePtr node);

    virtual ~CurveNetKeyed();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// A name a curve can have: a parameter name that no knob of this node has, except its own curve's.
    bool isValidCurveName(const std::string& name,
                          std::string* error) const WARN_UNUSED_RETURN;

    /// The curves, in the order they were made.
    std::vector<std::string> getCurveNames() const;

    KnobDoublePtr getCurveKnob(const std::string& name) const;

    /// Makes the curves that are missing, with no keys. False, with *error set and nothing made, for an invalid name.
    bool addCurves(const std::vector<std::string>& names,
                   std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief Sets keys on curves, making the missing ones first. A key replaces the one at its
     * frame and keeps the others. False, with *error set and nothing changed, for an invalid name.
     **/
    bool setKeys(const CurveKeys& keys,
                 std::string* error) WARN_UNUSED_RETURN;

    /// Removes the keys of a curve whose frames are in [first, last]. False when there is no such curve.
    bool removeKeys(const std::string& name,
                    double first,
                    double last);

    /// Removes every key of a curve, which then holds 0. False when there is no such curve.
    bool clearCurve(const std::string& name);

    /// False when there is no such curve.
    bool removeCurve(const std::string& name);

    void clear();

protected:
    /// The curves are the node's output, so an undo or a load that brings them back must not reuse a
    /// cook made without them.
    virtual void onUserKnobsChanged() OVERRIDE FINAL;

private:
    struct Curves {
        std::vector<std::string> names;
        std::vector<KnobIPtr> knobs;
    };

    KnobPagePtr curvesPage(bool create);

    void onCurvesChanged();

    /// The curve knobs are a list that grows on the main thread, so cook() reads this copy of it.
    void publishCurves();

    std::shared_ptr<const Curves> getPublishedCurves() const;

    mutable std::mutex _curvesMutex;
    std::shared_ptr<const Curves> _curves;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetKeyedPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetKeyed_h
