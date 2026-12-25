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

#ifndef Engine_ParameterWrapper_h
#define Engine_ParameterWrapper_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

/**
 * @brief Simple wrap for the Knob class that is the API we want to expose to the Python
 * Engine module.
 **/

#include <map>
#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER;
NATRON_PYTHON_NAMESPACE_ENTER;

// Python writes bypass the enabled state the GUI honours, so every Python entry point that
// modifies a node calls this: it raises a ValueError and returns false for a read-only node.
bool checkHolderIsEditable(const KnobHolder* holder);

/**
 * @brief Raises a RuntimeError saying that the named object ("node", "parameter") no longer exists.
 **/
void raiseNoLongerExists(const char* what);

/**
 * @brief Python handles only hold weak references, so a script can keep one past the node or parameter
 * it stands for, which a project reset or load deletes. Every binding method resolves its object through
 * this: it returns null and raises a RuntimeError when the object is gone. A binding whose return value
 * takes ownership must check for the null before Shiboken's ownership transfer, which clears the error.
 **/
template <typename T>
std::shared_ptr<T>
lockOrRaise(const std::weak_ptr<T>& handle,
            const char* what)
{
    std::shared_ptr<T> object = handle.lock();

    if (!object) {
        raiseNoLongerExists(what);
    }

    return object;
}

/**
 * @brief True if handle never referred to an object, as opposed to referring to one that was deleted.
 **/
template <typename T>
bool
isUnsetReference(const std::weak_ptr<T>& handle)
{
    const std::weak_ptr<T> unset;

    return !handle.owner_before(unset) && !unset.owner_before(handle);
}

class Param
{
    friend class ItemBase;

protected:
    KnobIWPtr _knob;

    // The node holding the roto item whose knob this is; null for any other knob.
    NodeWPtr _itemNode;

    bool checkIsEditable() const;

    /**
     * @brief False, with a RuntimeError raised, when an exported network curve gives dimension,
     * or any dimension for -1: a script's edit there would be stored but never seen. A call that
     * sets every dimension at once is refused whole, so that a script either sees all its values
     * written or an error with none written.
     **/
    bool checkIsNotDriven(int dimension) const WARN_UNUSED_RETURN;

    /**
     * @brief recordPythonKnobEdit() for knob, a knob of this parameter.
     **/
    bool recordEdit(const KnobIPtr& knob) const WARN_UNUSED_RETURN;

public:

    Param(const KnobIPtr& knob);

    virtual ~Param();

    KnobIPtr getInternalKnob() const { return _knob.lock(); }

    /**
     * @brief getInternalKnob() through lockOrRaise().
     **/
    KnobIPtr getLiveKnob() const { return lockOrRaise(_knob, "parameter"); }

    /**
     * @brief Returns the parent of this parameter if any. If the parameter has no parent it is assumed to be a top-level
     * param of the effect.
     **/
    Param* getParent() const;

    /**
     * @brief Returns the number of dimensions that the parameter have.
     * For example a size integer parameter could have 2 dimensions: width and height.
     **/
    int getNumDimensions() const;

    /**
     * @brief Returns the name of the Param internally. This is the identifier that allows the Python programmer
     * to find and identify a specific Param.
     **/
    QString getScriptName() const;

    /**
     * @brief Returns the label of the Param as shown on the GUI.
     **/
    QString getLabel() const;

    /**
     * @brief Set the icon file-path that should be used for the button.
     * This can only be called right away after the parameter has been created.
     **/
    void setIconFilePath(const QString& icon);

    /**
     * @brief Returns the type of the parameter. The list of known type is:
     * "Int" "Bool" "Double" "Button" "Choice" "Color" "String" "Group" "Page" "Parametric" "InputFile" "OutputFile" "Path"
     **/
    QString getTypeName() const;

    /**
     * @brief Returns the help that describes the parameter, its effect, etc...
     **/
    QString getHelp() const;
    void setHelp(const QString& help);

    /**
     * @brief Returns true if this parameter is visible in the user interface, false if it is hidden.
     **/
    bool getIsVisible() const;

    /**
     * @brief Set the visibility of the parameter
     **/
    void setVisible(bool visible);

    void setVisibleByDefault(bool visible);

    /**
     * @brief Returns whether the given dimension is enabled, i.e: whether the user can interact with it or not.
     **/
    bool getIsEnabled(int dimension = 0) const;

    /**
     * @brief Set the given dimension enabledness
     **/
    void setEnabled(bool enabled, int dimension = 0);

    void setEnabledByDefault(bool enabled = 0);

    /**
     * @brief Returns whether this parameter is persistent or not. A persistent parameter will be saved into the project.
     **/
    bool getIsPersistent() const;

    /**
     * @brief Set the parameter persistency.
     **/
    void setPersistent(bool persistent);

    /**
     * @brief Returns whether the parameter forces a new evaluation when its value changes. An evaluation is typically
     * a request for a re-render of the current frame.
     **/
    bool getEvaluateOnChange() const;

    /**
     * @brief Set whether this Param evaluates on change.
     **/
    void setEvaluateOnChange(bool eval);

    /**
     * @brief Returns whether the parameter type can animate or not. For example a button parameter cannot animate.
     * This is "static" (per parameter type property) and does not mean the same thing that getIsAnimationEnabled().
     * A parameter can have the function getCanAnimate() return true but getIsAnimationEnabled() return false.
     **/
    bool getCanAnimate() const;

    /**
     * @brief Returns whether this parameter can animate.
     **/
    bool getIsAnimationEnabled() const;
    void setAnimationEnabled(bool e);

    /**
     * @brief The fully qualified name of the network node whose exported curve gives dimension,
     * or None when no curve drives it. A driven dimension reads the curve's value and refuses
     * edits; edit the curve in the network or turn its export off. A set(...) of every dimension
     * raises, writing none, when any is driven: set the others one dimension at a time.
     **/
    QString getCurveDriver(int dimension = 0) const;

    /**
     * @brief Controls whether the next parameter defined after this parameter should add a new line or not.
     **/
    bool getAddNewLine();
    void setAddNewLine(bool a);

    /**
     * @brief Copies all the content of the other param: animation, expression and value.
     * The parameters must be compatible types. E.g: you cannot copy
     * a StringParam to an IntParam but you can convert a Doubleparam to an IntParam.
     **/
    bool copy(Param* other, int dimension = -1);

    /**
     * @brief Links this parameter two-way to other: an edit of either one reaches the other. This parameter
     * takes other's value, animation and expression. thisDimension -1 links every dimension the two have in
     * common one-to-one, or every dimension of this parameter to otherDimension when that is not -1.
     * Returns False if the types are not compatible or nothing was linked.
     **/
    bool linkTo(Param* other, int thisDimension = -1, int otherDimension = -1);

    /**
     * @brief Unlinks the parameter from the parameters it is linked to, keeping its current value, animation
     * and expression. relink() links it back. Raises ValueError if the parameter is an alias or has aliases:
     * those links cannot be broken. Returns False if the parameter was not linked.
     **/
    bool unlink();

    /**
     * @brief Links the parameter back to the parameters unlink() unlinked it from, discarding its own value,
     * animation and expression for theirs. Returns False if there was nothing to link back to.
     **/
    bool relink();

    /**
     * @brief Whether the dimension is linked to another parameter, or any dimension for -1.
     **/
    bool isLinked(int dimension = -1) const;

    /**
     * @brief Returns a pseudo-random number. This will always be the same for the same time on the timeline.
     * The version with the seed can be used to retrieve the same value for 2 successive randoms, or at different time frames.
     **/
    double random(double min = 0., double max = 1.) const;
    double random(double min, double max, double time, unsigned int seed = 0) const;

    int randomInt(int min, int max);
    int randomInt(int min, int max, double time, unsigned int seed = 0) const;

    /**
     * @brief Returns the raw value of the curve at the given dimension at the given time. Note that
     * if there's an expression this will not return the value of the expression but the value of the animation curve
     * if there is any.
     **/
    double curve(double time, int dimension = 0) const;

    bool setAsAlias(Param* other);

protected:

    /**
     * @brief Adds this Param as a dependency of the given Param. This is used mainly by the GUI to notify the user
     * when a dependency (through expressions) is destroyed (because the holding node has been removed).
     * You should not call this directly.
     **/
    void _addAsDependencyOf(int fromExprDimension, Param* param, int thisDimension);
};


class AnimatedParam
    : public Param
{
public:

    AnimatedParam(const KnobIPtr& knob);

    virtual ~AnimatedParam();

    /**
     * @brief Returns whether the given dimension has animation or not. A dimension is considered to have an animation when it has
     * at least 1 keyframe.
     **/
    bool getIsAnimated(int dimension = 0) const;

    /**
     * @brief Returns the number of keyframes for the given dimension.
     **/
    int getNumKeys(int dimension = 0) const;

    /**
     * @brief Returns the index of the keyframe at the given time for the given dimension.
     * Returns -1 if no keyframe could be found at the given time.
     **/
    int getKeyIndex(double time, int dimension = 0) const;

    /**
     * @brief Set in 'time' the time of the keyframe at the given index for the given dimension.
     * This function returns true if a keyframe was found at the given index, false otherwise.
     **/
    bool getKeyTime(int index, int dimension, double* time) const;

    /**
     * @brief Removes the keyframe at the given time and dimension if it matches any.
     **/
    void deleteValueAtTime(double time, int dimension = 0);

    /**
     * @brief Removes all animation for the given dimension.
     **/
    void removeAnimation(int dimension = 0);

    /**
     * @brief Compute the derivative at time as a double
     **/
    double getDerivativeAtTime(double time, int dimension = 0) const;

    /**
     * @brief Compute the integral of dimension from time1 to time2 as a double
     **/
    double getIntegrateFromTimeToTime(double time1, double time2, int dimension = 0) const;

    /**
     * @brief Get the current global time in the parameter context. Most generally this is the time on the timeline,
     * but when multiple frames are being rendered at different times, this is the time of the frame being rendered
     * by the caller thread.
     **/
    int getCurrentTime() const;

    /**
     * @brief Set an expression on the Param. This is a Python script, see documentation for more infos.
     * An empty expr clears it. Either way the change is evaluated: the node re-renders and its
     * param-changed callback runs with userEdited False, as for setValue, on every set. Inside a
     * begin/endChanges batch only the render request is held back, and it is posted once by the
     * outermost endChanges. Setting what is already set, or clearing an empty expression, changes
     * nothing and evaluates nothing.
     **/
    bool setExpression(const QString& expr, bool hasRetVariable, int dimension = 0);
    QString getExpression(int dimension, bool* hasRetVariable) const;

    /**
     * @brief Drives the dimension, or every dimension for -1, from a loop variable ("loop.t",
     * "loops.<name>.t", ...): it goes from start to end as the variable goes from 0 to 1, eased
     * by "linear", "smooth" or "curve" (an identity curve). False if the parameter cannot be
     * driven or the easing is unknown.
     **/
    bool setDriver(const QString& variable, double start, double end, const QString& easing = QString(), int dimension = -1);
    bool removeDriver(int dimension = -1);
    bool hasDriver(int dimension = 0) const;
    QString getDriverVariable(int dimension = 0) const;
    /**
     * @brief The driver's start and end at the current frame.
     **/
    double getDriverStart(int dimension = 0) const;
    double getDriverEnd(int dimension = 0) const;
    double getDriverStartAtTime(double time, int dimension = 0) const;
    double getDriverEndAtTime(double time, int dimension = 0) const;

    /**
     * @brief The number of keys on the driver's start or end, 0 for a constant one.
     **/
    int getDriverStartKeyCount(int dimension = 0) const;
    int getDriverEndKeyCount(int dimension = 0) const;
    QString getDriverEasing(int dimension = 0) const;

    bool setInterpolationAtTime(double time, Natron::KeyframeTypeEnum interpolation, int dimension = 0);

    /**
     * @brief Reads the interpolation, derivatives and weights of the keyframe at the given time.
     * A weight is the handle's extent in time as a fraction of the segment on that side; keys that
     * are neither Free nor Broken always have the default 1/3. Python gets the tuple
     * (interpolation, left, right, leftWeight, rightWeight). With no keyframe at that time, or a
     * dimension out of range, a Python ValueError is set and false is returned.
     * The output pointers default to null only so that Python can omit the dimension; the
     * interpolation is an int so that the binding only meets pointers to primitive types.
     **/
    bool getKeyTangents(double time,
                        int dimension = 0,
                        int* interpolation = 0,
                        double* leftDerivative = 0,
                        double* rightDerivative = 0,
                        double* leftWeight = 0,
                        double* rightWeight = 0) const;

    /**
     * @brief Sets both derivatives and weights of the keyframe at the given time, as dragging its
     * handles in the curve editor does: a Broken key stays Broken, any other becomes Free when the
     * derivatives are equal and Broken otherwise. Sets a Python ValueError when there is no
     * keyframe at that time, the dimension is out of range, a derivative is not finite or a weight
     * is outside [0.01, 0.99].
     **/
    void setKeyTangents(double time,
                        double leftDerivative,
                        double rightDerivative,
                        double leftWeight = 1. / 3.,
                        double rightWeight = 1. / 3.,
                        int dimension = 0);
};

/**
 * @brief Small helper struct that is returned by the get() function of all params type
 * so the user can write stuff like myParam.get().x
 **/
struct Int2DTuple
{
    int x, y;
};

struct Int3DTuple
{
    int x, y, z;
};

struct Double2DTuple
{
    double x, y;
};

struct Double3DTuple
{
    double x, y, z;
};

struct ColorTuple
{
    double r, g, b, a; //< Color params are 4-dimensional
};

class IntParam
    : public AnimatedParam
{
protected:
    KnobIntWPtr _intKnob;

public:

    IntParam(const KnobIntPtr& knob);

    virtual ~IntParam();

    /**
     * @brief Convenience function that calls getValue() for all dimensions and store them in a tuple-like struct.
     **/
    int get() const;
    int get(double frame) const;

    /**
     * @brief Convenience functions for multi-dimensional setting of values
     **/
    void set(int x);
    void set(int x, double frame);

    /**
     * @brief Returns the value held by the parameter. If it is animated, getValueAtTime
     * will be called instead at the current's timeline position.
     **/
    int getValue(int dimension = 0) const;

    /**
     * @brief Set the value held by the parameter. If it is animated
     * this function will either add a new keyframe or modify a keyframe already existing at the current time.
     **/
    void setValue(int value, int dimension = 0);

    /**
     * @brief If this parameter is animated for the given dimension, this function returns a value interpolated between the
     * 2 keyframes surrounding the given time. If time is exactly one keyframe then the value of the keyframe is returned.
     * If this parameter is not animated for the given dimension, then this function returns the same as getValue(int)
     **/
    int getValueAtTime(double time, int dimension = 0) const;

    /**
     * @brief Set a new keyframe on the parameter at the given time. If a keyframe already exists, it will modify it.
     **/
    void setValueAtTime(int value, double time, int dimension = 0);

    /**
     * @brief Set the default value for the given dimension
     **/
    void setDefaultValue(int value, int dimension = 0);

    /**
     * @brief Return the default value for the given dimension
     **/
    int getDefaultValue(int dimension = 0) const;

    /**
     * @brief Restores the default value for the given dimension
     **/
    void restoreDefaultValue(int dimension = 0);

    /**
     * @brief Set the minimum possible value for the given dimension. The minimum will not limit the user on the GUI, i.e: he/she
     * will still be able to input values smaller than the minimum, but values returned by getValue() or getValueAtTime() will
     * return a value clamped to it.
     **/
    void setMinimum(int minimum, int dimension = 0);

    /**
     * @brief Get the minimum for the given dimension.
     **/
    int getMinimum(int dimension = 0) const;

    /**
     * @brief Set the maximum possible value for the given dimension. The maximum will not limit the user on the GUI, i.e: he/she
     * will still be able to input values greater than the maximum, but values returned by getValue() or getValueAtTime() will
     * return a value clamped to it.
     **/
    void setMaximum(int maximum, int dimension = 0);

    /**
     * @brief Get the minimum for the given dimension.
     **/
    int getMaximum(int dimension = 0) const;

    /**
     * @brief Set the minimum to be displayed on a slider if this parameter has a slider.
     **/
    void setDisplayMinimum(int minimum, int dimension = 0);

    /**
     * @brief Get the display minimum for the given dimension
     **/
    int getDisplayMinimum(int dimension) const;

    /**
     * @brief Set the maximum to be displayed on a slider if this parameter has a slider.
     **/
    void setDisplayMaximum(int maximum, int dimension = 0);

    /**
     * @brief Get the display maximum for the given dimension
     **/
    int getDisplayMaximum(int dimension) const;

    /**
     * @brief Adds this Param as a dependency of the given Param. This is used mainly by the GUI to notify the user
     * when a dependency (through expressions) is destroyed (because the holding node has been removed).
     * You should not call this directly.
     **/
    int addAsDependencyOf(int fromExprDimension, Param* param, int thisDimension);
};

class Int2DParam
    : public IntParam
{
public:

    Int2DParam(const KnobIntPtr& knob)
        : IntParam(knob) {}

    virtual ~Int2DParam() {}

    Int2DTuple get() const;
    Int2DTuple get(double frame) const;
    void set(int x, int y);
    void set(int x, int y, double frame);

private:
    void set(int x);
};

class Int3DParam
    : public Int2DParam
{
public:

    Int3DParam(const KnobIntPtr& knob)
        : Int2DParam(knob) {}

    virtual ~Int3DParam() {}

    Int3DTuple get() const;
    Int3DTuple get(double frame) const;
    void set(int x, int y, int z);
    void set(int x, int y, int z, double frame);

private:
    void set(int x);
    void set(int x, int y);
};


class DoubleParam
    : public AnimatedParam
{
protected:
    KnobDoubleWPtr _doubleKnob;

public:

    DoubleParam(const KnobDoublePtr& knob);

    virtual ~DoubleParam();

    /**
     * @brief Convenience function that calls getValue() for all dimensions and store them in a tuple-like struct.
     **/
    double get() const;
    double get(double frame) const;

    /**
     * @brief Convenience functions for multi-dimensional setting of values
     **/
    void set(double x);
    void set(double x, double frame);

    /**
     * @brief Returns the value held by the parameter. If it is animated, getValueAtTime
     * will be called instead at the current's timeline position.
     **/
    double getValue(int dimension = 0) const;

    /**
     * @brief Set the value held by the parameter. If it is animated
     * this function will either add a new keyframe or modify a keyframe already existing at the current time.
     **/
    void setValue(double value, int dimension = 0);

    /**
     * @brief If this parameter is animated for the given dimension, this function returns a value interpolated between the
     * 2 keyframes surrounding the given time. If time is exactly one keyframe then the value of the keyframe is returned.
     * If this parameter is not animated for the given dimension, then this function returns the same as getValue(int)
     **/
    double getValueAtTime(double time, int dimension = 0) const;

    /**
     * @brief Set a new keyframe on the parameter at the given time. If a keyframe already exists, it will modify it.
     **/
    void setValueAtTime(double value, double time, int dimension = 0);

    /**
     * @brief Set the default value for the given dimension
     **/
    void setDefaultValue(double value, int dimension = 0);

    /**
     * @brief Return the default value for the given dimension
     **/
    double getDefaultValue(int dimension = 0) const;

    /**
     * @brief Restores the default value for the given dimension
     **/
    void restoreDefaultValue(int dimension = 0);

    /**
     * @brief Set the minimum possible value for the given dimension. The minimum will not limit the user on the GUI, i.e: he/she
     * will still be able to input values smaller than the minimum, but values returned by getValue() or getValueAtTime() will
     * return a value clamped to it.
     **/
    void setMinimum(double minimum, int dimension = 0);

    /**
     * @brief Get the minimum for the given dimension.
     **/
    double getMinimum(int dimension = 0) const;

    /**
     * @brief Set the maximum possible value for the given dimension. The maximum will not limit the user on the GUI, i.e: he/she
     * will still be able to input values greater than the maximum, but values returned by getValue() or getValueAtTime() will
     * return a value clamped to it.
     **/
    void setMaximum(double maximum, int dimension = 0);

    /**
     * @brief Get the minimum for the given dimension.
     **/
    double getMaximum(int dimension = 0) const;

    /**
     * @brief Set the minimum to be displayed on a slider if this parameter has a slider.
     **/
    void setDisplayMinimum(double minimum, int dimension = 0);

    /**
     * @brief Get the display minimum for the given dimension
     **/
    double getDisplayMinimum(int dimension) const;

    /**
     * @brief Set the maximum to be displayed on a slider if this parameter has a slider.
     **/
    void setDisplayMaximum(double maximum, int dimension = 0);

    /**
     * @brief Get the display maximum for the given dimension
     **/
    double getDisplayMaximum(int dimension) const;

    /**
     * @brief Adds this Param as a dependency of the given Param. This is used mainly by the GUI to notify the user
     * when a dependency (through expressions) is destroyed (because the holding node has been removed).
     * You should not call this directly.
     **/
    double addAsDependencyOf(int fromExprDimension, Param* param, int thisDimension);
};

class Double2DParam
    : public DoubleParam
{
public:

    Double2DParam(const KnobDoublePtr& knob)
        : DoubleParam(knob) {}

    virtual ~Double2DParam() {}

    Double2DTuple get() const;
    Double2DTuple get(double frame) const;
    void set(double x, double y);
    void set(double x, double y, double frame);

    void setUsePointInteract(bool use);
    void setCanAutoFoldDimensions(bool can);
};

class Double3DParam
    : public Double2DParam
{
public:

    Double3DParam(const KnobDoublePtr& knob)
        : Double2DParam(knob) {}

    virtual ~Double3DParam() {}

    Double3DTuple get() const;
    Double3DTuple get(double frame) const;
    void set(double x, double y, double z);
    void set(double x, double y, double z, double frame);
};


class ColorParam
    : public AnimatedParam
{
protected:
    KnobColorWPtr _colorKnob;

public:

    ColorParam(const KnobColorPtr& knob);

    virtual ~ColorParam();

    /**
     * @brief Convenience function that calls getValue() for all dimensions and store them in a tuple-like struct.
     **/
    ColorTuple get() const;
    ColorTuple get(double frame) const;

    /**
     * @brief Convenience functions for multi-dimensional setting of values
     **/
    void set(double r, double g, double b, double a);
    void set(double r, double g, double b, double a, double frame);


    /**
     * @brief Returns the value held by the parameter. If it is animated, getValueAtTime
     * will be called instead at the current's timeline position.
     **/
    double getValue(int dimension = 0) const;

    /**
     * @brief Set the value held by the parameter. If it is animated
     * this function will either add a new keyframe or modify a keyframe already existing at the current time.
     **/
    void setValue(double value, int dimension = 0);

    /**
     * @brief If this parameter is animated for the given dimension, this function returns a value interpolated between the
     * 2 keyframes surrounding the given time. If time is exactly one keyframe then the value of the keyframe is returned.
     * If this parameter is not animated for the given dimension, then this function returns the same as getValue(int)
     **/
    double getValueAtTime(double time, int dimension = 0) const;

    /**
     * @brief Set a new keyframe on the parameter at the given time. If a keyframe already exists, it will modify it.
     **/
    void setValueAtTime(double value, double time, int dimension = 0);

    /**
     * @brief Set the default value for the given dimension
     **/
    void setDefaultValue(double value, int dimension = 0);

    /**
     * @brief Return the default value for the given dimension
     **/
    double getDefaultValue(int dimension = 0) const;

    /**
     * @brief Restores the default value for the given dimension
     **/
    void restoreDefaultValue(int dimension = 0);

    /**
     * @brief Set the minimum possible value for the given dimension. The minimum will not limit the user on the GUI, i.e: he/she
     * will still be able to input values smaller than the minimum, but values returned by getValue() or getValueAtTime() will
     * return a value clamped to it.
     **/
    void setMinimum(double minimum, int dimension = 0);

    /**
     * @brief Get the minimum for the given dimension.
     **/
    double getMinimum(int dimension = 0) const;

    /**
     * @brief Set the maximum possible value for the given dimension. The maximum will not limit the user on the GUI, i.e: he/she
     * will still be able to input values greater than the maximum, but values returned by getValue() or getValueAtTime() will
     * return a value clamped to it.
     **/
    void setMaximum(double maximum, int dimension = 0);

    /**
     * @brief Get the minimum for the given dimension.
     **/
    double getMaximum(int dimension = 0) const;

    /**
     * @brief Set the minimum to be displayed on a slider if this parameter has a slider.
     **/
    void setDisplayMinimum(double minimum, int dimension = 0);

    /**
     * @brief Get the display minimum for the given dimension
     **/
    double getDisplayMinimum(int dimension) const;

    /**
     * @brief Set the maximum to be displayed on a slider if this parameter has a slider.
     **/
    void setDisplayMaximum(double maximum, int dimension = 0);

    /**
     * @brief Get the display maximum for the given dimension
     **/
    double getDisplayMaximum(int dimension) const;

    /**
     * @brief Adds this Param as a dependency of the given Param. This is used mainly by the GUI to notify the user
     * when a dependency (through expressions) is destroyed (because the holding node has been removed).
     * You should not call this directly.
     **/
    double addAsDependencyOf(int fromExprDimension, Param* param, int thisDimension);
};

class ChoiceParam
    : public AnimatedParam
{
protected:
    KnobChoiceWPtr _choiceKnob;

public:

    ChoiceParam(const KnobChoicePtr& knob);

    virtual ~ChoiceParam();

    /**
     * @brief Convenience function that calls getValue() for all dimensions and store them in a tuple-like struct.
     **/
    int get() const;
    int get(double frame) const;

    /**
     * @brief Convenience functions for multi-dimensional setting of values
     **/
    void set(int x);
    void set(int x, double frame);

    /*
     * @brief Set the value from label if it exists.
     * The label will be compared without case sensitivity to existing entries. If it's not found, nothing is done.
     */
    void set(const QString& label);

    /**
     * @brief Returns the value held by the parameter. If it is animated, getValueAtTime
     * will be called instead at the current's timeline position.
     **/
    int getValue() const;

    /**
     * @brief Set the value held by the parameter. If it is animated
     * this function will either add a new keyframe or modify a keyframe already existing at the current time.
     **/
    void setValue(int value);

    void setValue(const QString& label);

    /**
     * @brief If this parameter is animated for the given dimension, this function returns a value interpolated between the
     * 2 keyframes surrounding the given time. If time is exactly one keyframe then the value of the keyframe is returned.
     * If this parameter is not animated for the given dimension, then this function returns the same as getValue(int)
     **/
    int getValueAtTime(double time) const;

    /**
     * @brief Set a new keyframe on the parameter at the given time. If a keyframe already exists, it will modify it.
     **/
    void setValueAtTime(int value, double time);

    /**
     * @brief Set the default value for the given dimension
     **/
    void setDefaultValue(int value);

    /**
     * @brief Set the default value from an existing entry. If it does not match (without case sensitivity) an existing entry, nothing is done.
     **/
    void setDefaultValue(const QString& value);

    /**
     * @brief Return the default value for the given dimension
     **/
    int getDefaultValue() const;

    /**
     * @brief Restores the default value for the given dimension
     **/
    void restoreDefaultValue();

    /**
     * @brief Add a new option to the drop-down menu
     **/
    void addOption(const QString& option, const QString& help);

    /**
     * @brief Set all options at once
     **/
    void setOptions(const std::list<std::pair<QString, QString> >& options);

    /**
     * @brief Returns the option at the given index
     **/
    QString getOption(int index) const;

    /**
     * @brief Returns the count of options
     **/
    int getNumOptions() const;

    /**
     * @brief Returns all options
     **/
    QStringList getOptions() const;

    /**
     * @brief Adds this Param as a dependency of the given Param. This is used mainly by the GUI to notify the user
     * when a dependency (through expressions) is destroyed (because the holding node has been removed).
     * You should not call this directly.
     **/
    int addAsDependencyOf(int fromExprDimension, Param* param, int thisDimension);
};

class BooleanParam
    : public AnimatedParam
{
protected:
    KnobBoolWPtr _boolKnob;

public:

    BooleanParam(const KnobBoolPtr& knob);

    virtual ~BooleanParam();

    /**
     * @brief Convenience function that calls getValue() for all dimensions and store them in a tuple-like struct.
     **/
    bool get() const;
    bool get(double frame) const;

    /**
     * @brief Convenience functions for multi-dimensional setting of values
     **/
    void set(bool x);
    void set(bool x, double frame);

    /**
     * @brief Returns the value held by the parameter. If it is animated, getValueAtTime
     * will be called instead at the current's timeline position.
     **/
    bool getValue() const;

    /**
     * @brief Set the value held by the parameter. If it is animated
     * this function will either add a new keyframe or modify a keyframe already existing at the current time.
     **/
    void setValue(bool value);

    /**
     * @brief If this parameter is animated for the given dimension, this function returns a value interpolated between the
     * 2 keyframes surrounding the given time. If time is exactly one keyframe then the value of the keyframe is returned.
     * If this parameter is not animated for the given dimension, then this function returns the same as getValue(int)
     **/
    bool getValueAtTime(double time) const;

    /**
     * @brief Set a new keyframe on the parameter at the given time. If a keyframe already exists, it will modify it.
     **/
    void setValueAtTime(bool value, double time);

    /**
     * @brief Set the default value for the given dimension
     **/
    void setDefaultValue(bool value);

    /**
     * @brief Return the default value for the given dimension
     **/
    bool getDefaultValue() const;

    /**
     * @brief Restores the default value for the given dimension
     **/
    void restoreDefaultValue();

    /**
     * @brief Adds this Param as a dependency of the given Param. This is used mainly by the GUI to notify the user
     * when a dependency (through expressions) is destroyed (because the holding node has been removed).
     * You should not call this directly.
     **/
    bool addAsDependencyOf(int fromExprDimension, Param* param, int thisDimension);
};

/////////////StringParam

class StringParamBase
    : public AnimatedParam
{
protected:
    KnobStringBaseWPtr _stringKnob;

public:

    StringParamBase(const KnobStringBasePtr& knob);

    virtual ~StringParamBase();

    /**
     * @brief Convenience function that calls getValue() for all dimensions and store them in a tuple-like struct.
     **/
    QString get() const;
    QString get(double frame) const;

    /**
     * @brief Convenience functions for multi-dimensional setting of values
     **/
    void set(const QString& x);
    void set(const QString& x, double frame);

    /**
     * @brief Returns the value held by the parameter. If it is animated, getValueAtTime
     * will be called instead at the current's timeline position.
     **/
    QString getValue() const;

    /**
     * @brief Set the value held by the parameter. If it is animated
     * this function will either add a new keyframe or modify a keyframe already existing at the current time.
     **/
    void setValue(const QString& value);

    /**
     * @brief If this parameter is animated for the given dimension, this function returns a value interpolated between the
     * 2 keyframes surrounding the given time. If time is exactly one keyframe then the value of the keyframe is returned.
     * If this parameter is not animated for the given dimension, then this function returns the same as getValue(int)
     **/
    QString getValueAtTime(double time) const;

    /**
     * @brief Set a new keyframe on the parameter at the given time. If a keyframe already exists, it will modify it.
     **/
    void setValueAtTime(const QString& value, double time);

    /**
     * @brief Set the default value for the given dimension
     **/
    void setDefaultValue(const QString& value);

    /**
     * @brief Return the default value for the given dimension
     **/
    QString getDefaultValue() const;

    /**
     * @brief Restores the default value for the given dimension
     **/
    void restoreDefaultValue();

    /**
     * @brief Adds this Param as a dependency of the given Param. This is used mainly by the GUI to notify the user
     * when a dependency (through expressions) is destroyed (because the holding node has been removed).
     * You should not call this directly.
     **/
    QString addAsDependencyOf(int fromExprDimension, Param* param, int thisDimension);
};

class StringParam
    : public StringParamBase
{
    KnobStringWPtr _sKnob;

public:

    enum TypeEnum
    {
        eStringTypeLabel = 0, //< A label shown on gui, cannot animate
        eStringTypeMultiLine, //< A text area in plain text
        eStringTypeRichTextMultiLine, //< A text area with Qt Html support
        eStringTypeCustom, //< A custom string where anything can be passed, it animates but is not editable by the user
        eStringTypeDefault, //< Same as custom except that it is editable
    };

    StringParam(const KnobStringPtr& knob);

    virtual ~StringParam();

    /**
     * @brief Set the type of the string, @see TypeEnum.
     * This is not dynamic and has to be called right away after creating the parameter!
     **/
    void setType(TypeEnum type);
};

class FileParam
    : public StringParamBase
{
    KnobFileWPtr _sKnob;

public:


    FileParam(const KnobFilePtr& knob);

    virtual ~FileParam();

    /**
     * @brief If enabled is true then the dialog associated to this parameter will be able to display sequences.
     * By default this is set to false. This property is not dynamic and should be set right away after parameter creation.
     **/
    void setSequenceEnabled(bool enabled);

    /**
     * @brief Forces the GUI to pop-up the dialog
     **/
    void openFile();

    /**
     * @brief Force a refresh of the file, the way the node's panel does: through the node's Reload
     * button when the file has one.
     **/
    void reloadFile();
};

class OutputFileParam
    : public StringParamBase
{
    KnobOutputFileWPtr _sKnob;

public:


    OutputFileParam(const KnobOutputFilePtr& knob);

    virtual ~OutputFileParam();

    /**
     * @brief If enabled is true then the dialog associated to this parameter will be able to display sequences.
     * By default this is set to false. This property is not dynamic and should be set right away after parameter creation.
     **/
    void setSequenceEnabled(bool enabled);

    /**
     * @brief Forces the GUI to pop-up the dialog
     **/
    void openFile();
};

class PathParam
    : public StringParamBase
{
    KnobPathWPtr _sKnob;

public:


    PathParam(const KnobPathPtr& knob);

    virtual ~PathParam();

    /**
     * @brief When set, instead of being a regular line-edit with a button to select a directory, the parameter will
     * be a table much like the Project paths table of the Project settings. This cannot animate.
     **/
    void setAsMultiPathTable();

    void setTable(const std::list<std::vector<std::string> >& table);

    void getTable(std::list<std::vector<std::string> >* table) const;
};

/////////////////RenderVarsParam

class RenderVarsParam
    : public StringParamBase {
    KnobRenderVarsWPtr _tKnob;

public:
    RenderVarsParam(const KnobRenderVarsPtr& knob);

    virtual ~RenderVarsParam();

    /**
     * @brief One [name, sourceType, dataType, layer] row per RenderVar. sourceType is "raw",
     * "primvar" or "lpe" (empty is raw); dataType and layer may be empty.
     **/
    void getTable(std::list<std::vector<std::string>>* table) const;

    /**
     * @brief Replaces every row. Raises ValueError when a row does not have 4 cells.
     **/
    void setTable(const std::list<std::vector<std::string>>& table);

    /**
     * @brief Raises ValueError when the row does not have 4 cells.
     **/
    void appendRow(const std::vector<std::string>& row);

    /**
     * @brief Raises ValueError when index is out of range.
     **/
    void removeRow(int index);
};

/////////////////ChannelSetParam

class ChannelSetParam
    : public StringParamBase {
    KnobChannelSetWPtr _tKnob;

public:
    ChannelSetParam(const KnobChannelSetPtr& knob);

    virtual ~ChannelSetParam();

    /**
     * @brief One (mode, layerOrPattern, channels) triple per row, in row order. mode is
     * one of "none"/"all"/"layer"/"regex"; channels is only meaningful in "layer" mode,
     * where an empty list means every channel of the layer at resolve time.
     **/
    void getRows(std::list<std::string>* modes, std::list<std::string>* layersOrPatterns, std::list<std::list<std::string>>* channels) const;

    void setNone();
    void setAll();

    void setLayer(const QString& layerID, const QStringList& channels = QStringList(), int row = 0);

    /**
     * @brief Sets row's enabled channels. If row 0 is currently None or All, it is switched to
     * the Color layer first (the layer that mode stood for before per-row layers existed), so a
     * script written before that change still lands where it meant to. Raises ValueError on a
     * regex row.
     **/
    void setChannels(const QStringList& channels, int row = 0);
    void setRegex(const QString& pattern, int row = 0);

    /**
     * @brief The channels a regex row excludes from its matched layers. Raises ValueError
     * when row is not a regex row.
     **/
    void setExcludedChannels(const QStringList& channels, int row = 0);
    QStringList getExcludedChannels(int row) const;

    int addLayer(const QString& layerID, const QStringList& channels = QStringList());
    int addRegex(const QString& pattern);

    /**
     * @brief Raises ValueError: row 0 cannot be removed, and neither can an out-of-range row.
     **/
    void removeRow(int row);

    QString getSummary() const;
};

/////////////////LayerSelectParam

class LayerSelectParam
    : public StringParamBase {
    KnobLayerSelectWPtr _tKnob;

public:
    LayerSelectParam(const KnobLayerSelectPtr& knob);

    virtual ~LayerSelectParam();

    QString getLayer() const;

    /**
     * @brief Resets the channel selection to every channel of the new layer.
     **/
    void setLayer(const QString& layerID);

    QStringList getChannels() const;

    /**
     * @brief Raises ValueError when the parameter was created without channel buttons.
     **/
    void setChannels(const QStringList& channels);

    QString getSummary() const;
};

/////////////////ChannelSelectParam

class ChannelSelectParam
    : public StringParamBase {
    KnobChannelSelectWPtr _tKnob;

public:
    ChannelSelectParam(const KnobChannelSelectPtr& knob);

    virtual ~ChannelSelectParam();

    /**
     * @brief "<layerID>.<channelName>", or an empty string for none.
     **/
    QString get() const;

    void set(const QString& value);

    void setNone();

    bool isNone() const;

    QString getSummary() const;
};

/////////////////ShuffleMapParam

class ShuffleMapParam
    : public StringParamBase {
    KnobShuffleMapWPtr _tKnob;

public:
    ShuffleMapParam(const KnobShuffleMapPtr& knob);

    virtual ~ShuffleMapParam();

    /**
     * @brief Wires dst's channel to src. dst is "out1.<channel>" or "out2.<channel>"; src is
     * "in1.<channel>", "in2.<channel>", "0" or "1". A channel is a name of the layer currently
     * selected on the named slot (in1/in2/out1/out2) or "#" and its index within that layer
     * (e.g. "in2.#3", distinct from a channel named "3"). The index form needs no layer, so it
     * also addresses a channel of a None slot or one beyond the slot's current layer. Raises
     * ValueError when a slot is unknown, or a channel is neither a name nor an index.
     **/
    void connect(const QString& src, const QString& dst);

    /**
     * @brief Erases dst's override, if any, so it falls back to its default source. Raises
     * ValueError when dst does not resolve.
     **/
    void disconnect(const QString& dst);

    /**
     * @brief dst's effective source (ShuffleMapHolder::getEffectiveSource), in the same
     * syntax connect() takes: by channel name, or by index when the source slot has no channel
     * of that index (e.g. "in2.#3" once in2 is None). Never an empty string. Raises ValueError
     * when dst does not resolve.
     **/
    QString getSource(const QString& dst) const;

    /**
     * @brief Every out1 channel's effective source, and every out2 channel's when out2 has a
     * layer selected, keyed by dst using the slots' current channel names.
     **/
    std::map<std::string, std::string> getConnections() const;

    /**
     * @brief Restores the knob's default value (the node kind's default mapping).
     **/
    void reset();

    /**
     * @brief Always raises ValueError: the mapping parameter has no expressions.
     **/
    bool setExpression(const QString& expr, bool hasRetVariable, int dimension = 0);
};

/**
 * @brief Every channel whose current source differs from the same channel's row in
 * mappingKnob's own default value (mappingKnob's implicitDefault() when neither has an
 * explicit row), formatted as ShuffleMapParam::connect()'s (dst, src) pairs, a channel the
 * slot's current layer cannot name written by index so no row is dropped. A default row the
 * current value no longer carries is reported with its implicit source, so replaying these
 * calls on a fresh node reproduces the current value exactly. Used by the project/PyPlug
 * exporter; not part of the Python-facing API.
 **/
std::map<std::string, std::string> getShuffleMapModifiedConnections(const KnobShuffleMapPtr& mappingKnob);

/////////////////ColorWarpPinsParam

/**
 * @brief The pins of a ColorWarp node. Pins are addressed by index in the list, 0 first; a bad
 * index raises IndexError. Values that may be animated are read at frame; a setter writes a key
 * at frame when that value is animated and the static value otherwise, while the setXxxKey()
 * setters always write a key. Each call is one undo step.
 **/
class ColorWarpPinsParam
    : public StringParamBase {
    KnobColorWarpPinsWPtr _tKnob;

public:
    ColorWarpPinsParam(const KnobColorWarpPinsPtr& knob);

    virtual ~ColorWarpPinsParam();

    int getPinCount() const;

    /**
     * @brief Adds a pin mapping (r, g, b) to itself, picked at canonical (x, y) on frame, and
     * returns its index.
     **/
    int addPin(double r, double g, double b, double x, double y, double frame);

    void removePin(int index);

    QString getPinName(int index) const;
    void setPinName(int index, const QString& name);

    bool getPinEnabled(int index) const;
    void setPinEnabled(int index, bool enabled);

    ColorTuple getPinSource(int index) const;

    /**
     * @brief Moves the pin onto a new source colour, keeping its target - source shift.
     **/
    void setPinSource(int index, double r, double g, double b);

    Double2DTuple getPinPosition(int index) const;
    double getPinFrame(int index) const;

    ColorTuple getPinTarget(int index, double frame) const;
    void setPinTarget(int index, double r, double g, double b, double frame);
    void setPinTargetKey(int index, double r, double g, double b, double frame);

    double getPinStrength(int index, double frame) const;
    void setPinStrength(int index, double strength, double frame);
    void setPinStrengthKey(int index, double strength, double frame);

    double getPinFalloff(int index, double frame) const;
    void setPinFalloff(int index, double falloff, double frame);
    void setPinFalloffKey(int index, double falloff, double frame);

    /**
     * @brief Whether any of the pin's target, strength or falloff has a key at frame.
     **/
    bool getPinHasKey(int index, double frame) const;

    /**
     * @brief Removes the pin's target, strength and falloff keys at frame.
     **/
    void removePinKeys(int index, double frame);

    /**
     * @brief The index of the selected pin, or -1.
     **/
    int getSelectedPin() const;

    /**
     * @brief Selects the pin at index, or none for -1. Not an undo step.
     **/
    void setSelectedPin(int index);

private:
    bool beginEdit(int index, ColorWarpPinSet* pins);
    bool readPin(int index, ColorWarpPinData* pin) const;
};

/////////////////ButtonParam

class ButtonParam
    : public Param
{
protected:
    KnobButtonWPtr _buttonKnob;

public:

    ButtonParam(const KnobButtonPtr& knob);

    virtual ~ButtonParam();


    void trigger();

    /**
     * @brief The Python script a user button runs when pressed, before the node's
     * onParamChanged callback, with thisNode, thisParam, thisGroup and app declared.
     **/
    void setScript(const QString& script);

    QString getScript() const;
};


class SeparatorParam
    : public Param
{
protected:
    KnobSeparatorWPtr _separatorKnob;

public:

    SeparatorParam(const KnobSeparatorPtr& knob);

    virtual ~SeparatorParam();
};

class GroupParam
    : public Param
{
protected:
    KnobGroupWPtr _groupKnob;

public:

    GroupParam(const KnobGroupPtr& knob);

    virtual ~GroupParam();

    /**
     * @brief Add a param as a child of this group
     **/
    void addParam(const Param* param);

    /**
     * @brief Set this group as a tab. If the holding node doesn't have a tab to contain this tab, it will create then a tab widget container.
     **/
    void setAsTab();

    /**
     * @brief Set whether the group should be folded or expanded.
     **/
    void setOpened(bool opened);
    bool getIsOpened() const;
};

class PageParam
    : public Param
{
protected:
    KnobPageWPtr _pageKnob;

public:

    PageParam(const KnobPagePtr& knob);

    virtual ~PageParam();

    /**
     * @brief Add a param as a child of this group. All params should belong to a page, otherwise they will end up in the default page.
     **/
    void addParam(const Param* param);
};

class ParametricParam
    : public Param
{
protected:
    KnobParametricWPtr _parametricKnob;

public:

    ParametricParam(const KnobParametricPtr& knob);

    virtual ~ParametricParam();

    void setCurveColor(int dimension, double r, double g, double b);

    void getCurveColor(int dimension, ColorTuple& ret) const;

    Natron::StatusEnum addControlPoint(int dimension, double key, double value, Natron::KeyframeTypeEnum interpolation = Natron::KeyframeTypeEnum::eKeyframeTypeSmooth);
    Natron::StatusEnum addControlPoint(int dimension, double key, double value, double leftDerivative, double rightDerivative, Natron::KeyframeTypeEnum interpolation = Natron::KeyframeTypeEnum::eKeyframeTypeSmooth);
    /// Weights only hold on a Free or Broken control point. Sets a Python ValueError for a weight
    /// outside [0.01, 0.99].
    Natron::StatusEnum addControlPointWithWeights(int dimension, double key, double value, double leftDerivative, double rightDerivative, double leftWeight, double rightWeight, Natron::KeyframeTypeEnum interpolation = Natron::KeyframeTypeEnum::eKeyframeTypeFree);

    double getValue(int dimension, double parametricPosition) const;

    int getNControlPoints(int dimension) const;

    // Natron:: is necessary for shiboken
    Natron::StatusEnum getNthControlPoint(int dimension,
                                          int nthCtl,
                                          double* key,
                                          double* value,
                                          double* leftDerivative,
                                          double* rightDerivative,
                                          double* leftWeight,
                                          double* rightWeight) const;
    /// Keeps the control point's weights.
    Natron::StatusEnum setNthControlPoint(int dimension,
                                                    int nthCtl,
                                                    double key,
                                                    double value,
                                                    double leftDerivative,
                                                    double rightDerivative);
    /// Weights only hold on a Free or Broken control point. Sets a Python ValueError for a weight
    /// outside [0.01, 0.99].
    Natron::StatusEnum setNthControlPointWithWeights(int dimension,
                                                     int nthCtl,
                                                     double key,
                                                     double value,
                                                     double leftDerivative,
                                                     double rightDerivative,
                                                     double leftWeight,
                                                     double rightWeight);
    // eKeyframeTypeNone when there is no such control point.
    Natron::KeyframeTypeEnum getNthControlPointInterpolation(int dimension,
                                                             int nthCtl) const;
    Natron::StatusEnum setNthControlPointInterpolation(int dimension,
                                                                 int nThCtl,
                                                                 Natron::KeyframeTypeEnum interpolation);
    Natron::StatusEnum deleteControlPoint(int dimension, int nthCtl);
    Natron::StatusEnum deleteAllControlPoints(int dimension);

    void setDefaultCurvesFromCurrentCurves();
};

NATRON_PYTHON_NAMESPACE_EXIT;
NATRON_NAMESPACE_EXIT;

#endif // Engine_ParameterWrapper_h
