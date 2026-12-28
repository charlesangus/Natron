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
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

namespace CurveNetExportFlag {
class Follower;
}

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
    Unbounded,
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
 * CurveNetSampleSet over a range of frames, under the contract of CurveNetCookable. What cook()
 * reads of its attribute knobs goes through readValue(), readText() and sampleKnob().
 **/
class CurveNetNode
    : public NetworkNode,
      public CurveNetCookable {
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
    virtual bool resolveCookSettings(CurveNetCookSettings* settings,
                                     std::string* error) const OVERRIDE;

    /**
     * @brief Checks settings, which hold a frame rate, a range and a sample rate, as
     * resolveCookSettings() does and sets their sample count. False, with *error (may be null)
     * set, when they cannot be cooked. Any thread.
     **/
    static bool checkCookSettings(CurveNetCookSettings* settings,
                                  std::string* error);

    /**
     * @brief Moves the range of the settings of an unbounded cook onto demand: the samples run
     * from the last sample position at or before demand's start to the first at or after its end,
     * on the grid of positions the nominal range starts, so that a frame lands on the same sample
     * whatever is asked. A strided demand keeps every so many positions of that grid, as many as
     * fit in its step, and lowers the sample rate to match (CurveNetCookSettings::sampleStride).
     * An empty demand keeps the nominal range. Settings that are not unbounded
     * are left as they are. False, with *error (may be null) set, as for checkCookSettings().
     * Any thread.
     **/
    static bool applyDemand(CurveNetCookSettings* settings,
                            const CurveNetDemand& demand,
                            std::string* error);

    /**
     * @brief The frames of input that the node reads for output: a generator whose range is its
     * own reads that range, whatever is asked of it, and other nodes read the frames asked of
     * them. Operators that read other frames override it. Main thread.
     **/
    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE;

    /**
     * @brief True when the node's set is the one its first input reads, or an empty one with
     * nothing connected there, whatever the node's other knobs and inputs hold. By default that is
     * a disabled node: by its own disable knob or that of a group around it, all of which the
     * content hash covers. Being one value for the whole cook, the disable knob is read at frame 1
     * when it has an expression. The lifetime is ignored: a cook covers all frames at once.
     * Main thread.
     **/
    virtual bool passesFirstInputThrough() const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief Computes the node's curves into *out, an empty set. False when it failed, with
     * *error set, or when it stopped because context.isCancelled(), whatever *error holds; *out is
     * then to be dropped. It polls for cancelling at least every kCurveNetCookCancelInterval
     * samples. Memory running out throws std::bad_alloc, which the caller reports. Neither pointer
     * is null.
     **/
    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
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

    /// An override calls this one for a reader knob that is not its own.
    virtual void onReadDependenciesChanged(const KnobIPtr& reader,
                                           int dimension,
                                           KnobReadDependencyChangeEnum change,
                                           const std::string& oldName,
                                           const std::string& newName) OVERRIDE;

    virtual void onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                               const NodesList& pasted) OVERRIDE;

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
     * @brief For an onNodesPasted() override: rewrites the text attribute holds as
     * CurveNetKnobPaths::retargetPastedPaths() does when it holds parameter paths, or as
     * retargetPastedNode() does when it holds a node path. A linked attribute, or one with an
     * expression, is left alone. Main thread.
     **/
    void retargetPastedAttribute(const std::string& attribute,
                                 bool parameterPaths,
                                 const std::map<std::string, std::string>& oldNewScriptNames,
                                 const NodesList& pasted);

private:
    void refreshCurvePageEnabled();

    std::unique_ptr<CurveNetExportFlag::Follower> _exportFlag;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetNode_h
