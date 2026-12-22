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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetNode_h
#define Engine_Nodes_Network_CurveNet_CurveNetNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

// The page addCurvePage() adds, and its knobs.
#define kCurveNetNodePage "Curve"
#define kCurveNetNodeParamRange "curveRange"
#define kCurveNetNodeParamStart "start"
#define kCurveNetNodeParamEnd "end"
#define kCurveNetNodeParamOverrideSampleRate "overrideSampleRate"
#define kCurveNetNodeParamSampleRate "sampleRate"
#define kCurveNetNodeParamInterpolation "interpolation"
#define kCurveNetNodeParamExtendLeft "extendLeft"
#define kCurveNetNodeParamExtendRight "extendRight"
#define kCurveNetNodeParamDefaultValue "defaultValue"
#define kCurveNetNodeParamUseDefaultValue "useDefaultValue"

// The choices of curveRange, in order.
enum class CurveNetRangeMode {
    ProjectRange,
    Custom,
};

/**
 * @brief The values of one knob dimension over a cook's samples: one value when it is the same at
 * every time, one per sample otherwise.
 **/
struct CurveNetKnobValues {
    std::vector<double> values;

    double operator[](std::size_t sample) const
    {
        return (values.size() == 1) ? values[0] : values[sample];
    }
};

/**
 * @brief The base of every node of a curve network: a network node that cooks a
 * CurveNetSampleSet over a range of frames.
 *
 * A cook has two steps, run by whoever schedules it:
 *  1. Main thread: note Node::getHashMarkCount(), then call resolveCookSettings(). It resolves
 *     what comes from the project (range, frame rate) and from the Curve page, all of which is
 *     one value for the whole cook.
 *  2. Any one worker thread, never a render thread: cook() with a CurveNetCookContext made of those
 *     settings and the upstream sets.
 * The result is good only if the hash mark count, read again on the main thread, has not moved.
 * The content hash covers all a cook reads: the knobs, the inputs, the project frame rate, and the
 * project range when dependsOnProjectFrameRange().
 *
 * What cook() may read of the node, live, from the worker:
 *  - Its attribute knobs, through readValue(), readText() and sampleKnob(). Each read is safe while
 *    the user edits, but two reads may fall on either side of an edit. A cook must therefore cope
 *    with any combination of values without crashing or looping forever; the wrong result it may
 *    give is dropped, since an edit moves the hash mark count.
 *  - Nothing else that the main thread changes. A node with state beyond its knobs, such as a list
 *    of knobs that grows or a resolved target, must publish it from the main thread as an
 *    immutable object swapped atomically, and take one copy of the pointer in cook().
 * Knob::getValue() is not allowed in a cook: it reads at the timeline's current frame, which the
 * content hash does not cover. Expressions take the Python lock, so nothing may wait for a cook
 * while holding it.
 *
 * A node that passesFirstInputThrough() is not cooked: its set is its first input's, shared.
 *
 * An expression that fails at some frames only changes its validity, which the content hash covers,
 * during every cook. Whoever schedules cooks must not start over for that alone: a failed cook
 * whose node was not edited stands.
 *
 * cook() sets no knob, posts no message and keeps nothing on the node; it reports through its
 * return value and *error only. Two cooks of a node may overlap when a cancelled one is still
 * winding down.
 **/
class CurveNetNode
    : public NetworkNode {
public:
    explicit CurveNetNode(NodePtr node);

    virtual ~CurveNetNode();

    /**
     * @brief Which form of the Curve page a node has.
     *  - Generator: the range, the sample rate, and the interpolation, extend modes and default
     *    value of the curves the node makes.
     *  - Operator: no range or rate, which each curve keeps from its input; Interpolation, Extend
     *    Left and Extend Right each start with From Input, their default, and Default Value
     *    applies only when Use Default Value is on.
     **/
    enum class CurvePageKind {
        Generator,
        Operator,
    };

    /**
     * @brief Adds the Curve page and its attributes to layout. A layout without it cooks the
     * project range at the project frame rate, with CurveNetCookSettings' other defaults.
     **/
    static void addCurvePage(NetworkNodeLayout* layout,
                             CurvePageKind kind = CurvePageKind::Generator);

    /**
     * @brief Resolves the settings of a cook. The fromInput flags are set for what an Operator
     * Curve page leaves at From Input and cleared for a Generator page, and an Operator page's
     * range is the project's. False, with *error (may be null) set, for a range
     * that ends before it starts, a sample rate or project frame rate that is not positive, a
     * value that is not finite, more samples than can be numbered exactly, or a failing
     * expression. Main thread.
     **/
    bool resolveCookSettings(CurveNetCookSettings* settings,
                             std::string* error) const;

    /**
     * @brief True when the node's set is the one its first input reads, or an empty one with
     * nothing connected there, whatever the node's other knobs and inputs hold. By default that is
     * a disabled node: by its own disable knob or that of a group around it, all of which the
     * content hash covers. Being one value for the whole cook, the disable knob is read at frame 1
     * when it has an expression. The lifetime is ignored: a cook covers all frames at once.
     * Main thread.
     **/
    virtual bool passesFirstInputThrough() const WARN_UNUSED_RETURN;

    /**
     * @brief Computes the node's curves into *out, an empty set. False when it failed, with
     * *error set, or when it stopped because context.isCancelled(), whatever *error holds; *out is
     * then to be dropped. It polls for cancelling at least every kCurveNetCookCancelInterval
     * samples. Memory running out throws std::bad_alloc, which the caller reports. Neither pointer
     * is null.
     **/
    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error)
        = 0;

    /**
     * @brief True unless curveRange is Custom. Any thread; it evaluates no expression, and
     * answers true for a curveRange that has one.
     **/
    virtual bool dependsOnProjectFrameRange() const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief Cancels the node's cooks and, blocking, waits for them. Any thread but one that cooks.
     **/
    virtual void quitBackgroundWork(bool blocking) OVERRIDE;

protected:
    /**
     * @brief An override calls this one first, then disableAnimation() on each of its attributes
     * that is one value for the whole cook, such as a type or a seed.
     **/
    virtual void initializeKnobs() OVERRIDE;

    virtual void onKnobsLoaded() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    void disableAnimation(const std::string& attribute);

    /**
     * @brief Enables or disables an attribute's knob, leaving a linked one disabled: its value is
     * edited where it is linked to. Main thread.
     **/
    void setAttributeEnabled(const char* attribute,
                             bool enabled);

    /**
     * @brief The value of an attribute that is one value for the whole cook, a choice being its
     * index. An expression on it is evaluated at frame 1, whatever the current frame, so the
     * result depends only on what the content hash covers. False, with *error set, when the
     * expression fails or the attribute has no numeric knob. Any thread.
     **/
    bool readValue(const std::string& attribute,
                   double* value,
                   std::string* error,
                   int dimension = 0) const;

    /// readValue() of a text attribute.
    bool readText(const std::string& attribute,
                  std::string* text,
                  std::string* error) const;

    /**
     * @brief readText() of a text knob that is not an attribute, such as one a node adds in
     * blocks.
     **/
    static bool readTextKnob(const KnobIPtr& knob,
                             std::string* text,
                             std::string* error);

    /**
     * @brief Reads a dimension of a numeric knob over the samples of context: at each sample's
     * frame when it is animated, driven or has an expression, itself or through the knob it is
     * linked to, and once otherwise. False when cancelled, or with *error set when knob is not
     * numeric or its expression fails at a sample, the first of which ends the read.
     **/
    static bool sampleKnob(const CurveNetCookContext& context,
                           const KnobIPtr& knob,
                           int dimension,
                           CurveNetKnobValues* values,
                           std::string* error);

private:
    void refreshCurvePageEnabled();
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetNode_h
