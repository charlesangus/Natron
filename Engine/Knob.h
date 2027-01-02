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

#ifndef Engine_Knob_h
#define Engine_Knob_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <QReadWriteLock>
#include <QMutex>
#include <QString>
#include <QCoreApplication>
#include <QRecursiveMutex>

#include "Global/GlobalDefines.h"

#include "Engine/AppManager.h" // for AppManager::createKnob
#include "Engine/EngineFwd.h"
#include "Engine/KnobItemOwner.h"
#include "Engine/KnobLinkGroup.h"
#include "Engine/OverlaySupport.h"
#include "Engine/Variant.h"
#include "Engine/ViewIdx.h"

#include "Serialization/SerializationFwd.h"

#define NATRON_USER_MANAGED_KNOBS_PAGE_LABEL "User"
#define NATRON_USER_MANAGED_KNOBS_PAGE "userNatron"

NATRON_NAMESPACE_ENTER

class ContentHasher;

/**
 * @brief Why KnobHolder::onReadDependenciesChanged() is called.
 **/
enum KnobReadDependencyChangeEnum {
    // A node holding a target, or a group enclosing one, has a new script name, or the item holding
    // a target has a new item path.
    eKnobReadDependencyRenamed = 0,

    // A target was deleted, or its node or item was. The dimension no longer depends on it.
    eKnobReadDependencyDeleted,

    // The deletion of a target's node or item was undone. The dimension depends on it again.
    eKnobReadDependencyRestored,

    // Targets named by saved or pasted values may resolve now, or resolve differently.
    eKnobReadDependencyRefreshed
};

/**
 * @brief KnobI is deliberately not a QObject: knobs are created in large
 * numbers and must stay lightweight and copyable. This companion class
 * carries the signals a knob needs to emit on its behalf.
 **/
class KnobSignalSlotHandler
    : public QObject
{
    Q_OBJECT

    KnobIWPtr k;

public:

    KnobSignalSlotHandler(const KnobIPtr &knob);

    KnobIPtr getKnob() const
    {
        return k.lock();
    }

    void s_animationLevelChanged(ViewSpec view,
                                 int dim)
    {
        Q_EMIT animationLevelChanged(view, dim);
    }

    void s_valueChanged(ViewSpec view,
                        int dimension,
                        int reason)
    {
        Q_EMIT valueChanged(view, dimension, reason);
    }

    void s_secretChanged()
    {
        Q_EMIT secretChanged();
    }

    void s_viewerContextSecretChanged()
    {
        Q_EMIT viewerContextSecretChanged();
    }

    void s_enabledChanged()
    {
        Q_EMIT enabledChanged();
    }

    void s_dimensionsFoldStateRestored()
    {
        Q_EMIT dimensionsFoldStateRestored();
    }

    void s_keyFrameSet(double time,
                       ViewSpec view,
                       int dimension,
                       int reason,
                       bool added)
    {
        Q_EMIT keyFrameSet(time, view, dimension, reason, added);
    }

    void s_keyFrameRemoved(double time,
                           ViewSpec view,
                           int dimension,
                           int reason)
    {
        Q_EMIT keyFrameRemoved(time, view, dimension, reason);
    }

    void s_multipleKeyFramesSet(const std::list<double>& keys,
                                ViewSpec view,
                                int dimension,
                                int reason)
    {
        Q_EMIT multipleKeyFramesSet(keys, view,  dimension, reason);
    }

    void s_multipleKeyFramesRemoved(const std::list<double>& keys,
                                    ViewSpec view,
                                    int dimension,
                                    int reason)
    {
        Q_EMIT multipleKeyFramesRemoved(keys, view,  dimension, reason);
    }

    void s_animationAboutToBeRemoved(ViewSpec view,
                                     int dimension)
    {
        Q_EMIT animationAboutToBeRemoved(view, dimension);
    }

    void s_animationRemoved(ViewSpec view,
                            int dimension)
    {
        Q_EMIT animationRemoved(view, dimension);
    }

    void s_knobSlaved(int dim,
                      bool slaved)
    {
        Q_EMIT knobSlaved(dim, slaved);
    }

    void s_setValueWithUndoStack(const Variant& v,
                                 ViewSpec view,
                                 int dim)
    {
        Q_EMIT setValueWithUndoStack(v, view, dim);
    }

    void s_appendParamEditChange(Natron::ValueChangedReasonEnum reason,
                                 Variant v,
                                 ViewSpec view,
                                 int dim,
                                 double time,
                                 bool createNewCommand,
                                 bool setKeyFrame)
    {
        Q_EMIT appendParamEditChange( (int)reason, v, view,  dim, time, createNewCommand, setKeyFrame );
    }

    void s_setDirty(bool b)
    {
        Q_EMIT dirty(b);
    }

    void s_setFrozen(bool f)
    {
        Q_EMIT frozenChanged(f);
    }

    void s_keyFrameMoved(ViewSpec view,
                         int dimension,
                         double oldTime,
                         double newTime)
    {
        Q_EMIT keyFrameMoved(view, dimension, oldTime, newTime);
    }

    void s_redrawGuiCurve(Natron::CurveChangeReason reason,
                          ViewSpec view,
                          int dimension)
    {
        Q_EMIT redrawGuiCurve( (int)reason, view, dimension );
    }

    void s_curveEditHeldForRender(ViewSpec view,
                                  int dimension)
    {
        Q_EMIT curveEditHeldForRender(view, dimension);
    }

    void s_minMaxChanged(double mini,
                         double maxi,
                         int index)
    {
        Q_EMIT minMaxChanged(mini, maxi, index);
    }

    void s_displayMinMaxChanged(double mini,
                                double maxi,
                                int index)
    {
        Q_EMIT displayMinMaxChanged(mini, maxi, index);
    }

    void s_helpChanged()
    {
        Q_EMIT helpChanged();
    }

    void s_expressionChanged(int dimension)
    {
        Q_EMIT expressionChanged(dimension);
    }

    void s_derivativeMoved(double time,
                           ViewSpec view,
                           int dimension)
    {
        Q_EMIT derivativeMoved(time, view, dimension);
    }

    void s_keyFrameInterpolationChanged(double time,
                                        ViewSpec view,
                                        int dimension)
    {
        Q_EMIT keyFrameInterpolationChanged(time, view, dimension);
    }

    void s_hasModificationsChanged()
    {
        Q_EMIT hasModificationsChanged();
    }

    void s_labelChanged()
    {
        Q_EMIT labelChanged();
    }

    void s_inViewerContextLabelChanged()
    {
        Q_EMIT inViewerContextLabelChanged();
    }

    void s_evaluateOnChangeChanged(bool value)
    {
        Q_EMIT evaluateOnChangeChanged(value);
    }

    void s_dimensionNameChanged(int dimension)
    {
        Q_EMIT dimensionNameChanged(dimension);
    }

    void s_linkChanged()
    {
        Q_EMIT linkChanged();
    }

    void s_driverChanged(int dimension)
    {
        Q_EMIT driverChanged(dimension);
    }

    void s_valueOverrideChanged(int dimension)
    {
        Q_EMIT valueOverrideChanged(dimension);
    }

public Q_SLOTS:

    /**
     * @brief Calls KnobI::onAnimationRemoved
     **/
    void onAnimationRemoved(ViewSpec view, int dimension);

    void onMasterKeyFrameSet(double time, ViewSpec view, int dimension, int reason, bool added);

    void onMasterKeyFrameRemoved(double time, ViewSpec view, int dimension, int reason);

    void onMasterKeyFrameMoved(ViewSpec view, int dimension, double oldTime, double newTime);

    void onMasterAnimationRemoved(ViewSpec view, int dimension);


Q_SIGNALS:

    void evaluateOnChangeChanged(bool value);

    ///emitted whenever setAnimationLevel is called. It is meant to notify
    ///openfx params whether it is auto-keying or not.
    void animationLevelChanged(ViewSpec view, int dimension);

    ///Emitted when the value is changed with a reason different than eValueChangedReasonUserEdited
    ///This can happen as the result of a setValue() call from the plug-in or by
    ///a slaved knob whose master's value changed. The reason is passed in parameter.
    void valueChanged(ViewSpec view, int dimension, int reason);

    ///Emitted when the secret state of the knob changed
    void secretChanged();

    ///Emitted when the secret state of the knob changed in the viewer context
    void viewerContextSecretChanged();

    ///Emitted when a dimension enabled state changed
    void enabledChanged();

    /// Emitted when a loaded project set the fold state of the knob's dimensions
    void dimensionsFoldStateRestored();

    ///This is called to notify the gui that the knob shouldn't be editable.
    ///Basically this is used when rendering with a Writer or for Trackers while tracking is active.
    void frozenChanged(bool frozen);

    ///Emitted whenever a keyframe is set with a reason different of eValueChangedReasonUserEdited
    ///@param added True if this is the first time that the keyframe was set
    void keyFrameSet(double time, ViewSpec view, int dimension, int reason, bool added);

    void multipleKeyFramesSet(std::list<double>, ViewSpec view, int dimension, int reason);

    void multipleKeyFramesRemoved(std::list<double>, ViewSpec view, int dimension, int reason);

    ///Emitted whenever a keyframe is removed with a reason different of eValueChangedReasonUserEdited
    void keyFrameRemoved(double time,  ViewSpec view, int dimension, int reason);

    void keyFrameMoved( ViewSpec view, int dimension, double oldTime, double newTime);

    void derivativeMoved(double time, ViewSpec view, int dimension);

    void keyFrameInterpolationChanged(double time, ViewSpec view, int dimension);

    /// Emitted when the gui curve has been cloned
    void redrawGuiCurve(int reason,  ViewSpec view, int dimension);

    ///Emitted whenever all keyframes of a dimension are about removed with a reason different of eValueChangedReasonUserEdited
    void animationAboutToBeRemoved(ViewSpec view, int dimension);

    ///Emitted whenever all keyframes of a dimension are effectively removed
    void animationRemoved(ViewSpec view, int dimension);

    /// Emitted on the main thread when, while the holder renders, a key is set that no other signal
    /// reports until the render ends: a key held in the set-value queue, or one written to the GUI
    /// curve only.
    void curveEditHeldForRender(ViewSpec view, int dimension);

    ///Emitted whenever a knob is slaved via the slaveTo function with a reason of eValueChangedReasonPluginEdited.
    void knobSlaved(int dimension, bool slaved);

    ///Emitted whenever the GUI should set the value using the undo stack. This is
    ///only to address the problem of interacts that should use the undo/redo stack.
    void setValueWithUndoStack(Variant v,  ViewSpec view, int dim);

    ///Same as setValueWithUndoStack except that the value change will be compressed
    ///in a multiple edit undo/redo action
    void appendParamEditChange(int reason, Variant v, ViewSpec view, int dim, double time, bool createNewCommand, bool setKeyFrame);

    ///Emitted whenever the knob is dirty, @see KnobI::setDirty(bool)
    void dirty(bool);

    void minMaxChanged(double mini, double maxi, int index);

    void displayMinMaxChanged(double mini, double maxi, int index);

    void helpChanged();

    void expressionChanged(int dimension);

    void hasModificationsChanged();

    void labelChanged();

    void inViewerContextLabelChanged();

    void dimensionNameChanged(int dimension);

    /// Emitted when a dimension of the knob joins or leaves a link group, is unlinked or re-linked,
    /// or when another member of one of its link groups does.
    void linkChanged();

    /// Emitted when a driver is set on or removed from the dimension (see KnobHelper::setDriver()).
    void driverChanged(int dimension);

    /// Emitted when a value override is set on, replaced on or removed from the dimension (see
    /// KnobHelper::setValueOverride()).
    void valueOverrideChanged(int dimension);
};

struct KnobChange
{
    KnobIPtr knob;
    Natron::ValueChangedReasonEnum reason, originalReason;
    bool originatedFromMainThread;
    bool refreshGui;
    double time;
    ViewSpec view;
    std::set<int> dimensionChanged;
    bool valueChangeBlocked;
};

typedef std::list<KnobChange> KnobChanges;

/**
 * @brief IsolatedJob::refusesWrite(knob), for code that sees only this header.
 **/
bool isWriteRefusedByIsolatedJob(const KnobI* knob);

class KnobI
    : public OverlaySupport
    , public std::enable_shared_from_this<KnobI>
{
    friend class KnobHolder;

public:
    // TODO: enable_shared_from_this
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>

    KnobI()
    {
    }

public:

    // dtor
    virtual ~KnobI()
    {
    }

protected:
    /**
     * @brief Deletes this knob permanently
     **/
    virtual void deleteKnob() = 0;

public:

    struct ListenerDim
    {
        bool isExpr;
        bool isListening;
        // The (dimension, view) pairs of the listened-to knob that are read, -1 for any dimension
        // or view. An expression may read several dimensions of one knob. Always non-empty while
        // isListening. Refresh matches on dimension only (listensTo compares .first): the view is
        // recorded but unused until change notifications carry a view.
        std::vector<std::pair<int, int>> targets;
        ListenerDim()
            : isExpr(false)
            , isListening(false)
            , targets()
        {
        }

        void addTarget(int dimension,
                       int view)
        {
            const std::pair<int, int> target(dimension, view);
            for (std::size_t i = 0; i < targets.size(); ++i) {
                if (targets[i] == target) {
                    return;
                }
            }
            targets.push_back(target);
        }

        // Whether a change of the listened-to dimensions in changed reaches this listener.
        bool listensTo(const std::set<int>& changed) const
        {
            if (changed.count(-1)) {
                return true;
            }
            for (std::size_t i = 0; i < targets.size(); ++i) {
                if ((targets[i].first == -1) || changed.count(targets[i].first)) {
                    return true;
                }
            }

            return false;
        }

        void stopListening()
        {
            isListening = false;
            targets.clear();
        }
    };

    typedef std::map<KnobIWPtr, std::vector<ListenerDim>, std::owner_less<KnobIWPtr>> ListenerDimsMap;

    /**
     * @brief Do not call this. It is called right away after the constructor by the factory
     * to initialize curves and values. This is separated from the constructor as we need RTTI
     * for Curve.
     **/
    virtual void populate() = 0;
    virtual void setKnobGuiPointer(const std::shared_ptr<KnobGuiI>& ptr) = 0;
    virtual std::shared_ptr<KnobGuiI> getKnobGuiPointer() const = 0;
    virtual bool getAllDimensionVisible() const = 0;

    /**
     * @brief Whether the knob's dimensions are shown unfolded, so that a GUI built for it later
     * starts the same way. Saved with the project: a folded knob saves one dimension for all.
     **/
    virtual void setDimensionsUnfoldedInGui(bool unfolded) = 0;
    virtual bool getDimensionsUnfoldedInGui() const = 0;

    /**
     * @brief Whether the unfolded dimensions are shown one per row, each with its own slider,
     * rather than side by side on one row. Setting it unfolds the knob, and folding clears it.
     * Saved with the project.
     **/
    virtual void setDimensionsInRowsInGui(bool inRows) = 0;
    virtual bool getDimensionsInRowsInGui() const = 0;

    /**
     * @brief False until the fold state is set by a GUI, the user or a loaded project. Until
     * then a new GUI picks the start state itself, from the knob's values.
     **/
    virtual bool hasDimensionsFoldState() const = 0;

    /**
     * @brief Sets the fold state and row layout a loaded project saved, and makes a GUI that
     * already shows the knob match them.
     **/
    virtual void restoreDimensionsUnfoldedInGui(bool unfolded, bool inRows) = 0;
    static bool areTypesCompatibleForSlave(KnobI* lhs, KnobI* rhs);

    /**
     * @brief Returns the knob was created by a plugin or added automatically by Natron (e.g like mask knobs)
     **/
    virtual bool isDeclaredByPlugin() const = 0;

    /**
     * @brief Must flag that the knob was dynamically created to warn the gui it should handle it correctly
     **/
    virtual void setDynamicallyCreated() = 0;
    virtual bool isDynamicallyCreated() const = 0;

    /**
     * @brief A user knob is a knob created by the user by the gui
     **/
    virtual void setAsUserKnob(bool b) = 0;
    virtual bool isUserKnob() const = 0;


    /**
     * @brief Must return the type name of the knob. This name will be used by the KnobFactory
     * to create an instance of this knob.
     **/
    virtual const std::string & typeName() const = 0;

    /**
     * @brief Must return true if this knob can animate (i.e: if we can set different values depending on the time)
     * Some parameters cannot animate, for example a file selector.
     **/
    virtual bool canAnimate() const = 0;

    /**
     * @brief Must return true if this knob accepts a Python expression. Table-valued knobs refuse:
     * their value is a serialized row set, not a scalar an expression could sensibly produce.
     **/
    virtual bool supportsExpressions() const
    {
        return true;
    }

    /**
     * @brief Returns true if the knob has had modifications
     **/
    virtual bool hasModifications() const = 0;
    virtual bool hasModifications(int dimension) const = 0;
    virtual bool hasModificationsForSerialization() const = 0;

    /**
     * @brief Whether a dimension differs from its default, read from the knob's state rather than
     * from the flag hasModifications() returns. That flag is set by the change's notifications,
     * which run after the write has marked the node's hash, so a render keyed by that hash can
     * find the flag of before. What a render authors depends on this one. Any thread.
     **/
    virtual bool differsFromDefault() const = 0;

    /**
     * @brief Replaces serialization with everything a project file saves for this knob, as it is now.
     * Not const: reading a value may evaluate an expression and update its cache.
     * @returns Whether a node must save this knob: it carries an expression or a link, or it is
     * persistent and hasModificationsForSerialization() says it differs from its defaults (which
     * a KnobChannelSet always does).
     **/
    virtual bool toSerialization(Serialization::KnobSerialization* serialization) = 0;

    /**
     * @brief Applies serialized values, defaults, animation, secretness and enabled state to this
     * existing knob, the way loading a project applies a saved knob to the knob of the same name.
     * Choice knobs restore their selected entry by ID. Expressions and links
     * are not restored here: they may refer to knobs that do not exist yet, see
     * restoreExpressionsFromSerialization() and storeLinksFromSerialization().
     * @returns false, doing nothing, when serialization holds another knob type.
     **/
    virtual bool fromSerialization(const Serialization::KnobSerialization& serialization) = 0;
    virtual void computeHasModifications() = 0;
    virtual void checkAnimationLevel(ViewSpec view, int dimension) = 0;

    /**
     * @brief If the parameter is multidimensional, this is the label that will be displayed for a dimension.
     **/
    virtual std::string getDimensionName(int dimension) const = 0;
    virtual void setDimensionName(int dim, const std::string & name) = 0;


    /**
     * @brief When set to true the evaluate (render) action will not be called
     * when issuing value changes. Internally it maintains a counter, when it reaches 0 the evaluation is unblocked.
     **/
    virtual void beginChanges() = 0;

    /**
     * @brief To be called to reactivate evaluation. Internally it maintains a counter, when it reaches 0 the evaluation is unblocked.
     **/
    virtual void endChanges() = 0;
    virtual void blockValueChanges() = 0;
    virtual void unblockValueChanges() = 0;
    virtual bool isValueChangesBlocked() const = 0;
    virtual void blockListenersNotification() = 0;
    virtual void unblockListenersNotification() = 0;
    virtual bool isListenersNotificationBlocked() const = 0;

    /**
     * @brief Called by setValue to refresh the GUI, call the instanceChanged action on the plugin and
     * evaluate the new value (cause a render).
     * @returns true if the knobChanged handler was called once for this knob
     **/
    virtual bool evaluateValueChange(int dimension, double time, ViewSpec view, Natron::ValueChangedReasonEnum reason) = 0;

    /**
     * @brief Copies all the values, animations and extra data the other knob might have
     * to this knob. This function calls cloneExtraData.
     * The evaluateValueChange function will not be called as a result of the clone.
     * However a valueChanged signal will be emitted by the KnobSignalSlotHandler if there's any.
     *
     * @param dimension If -1 all dimensions will be cloned, otherwise you can clone only a specific dimension
     *
     * WARNING: This knob and 'other' MUST have the same dimension as well as the same type.
     **/
    virtual void clone(KnobI* other, int dimension = -1, int otherDimension = -1) = 0;
    virtual void clone(const KnobIPtr & other,
                       int dimension = -1,
                       int otherDimension = -1)
    {
        clone( other.get(), dimension, otherDimension );
    }

    /**
     * @brief Performs the same as clone but also refresh any gui it has.
     **/
    virtual void cloneAndUpdateGui(KnobI* other, int dimension = -1, int otherDimension = -1) = 0;
    virtual void cloneDefaultValues(KnobI* other) = 0;

    /**
     * @brief Same as clone but returns whether the knob state changed as the result of the clone operation
     **/
    virtual bool cloneAndCheckIfChanged(KnobI* other, int dimension = -1, int otherDimension = -1) = 0;

    /**
     * @brief Same as clone(const KnobIPtr& ) except that the given offset is applied
     * on the keyframes time and only the keyframes within the given range are copied.
     * If the range is NULL everything will be copied.
     *
     * Note that unlike the other version of clone, this version is more relaxed and accept parameters
     * with different dimensions, but only the intersection of the dimension of the 2 parameters will be copied.
     * The restriction on types still apply.
     **/
    virtual void clone(KnobI* other, double offset, const RangeD* range, int dimension = -1, int otherDimension = -1) = 0;
    virtual void clone(const KnobIPtr & other,
                       double offset,
                       const RangeD* range,
                       int dimension = -1,
                       int otherDimension = -1)
    {
        clone(other.get(), offset, range, dimension, otherDimension);
    }

    /**
     * @brief Must return the curve used by the GUI of the parameter
     **/
    virtual std::shared_ptr<Curve> getGuiCurve(ViewSpec view, int dimension, bool byPassMaster = false) const = 0;
    virtual double random(double min, double max, double time, unsigned int seed = 0) const = 0;
    virtual double random(double min = 0., double max = 1.) const = 0;
    virtual int randomInt(int min, int max, double time, unsigned int seed = 0) const = 0;
    virtual int randomInt(int min, int max) const = 0;

    /**
     * @brief Evaluates the curve at the given dimension and at the given time. This returns the value of the curve directly.
     * If the knob is holding a string, it will return the index.
     **/
    virtual double getRawCurveValueAt(double time, ViewSpec view, int dimension)  = 0;

    /**
     * @brief Same as getRawCurveValueAt, but first check if an expression is present. The expression should return a PoD.
     **/
    virtual double getValueAtWithExpression(double time, ViewSpec view, int dimension) = 0;

protected:


    /**
     * @brief Removes all the keyframes in the given dimension.
     **/
    virtual void removeAnimationWithReason(ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason) = 0;

public:

    /**
     * @brief Removes the keyframe at the given time and dimension if it matches any.
     **/
    virtual void deleteValueAtTime(Natron::CurveChangeReason curveChangeReason, double time, ViewSpec view, int dimension, bool copyCurveValueAtTimeToInternalValue) = 0;
    virtual void deleteValuesAtTime(Natron::CurveChangeReason curveChangeReason, const std::list<double>& times, ViewSpec view, int dimension, bool copyCurveValueAtTimeToInternalValue) = 0;


    /**
     * @brief Moves a keyframe by a given delta and emits the signal keyframeMoved
     **/
    virtual bool moveValueAtTime(Natron::CurveChangeReason reason, double time, ViewSpec view,  int dimension, double dt, double dv, KeyFrame* newKey) = 0;
    virtual bool moveValuesAtTime(Natron::CurveChangeReason reason, ViewSpec view,  int dimension, double dt, double dv, std::vector<KeyFrame>* keyframes) = 0;

    /**
     * @brief Transforms a keyframe by a given matrix. The matrix must not contain any skew or rotation.
     **/
    virtual bool transformValueAtTime(Natron::CurveChangeReason curveChangeReason, double time, ViewSpec view,  int dimension, const Transform::Matrix3x3& matrix, KeyFrame* newKey) = 0;
    virtual bool transformValuesAtTime(Natron::CurveChangeReason curveChangeReason, ViewSpec view,  int dimension, const Transform::Matrix3x3& matrix, std::vector<KeyFrame>* keyframes) = 0;

    /**
     * @brief Copies all the animation of *curve* into the animation curve at the given dimension.
     **/
    virtual void cloneCurve(ViewSpec view, int dimension, const Curve& curve) = 0;

    /**
     * @brief Changes the interpolation type for the given keyframe
     **/
    virtual bool setInterpolationAtTime(Natron::CurveChangeReason reason, ViewSpec view, int dimension, double time, Natron::KeyframeTypeEnum interpolation, KeyFrame* newKey) = 0;

    /**
     * @brief Sets both tangents of the control point at the given time. A Broken key stays
     * Broken; any other key becomes Free when the derivatives are equal and Broken otherwise.
     * If newKey is not NULL it receives the updated key.
     **/
    virtual bool setTangentsAtTime(Natron::CurveChangeReason reason, ViewSpec view, int dimension, double time, const KeyTangents& tangents, KeyFrame* newKey) = 0;

    /**
     * @brief Removes animation before the given time and dimension. If the reason is different than eValueChangedReasonUserEdited
     * a signal will be emitted
     **/
    virtual void deleteAnimationBeforeTime(double time, ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason) = 0;

    /**
     * @brief Removes animation before the given time and dimension. If the reason is different than eValueChangedReasonUserEdited
     * a signal will be emitted
     **/
    virtual void deleteAnimationAfterTime(double time, ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason) = 0;

    /**
     * @brief Calls removeAnimation with a reason of eValueChangedReasonNatronInternalEdited.
     **/
    void removeAnimation(ViewSpec view, int dimension);

    /**
     * @brief Calls deleteValueAtTime with a reason of eValueChangedReasonUserEdited
     **/
    virtual void onKeyFrameRemoved(double time, ViewSpec view, int dimension, bool copyCurveValueAtTimeToInternalValue) = 0;

    /**
     * @brief Calls removeAnimation with a reason of eValueChangedReasonUserEdited
     **/
    void onAnimationRemoved(ViewSpec view, int dimension);

    /**
     * @brief Set an expression on the knob. If this expression is invalid, this function throws an excecption with the error from the
     * Python interpreter.
     * @param hasRetVariable If true the expression is expected to be multi-line and have its return value set to the variable "ret", otherwise
     * the expression is expected to be single-line.
     * @param force If set to true, this function will not check if the expression is valid nor will it attempt to compile/evaluate it, it will
     * just store it. This flag is used for serialisation, you should always pass false
     **/

protected:
    virtual void setExpressionInternal(int dimension, const std::string& expression, bool hasRetVariable, bool clearResults, bool failIfInvalid) = 0;

public:

    void restoreExpression(int dimension,
                           const std::string& expression,
                           bool hasRetVariable)
    {
        setExpressionInternal(dimension, expression, hasRetVariable, false, false);
    }

    /**
     * @brief A user's expression (reason eValueChangedReasonUserEdited or
     * eValueChangedReasonNatronGuiEdited) is refused on a dimension a value override gives,
     * see refusesDrivenEdit(); any other is stored.
     **/
    void setExpression(int dimension,
                       const std::string& expression,
                       bool hasRetVariable,
                       bool failIfInvalid,
                       Natron::ValueChangedReasonEnum reason = Natron::eValueChangedReasonNatronInternalEdited)
    {
        if (isWriteRefusedByIsolatedJob(this)) {
            return;
        }
        if (refusesDrivenEdit(dimension, reason)) {
            return;
        }
        setExpressionInternal(dimension, expression, hasRetVariable, true, failIfInvalid);
    }

    /**
     * @brief True when reason is a user's edit (eValueChangedReasonUserEdited,
     * eValueChangedReasonNatronGuiEdited, or a plug-in's write while its overlay is dragged) of
     * dimension, or of any dimension for -1, while a value override gives it: the holder is told
     * through KnobHolder::onDrivenEditRefused() and the caller changes nothing. Main thread.
     **/
    virtual bool refusesDrivenEdit(int dimension, Natron::ValueChangedReasonEnum reason) = 0;

    /**
     * @brief Tries to re-apply invalid expressions, returns true if they are all valid
     **/
    virtual bool checkInvalidExpressions() = 0;

    /**
     * @brief Puts this knob's expression functions back on its Python parameter, which is a new
     * object once the node's Python attributes have been declared again.
     **/
    virtual void restoreExpressionFunctions() = 0;
    virtual bool isExpressionValid(int dimension, std::string* error) const = 0;
    virtual void setExpressionInvalid(int dimension, bool valid, const std::string& error) = 0;

    /**
     * @brief Flags the expression of dimension invalid with error because node, which it reads, was
     * deactivated. If it was valid, or only invalid because of other deactivated nodes, a recheck
     * once they are all active again under the names they had then makes it valid again without
     * running Python.
     **/
    virtual void setExpressionMissingNode(int dimension, const NodePtr& node, const std::string& error) = 0;

    /**
     * @brief Adds to names the script names, at their deactivation, of the nodes whose deactivation
     * made the expression of dimension invalid.
     **/
    virtual void getExpressionMissingNodeNames(int dimension, std::set<std::string>* names) const = 0;

    /**
     * @brief Replaces the node name "oldName" by "newName" in the expression of dimension, if set,
     * where the expression names it in code: whole identifiers and node paths, outside string
     * literals and comments.
     **/
    virtual void replaceNodeNameInExpressionCode(int dimension,
                                                 const std::string& oldName,
                                                 const std::string& newName)
        = 0;
    virtual void clearExpressionsResults(int dimension) = 0;
    virtual void clearExpression(int dimension, bool clearResults) = 0;
    virtual std::string getExpression(int dimension) const = 0;

    /**
     * @brief Checks that the given expr for the given dimension will produce a correct behaviour.
     * On success this function returns correctly, otherwise an exception is thrown with the error.
     * This function also declares some extra python variables via the declareCurrentKnobVariable_Python function.
     * The new expression is returned.
     * @param resultAsString[out] The result of the execution of the expression will be written to the string.
     * @returns A new string containing the modified expression with the 'ret' variable declared if it wasn't already declared
     * by the user.
     **/
    virtual std::string validateExpression(const std::string& expression, int dimension, bool hasRetVariable,
                                           std::string* resultAsString) = 0;

protected:

    virtual void refreshListenersAfterValueChange(ViewSpec view, Natron::ValueChangedReasonEnum reason, int dimension) = 0;

public:

    /**
     * @brief Returns whether the expr at the given dimension uses the ret variable to assign to the return value or not
     **/
    virtual bool isExpressionUsingRetVariable(int dimension = 0) const = 0;

    /**
     * @brief Returns in dependencies a list of all the knobs used in the expression at the given dimension
     * @returns True on success, false if no expression is set.
     **/
    virtual bool getExpressionDependencies(int dimension, std::list<std::pair<KnobIWPtr, int> >& dependencies) const = 0;

    /**
     * @brief Records that the expression at the given dimension reads the output metadata of node,
     * and registers this knob as one of node's metadata readers. Cleared with the expression.
     **/
    virtual void addMetadataDependency(int dimension, const NodePtr& node) = 0;

    /**
     * @brief Appends the live nodes whose output metadata the expression at the given dimension
     * reads, or every dimension's if dimension is -1.
     **/
    virtual void getMetadataDependencies(int dimension, std::list<NodePtr>* nodes) const = 0;

    /**
     * @brief Calls setValueAtTime with a reason of eValueChangedReasonUserEdited.
     **/
    virtual bool onKeyFrameSet(double time, ViewSpec view, int dimension) = 0;
    virtual bool onKeyFrameSet(double time, ViewSpec view, const KeyFrame& key, int dimension) = 0;
    virtual bool setKeyFrame(const KeyFrame& key, ViewSpec view,  int dimension, Natron::ValueChangedReasonEnum reason) = 0;

    /**
     * @brief Called when the current time of the timeline changes.
     * It must get the value at the given time and notify  the gui it must
     * update the value displayed.
     **/
    virtual void onTimeChanged(bool isPlayback, double time) = 0;

    /**
     * @brief Compute the derivative at time as a double
     **/
    virtual double getDerivativeAtTime(double time, ViewSpec view, int dimension = 0)  = 0;

    /**
     * @brief Compute the integral of dimension from time1 to time2 as a double
     **/
    virtual double getIntegrateFromTimeToTime(double time1, double time2, ViewSpec view, int dimension = 0)  = 0;

    /**
     * @brief Places in time the keyframe time at the given index.
     * If it exists the function returns true, false otherwise.
     **/
    virtual bool getKeyFrameTime(ViewSpec view, int index, int dimension, double* time) const = 0;

    /**
     * @brief Convenience function, does the same as getKeyFrameWithIndex but returns the last
     * keyframe.
     **/
    virtual bool getLastKeyFrameTime(ViewSpec view, int dimension, double* time) const = 0;

    /**
     * @brief Convenience function, does the same as getKeyFrameWithIndex but returns the first
     * keyframe.
     **/
    virtual bool getFirstKeyFrameTime(ViewSpec view, int dimension, double* time) const = 0;

    /**
     * @brief Returns the count of keyframes in the given dimension.
     **/
    virtual int getKeyFramesCount(ViewSpec view, int dimension) const = 0;

    /**
     * @brief Returns the nearest keyframe time if it was found.
     * Returns true if it succeeded, false otherwise.
     **/
    virtual bool getNearestKeyFrameTime(ViewSpec view, int dimension, double time, double* nearestTime) const = 0;

    /**
     * @brief Returns the keyframe index if there's any keyframe in the curve
     * at the given dimension and the given time. -1 otherwise.
     **/
    virtual int getKeyFrameIndex(ViewSpec view, int dimension, double time) const = 0;

    /**
     * @brief Returns a pointer to the curve in the given dimension.
     * It cannot be a null pointer.
     **/
    virtual std::shared_ptr<Curve> getCurve(ViewSpec view, int dimension, bool byPassMaster = false) const = 0;

    /**
     * @brief Returns true if the dimension is animated with keyframes.
     **/
    virtual bool isAnimated( int dimension, ViewSpec view = ViewSpec::current() ) const = 0;

    /**
     * @brief Returns true if at least 1 dimension is animated. MT-Safe
     **/
    virtual bool hasAnimation() const = 0;

    /**
     * @brief Returns a const ref to the curves held by this knob. This is MT-safe as they're
     * never deleted (except on program exit).
     **/
    virtual const std::vector<std::shared_ptr<Curve>  > & getCurves() const = 0;

    /**
     * @brief Activates or deactivates the animation for this parameter. On the GUI side that means
     * the user can never interact with the animation curves nor can he/she set any keyframe.
     **/
    virtual void setAnimationEnabled(bool val) = 0;

    /**
     * @brief Returns true if the animation is enabled for this knob. A return value of
     * true doesn't necessarily means that the knob is animated at all.
     **/
    virtual bool isAnimationEnabled() const = 0;

    /**
     * @brief Get the knob label, that is the label next to the knob on the user interface.
     * This function is MT-safe as it the label can only be changed by the main thread.
     **/
    virtual std::string getLabel() const = 0;
    virtual void setLabel(const std::string& label) = 0;

    void setLabel(const QString & label)
    {
        setLabel( label.toStdString() );
    }

    /**
     * @brief Set an icon instead of the text label for this knob
     * @param modeOff If true, this icon will be used when the parameter is an unchecked state (only relevant for
     * buttons/booleans parameters), otherwise the icon will be used when the parameter is in a checked state
     **/
    virtual void setIconLabel(const std::string& iconFilePath, bool checked = false) = 0;
    virtual const std::string& getIconLabel(bool checked = false) const = 0;

    /**
     * @brief Returns a pointer to the holder owning the knob.
     **/
    virtual KnobHolder* getHolder() const = 0;
    virtual void setHolder(KnobHolder* holder) = 0;

    /**
     * @brief Get the knob dimension. MT-safe as it is static and never changes.
     **/
    virtual int getDimension() const = 0;

    /**
     * @brief Any GUI representing this parameter should represent the next parameter on the same line as this parameter.
     **/
    virtual void setAddNewLine(bool newLine) = 0;
    virtual void setAddSeparator(bool addSep) = 0;

    /**
     * @brief Any GUI representing this parameter should represent the next parameter on the same line as this parameter.
     **/
    virtual bool isNewLineActivated() const = 0;
    virtual bool isSeparatorActivated() const = 0;

    /**
     * @brief GUI-related
     **/
    virtual void setSpacingBetweenItems(int spacing) = 0;
    virtual int getSpacingBetweenitems() const = 0;

    /**
     * @brief Set the label of the knob on the viewer
     **/
    virtual std::string getInViewerContextLabel() const = 0;
    virtual void setInViewerContextLabel(const QString& label) = 0;

    /**
     * @brief Determines whether this knob can be assigned a shortcut or not via the shortcut editor.
     * If true, Natron will look for a shortcut in the shortcuts database with an ID matching the name of this
     * parameter. To set default values for shortcuts, implement EffectInstance::getPluginShortcuts(...)
     **/
    virtual void setInViewerContextCanHaveShortcut(bool haveShortcut) = 0;
    virtual bool getInViewerContextHasShortcut() const = 0;

    /**
     * @brief Returns whether this type of knob can be instantiated in the viewer UI
     **/
    virtual bool supportsInViewerContext() const
    {
        return false;
    }

    /**
     * @brief Set how much space (in pixels) to leave between the current parameter and the next parameter in horizontal layouts.
     **/
    virtual void setInViewerContextItemSpacing(int spacing) = 0;
    virtual int  getInViewerContextItemSpacing() const = 0;

    /**
     * @brief Set whether the knob should have a vertical separator after or not in the viewer
     **/
    virtual void setInViewerContextAddSeparator(bool addSeparator) = 0;
    virtual bool  getInViewerContextAddSeparator() const = 0;

    /**
     * @brief Set whether the viewer UI should create a new line after this parameter or not
     **/
    virtual void setInViewerContextNewLineActivated(bool activated) = 0;
    virtual bool  getInViewerContextNewLineActivated() const = 0;

    /**
     * @brief Set whether the knob should have its viewer GUI secret or not
     **/
    virtual void setInViewerContextSecret(bool secret) = 0;
    virtual bool  getInViewerContextSecret() const = 0;

    /**
     * @brief Enables/disables user interaction with the given dimension.
     **/
    virtual void setEnabled(int dimension, bool b) = 0;
    virtual void setDefaultEnabled(int dimension, bool b) = 0;

    /**
     * @brief Is the dimension enabled ?
     **/
    virtual bool isEnabled(int dimension) const = 0;
    virtual bool isDefaultEnabled(int dimension) const = 0;

    /**
     * @brief Convenience function, same as calling setEnabled(int,bool) for all dimensions.
     **/
    virtual void setAllDimensionsEnabled(bool b) = 0;
    virtual void setDefaultAllDimensionsEnabled(bool b) = 0;

    /**
     * @brief Set the knob visible/invisible on the GUI representing it.
     **/
    virtual void setSecret(bool b) = 0;
    virtual void setSecretByDefault(bool b) = 0;

    /**
     * @brief Is the knob visible to the user ?
     **/
    virtual bool getIsSecret() const = 0;
    virtual bool getDefaultIsSecret() const = 0;

    /**
     * @brief Returns true if a knob is secret because it is either itself secret or one of its parent, recursively
     **/
    virtual bool getIsSecretRecursive() const = 0;

    /**
     * @brief While locked, setSecret() is ignored, so neither the plug-in (whose reads of the
     * OpenFX secret property then return the knob's state, whatever it wrote there) nor the
     * host's own refreshes can change whether the knob is secret. Set the state before locking.
     **/
    virtual void setSecretLocked(bool locked) = 0;
    virtual bool isSecretLocked() const = 0;

    /**
     * @biref This is called to notify the gui that the knob shouldn't be editable.
     * Basically this is used when rendering with a Writer or for Trackers while tracking is active.
     **/
    virtual void setIsFrozen(bool frozen) = 0;
    virtual bool evaluateValueChangeOnTimeChange() const { return false; }

    /**
     * @brief When dirty, the knob is actually representing several elements that do not hold the same value.
     * For example for the roto node, a knob actually represent the value of the opacity of the selected curve.
     * If they're multiple curves selected,then the value of the knob is dirty
     * since we have no means to know the specifics values for each curve.
     * This is purely a GUI stuff and should only be called when the GUI is created. This is here just for means to
     * notify the GUI.
     **/
    virtual void setDirty(bool d) = 0;

    /**
     * @brief Call this to change the knob name. The name is not the text label displayed on
     * the GUI but what Natron uses internally to identify knobs from each other. By default the
     * name is the same as the getLabel(i.e: the text label).
     */
    virtual void setName(const std::string & name, bool throwExceptions = false) = 0;

    /**
     * @brief Returns the knob name. By default the
     * name is the same as the getLabel(i.e: the text label).
     */
    virtual const std::string & getName() const = 0;

    /**
     * @brief Returns the name passed to setName(). This might be different than getName() if
     * the name passed to setName() was not python compliant.
     **/
    virtual const std::string & getOriginalName() const = 0;

    /**
     * @brief Set the given knob as the parent of this knob.
     * @param knob It must be a tab or group knob.
     */
    virtual void setParentKnob(KnobIPtr knob) = 0;
    virtual void resetParent() = 0;

    /**
     * @brief Returns a pointer to the parent knob if any.
     */
    virtual KnobIPtr getParentKnob() const = 0;

    /**
     * @brief Returns the hierarchy level of this knob.
     * By default it is 0, however a knob with a parent will
     * have a hierarchy level of 1, etc...
     **/
    virtual int determineHierarchySize() const = 0;

    /**
     * @brief If a knob is evaluating on change, that means
     * every time a value changes, the knob will call the
     * evaluate function on the KnobHolder holding it.
     * By default this is set to true.
     **/
    virtual void setEvaluateOnChange(bool b) = 0;

    /**
     * @brief Does the knob evaluates on change ?
     **/
    virtual bool getEvaluateOnChange() const = 0;


    /**
     * @brief Should the knob be saved in the project ? This is MT-safe
     * because it never changes throughout the object's life-time.
     **/
    virtual bool getIsPersistent() const = 0;

    /**
     * @brief Should the knob be saved in the project ?
     * By default this is set to true.
     **/
    virtual void setIsPersistent(bool b) = 0;

    /**
     * @brief Whether a render can read this knob's value. A knob that is not read by renders keeps
     * accepting writes while a render or track reads its holder (the project's save bookkeeping,
     * for instance). True by default; set when the knob is created, never changed afterwards.
     **/
    virtual bool isReadByRenders() const = 0;
    virtual void setReadByRenders(bool b) = 0;

    /**
     * @brief If set to false, the knob will not be able to use undo/redo actions.
     * By default this is set to true.
     **/
    virtual void setCanUndo(bool val) = 0;

    /**
     * @brief Can the knob use undo/redo actions ?
     **/
    virtual bool getCanUndo() const = 0;

    /**
     * @brief When a knob is clip preferences slaves, when its value changes, checkOFXClipPreferences will be called on the
     * holder effect
     **/
    virtual void setIsMetadataSlave(bool slave) = 0;
    virtual bool getIsMetadataSlave() const = 0;

    /**
     * @brief Set the text displayed by the tooltip when
     * the user hovers the knob with the mouse.
     **/
    virtual void setHintToolTip(const std::string & hint) = 0;

    void setHintToolTip(const QString & hint)
    {
        setHintToolTip( hint.toStdString() );
    }

    //void setHintToolTip(const char* hint)
    //{
    //    setHintToolTip(std::string(hint));
    //}

    /**
     * @brief Get the tooltip text.
     **/
    virtual const std::string & getHintToolTip() const = 0;

    /**
     * @brief Returns whether the hint is encoded in markdown or not
     **/
    virtual bool isHintInMarkdown() const = 0;
    virtual void setHintIsMarkdown(bool b) = 0;

    /**
     * @brief Call this to set a custom interact entry point, replacing any existing gui.
     **/
    virtual void setCustomInteract(const std::shared_ptr<OfxParamOverlayInteract> & interactDesc) = 0;
    virtual std::shared_ptr<OfxParamOverlayInteract> getCustomInteract() const = 0;
    virtual void swapOpenGLBuffers() OVERRIDE = 0;
    virtual void redraw() OVERRIDE = 0;
    virtual void getViewportSize(double &width, double &height) const OVERRIDE = 0;
    virtual void getPixelScale(double & xScale, double & yScale) const OVERRIDE = 0;
#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const OVERRIDE = 0;
#endif
    virtual void getBackgroundColour(double &r, double &g, double &b) const OVERRIDE = 0;

    virtual RectD getViewportRect() const OVERRIDE = 0;
    virtual void getCursorPosition(double& x, double& y) const OVERRIDE = 0;
    virtual void saveOpenGLContext() OVERRIDE = 0;
    virtual void restoreOpenGLContext() OVERRIDE = 0;

    /**
     * @brief Returns whether any interact associated to this knob should be drawn or not
     **/
    bool shouldDrawOverlayInteract() const;

    /**
     * @brief Converts the given (x,y) coordinates which are in OpenGL canonical coordinates to widget coordinates.
     **/
    virtual void toWidgetCoordinates(double *x, double *y) const OVERRIDE = 0;

    /**
     * @brief Converts the given (x,y) coordinates which are in widget coordinates to OpenGL canonical coordinates
     **/
    virtual void toCanonicalCoordinates(double *x, double *y) const OVERRIDE = 0;

    /**
     * @brief Returns the font height, i.e: the height of the highest letter for this font
     **/
    virtual int getWidgetFontHeight() const OVERRIDE = 0;

    /**
     * @brief Returns for a string the estimated pixel size it would take on the widget
     **/
    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE = 0;

    /**
     * @brief If this is an openfx param, this is the pointer to the handle.
     **/
    virtual void setOfxParamHandle(void* ofxParamHandle) = 0;
    virtual void* getOfxParamHandle() const = 0;

    /**
     * @brief For MultiInstance effects, flagging a knob as instance specific will make it appear in the table of the instances
     * instead as the regular way of showing knobs.
     * Not MT-safe, should be called right away after creation.
     **/
    virtual void setAsInstanceSpecific() = 0;
    virtual bool isInstanceSpecific() const = 0;

    /**
     * @brief If this knob has a gui view, then the gui view should set the animation of this knob on the application's knob clipboard.
     **/
    virtual void copyAnimationToClipboard() const = 0;

    /**
     * @brief Dequeues any setValue/setValueAtTime calls that were queued in the queue.
     * @returns true if any value was dequeued
     **/
    virtual bool dequeueValuesSet(bool disableEvaluation) = 0;

    /**
     * @brief Drops the setValue/setValueAtTime calls queued while the holder renders, which then
     * never apply.
     **/
    virtual void discardQueuedValues() = 0;

    /**
     * @brief Drops the curve edits made on the GUI curves while the holder renders, which then never
     * reach the internal curves, and shows the internal curves on the GUI curves again.
     **/
    virtual void discardGuiCurveChanges() = 0;

    /**
     * @brief Returns the current time if attached to a timeline or the time being rendered
     **/
    virtual double getCurrentTime() const = 0;

    /**
     * @brief Returns the current view being rendered
     **/
    virtual ViewIdx getCurrentView() const = 0;
    virtual std::shared_ptr<KnobSignalSlotHandler> getSignalSlotHandler() const = 0;

    /**
     * @brief Adds a new listener to this knob. This is just a pure notification about the fact that the given knob
     * is now listening to the values/keyframes of "this" either via a hard-link (slave/master) or via its expressions
     * @param isExpression Is this listener listening through expressions or via a slave/master link
     * @param listenerDimension The dimension of the listener that is listening to this knob
     * @param listenedDimension The dimension of this knob that is listened to by the listener
     * @param listenedToView The view of listenedToDimension read, -1 for any view
     **/
    virtual void addListener(const bool isExpression,
                             const int listenerDimension,
                             const int listenedToDimension,
                             const KnobIPtr& listener,
                             const int listenedToView = -1)
        = 0;
    /**
     * @brief Adds to nodes the nodes whose parameters this knob's expressions and links read,
     * directly or through theirs, the nodes whose metadata they read, and the tracker nodes whose
     * tracks they read. With metadataSources, also adds to it the nodes whose metadata they read.
     **/
    virtual void getAllExpressionDependenciesRecursive(std::set<NodePtr>& nodes,
                                                       std::set<NodePtr>* metadataSources = NULL) const
        = 0;

private:
    virtual void removeListener(KnobI* listener, int listenerDimension) = 0;

public:

    virtual bool useHostOverlayHandle() const { return false; }

protected:

    virtual bool setHasModifications(int dimension, bool value, bool lock) = 0;

    /**
     * @brief Slaves the value for the given dimension to the curve
     * at the same dimension for the knob 'other'.
     * In case of success, this function returns true, otherwise false.
     **/
    virtual bool slaveToInternal(int dimension, const KnobIPtr &  other, int otherDimension, Natron::ValueChangedReasonEnum reason,
                                 bool ignoreMasterPersistence) = 0;

    /**
     * @brief Unslaves a previously slaved dimension. The implementation should assert that
     * the dimension was really slaved.
     **/
    virtual void unSlaveInternal(int dimension, Natron::ValueChangedReasonEnum reason, bool copyState) = 0;

public:

    virtual void onKnobAboutToAlias(const KnobIPtr& /*slave*/) {}


    /**
     * @brief Calls slaveTo with a value changed reason of eValueChangedReasonNatronInternalEdited.
     * @param ignoreMasterPersistence If true the master will not be serialized.
     **/
    bool slaveTo(int dimension, const KnobIPtr & other, int otherDimension, bool ignoreMasterPersistence = false);


    void storeLink(int slaveDimension,
                   const std::string& nodeNameFull,
                   const std::string& nodeName,
                   const std::string& trackName,
                   const std::string& knobName,
                   int dimension)
    {
        _links.push_back(Link(slaveDimension, nodeNameFull, nodeName, trackName, knobName, dimension));
    }

    /**
     * @brief Resolves the links stored by storeLinksFromSerialization(). A link whose target is
     * not found throws when throwOnFailure is set; otherwise it is skipped, and when
     * missingTargets is given the target is added to it as "node.knob" or "node.track.knob".
     **/
    void restoreLinks(const NodesList& allNodes,
                      const std::map<std::string, std::string>& oldNewScriptNamesMapping,
                      bool throwOnFailure,
                      std::vector<std::string>* missingTargets = NULL);

    /**
     * @brief Whether a one-way link to master is one a file holds: only those are saved, and only
     * those are made again by restoreLinks().
     **/
    static bool isSavedOneWayLinkMaster(const KnobIPtr& master);

    /**
     * @brief Stores the links serialization saved, for restoreLinks() to resolve once every node exists.
     **/
    void storeLinksFromSerialization(const Serialization::KnobSerialization& serialization);

    /**
     * @brief Stores only the link groups serialization saved, for KnobHelper::restoreLinkGroups(). Used by
     * holders such as track markers whose one-way links belong to their subsystem and are not restored.
     **/
    void storeLinkGroupsFromSerialization(const Serialization::KnobSerialization& serialization);

    /**
     * @brief Restores the expressions serialization saved, with each old node script name of
     * oldNewScriptNamesMapping replaced by its new one. Only valid once every knob the
     * expressions may refer to exists.
     **/
    void restoreExpressionsFromSerialization(const Serialization::KnobSerialization& serialization,
                                             const std::map<std::string, std::string>& oldNewScriptNamesMapping);

    /**
     * @brief The link group a dimension was saved in, kept by storeLinksFromSerialization() until
     * KnobHelper::restoreLinkGroups() rebuilds the groups of everything that was saved with it.
     **/
    struct StoredLinkGroup {
        int dimension;
        std::string id;
        bool linked;
        bool nodeLink;
    };

    /**
     * @brief Returns the link groups storeLinksFromSerialization() kept and forgets them.
     **/
    std::vector<StoredLinkGroup> takeStoredLinkGroups()
    {
        std::vector<StoredLinkGroup> ret;
        ret.swap(_storedLinkGroups);

        return ret;
    }

    /**
     * @brief Forgets the links and link groups stored and not restored yet, so that storing a
     * newer serialization replaces them rather than adding to them.
     **/
    void clearStoredLinks()
    {
        _links.clear();
        _storedLinkGroups.clear();
    }

private:
    struct Link {
        int slaveDimension;
        std::string nodeNameFull;
        std::string nodeName;
        std::string trackName;
        std::string knobName;
        int dimension; // -1 means alias

        Link(int slaveDimension_,
             const std::string& nodeNameFull_,
             const std::string& nodeName_,
             const std::string& trackName_,
             const std::string& knobName_,
             int dimension_)
        : slaveDimension(slaveDimension_)
        , nodeNameFull(nodeNameFull_)
        , nodeName(nodeName_)
        , trackName(trackName_)
        , knobName(knobName_)
        , dimension(dimension_)
        {}
    };

    std::vector<Link> _links;
    std::vector<StoredLinkGroup> _storedLinkGroups;

public:

    virtual bool isMastersPersistenceIgnored() const = 0;
    virtual KnobIPtr createDuplicateOnHolder(KnobHolder* otherHolder,
                                            const std::shared_ptr<KnobPage>& page,
                                            const std::shared_ptr<KnobGroup>& group,
                                            int indexInParent,
                                            bool makeAlias,
                                            const std::string& newScriptName,
                                            const std::string& newLabel,
                                            const std::string& newToolTip,
                                            bool refreshParams,
                                            bool isUserKnob) = 0;

    /**
     * @brief If a knob was created using createDuplicateOnHolder(effect,true), this function will return true
     **/
    virtual KnobIPtr getAliasMaster() const = 0;

    /**
     * @brief Makes this knob an alias of master, a permanent two-way link on every dimension (see
     * linkAsAlias()), or with doAlias false ends that alias, each knob keeping its current state.
     **/
    virtual bool setKnobAsAliasOfThis(const KnobIPtr& master, bool doAlias) = 0;

    /**
     * @brief The knobs whose alias master is this knob.
     **/
    virtual KnobsVec getAliasesOfThis() const = 0;

    /**
     * @brief Links a dimension of this knob two-way to a dimension of other: this dimension joins the
     * link group of other's dimension, or a new one, and takes the group's value, animation and
     * expression. An edit through any linked member then reaches every other linked member.
     * A thisDimension of -1 links every dimension the two knobs have in common one-to-one, or every
     * dimension of this knob to otherDimension when that is not -1.
     * Returns false if the types are not compatible or nothing was linked.
     **/
    virtual bool linkTo(int thisDimension, const KnobIPtr& other, int otherDimension) = 0;

    /**
     * @brief Like linkTo() on every dimension, with groups that cannot be unlinked.
     **/
    virtual bool linkAsAlias(const KnobIPtr& other) = 0;

    /**
     * @brief Leaves every link group that is not permanent, keeping the current value, animation and
     * expression. The knob stays known to those groups so that relinkToGroups() can rejoin them.
     * Returns false if there was nothing to unlink.
     **/
    virtual bool unlinkFromGroups() = 0;

    /**
     * @brief Rejoins the groups left by unlinkFromGroups(), discarding this knob's own state for theirs.
     **/
    virtual bool relinkToGroups() = 0;

    /**
     * @brief Leaves the link group of the dimension, or of every dimension for -1, permanent groups
     * included, without remembering it: the knob keeps its current state and cannot rejoin the group.
     **/
    virtual void leaveLinkGroups(int dimension) = 0;

    /**
     * @brief Pastes what Copy Value, Copy Animation or Copy Link put on the clipboard from other.
     * fromDimension is the dimension that was copied, or -1 for all of them, and targetDimension the
     * dimension of this knob pasted onto, or -1 for all of them. Each target dimension takes the
     * source dimension given by getPasteSourceDimension(). A link paste links each of them two-way to
     * its source dimension, starting from the source's state, and skips dimensions in a permanent group.
     * Returns false if the types are not compatible or nothing was pasted.
     **/
    virtual bool pasteFrom(const KnobIPtr& other, Natron::KnobClipBoardType type, int fromDimension, int targetDimension) = 0;

    /**
     * @brief The dimension of the copied knob, which has fromDimensionCount dimensions, that a paste
     * gives to dimension of the target, or -1 if that dimension is left as it is: one copied
     * dimension, or a knob with a single one, fills every target dimension; otherwise each target
     * dimension takes the same one, and a single target dimension the source has not takes the first.
     **/
    static int getPasteSourceDimension(int dimension, int targetDimension, int fromDimension, int fromDimensionCount);

    /**
     * @brief Whether knob is an alias or has aliases, i.e. any of its dimensions is in a permanent link group.
     * Pasting a link from such a knob is refused: the target would join the permanent group and
     * could never be unlinked.
     **/
    static bool isAliasKnob(const KnobI* knob);

    virtual bool isLinked(int dimension) const = 0;
    virtual bool isLinkPermanent(int dimension) const = 0;
    virtual bool hasRelinkableGroups() const = 0;

    /**
     * @brief The group the dimension is in, linked or not, or a null pointer.
     **/
    virtual KnobLinkGroupPtr getLinkGroup(int dimension) const = 0;

    /**
     * @brief For each linked dimension of this knob, the other dimensions currently linked to it.
     **/
    virtual std::vector<KnobLinkedDimension> getLinkedKnobs() const = 0;

    /**
     * @brief Calls slaveTo with a value changed reason of eValueChangedReasonUserEdited.
     **/
    void onKnobSlavedTo(int dimension, const KnobIPtr& other, int otherDimension);


    /**
     * @brief Calls unSlave with a value changed reason of eValueChangedReasonNatronInternalEdited.
     **/
    void unSlave(int dimension, bool copyState);

    /**
     * @brief Returns a list of all the knobs whose value depends upon this knob.
     **/
    virtual void getListeners(ListenerDimsMap & listeners) const = 0;

    /**
     * @brief Calls unSlave with a value changed reason of eValueChangedReasonUserEdited.
     **/
    void onKnobUnSlaved(int dimension);

    /**
     * @brief Returns a valid pointer to a knob if the value at
     * the given dimension is slaved.
     **/
    virtual std::pair<int, KnobIPtr> getMaster(int dimension) const = 0;

    /**
     * @brief Returns true if the value at the given dimension is slave to another parameter
     **/
    virtual bool isSlave(int dimension) const = 0;

    /**
     * @brief Get the current animation level.
     **/
    virtual Natron::AnimationLevelEnum getAnimationLevel(int dimension) const = 0;

    /**
     * @brief Restores the default value
     **/
    virtual void resetToDefaultValue(int dimension) = 0;
    virtual void resetToDefaultValueWithoutSecretNessAndEnabledNess(int dimension) = 0;

    /**
     * @brief Must return true if this Lnob holds a POD (plain old data) type, i.e. int, bool, or double.
     **/
    virtual bool isTypePOD() const = 0;

    /**
     * @brief Must return true if the other knobs type can convert to this knob's type.
     **/
    virtual bool isTypeCompatible(const KnobIPtr & other) const = 0;
    std::shared_ptr<KnobPage> getTopLevelPage() const;

    /**
     * @brief A hash of what this knob feeds a render: for each dimension its static value and
     * clamping range, its whole animation curve, its expression and any data the knob type keeps
     * beside them (the selected choice entry ID, parametric curves, string keyframes). A slaved
     * dimension hashes as the master dimension it follows. Two knobs in the same state hash
     * equal whatever edits led there; labels, visibility and other GUI state do not count.
     * The hash of every knob an expression reads is folded in, and an expression calling something
     * volatile (random, time, files) hashes differently in each session.
     * Cheap to call repeatedly: each dimension's own hash is memoized until the knob changes;
     * the dependency part of an expression is recomputed on every call.
     * MT-safe.
     **/
    virtual U64 getContentHash() const = 0;

    /**
     * @brief Appends getContentHash() to h.
     **/
    void appendContentHash(ContentHasher& h) const;

    /**
     * @brief The memoized hash of one dimension, through its master if it is slaved. MT-safe.
     **/
    virtual U64 getDimensionContentHash(int dimension) const = 0;

    /**
     * @brief Discards the memoized content hash. Must be called after, never before, any change
     * to what getContentHash() covers. MT-safe.
     **/
    virtual void invalidateContentHash() = 0;

    /**
     * @brief Marks a node-level GUI knob whose value never feeds a render, even though it is
     * persistent or evaluates on change. Set once at creation.
     **/
    virtual void setHashExempt(bool exempt) = 0;
    virtual bool isHashExempt() const = 0;

    /**
     * @brief Puts a render-hashed knob in a hash namespace, such as the attribute namespace of a
     * render delegate ("cycles"): the node keeps its content out of the node hash and digests it
     * per namespace instead (Node::getHashNamespaces()). Every node downstream folds every
     * namespace, but one that reads only some, such as USDRender
     * (EffectInstance::consumesHashNamespaces()). Empty, the default, is no namespace. Set once
     * at creation.
     **/
    virtual void setHashNamespace(const std::string& hashNamespace) = 0;
    virtual std::string getHashNamespace() const = 0;

    /**
     * @brief True if this knob's content belongs in the node hash: it holds data (not a page,
     * group, separator or plain button), is not hash-exempt, and is saved or evaluates on change.
     * Persistence alone qualifies so that secret OFX state params stay hashed.
     **/
    virtual bool isRenderHashed() const = 0;

    /**
     * @brief Reports whether any dimension has an expression, and whether getContentHash() can
     * change without this knob's invalidateContentHash() being called: a master link or an
     * expression reads another knob, and some knobs hash state outside the memo (a file on disk).
     * Only the expression set, the master links and the knob type decide this, and all of them
     * invalidate the knob's hash when they change.
     **/
    virtual void getContentHashDependencies(bool* hasExpression, bool* readsOutsideKnob) const = 0;

    /**
     * @brief Registers something that makes this knob's value depend on render context
     * variables. Adding or removing a source invalidates every memoized read-set. MT-safe.
     **/
    virtual void addContextReadSource(const ContextReadSourcePtr& source) = 0;
    virtual void removeContextReadSource(const ContextReadSourcePtr& source) = 0;
    virtual bool hasContextReadSources() const = 0;

    /**
     * @brief The union of the reads of the sources registered on this knob; empty without any.
     * MT-safe.
     **/
    virtual RenderContextReadSet getContextReadSet() const = 0;
};

/**
 * @brief Brackets a knob content write, from before the store until after the hash marks it
 * raises. A knob stores its value before it marks its node, so a cache keyed by a node hash can
 * otherwise derive from the new value and still read the old hash and mark count on both sides
 * of the derive. A cache filled only when isSettled() held for a snapshot taken before its mark
 * count, and the snapshot is unchanged after the derive, cannot have seen a write its hash misses:
 * a write that began before the snapshot either ended, with its marks raised before the hash was
 * read, or is still counted in it; one that began after it moves the snapshot.
 **/
class KnobContentWrite {
public:
    KnobContentWrite();
    ~KnobContentWrite();

    void finish();

    static U64 snapshot();
    static bool isSettled(U64 snapshot);

    /// True if no write is in flight at the call. CleanHashSnapshot relies on it.
    static bool noneInFlight();

    /**
     * @brief Waits, yielding, until no write is in flight, for at most limitMicroseconds; returns
     * whether that happened. Only for callers that cannot refresh a hash and must not sleep, since
     * a write's in-flight span covers just its store and the marks it raises. Returns false at
     * once when the calling thread has a write open itself.
     **/
    static bool awaitNoneInFlight(U64 limitMicroseconds);

private:
    bool _open;
};

/**
 * @brief While one lives on the calling thread, a plug-in's own edits there are refused rather
 * than applied: knob values and keys it sets, and the options and properties it changes on its
 * parameters. Held around a plug-in action that may run on any thread at any frame, which must
 * leave the parameters as the main thread sees them; the refusals are counted so the holder can
 * have the main thread redo the action and apply them.
 **/
class PluginEditsDeferral {
public:
    PluginEditsDeferral();
    ~PluginEditsDeferral();

    /// True, and the refusal counted, if a deferral lives on the calling thread.
    static bool refuse();

    bool hasRefused() const { return _refused > 0; }

private:
    PluginEditsDeferral(const PluginEditsDeferral&);
    PluginEditsDeferral& operator=(const PluginEditsDeferral&);

    PluginEditsDeferral* _previous;
    int _refused;
};

/**
 * @brief While alive, collects the knobs this thread reads through getValue() and
 * getValueAtTime(), so that an expression's reads the parser cannot see (a node found by getattr,
 * a parameter picked in a loop) become its dependencies. Scopes nest: a read lands in the innermost.
 **/
class ExpressionReadRecorder {
public:
    struct Read {
        KnobIWPtr knob;
        int dimension;
        int view;
    };
    typedef std::vector<Read> Reads;

    /// The curve nodes whose sets the expression read through curveNet(), each once.
    typedef std::vector<NodeWPtr> CurveReads;

    ExpressionReadRecorder(const KnobI* evaluating, int evaluatingDimension, ViewIdx evaluatingView);
    ~ExpressionReadRecorder();

    static void record(KnobI* knob, int dimension, ViewSpec view);

    static void recordCurveRead(const NodePtr& source);

    const Reads& getReads() const
    {
        return _reads;
    }

    const CurveReads& getCurveReads() const
    {
        return _curveReads;
    }

private:
    ExpressionReadRecorder(const ExpressionReadRecorder&);
    ExpressionReadRecorder& operator=(const ExpressionReadRecorder&);

    ExpressionReadRecorder* _outer;
    const KnobI* _evaluating;
    int _evaluatingDimension;
    int _evaluatingView;
    Reads _reads;
    CurveReads _curveReads;
};

///Skins the API of KnobI by implementing most of the functions in a non templated manner.
struct KnobHelperPrivate;
class KnobHelper
    : public KnobI
{
    Q_DECLARE_TR_FUNCTIONS(KnobHelper)

    // friends
    friend class KnobHolder;

public:

    enum ValueChangedReturnCodeEnum
    {
        eValueChangedReturnCodeNoKeyframeAdded = 0,
        eValueChangedReturnCodeKeyframeModified,
        eValueChangedReturnCodeKeyframeAdded,
        eValueChangedReturnCodeNothingChanged,
    };

    /**
     * @brief Creates a new Knob that belongs to the given holder, with the given label.
     * The name of the knob will be equal to the label, you can change it by calling setName()
     * The dimension parameter indicates how many dimension the knob should have.
     * If declaredByPlugin is false then Natron will never call onKnobValueChanged on the holder.
     **/
    KnobHelper(KnobHolder*  holder,
               const std::string &label,
               int dimension = 1,
               bool declaredByPlugin = true);

    virtual ~KnobHelper();

private:
    virtual void deleteKnob() OVERRIDE FINAL;

    // With visited shared across the knobs of a holder, each knob they reach is walked once. held
    // keeps the knobs in visited alive, so that no address in it is reused by another knob.
    void getAllExpressionDependenciesRecursive(std::set<NodePtr>& nodes,
                                               std::set<NodePtr>* metadataSources,
                                               std::set<const KnobHelper*>* visited,
                                               std::vector<KnobIPtr>* held) const;

public:

    struct KnobTLSData
    {
        // Scopes that keep every expression of the knob from running, such as a validation.
        int expressionRecursionLevel;
        // The (dimension, view) pairs whose expression this thread is evaluating.
        std::vector<std::pair<int, int>> evaluating;

        KnobTLSData()
            : expressionRecursionLevel(0)
            , evaluating()
        {
        }
    };

    typedef std::shared_ptr<KnobTLSData> KnobDataTLSPtr;

    virtual void setKnobGuiPointer(const std::shared_ptr<KnobGuiI>& ptr) OVERRIDE FINAL;
    virtual std::shared_ptr<KnobGuiI> getKnobGuiPointer() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getAllDimensionVisible() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setDimensionsUnfoldedInGui(bool unfolded) OVERRIDE FINAL;
    virtual bool getDimensionsUnfoldedInGui() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setDimensionsInRowsInGui(bool inRows) OVERRIDE FINAL;
    virtual bool getDimensionsInRowsInGui() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool hasDimensionsFoldState() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void restoreDimensionsUnfoldedInGui(bool unfolded, bool inRows) OVERRIDE FINAL;
    /**
     * @brief Returns the knob was created by a plugin or added automatically by Natron (e.g like mask knobs)
     **/
    virtual bool isDeclaredByPlugin() const OVERRIDE FINAL;
    virtual void setAsInstanceSpecific() OVERRIDE FINAL;
    virtual bool isInstanceSpecific() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setDynamicallyCreated() OVERRIDE FINAL;
    virtual bool isDynamicallyCreated() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setAsUserKnob(bool b) OVERRIDE FINAL;
    virtual bool isUserKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    /**
     * @brief Set a shared ptr to the signal slot handler, that will live as long as the knob lives.
     * It is set by the factory, do not call it yourself.
     **/
    void setSignalSlotHandler(const std::shared_ptr<KnobSignalSlotHandler> & handler);

    virtual std::shared_ptr<KnobSignalSlotHandler> getSignalSlotHandler() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return _signalSlotHandler;
    }

    //////////////////////////////////////////////////////////////////////
    ///////////////////////////////////
    /////////////////////////////////// Implementation of KnobI
    //////////////////////////////////////////////////////////////////////

    ///Populates for each dimension: the enabled state, the curve and the animation level
    virtual void populate() OVERRIDE;
    virtual void beginChanges() OVERRIDE FINAL;
    virtual void endChanges() OVERRIDE FINAL;
    virtual void blockValueChanges() OVERRIDE FINAL;
    virtual void unblockValueChanges() OVERRIDE FINAL;
    virtual bool isValueChangesBlocked() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void blockListenersNotification() OVERRIDE FINAL;
    virtual void unblockListenersNotification() OVERRIDE FINAL;
    virtual bool isListenersNotificationBlocked() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool evaluateValueChange(int dimension, double time, ViewSpec view,  Natron::ValueChangedReasonEnum reason) OVERRIDE FINAL;

protected:
    // Returns true if the knobChanged handler was called
    bool evaluateValueChangeInternal(int dimension,
                                     double time,
                                     ViewSpec view,
                                     Natron::ValueChangedReasonEnum reason,
                                     Natron::ValueChangedReasonEnum originalReason);

    virtual void onInternalValueChanged(int /*dimension*/,
                                        double /*time*/,
                                        ViewSpec /*view*/)
    {
    }

public:


    virtual double random(double min, double max, double time, unsigned int seed = 0) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual double random(double min = 0., double max = 1.) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int randomInt(int min, int max, double time, unsigned int seed = 0) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int randomInt(int min, int max) const OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:


    void randomSeed(double time, unsigned int seed) const;

#ifdef DEBUG
    //Helper to set breakpoints in templated code
    void debugHook();
#endif

private:


    virtual void removeAnimationWithReason(ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason) OVERRIDE FINAL;
    virtual void deleteValueAtTime(Natron::CurveChangeReason curveChangeReason, double time, ViewSpec view,  int dimension,bool copyCurveValueAtTimeToInternalValue) OVERRIDE FINAL;
    virtual void deleteValuesAtTime(Natron::CurveChangeReason curveChangeReason, const std::list<double>& times, ViewSpec view, int dimension, bool copyCurveValueAtTimeToInternalValue) OVERRIDE FINAL;

public:

    virtual void onKeyFrameRemoved(double time, ViewSpec view, int dimension, bool copyCurveValueAtTimeToInternalValue) OVERRIDE FINAL;
    virtual bool moveValueAtTime(Natron::CurveChangeReason reason, double time, ViewSpec view, int dimension, double dt, double dv, KeyFrame* newKey) OVERRIDE FINAL;
    virtual bool moveValuesAtTime(Natron::CurveChangeReason reason, ViewSpec view,  int dimension, double dt, double dv, std::vector<KeyFrame>* keyframes) OVERRIDE FINAL;

private:
    bool moveValueAtTimeInternal(bool useGuiCurve, double time, ViewSpec view, int dimension, double dt, double dv, KeyFrame* newKey);

public:


    virtual bool transformValueAtTime(Natron::CurveChangeReason curveChangeReason, double time, ViewSpec view, int dimension, const Transform::Matrix3x3& matrix, KeyFrame* newKey) OVERRIDE FINAL;
    virtual bool transformValuesAtTime(Natron::CurveChangeReason curveChangeReason, ViewSpec view,  int dimension, const Transform::Matrix3x3& matrix, std::vector<KeyFrame>* keyframes) OVERRIDE FINAL;

private:
    bool transformValueAtTimeInternal(bool useGuiCurve, double time, ViewSpec view, int dimension, const Transform::Matrix3x3& matrix, KeyFrame* newKey);

public:

    virtual void cloneCurve(ViewSpec view, int dimension, const Curve& curve) OVERRIDE FINAL;
    virtual bool setInterpolationAtTime(Natron::CurveChangeReason reason, ViewSpec view, int dimension, double time, Natron::KeyframeTypeEnum interpolation, KeyFrame* newKey) OVERRIDE FINAL;
    virtual bool setTangentsAtTime(Natron::CurveChangeReason reason, ViewSpec view, int dimension, double time, const KeyTangents& tangents, KeyFrame* newKey) OVERRIDE FINAL;
    virtual void deleteAnimationBeforeTime(double time, ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason) OVERRIDE FINAL;
    virtual void deleteAnimationAfterTime(double time, ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason) OVERRIDE FINAL;

private:

    void deleteAnimationConditional(double time, ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason, bool before);

public:


    virtual bool getKeyFrameTime(ViewSpec view, int index, int dimension, double* time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getLastKeyFrameTime(ViewSpec view, int dimension, double* time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getFirstKeyFrameTime(ViewSpec view, int dimension, double* time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getKeyFramesCount(ViewSpec view, int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getNearestKeyFrameTime(ViewSpec view, int dimension, double time, double* nearestTime) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getKeyFrameIndex(ViewSpec view, int dimension, double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::shared_ptr<Curve> getCurve(ViewSpec view, int dimension, bool byPassMaster = false) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isAnimated( int dimension, ViewSpec view = ViewSpec::current() ) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool hasAnimation() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool checkInvalidExpressions() OVERRIDE FINAL;
    virtual void restoreExpressionFunctions() OVERRIDE FINAL;
    virtual bool isExpressionValid(int dimension, std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setExpressionInvalid(int dimension, bool valid, const std::string& error) OVERRIDE FINAL;
    virtual void setExpressionMissingNode(int dimension, const NodePtr& node, const std::string& error) OVERRIDE FINAL;
    virtual void getExpressionMissingNodeNames(int dimension, std::set<std::string>* names) const OVERRIDE FINAL;

private:
    // Makes the expression of dimension valid again if only the deactivation of nodes now back
    // made it invalid, returning false if it must be set again instead.
    bool restoreExpressionOfReturnedNodes(int dimension);

protected:
public:
    virtual void setExpressionInternal(int dimension, const std::string& expression, bool hasRetVariable, bool clearResults, bool failIfInvalid) OVERRIDE FINAL;
    virtual void replaceNodeNameInExpressionCode(int dimension,
                                                 const std::string& oldName,
                                                 const std::string& newName) OVERRIDE FINAL;
    virtual void clearExpression(int dimension, bool clearResults) OVERRIDE FINAL;
    virtual std::string validateExpression(const std::string& expression, int dimension, bool hasRetVariable,
                                           std::string* resultAsString) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // A knob being deleted or about to get a new expression must not listen to its read source
    // again, which a plain clear does when there was no expression to stand in for it.
    void clearExpressionInternal(int dimension, bool clearResults, bool restoreListeners);

    // As validateExpression, also handing back in *function (a new reference, or null) the
    // function the expression is evaluated by.
    std::string validateExpressionInternal(const std::string& expression, int dimension, bool hasRetVariable,
                                           std::string* resultAsString, PyObject** function);

public:
protected:

    template <typename T>
    static T pyObjectToType(PyObject* o);

    virtual void refreshListenersAfterValueChange(ViewSpec view, Natron::ValueChangedReasonEnum reason, int dimension) OVERRIDE FINAL;

public:

    virtual bool isExpressionUsingRetVariable(int dimension = 0) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Whether the expression of dimension gives the same value at every time, classified
     * on first use after the expression was set or the results were cleared. False without an
     * expression, and whenever the expression could read anything that varies in time.
     **/
    virtual bool isExpressionTimeIndependent(int dimension) const WARN_UNUSED_RETURN { return false; }

    /**
     * @brief Classifies the expression of dimension from its text and the knobs it reads, without
     * keeping the result: the owner of the kept classification stores it.
     **/
    bool computeExpressionTimeIndependence(int dimension) const;

    virtual bool getExpressionDependencies(int dimension, std::list<std::pair<KnobIWPtr, int> >& dependencies) const OVERRIDE FINAL;
    virtual void addMetadataDependency(int dimension, const NodePtr& node) OVERRIDE FINAL;
    virtual void getMetadataDependencies(int dimension, std::list<NodePtr>* nodes) const OVERRIDE FINAL;

    /**
     * @brief Makes the expression of dimension read the set of the curve node source through
     * curveNet(): its content hash then folds the pin of source (CurveNetReadPins), which is kept
     * cooking, and each set published for it refreshes the dimension. A read closing a cycle is
     * refused instead, the expression then failing with why: one from a knob inside the network
     * source is in, one of a network that drives dimension, or one of a node whose hash depends on
     * dimension. Dropped with the expression. Main thread.
     **/
    void addCurveNetRead(int dimension, const NodePtr& source);

    /**
     * @brief The curve nodes the expression of dimension reads through curveNet(), as
     * addCurveNetRead() registered them.
     **/
    void getCurveNetReads(int dimension, std::list<NodePtr>* sources) const;

    /**
     * @brief Appends to sources, each once, the other nodes whose hashes the content hash of
     * dimension folds: those whose metadata this knob's expression reads, and so on through the
     * knobs its expression or master link reads. Each (knob, dimension) passed through is added to
     * visited, and not walked again.
     **/
    void appendHashedMetadataSources(int dimension, std::vector<NodePtr>* sources, std::set<std::pair<const KnobI*, int>>* visited) const;

    /**
     * @brief True if some expression reads node metadata.
     **/
    static bool anyExpressionReadsMetadata();

    /**
     * @brief A counter that every edit able to alter what appendHashedMetadataSources() finds for
     * some knob moves: an expression's knob or metadata reads, a master link, the knobs a holder
     * has or which of them are render-hashed. Read it before walking the knobs, so that an edit
     * landing meanwhile leaves the result stale.
     **/
    static U64 getHashedMetadataSourcesGeneration();
    static void moveHashedMetadataSourcesGeneration();

    /**
     * @brief Moved whenever a Python name an expression's function is reached by may stop
     * leading to it, so that functions kept for evaluation are looked up again.
     **/
    static void moveExpressionFunctionsGeneration();

    /**
     * @brief For tests: how many times an expression's function was looked up by its Python
     * name, and how many evaluations ran the expression as a script instead of calling it.
     **/
    static U64 getExpressionFunctionsResolvedCount();
    static U64 getExpressionScriptsRunCount();

    /**
     * @brief For tests: how many times an expression of any knob was evaluated.
     **/
    static U64 getExpressionEvaluationCount();

    /**
     * @brief For tests: how many computed results were discarded because the results of their
     * dimension were cleared or replaced while they were computed, and how many because a
     * binding of the context key was edited meanwhile.
     **/
    static U64 getExpressionResultStoresDroppedByGeneration();
    static U64 getExpressionResultStoresDroppedByBindings();

    /**
     * @brief For tests: how many times the results of a dimension were cleared or its expression replaced.
     **/
    static U64 getExpressionResultClears();

    /**
     * @brief For tests: how many listener refreshes refreshListenersAfterValueChange() made.
     **/
    static U64 getListenerRefreshCount();

    /**
     * @brief For tests: called with the knob at the start of each content hash invalidation, on
     * the writing thread, after the edit is stored and before any hash is marked. An empty
     * function removes it; a call already in progress runs on.
     **/
    typedef std::function<void(const KnobI* knob)> ContentInvalidationHook;
    static void setContentInvalidationHookForTesting(const ContentInvalidationHook& hook);
    virtual std::string getExpression(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<std::shared_ptr<Curve>  > & getCurves() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setAnimationEnabled(bool val) OVERRIDE FINAL;
    virtual bool isAnimationEnabled() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string  getLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    void setLabel(const std::string& label) OVERRIDE FINAL;
    void setLabel(const QString & label) { setLabel( label.toStdString() ); }

    virtual void setIconLabel(const std::string& iconFilePath, bool checked = false) OVERRIDE FINAL;
    virtual const std::string& getIconLabel(bool checked = false) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KnobHolder* getHolder() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setHolder(KnobHolder* holder) OVERRIDE FINAL;

    /**
     * @brief The holder, null when it is gone. pin keeps it alive while held; it stays null for a
     * holder that lives as long as its app, which is then returned as is.
     **/
    KnobHolder* pinHolder(KnobHolderPtr* pin) const WARN_UNUSED_RETURN;
    virtual int getDimension() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setAddNewLine(bool newLine) OVERRIDE FINAL;
    virtual void setAddSeparator(bool addSep) OVERRIDE FINAL;
    virtual bool isNewLineActivated() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isSeparatorActivated() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setSpacingBetweenItems(int spacing) OVERRIDE FINAL;
    virtual int getSpacingBetweenitems() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInViewerContextLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setInViewerContextLabel(const QString& label) OVERRIDE FINAL;
    virtual void setInViewerContextCanHaveShortcut(bool haveShortcut) OVERRIDE FINAL;
    virtual bool getInViewerContextHasShortcut() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setInViewerContextItemSpacing(int spacing) OVERRIDE FINAL;
    virtual int  getInViewerContextItemSpacing() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setInViewerContextAddSeparator(bool addSeparator) OVERRIDE FINAL;
    virtual bool  getInViewerContextAddSeparator() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setInViewerContextNewLineActivated(bool activated) OVERRIDE FINAL;
    virtual bool  getInViewerContextNewLineActivated() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setInViewerContextSecret(bool secret) OVERRIDE FINAL;
    virtual bool  getInViewerContextSecret() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setEnabled(int dimension, bool b) OVERRIDE FINAL;
    virtual void setDefaultEnabled(int dimension, bool b) OVERRIDE FINAL;
    virtual bool isEnabled(int dimension) const OVERRIDE FINAL;
    virtual bool isDefaultEnabled(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setAllDimensionsEnabled(bool b) OVERRIDE FINAL;
    virtual void setDefaultAllDimensionsEnabled(bool b) OVERRIDE FINAL;
    virtual void setSecret(bool b) OVERRIDE FINAL;
    virtual void setSecretByDefault(bool b) OVERRIDE FINAL;
    virtual bool getIsSecret() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getIsSecretRecursive() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setSecretLocked(bool locked) OVERRIDE FINAL;
    virtual bool isSecretLocked() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getDefaultIsSecret() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setIsFrozen(bool frozen) OVERRIDE FINAL;
    virtual void setDirty(bool d) OVERRIDE FINAL;
    virtual void setName(const std::string & name, bool throwExceptions = false) OVERRIDE FINAL;
    virtual const std::string & getName() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::string & getOriginalName() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setParentKnob(KnobIPtr knob) OVERRIDE FINAL;
    virtual void resetParent() OVERRIDE FINAL;
    virtual KnobIPtr getParentKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int determineHierarchySize() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setEvaluateOnChange(bool b) OVERRIDE FINAL;
    virtual bool getEvaluateOnChange() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getIsPersistent() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setIsPersistent(bool b) OVERRIDE FINAL;
    virtual bool isReadByRenders() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setReadByRenders(bool b) OVERRIDE FINAL;
    virtual void setCanUndo(bool val) OVERRIDE FINAL;
    virtual bool getCanUndo() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setIsMetadataSlave(bool slave) OVERRIDE FINAL;
    virtual bool getIsMetadataSlave() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setHintToolTip(const std::string & hint) OVERRIDE FINAL;
    void setHintToolTip(const QString & hint) { setHintToolTip( hint.toStdString() ); }

    //void setHintToolTip(const char* hint) { setHintToolTip(std::string(hint)); }
    virtual const std::string & getHintToolTip() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isHintInMarkdown() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setHintIsMarkdown(bool b) OVERRIDE FINAL;
    virtual void setCustomInteract(const std::shared_ptr<OfxParamOverlayInteract> & interactDesc) OVERRIDE FINAL;
    virtual std::shared_ptr<OfxParamOverlayInteract> getCustomInteract() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void swapOpenGLBuffers() OVERRIDE FINAL;
    virtual void redraw() OVERRIDE FINAL;
    virtual void getViewportSize(double &width, double &height) const OVERRIDE FINAL;
    virtual void getPixelScale(double & xScale, double & yScale) const OVERRIDE FINAL;
#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const OVERRIDE FINAL;
#endif
    virtual void getBackgroundColour(double &r, double &g, double &b) const OVERRIDE FINAL;
    virtual RectD getViewportRect() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getCursorPosition(double& x, double& y) const OVERRIDE FINAL;
    virtual void saveOpenGLContext() OVERRIDE FINAL;
    virtual void restoreOpenGLContext() OVERRIDE FINAL;
    virtual void toWidgetCoordinates(double *x, double *y) const OVERRIDE FINAL;
    virtual void toCanonicalCoordinates(double *x, double *y) const OVERRIDE FINAL;
    virtual int getWidgetFontHeight() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setOfxParamHandle(void* ofxParamHandle) OVERRIDE FINAL;
    virtual void* getOfxParamHandle() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isMastersPersistenceIgnored() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void copyAnimationToClipboard() const OVERRIDE FINAL;
    virtual double getCurrentTime() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The time the innermost expression running on this thread is evaluated at. False, with
     * time left alone, when no expression is running.
     **/
    static bool getExpressionEvaluationTime(double* time);

    virtual ViewIdx getCurrentView() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The view an expression is evaluated at: the requested one, for the current view the one the
    // calling thread renders or acts at, and for all views the main view.
    ViewIdx expressionView(ViewSpec view) const
    {
        if (view.isCurrent()) {
            return getCurrentView();
        }

        return view.isAll() ? ViewIdx(0) : ViewIdx(view.value());
    }

    virtual std::string getDimensionName(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setDimensionName(int dim, const std::string & name) OVERRIDE FINAL;
    virtual bool hasModifications() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool hasModifications(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool hasModificationsForSerialization() const OVERRIDE WARN_UNUSED_RETURN;
    virtual bool toSerialization(Serialization::KnobSerialization* serialization) OVERRIDE FINAL;
    virtual bool fromSerialization(const Serialization::KnobSerialization& serialization) OVERRIDE FINAL;
    virtual void checkAnimationLevel(ViewSpec view, int dimension) OVERRIDE FINAL;
    virtual KnobIPtr createDuplicateOnHolder(KnobHolder* otherHolder,
                                            const std::shared_ptr<KnobPage>& page,
                                            const std::shared_ptr<KnobGroup>& group,
                                            int indexInParent,
                                            bool makeAlias,
                                            const std::string& newScriptName,
                                            const std::string& newLabel,
                                            const std::string& newToolTip,
                                            bool refreshParams,
                                            bool isUserKnob) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KnobIPtr getAliasMaster() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool setKnobAsAliasOfThis(const KnobIPtr& master, bool doAlias) OVERRIDE FINAL;
    virtual bool linkTo(int thisDimension, const KnobIPtr& other, int otherDimension) OVERRIDE FINAL;
    virtual bool linkAsAlias(const KnobIPtr& other) OVERRIDE FINAL;
    virtual bool unlinkFromGroups() OVERRIDE FINAL;
    virtual bool relinkToGroups() OVERRIDE FINAL;
    virtual void leaveLinkGroups(int dimension) OVERRIDE FINAL;
    virtual bool pasteFrom(const KnobIPtr& other, Natron::KnobClipBoardType type, int fromDimension, int targetDimension) OVERRIDE FINAL;
    virtual KnobsVec getAliasesOfThis() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isLinked(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isLinkPermanent(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool hasRelinkableGroups() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KnobLinkGroupPtr getLinkGroup(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<KnobLinkedDimension> getLinkedKnobs() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Rebuilds the link groups that storeLinksFromSerialization() kept on the knobs of nodes,
     * and of the nodes inside them, once all of them exist: the dimensions saved with the same group
     * id are linked to each other only, never to a knob that was not saved with them. A group id saved
     * for a single dimension, or for dimensions already in one group together, changes nothing.
     *
     * With joinExistingGroups, as for pasted or duplicated copies, the dimensions saved with a group id
     * instead join the group the knob that id names is still in, when that group has a member on an
     * active node other than the given ones: copies join the groups of the knobs they were copied
     * from, and link only to each other when those are gone.
     *
     * otherKnobs are knobs held outside the nodes, such as the project's, whose stored groups are
     * rebuilt together with those of the nodes' knobs.
     **/
    static void restoreLinkGroups(const NodesList& nodes, bool joinExistingGroups = false, const KnobsVec& otherKnobs = KnobsVec());

    virtual U64 getContentHash() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual U64 getDimensionContentHash(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void invalidateContentHash() OVERRIDE FINAL;
    virtual void setHashExempt(bool exempt) OVERRIDE FINAL;
    virtual bool isHashExempt() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setHashNamespace(const std::string& hashNamespace) OVERRIDE FINAL;
    virtual std::string getHashNamespace() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isRenderHashed() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getContentHashDependencies(bool* hasExpression, bool* readsOutsideKnob) const OVERRIDE FINAL;
    virtual void addContextReadSource(const ContextReadSourcePtr& source) OVERRIDE FINAL;
    virtual void removeContextReadSource(const ContextReadSourcePtr& source) OVERRIDE FINAL;
    virtual bool hasContextReadSources() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RenderContextReadSet getContextReadSet() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For a knob whose value reads the render context, the key its expression results are
     * kept under on the calling thread, and returns true. The value reads what the knob's own
     * read sources name and, transitively, what the knobs its expressions and links read name,
     * and the upstream read-sets (see Node::getUpstreamContextReadSet()) of the nodes whose
     * metadata those expressions read. The key is the hash of the context the holder is queried
     * under (see EffectInstance::getCurrentRenderContext()), or for a knob not on a node, such as
     * a project variable's, the context its expression reads rfv under (see
     * PyRFV::getProjectExpressionContext()), restricted to those reads, 0 for the empty one.
     * Returns false for a knob reading none, whose results are kept by time whatever
     * else its holder node reads. context, if given, receives the restricted context, null for
     * the empty one.
     **/
    bool getExpressionContextKey(U64* key,
                                 RenderContextPtr* context = 0) const;

    /**
     * @brief Whether this knob's dimensions take a driver (see KnobDriver): those of Int, Double
     * and Color knobs, choices and parametric knobs excepted.
     **/
    bool canHaveDriver() const;

    /**
     * @brief Gives dimension a driver, or removes its own with a null one, and registers the
     * driver as a read source of the knob. Returns false, changing nothing, for a dimension out
     * of range or a knob that cannot have one. MT-safe.
     **/
    bool setDriver(int dimension, const KnobDriverPtr& driver);
    KnobDriverPtr getDriver(int dimension) const;
    bool hasDrivers() const;

    /**
     * @brief Whether a driver of any dimension has a keyed start or end. MT-safe.
     **/
    bool hasAnimatedDriver() const;

    /**
     * @brief Whether this knob's dimensions take a value override (see KnobValueOverride): those
     * of Int, Double and Bool knobs.
     **/
    bool canHaveValueOverride() const;

    /**
     * @brief Makes valueOverride give dimension's value at every time, or removes it with a null one.
     * Keys, expression, driver, link and static value are left as they are and are never written;
     * nothing of the override is saved. Returns false, changing nothing, for a dimension out of
     * range or a knob that cannot have one. Main thread.
     **/
    bool setValueOverride(int dimension, const KnobValueOverridePtr& valueOverride);

    /**
     * @brief The override of dimension, null without one. MT-safe.
     **/
    KnobValueOverridePtr getValueOverride(int dimension) const;
    bool hasValueOverrides() const;

    /**
     * @brief Whether the value of dimension, or of any with -1, depends on the frame, which a
     * frame change must then refresh in the interface: true for an override that varies over time
     * and, without an override, for keys or an expression. Keyed drivers are left to
     * hasAnimatedDriver(). MT-safe.
     **/
    bool refreshesOnTimeChange(int dimension = -1) const;

    virtual bool refusesDrivenEdit(int dimension, Natron::ValueChangedReasonEnum reason) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    /**
     * @brief For a user's edit (as refusesDrivenEdit() tells them) of a dimension an additive
     * override drives: the override's value at time, which the edit takes off what was typed so
     * that the composed value shows it. False for any other edit or dimension.
     **/
    bool getAdditiveEditOffset(int dimension, Natron::ValueChangedReasonEnum reason, double time, double* offset) const;

public:
    /**
     * @brief What a refused edit of dimension tells the user: the knob, the node driving it, and
     * where to edit it instead.
     **/
    std::string getDrivenEditMessage(int dimension) const;

    /**
     * @brief The variables the drivers of every dimension read. MT-safe.
     **/
    RenderContextReadSet getDriverReadSet() const;

    /**
     * @brief The times of every dimension's driver start and end keys, for the timeline.
     **/
    void getDriverKeyTimes(std::list<SequenceTime>* times) const;

    /**
     * @brief Whether the node's timeline marks show this knob's keys.
     **/
    bool showsKeysOnTimeline() const;

    /**
     * @brief Tells the timeline this knob's keys changed. Callable from any thread.
     **/
    void invalidateTimelineMarkers() const;

    /**
     * @brief Whether the GUI curve holds edits not yet copied to the internal curve, which happens while a render is running.
     **/
    bool hasGuiCurveChanged(ViewSpec view, int dimension) const;

    virtual void discardGuiCurveChanges() OVERRIDE FINAL;

private:
    static void appendDriverKeyTimes(const KnobDriver& driver, std::list<SequenceTime>* times);

public:
    /**
     * @brief The context variables the knob's value reads, as getExpressionContextKey() finds
     * them: its own read sources' and, transitively, those of what its expressions and links read.
     * Walks them all even when called while such a gathering runs.
     **/
    RenderContextReadSet getValueContextReads() const;

    /**
     * @brief getValueContextReads() and getContentHash(), memoized until the next
     * invalidateRenderContextReads(), which every content change of a node's or the project's
     * knob raises. Either output may be null. MT-safe.
     **/
    void getMemoizedValueContext(RenderContextReadSetConstPtr* reads, U64* contentHash) const;

    /**
     * @brief What the Python expression source reads of the rfv object: the variable named by each
     * rfv.<name>, rfv('<name>') and rfv['<name>'], either quote, in code rather than in a string
     * or a comment. Any other use of the name rfv, such as passing it on, getattr() or a computed
     * key, may read any variable and makes the result reads-all. loop.<v>, loops.<name>.<v>
     * and udim.<v> read the variable named; loop, loops.<name> or udim used otherwise read all of
     * their variables, and loops used otherwise any variable.
     **/
    static RenderContextReadSet getRFVExpressionReads(const std::string& expression);

    /**
     * @brief The union of getRFVExpressionReads() over the expressions of every dimension. The
     * knob registers it as one of its context read sources (see addContextReadSource()) while it
     * is not empty, and recomputes it whenever an expression is set or cleared. That source also
     * reads, transitively, what this set returns for each project variable it names, since such a
     * variable's value is its expression's; this set itself holds the direct reads only. MT-safe.
     **/
    RenderContextReadSet getRFVReadSet() const;

    /**
     * @brief Has every project variable an expression of this knob reads of rfv, or a driver of
     * it falls back to, listened to by that dimension, as setting the expression or the driver
     * does, for the variables the project declares after it was set. Listeners already registered
     * are kept as they are.
     **/
    void refreshRFVListeners();

    /**
     * @brief Has dimension depend on what the Python source reads, as if it were the dimension's
     * expression (parameters through getValue() and the like, node metadata, project variables
     * through rfv), without the source giving the dimension its value. For a holder that
     * evaluates Python of its own from a knob's content: an edit of anything the source reads
     * then moves this knob's content hash and reaches it as a listener. Replaces what the
     * previous source registered; an empty source registers nothing. While the dimension has an
     * expression, its dependencies are the expression's and the source only waits for it to be
     * cleared. Setting the source it already has does nothing. A source that is not empty
     * replaces the targets of setReadDependencies(). Main thread only; never throws.
     **/
    void setReadDependencyExpression(int dimension, const std::string& source);

    /**
     * @brief Has dimension depend on targets, each a knob and one of its dimensions or -1 for all
     * of them, as setReadDependencyExpression() does for what a source reads, but without Python.
     * For a holder that reads other knobs named by a value of this one: an edit of a target then
     * moves this knob's content hash and reaches it as a listener.
     *
     * Threading: main thread only, as are the holder's calls below. The hash that results may be
     * read from any thread. Never throws.
     *
     * Ownership: targets are held weakly, so depending on a knob keeps neither it nor its node
     * alive. The list belongs to this knob and goes with it. It is not saved: the holder saves the
     * names it resolved the targets from.
     *
     * Replacement: targets replace the previous ones, and the source of
     * setReadDependencyExpression(), which in turn replaces them. An empty list depends on nothing
     * but still has the holder told of a refresh. Setting the same list again does nothing. Null
     * knobs, dimensions a knob does not have, repeats, and the dimension itself are left out. While
     * the dimension has an expression, the list only waits for it to be cleared.
     *
     * Changes to the targets reach KnobHolder::onReadDependenciesChanged() of this knob's holder:
     * - The deletion of a target, or of its node or a group enclosing it, takes it out of the
     *   dependencies. Undoing the deletion of the node puts it back in its place, so the hash is
     *   what it was. A deleted parameter does not come back: undoing that creates another knob,
     *   which nothing announces.
     * - A new script name of a target's node, or of a group enclosing it, leaves the dependencies
     *   and the hash alone. A new script name of the target itself is not announced.
     * - Nodes do not move between groups: moving one creates a copy and deletes the original, which
     *   is announced as a deletion. The holder resolves the copy itself.
     * - After a load, a paste or an applied preset, restoring this knob calls
     *   refreshReadDependencies(), which announces a refresh once every node exists. The holder
     *   resolves its names and calls this again.
     *
     * A target may be in any group, or a parameter of the project.
     *
     * A cycle of reads is not refused: hashing closes it with a fixed marker and a change visits
     * each knob once, so neither recurses without end. The holder must refuse one it cannot
     * evaluate. The exception is a target reading the metadata of a node whose hash depends on this
     * dimension: it is left out silently, as the hash of that node could not be computed.
     **/
    void setReadDependencies(int dimension, const std::vector<std::pair<KnobIPtr, int>>& targets);

    /**
     * @brief Registers the read dependencies of every dimension's setReadDependencyExpression()
     * source or setReadDependencies() targets again, for the knobs and nodes that exist now (once a
     * project is loaded). The holder is told of the refresh of each dimension with targets. Main
     * thread only.
     **/
    void refreshReadDependencies();

    /**
     * @brief Calls refreshReadDependencies() on every knob of nodes and, with withDescendants, of
     * every node inside the groups among them. A restore that creates a group restores, and
     * refreshes, the nodes inside it while the group is created, before the nodes restored after
     * the group exist; a load, a paste or an applied preset calls this once all of them do. Main
     * thread only.
     **/
    static void refreshReadDependencies(const NodesList& nodes, bool withDescendants);

    /**
     * @brief For a paste or a duplicate: gives the holder of every node of pasted, and of every node
     * inside the groups among them, KnobHolder::onNodesPasted() with oldNewScriptNames, the script
     * name each pasted node was copied with mapped to the one it was given, then calls
     * refreshReadDependencies(pasted, true). Main thread only.
     **/
    static void refreshPastedReadDependencies(const NodesList& pasted, const std::map<std::string, std::string>& oldNewScriptNames);

    /**
     * @brief Tells the holder of each dimension with a target of setReadDependencies() in node, or
     * in a group node encloses, that the fully qualified script name of node went from oldName to
     * newName. Main thread only.
     **/
    void notifyReadTargetsRenamed(const Node& node, const std::string& oldName, const std::string& newName);

    /**
     * @brief Has every invalidateContentHash() of this knob also move generation, for an owner
     * that is not its holder (a roto item) and memoizes over the knob's content hash. Set before
     * the knob is shared.
     **/
    void setContentGenerationObserver(const std::shared_ptr<std::atomic<U64>>& generation);

    /**
     * @brief Makes owner the item of a knob that has no holder of its own, as a roto item's knobs.
     **/
    void setItemOwner(const std::weak_ptr<KnobItemOwner>& owner);

    /**
     * @brief The item knob belongs to: the one set with setItemOwner(), or its holder if that is
     * an item. Null for a knob of a node or of the project.
     **/
    static std::shared_ptr<KnobItemOwner> getItemOwner(const KnobI* knob);

protected:
    /**
     * @brief Records a write held until the holder's render ends as a graph edit now. The held
     * write is already part of what the main thread reads and saves, so a peer comparing project
     * checksums meanwhile has to have received it; the content hash moves only once it applies.
     **/
    void recordHeldWrite();

    /**
     * @brief The value the driver of dimension gives at time and view under the render context
     * the holder is queried under on the calling thread, and true; false without a driver or a
     * context holding its variable.
     **/
    bool getDriverValue(double time, ViewIdx view, int dimension, double* value) const;

    /**
     * @brief False for knobs that feed no render (pages, groups, separators, plain buttons):
     * their content hash then covers nothing, whatever GUI state their value carries.
     **/
    virtual bool isContentHashed() const
    {
        return true;
    }

    /**
     * @brief Appends the static value of the dimension, unless withStaticValue is false, and
     * anything else the value type keeps per dimension, as stored by this knob (never through a
     * master).
     **/
    virtual void appendValueContentHash(ContentHasher& h, int dimension, bool withStaticValue) const = 0;

    /**
     * @brief Appends the data a derived knob keeps for the dimension beside its value, curve
     * and expression. Implementations must call invalidateContentHash() after changing it.
     **/
    virtual void appendExtraContentHash(ContentHasher& /*h*/,
                                        int /*dimension*/) const
    {
    }

    /**
     * @brief Appends state that can change without any knob edit (such as a file on disk).
     * It is read on every getContentHash() call, outside the per-dimension memo.
     **/
    virtual void appendUnmemoizedContentHash(ContentHasher& /*h*/) const
    {
    }

    /**
     * @brief True if appendUnmemoizedContentHash() appends anything. Constant for a knob type.
     **/
    virtual bool hasUnmemoizedContentHash() const
    {
        return false;
    }

private:
    /**
     * @brief The state of one getDimensionContentHash() call: the knob dimensions on the current
     * path, the finished hashes of those whose walk met no cycle marker, and how many markers were
     * returned so far.
     **/
    struct ContentHashPass {
        std::set<std::pair<const KnobHelper*, int>> path;
        std::map<std::pair<const KnobHelper*, int>, U64> finished;
        U64 cycleMarkers = 0;
    };

    /**
     * @brief True, with message set, if the expression at dimension reading read's readDimension
     * would make a node's hash fold itself through a metadata read.
     **/
    bool expressionReadClosesMetadataCycle(int dimension, int readDimension, const KnobHelper* read, std::string* message) const;

    U64 getOwnDimensionContentHash(int dimension) const;
    U64 getDimensionContentHashRecursive(int dimension, ContentHashPass& pass) const;
    U64 getDimensionContentHashBelowOverride(int dimension, ContentHashPass& pass) const;

    void setLinkGroupInternal(int dimension, const KnobLinkGroupPtr& group);
    bool linkDimensionTo(int dimension, const KnobIPtr& other, int otherDimension);
    void leaveLinkGroup(int dimension);
    void leaveAllLinkGroups();

    /**
     * @brief Detaches every remaining member of a group left with a single live member.
     **/
    static void dissolveLinkGroupIfAlone(const KnobLinkGroupPtr& group);

    /**
     * @brief Emits linkChanged() for every live member of the group.
     **/
    static void notifyLinkGroupMembers(const KnobLinkGroupPtr& group);
    static void notifyLinkMembers(const std::vector<KnobLinkGroup::Member>& members);

    /**
     * @brief Makes the given dimension match the group's state through this knob's own setters, with the
     * given reason. Returns true if anything changed or was queued.
     **/
    bool adoptLinkGroupState(const KnobLinkGroupPtr& group, int dimension, double time, ViewSpec view, Natron::ValueChangedReasonEnum reason);

    /**
     * @brief Makes the keyframes of the given dimension match those of dimension 0 of state, through
     * deleteValueAtTime(), setKeyFrame() and removeAnimationWithReason(). Returns true if anything changed.
     **/
    bool writeLinkCurveFrom(KnobI* state, int dimension, Natron::ValueChangedReasonEnum reason);

    /**
     * @brief Copies the state of the linked dimensions among dimension (or all of them if -1) to their
     * groups and to every other linked member, re-evaluating each member that changed.
     **/
    void pushStateToLinkGroups(int dimension, double time, ViewSpec view, Natron::ValueChangedReasonEnum reason);

    /**
     * @brief Copies the state of the given linked dimension to its group and to every other linked member.
     * The calling thread must be the one copying the group's state.
     **/
    void copyStateToLinkGroup(const KnobLinkGroupPtr& group, int dimension, double time, ViewSpec view, Natron::ValueChangedReasonEnum reason);

    /**
     * @brief Ends the calling thread's copy of the group's state, after making the copies other threads
     * requested meanwhile.
     **/
    static void finishLinkGroupSync(const KnobLinkGroupPtr& group);

    friend class KnobLinkGroupSyncLocker;

    virtual bool slaveToInternal(int dimension, const KnobIPtr &  other, int otherDimension, Natron::ValueChangedReasonEnum reason
                                 , bool ignoreMasterPersistence) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:

    virtual bool setHasModifications(int dimension, bool value, bool lock) OVERRIDE FINAL;

    virtual bool hasDefaultValueChanged(int dimension) const = 0;
    /**
     * @brief Protected so the implementation of unSlave can actually use this to reset the master pointer
     **/
    void resetMaster(int dimension);

    ///The return value must be Py_DECRREF
    /// The Python GIL must be held before calling this, so the the PyObject remains valid.
    bool executeExpression(double time, ViewIdx view, int dimension, PyObject** ret, std::string* error) const;

    /**
     * @brief Makes the reads an evaluation of the expression of `dimension` recorded, and that are
     * not yet its dependencies, into dependencies. Off the main thread, or when `deferred`, this is
     * queued to the main thread, and dropped there if the expression has changed since.
     **/
    void registerExpressionReads(int dimension, const ExpressionReadRecorder::Reads& reads, bool deferred);

    /**
     * @brief registerExpressionReads() for what recorder recorded, its curveNet() reads included.
     **/
    void registerExpressionReads(int dimension, const ExpressionReadRecorder& recorder, bool deferred);

public:

    /// The return value must be Py_DECRREF
    /// The expression must put its result in the Python variable named "ret"
    /// The Python GIL must be held before calling this, so the the PyObject remains valid.
    static bool executeExpression(const std::string& expr, PyObject** ret, std::string* error);

    /**
     * @brief Compiles source, a single Python expression, into a function with the environment of an
     * expression of this knob: bare node names, thisNode, thisParam, rfv and app. It takes (frame, view)
     * then the parameters named, and returns the expression's value. The result is a new reference, null
     * with error set when the source or the environment cannot be compiled; a syntax error names
     * sourceName and the source's own line. Call it with callExpressionFunction(). The Python GIL must
     * be held.
     **/
    PyObject* compileExpressionSource(const std::string& source, const std::string& sourceName, const std::vector<std::string>& parameters, std::string* error) const;

    /**
     * @brief Calls a function from compileExpressionSource() the way an expression of this knob is
     * evaluated at time and view: the knobs it reads without a time read at time, and rfv reads the
     * context of this knob's node. arguments, a tuple, follow the frame and the view. The result is a new
     * reference, null with error set when the call raised. The Python GIL must be held.
     **/
    bool callExpressionFunction(PyObject* function, double time, ViewIdx view, PyObject* arguments, PyObject** ret, std::string* error) const;

    virtual std::pair<int, KnobIPtr> getMaster(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isSlave(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual Natron::AnimationLevelEnum getAnimationLevel(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isTypeCompatible(const KnobIPtr & other) const OVERRIDE WARN_UNUSED_RETURN = 0;

    /**
     * @brief Adds a new listener to this knob. This is just a pure notification about the fact that the given knob
     * is listening to the values/keyframes of "this". It could be call addSlave but it will also be use for expressions.
     **/
    virtual void addListener(bool isFromExpr, int fromExprDimension, int thisDimension, const KnobIPtr& knob, int thisView = -1) OVERRIDE FINAL;
    virtual void removeListener(KnobI* listener, int listenerDimension) OVERRIDE FINAL;
    virtual void getAllExpressionDependenciesRecursive(std::set<NodePtr>& nodes,
                                                       std::set<NodePtr>* metadataSources = NULL) const OVERRIDE FINAL;
    virtual void getListeners(KnobI::ListenerDimsMap& listeners) const OVERRIDE FINAL;
    virtual void clearExpressionsResults(int /*dimension*/) OVERRIDE {}

protected:
    static void noteExpressionResultStoreDropped(bool byBindings);
    static void noteExpressionResultsCleared();

    /**
     * @brief Brings the hash of the node holding this knob up to date, if it is dirty. The recompute
     * clears the expression results of the node's knobs, so it must land before a result is
     * computed against a generation: afterwards the clear would drop that result although no input
     * changed. No knob or results lock may be held.
     **/
    void settleHolderHash() const;

    /**
     * @brief Called once the expression of dimension was set or cleared, after its
     * classification: results computed for the expression before must not be stored under it.
     **/
    virtual void onExpressionReplaced(int /*dimension*/) { }

public:
    void incrementExpressionRecursionLevel() const;

    void decrementExpressionRecursionLevel() const;

    /**
     * @brief Whether the expression of dimension at view may not run on this thread now: it is
     * already being evaluated there, or a scope keeps all of the knob's expressions from running.
     **/
    bool isExpressionEvaluating(int dimension, ViewIdx view) const;

    void beginExpressionEvaluation(int dimension, ViewIdx view) const;

    void endExpressionEvaluation(int dimension, ViewIdx view) const;

    class ExprRecursionLevel_RAII
    {
        const KnobHelper* _k;

public:

        ExprRecursionLevel_RAII(const KnobHelper* k)
            : _k(k)
        {
            k->incrementExpressionRecursionLevel();
        }

        ~ExprRecursionLevel_RAII()
        {
            _k->decrementExpressionRecursionLevel();
        }
    };

    class ExprEvaluation_RAII {
        const KnobHelper* _k;
        int _dimension;
        ViewIdx _view;

    public:
        ExprEvaluation_RAII(const KnobHelper* k,
                            int dimension,
                            ViewIdx view)
            : _k(k)
            , _dimension(dimension)
            , _view(view)
        {
            k->beginExpressionEvaluation(dimension, view);
        }

        ~ExprEvaluation_RAII()
        {
            _k->endExpressionEvaluation(_dimension, _view);
        }
    };

protected:

    virtual void copyValuesFromCurve(int /*dim*/) {}

    /**
     * @brief Copies the value, animation and type-specific data of one dimension of other, but not its
     * expression. Returns true if anything changed.
     **/
    virtual bool copyLinkStateFrom(KnobI* other, int dimension, int otherDimension, bool updateGui) = 0;

    /**
     * @brief Writes the static value of dimension 0 of state to the given dimension through this knob's
     * setValue(), converted to this knob's type, so that a write while the holder renders is queued.
     * Returns true if the value changed or was queued.
     **/
    virtual bool writeLinkValueFrom(KnobI* state, int dimension, Natron::ValueChangedReasonEnum reason) = 0;

    virtual void handleSignalSlotsForAliasLink(const KnobIPtr& /*alias*/,
                                               bool /*connect*/)
    {
    }

    /**
     * @brief Called when you must copy any extra data you maintain from the other knob.
     * The other knob is guaranteed to be of the same type.
     **/
    virtual void cloneExtraData(KnobI* /*other*/,
                                int dimension = -1,
                                int otherDimension = -1)
    {
        Q_UNUSED(dimension);
        Q_UNUSED(otherDimension);
    }

    virtual bool cloneExtraDataAndCheckIfChanged(KnobI* /*other*/,
                                                 int dimension = -1,
                                                 int otherDimension = -1)
    {
        Q_UNUSED(dimension);
        Q_UNUSED(otherDimension);

        return false;
    }

    virtual void cloneExtraData(KnobI* /*other*/,
                                double /*offset*/,
                                const RangeD* /*range*/,
                                int dimension = -1,
                                int otherDimension = -1)
    {
        Q_UNUSED(dimension);
        Q_UNUSED(otherDimension);
    }

    void cloneExpressions(KnobI* other, int dimension = -1, int otherDimension = -1);
    bool cloneExpressionsAndCheckIfChanged(KnobI* other, int dimension = -1, int otherDimension = -1);

    void cloneOneCurve(KnobI* other, int offset, const RangeD* range, int dimension, int otherDimension);
    bool cloneOneCurveAndCheckIfChanged(KnobI* other, bool updateGui, int dimension, int otherDimension);

    void cloneCurves(KnobI* other, int offset, const RangeD* range, int dimension = -1, int otherDimension = -1);
    bool cloneCurvesAndCheckIfChanged(KnobI* other, bool updateGui, int dimension = -1, int otherDimension = -1);


    /**
     * @brief Called when a keyframe is removed.
     * Derived knobs can use it to refresh any data structure related to keyframes it may have.
     **/
    virtual void keyframeRemoved_virtual(int /*dimension*/,
                                         double /*time*/)
    {
    }

    /**
     * @brief Called when all keyframes are removed
     * Derived knobs can use it to refresh any data structure related to keyframes it may have.
     **/
    virtual void animationRemoved_virtual(int /*dimension*/)
    {
    }

    void cloneGuiCurvesIfNeeded(std::map<int, Natron::ValueChangedReasonEnum>& modifiedDimensions);

    void cloneInternalCurvesIfNeeded(std::map<int, Natron::ValueChangedReasonEnum>& modifiedDimensions);

    void setInternalCurveHasChanged(ViewSpec view, int dimension, bool changed);

    void guiCurveCloneInternalCurve(Natron::CurveChangeReason curveChangeReason, ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason);

    virtual std::shared_ptr<Curve> getGuiCurve(ViewSpec view, int dimension, bool byPassMaster = false) const OVERRIDE FINAL;

    void setGuiCurveHasChanged(ViewSpec view, int dimension, bool changed);
    void clearExpressionsResultsIfNeeded(std::map<int, Natron::ValueChangedReasonEnum>& modifiedDimensions);


    std::shared_ptr<KnobSignalSlotHandler> _signalSlotHandler;

private:

    void expressionChanged(int dimension);

    // Stops the dimension listening to the knobs its expression depends on and forgets them, or
    // only to dependency when it is given; every node metadata dependency goes too when it is not.
    void removeExpressionDependencies(int dimension, const KnobI* dependency);

    // Undoes the listener a driver the dimension no longer has registered on the project
    // variable name falls back to, unless the dimension's expression or read dependency source
    // reads that variable too.
    void unregisterDriverRFVListener(int dimension, const std::string& name);

    // Re-registers the dependencies of the dimension's read dependency source or targets, if it has
    // either and no expression.
    void registerReadDependencies(int dimension);

    // Whether setReadDependencies() manages the dimension, even with no target.
    bool hasReadTargets(int dimension) const;

    // The part of registerReadDependencies() for the targets of setReadDependencies().
    void registerReadTargets(int dimension);

    // Drops every dependency of a dimension with targets and no expression, and registers those
    // that hold now.
    void reregisterReadTargets(int dimension);

    // Follows the deletion of the node of a target, or its undoing.
    void onReadTargetNodeChanged(int dimension);

    // Forgets target, which is being deleted. Returns whether the dimension depended on it.
    bool dropReadTarget(int dimension, const KnobI* target);

    void notifyReadDependenciesChanged(int dimension, KnobReadDependencyChangeEnum change, const std::string& oldName, const std::string& newName);

    // Recomputes getRFVReadSet() and swaps the context read source holding it.
    void refreshRFVReads();

    std::unique_ptr<KnobHelperPrivate> _imp;
};

/**
 * @brief A Knob is a parameter, templated by a data type.
 * The template parameter is meant to be used with POD types or strings,
 * not complex classes or structures.
 **/
template <typename T>
class Knob
    : public KnobHelper
{
public:

    typedef T DataType;


    /*
       For each dimension, the results of the expressions at a given pair <frame, time> is stored so
       that we're able to get the same value again for the same render.
       Of course, this saved in the project to retrieve the same values between 2 runs of the project.
     */
    // Keyed by (time, view): an expression reads the view it is evaluated at, directly or through
    // the knobs and project variables it reads, so one view's result is not another's.
    typedef std::map<std::pair<double, int>, T> FrameValueMap;
    typedef std::vector<FrameValueMap> ExprResults;
    // The results of a knob whose value reads context variables, by (time, view, context key).
    typedef std::map<std::tuple<double, int, U64>, T> ContextValueMap;
    typedef std::vector<ContextValueMap> ExprContextResults;

    /**
     * @brief Make a knob for the given KnobHolder with the given label (the label displayed on
     * its interface) and with the given dimension. The dimension parameter is used for example for the
     * KnobColor which has 4 doubles (r,g,b,a), hence 4 dimensions.
     **/
    Knob(KnobHolder*  holder,
         const std::string & label,
         int dimension = 1,
         bool declaredByPlugin = true);

    virtual ~Knob();


    virtual void computeHasModifications() OVERRIDE FINAL;
    virtual bool differsFromDefault() const OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    bool dimensionDiffersFromDefault(int dimension) const WARN_UNUSED_RETURN;

    virtual bool computeValuesHaveModifications(int dimension,
                                                const T& value,
                                                const T& defaultValue) const;
    virtual bool hasModificationsVirtual(int /*dimension*/) const { return false; }

public:

    /**
     * @brief Get the current value of the knob for the given dimension.
     * If it is animated, it will return the value at the current time.
     **/
    T getValue(int dimension = 0, ViewSpec view = ViewSpec::current(), bool clampToMinMax = true) WARN_UNUSED_RETURN;


    /**
     * @brief Returns the value of the knob at the given time and for the given dimension.
     * If it is not animated, it will call getValue for that dimension and return the result.
     *
     * This function is overloaded by the KnobString which can have its custom interpolation
     * but this should be the only knob which should ever need to overload it.
     **/
    T getValueAtTime(double time, int dimension = 0, ViewSpec view = ViewSpec::current(), bool clampToMinMax = true, bool byPassMaster = false)  WARN_UNUSED_RETURN;

    /**
     * @brief Whether setValue(value) on dimension at the current time would change it as the GUI
     * shows it. While a render queues writes, the value the render reads is stale, so a dimension
     * with a queued write counts as changing: skipping the write would let the queued value land
     * after it. Main thread only.
     **/
    bool isValueChangeAtCurrentTime(const T& value, int dimension = 0) WARN_UNUSED_RETURN;

    /**
     * @brief The keys that writes queued while the holder renders will add to dimension's curve once
     * the render ends, oldest first.
     **/
    std::list<KeyFrame> getQueuedKeyFrames(int dimension) const;

    virtual double getRawCurveValueAt(double time, ViewSpec view,  int dimension)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual double getValueAtWithExpression(double time, ViewSpec view, int dimension)  OVERRIDE FINAL WARN_UNUSED_RETURN;

private:


    virtual void unSlaveInternal(int dimension,
                                 Natron::ValueChangedReasonEnum reason,
                                 bool copyState) OVERRIDE FINAL;

public:
    /**
     * @brief Set the value of the knob at the given time and for the given dimension with the given reason.
     * @param newKey[out] If not NULL, receives the keyframe that was added.
     * @returns True if a keyframe was successfully added, false otherwise.
     **/
    ValueChangedReturnCodeEnum setValueAtTime(double time,
                                              const T& v,
                                              ViewSpec view,
                                              int dimension,
                                              Natron::ValueChangedReasonEnum reason,
                                              KeyFrame* newKey = NULL,
                                              bool hasChanged = false); //!< set to true if any previous dimension of the same knob have changed

    virtual bool setKeyFrame(const KeyFrame& key, ViewSpec view, int dimension, Natron::ValueChangedReasonEnum reason) OVERRIDE FINAL;

    /**
     * @brief Set the value of the knob in the given dimension with the given reason.
     * @param newKey If not NULL and the animation level of the knob is eAnimationLevelInterpolatedValue
     * then a new keyframe will be set at the current time.
     **/
    ValueChangedReturnCodeEnum setValue(const T & v,
                                        ViewSpec view,
                                        int dimension,
                                        Natron::ValueChangedReasonEnum reason,
                                        KeyFrame* newKey,
                                        bool hasChanged = false); //!< set to true if any previous dimension of the same knob have changed


    /**
     * @brief Calls setValue with a reason of eValueChangedReasonNatronInternalEdited.
     * @param turnOffAutoKeying If set to true, the underlying call to setValue will
     * not set a new keyframe.
     **/
    ValueChangedReturnCodeEnum setValue(const T & value,
                                        ViewSpec view = ViewSpec::all(),
                                        int dimension = 0,
                                        bool turnOffAutoKeying = false);

    void setValues(const T& value0,
                   const T& value1,
                   ViewSpec view,
                   Natron::ValueChangedReasonEnum reason);

    void setValues(const T& value0,
                   const T& value1,
                   ViewSpec view,
                   Natron::ValueChangedReasonEnum reason,
                   int dimensionOffset);

    void setValues(const T& value0,
                   const T& value1,
                   const T& value2,
                   ViewSpec view,
                   Natron::ValueChangedReasonEnum reason);

    void setValues(const T& value0,
                   const T& value1,
                   const T& value2,
                   ViewSpec view,
                   Natron::ValueChangedReasonEnum reason,
                   int dimensionOffset);


    void setValues(const T& value0,
                   const T& value1,
                   const T& value2,
                   const T& value3,
                   ViewSpec view,
                   Natron::ValueChangedReasonEnum reason);

    /**
     * @brief Calls setValue
     * @param reason Can either be eValueChangedReasonUserEdited or eValueChangedReasonNatronGuiEdited
     * @param newKey[out] The keyframe that was added if the return value is true.
     * @returns A status according to the operation that was made to the keyframe.
     * @see ValueChangedReturnCodeEnum
     **/
    ValueChangedReturnCodeEnum onValueChanged(const T & v,
                                              ViewSpec view,
                                              int dimension,
                                              Natron::ValueChangedReasonEnum reason,
                                              KeyFrame* newKey);

    /**
     * @brief Calls setValue with a reason of eValueChangedReasonPluginEdited.
     **/
    ValueChangedReturnCodeEnum setValueFromPlugin(const T & value,
                                                  ViewSpec view,
                                                  int dimension);


    /**
     * @brief Calls setValueAtTime with a reason of eValueChangedReasonNatronInternalEdited.
     **/
    void setValueAtTime(double time,
                        const T & v,
                        ViewSpec view,
                        int dimension);

    /**
     * @brief Calls setValueAtTime with a reason of eValueChangedReasonPluginEdited.
     **/
    void setValueAtTimeFromPlugin(double time,
                                  const T & v,
                                  ViewSpec view,
                                  int dimension);

    void setValuesAtTime(double time,
                         const T& value0,
                         const T& value1,
                         ViewSpec view,
                         Natron::ValueChangedReasonEnum reason);

    void setValuesAtTime(double time,
                         const T& value0,
                         const T& value1,
                         ViewSpec view,
                         Natron::ValueChangedReasonEnum reason,
                         int dimensionOffset);

    void setValuesAtTime(double time,
                         const T& value0,
                         const T& value1,
                         const T& value2,
                         ViewSpec view,
                         Natron::ValueChangedReasonEnum reason);

    void setValuesAtTime(double time,
                         const T& value0,
                         const T& value1,
                         const T& value2,
                         ViewSpec view,
                         Natron::ValueChangedReasonEnum reason,
                         int dimensionOffset);

    void setValuesAtTime(double time,
                         const T& value0,
                         const T& value1,
                         const T& value2,
                         const T& value3,
                         ViewSpec view,
                         Natron::ValueChangedReasonEnum reason);

    /**
     * @brief Unlike getValueAtTime this function doesn't interpolate the values.
     * Instead the true value of the keyframe at the given index will be returned.
     * @returns True if a keyframe was found at the given index and for the given dimension,
     * false otherwise.
     **/
    T getKeyFrameValueByIndex(ViewSpec view,
                              int dimension,
                              int index,
                              bool* ok) const WARN_UNUSED_RETURN;

    /**
     * @brief Same as getValueForEachDimension() but MT thread-safe.
     **/
    std::vector<T> getValueForEachDimension_mt_safe_vector() const WARN_UNUSED_RETURN;
    std::list<T> getValueForEachDimension_mt_safe() const WARN_UNUSED_RETURN;

    T getRawValue(int dimension) const WARN_UNUSED_RETURN;

    /**
     * @brief Get Default values
     **/
    std::vector<T> getDefaultValues_mt_safe() const WARN_UNUSED_RETURN;
    T getDefaultValue(int dimension) const WARN_UNUSED_RETURN;

    bool isDefaultValueSet(int dimension) const WARN_UNUSED_RETURN;

    /**
     * @brief Set a default value and set the knob value to it for the particular dimension.
     **/
    void setDefaultValue(const T & v, int dimension = 0);
    void setDefaultValueWithoutApplying(const T& v, int dimension = 0);
    void setDefaultValuesWithoutApplying(const T& v1, const T& v2);
    void setDefaultValuesWithoutApplying(const T& v1, const T& v2, const T& v3);
    void setDefaultValuesWithoutApplying(const T& v1, const T& v2, const T& v3, const T& v4);


    //////////////////////////////////////////////////////////////////////
    ///////////////////////////////////
    /////////////////////////////////// Implementation of KnobI
    //////////////////////////////////////////////////////////////////////

    ///Populates for each dimension: the default value and the value member. The implementation MUST call
    /// the KnobHelper version.
    virtual void populate() OVERRIDE FINAL;

    /// You must implement it
    virtual const std::string & typeName() const OVERRIDE;

    /// You must implement it
    virtual bool canAnimate() const OVERRIDE;
    virtual bool isTypePOD() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isTypeCompatible(const KnobIPtr & other) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    ///Cannot be overloaded by KnobHelper as it requires setValueAtTime
    virtual bool onKeyFrameSet(double time, ViewSpec view, int dimension) OVERRIDE FINAL;
    virtual bool onKeyFrameSet(double time, ViewSpec view, const KeyFrame& key, int dimension) OVERRIDE FINAL;

    ///Cannot be overloaded by KnobHelper as it requires setValue
    virtual void onTimeChanged(bool isPlayback, double time) OVERRIDE FINAL;

    ///Cannot be overloaded by KnobHelper as it requires the value member
    virtual double getDerivativeAtTime(double time, ViewSpec view, int dimension = 0)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual double getIntegrateFromTimeToTime(double time1, double time2, ViewSpec view, int dimension = 0)  OVERRIDE FINAL WARN_UNUSED_RETURN;
    double getIntegrateFromTimeToTimeSimpson(double time1, double time2, ViewSpec view, int dimension = 0);

    ///Cannot be overloaded by KnobHelper as it requires setValue
    virtual void resetToDefaultValue(int dimension) OVERRIDE FINAL;
    virtual void resetToDefaultValueWithoutSecretNessAndEnabledNess(int dimension) OVERRIDE FINAL;
    virtual void clone(KnobI* other, int dimension = -1, int otherDimension = -1)  OVERRIDE FINAL;
    virtual void clone(KnobI* other, double offset, const RangeD* range, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual void cloneAndUpdateGui(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual void cloneDefaultValues(KnobI* other) OVERRIDE FINAL;
    virtual bool cloneAndCheckIfChanged(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool dequeueValuesSet(bool disableEvaluation) OVERRIDE FINAL;
    virtual void discardQueuedValues() OVERRIDE FINAL;

    ///MT-safe
    void setMinimum(const T& mini, int dimension = 0);
    void setMaximum(const T& maxi, int dimension = 0);
    void setDisplayMinimum(const T& mini, int dimension = 0);
    void setDisplayMaximum(const T& maxi, int dimension = 0);
    void setMinimumsAndMaximums(const std::vector<T> &minis, const std::vector<T> &maxis);
    void setDisplayMinimumsAndMaximums(const std::vector<T> &minis, const std::vector<T> &maxis);


    ///Not MT-SAFE, can only be called from main thread
    const std::vector<T> &getMinimums() const;
    const std::vector<T> &getMaximums() const;
    const std::vector<T> &getDisplayMinimums() const;
    const std::vector<T> &getDisplayMaximums() const;

    /// MT-SAFE
    T getMinimum(int dimension = 0) const;
    T getMaximum(int dimension = 0) const;
    T getDisplayMinimum(int dimension = 0) const;
    T getDisplayMaximum(int dimension = 0) const;

    T getValueFromMasterAt(double time, ViewSpec view, int dimension, KnobI* master);
    T getValueFromMaster(ViewSpec view, int dimension, KnobI* master, bool clamp);

    bool getValueFromCurve(double time, ViewSpec view, int dimension, bool useGuiCurve, bool byPassMaster, bool clamp, T* ret);

protected:

    virtual void resetExtraToDefaultValue(int /*dimension*/) {}

    // Whether setValue() must leave dimension alone rather than take v.
    virtual bool refusesValue(const T& /*v*/,
                              int /*dimension*/) const
    {
        return false;
    }

    virtual void appendValueContentHash(ContentHasher& h, int dimension, bool withStaticValue) const OVERRIDE FINAL;

private:

    virtual void copyValuesFromCurve(int dim) OVERRIDE FINAL;

    virtual bool copyLinkStateFrom(KnobI* other, int dimension, int otherDimension, bool updateGui) OVERRIDE FINAL;

    virtual bool writeLinkValueFrom(KnobI* state, int dimension, Natron::ValueChangedReasonEnum reason) OVERRIDE FINAL;

    virtual bool hasDefaultValueChanged(int dimension) const OVERRIDE FINAL;

    void initMinMax();

    T clampToMinMax(const T& value, int dimension) const;

    void signalMinMaxChanged(const T& mini, const T& maxi, int dimension);
    void signalDisplayMinMaxChanged(const T& mini, const T& maxi, int dimension);

    template <typename OTHERTYPE>
    void copyValueForType(Knob<OTHERTYPE>* other, int dimension, int otherDimension);

    template <typename OTHERTYPE>
    bool copyValueForTypeAndCheckIfChanged(Knob<OTHERTYPE>* other, int dimension, int otherDimension);

    void cloneValues(KnobI* other, int dimension, int otherDimension);

    bool cloneValuesAndCheckIfChanged(KnobI* other, int dimension, int otherDimension);

    void valueToVariant(const T & v, Variant* vari);

    int get_SetValueRecursionLevel() const
    {
        QMutexLocker l(&_setValueRecursionLevelMutex);

        return _setValueRecursionLevel;
    }

    void makeKeyFrame(Curve* curve, double time, ViewSpec view, const T& v, KeyFrame* key);

    virtual void clearExpressionsResults(int dimension) OVERRIDE FINAL
    {
        noteExpressionResultsCleared();
        QWriteLocker k(&_exprResMutex);

        _exprRes[dimension].clear();
        _exprCtxRes[dimension].clear();
        ++_exprResGenerations[dimension];
        _exprTimeIndependence[dimension] = kExprTimeIndependenceUnknown;
    }

protected:
    virtual void onExpressionReplaced(int dimension) OVERRIDE FINAL
    {
        noteExpressionResultsCleared();
        QWriteLocker k(&_exprResMutex);

        _exprRes[dimension].clear();
        _exprCtxRes[dimension].clear();
        ++_exprResGenerations[dimension];
        _exprTimeIndependence[dimension] = kExprTimeIndependenceUnknown;
    }

public:
    virtual bool isExpressionTimeIndependent(int dimension) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // Negative infinity, which no read time equals, so the shared result never collides with a per-time one.
    static double timeIndependentResultTime()
    {
        return -std::numeric_limits<double>::infinity();
    }

    /**
     * @brief Looks for the kept result of the expression of dimension at (time, view), and of
     * contextKey when byContext. On a miss, sets *generation and *timeIndependent to what the
     * result about to be computed is to be stored with by storeExpressionResult().
     **/
    bool findExpressionResult(int dimension, double time, ViewIdx view, bool byContext, U64 contextKey,
                              T* value, U64* generation, bool* timeIndependent);

    /**
     * @brief Keeps value as the result of the expression of dimension, unless the results were
     * cleared or the expression replaced since generation was handed out.
     **/
    void storeExpressionResult(int dimension, double time, ViewIdx view, bool byContext, U64 contextKey,
                               const T& value, U64 generation, bool timeIndependent);

    // _exprResMutex held.
    bool findExpressionResultLocked(int dimension, double time, ViewIdx view, bool byContext, U64 contextKey,
                                    T* value) const;

public:
    /// This static publicly-available function is useful to evaluate simple python expressions that evaluate to a double, int or string value.
    /// The expression must put its result in the Python variable named "ret"
    static bool evaluateExpression(const std::string& expr, T* ret, std::string* error);

private:

    bool evaluateExpression(double time, ViewIdx view, int dimension, T* ret, std::string* error);

    /*
     * @brief Same as evaluateExpression but expects it to return a PoD
     */
    bool evaluateExpression_pod(double time, ViewIdx view, int dimension, double* value, std::string* error);


    bool getValueFromExpression(double time, ViewIdx view, int dimension, bool clamp, T* ret);

    bool getValueFromDriver(double time, ViewIdx view, int dimension, bool clamp, T* ret) const;

    // An additive override adds to what getValue() would read without it when atCurrentTime is
    // true, and to what getValueAtTime() would read otherwise: the two read different static values.
    bool getValueFromOverride(double time, ViewSpec view, int dimension, bool clamp, bool atCurrentTime, bool byPassMaster, T* ret);

public:
    // getValue() and getValueAtTime() without the value override.
    T getValueBelowOverride(int dimension, ViewSpec view, bool clamp);
    T getValueAtTimeBelowOverride(double time, int dimension, ViewSpec view, bool clamp, bool byPassMaster);

    /**
     * @brief What to set at the current time, with reason, for setValue() to store what setting
     * typed at editTime with reason stored. An undo replays a value composed at the time of the
     * edit, which an additive override may offset differently at the time of the undo.
     **/
    T replayedEditValue(const T& typed, double editTime, int dimension, Natron::ValueChangedReasonEnum reason) const;

private:
    // What an edit of typed at time stores: typed itself, or typed less an additive offset.
    T storedValueOfEdit(const T& typed, double time, int dimension, Natron::ValueChangedReasonEnum reason) const;

    bool getValueFromExpression_pod(double time, ViewIdx view, int dimension, bool clamp, double* ret);

    // Whether a setValue() held back while the holder renders would set a keyframe once applied.
    bool isQueuedWriteKeying(ViewSpec view, int dimension, const KeyFrame* newKey) const;

    // Whether dimension holds v and every write queued for it is a v without a keyframe.
    bool isQueuedWriteUnchanged(const T& v, int dimension) const;

    //////////////////////////////////////////////////////////////////////
    /////////////////////////////////// End implementation of KnobI
    //////////////////////////////////////////////////////////////////////
    struct QueuedSetValuePrivate;
    class QueuedSetValue
    {
public:
        QueuedSetValue(ViewSpec view,
                       int dimension,
                       const T& value,
                       const KeyFrame& key,
                       bool useKey,
                       Natron::ValueChangedReasonEnum reason,
                       bool valueChangesBlocked);

        virtual bool isSetValueAtTime() const { return false; }

        virtual ~QueuedSetValue();

        int dimension() const;

        ViewSpec view() const;

        const T& value() const;
        const KeyFrame& key() const;

        bool useKey() const;

        Natron::ValueChangedReasonEnum reason() const;

        bool valueChangesBlocked() const;

private:
        std::unique_ptr<QueuedSetValuePrivate> _imp;
    };

    typedef std::shared_ptr<QueuedSetValue> QueuedSetValuePtr;

    class QueuedSetValueAtTime
        : public QueuedSetValue
    {
public:
        QueuedSetValueAtTime(double time,
                             ViewSpec view,
                             int dimension,
                             const T& value,
                             const KeyFrame& key,
                             Natron::ValueChangedReasonEnum reason,
                             bool valueChangesBlocked)
            : QueuedSetValue(view, dimension, value, key, true, reason, valueChangesBlocked)
            , _time(time)
        {
        }

        virtual bool isSetValueAtTime() const { return true; }

        virtual ~QueuedSetValueAtTime() {}

        double time() const { return _time; };

private:
        double _time;
    };

    typedef std::shared_ptr<QueuedSetValueAtTime> QueuedSetValueAtTimePtr;

    ///Here is all the stuff we couldn't get rid of the template parameter
    mutable QRecursiveMutex _valueMutex;

    std::vector<T> _values, _guiValues;

    struct DefaultValue
    {
        T initialValue,value;
        bool defaultValueSet;
    };
    std::vector<DefaultValue> _defaultValues;
    // Guards the four members below and nothing else, so render threads reading kept results
    // share it and never wait on the knob's values.
    mutable QReadWriteLock _exprResMutex;
    mutable ExprResults _exprRes;
    mutable ExprContextResults _exprCtxRes;
    // By dimension, moved by every clear of _exprRes and _exprCtxRes: a result computed while a clear landed may
    // predate what the clear was for, and is then not stored.
    mutable std::vector<U64> _exprResGenerations;
    // By dimension, whether the expression is time-independent as classified at the current
    // generation, or kExprTimeIndependenceUnknown.
    enum {
        kExprTimeIndependenceUnknown = -1
    };
    mutable std::vector<signed char> _exprTimeIndependence;

    //Only for double and int
    mutable QReadWriteLock _minMaxMutex;
    std::vector<T>  _minimums, _maximums, _displayMins, _displayMaxs;
    mutable QRecursiveMutex _setValuesQueueMutex;

    std::list<std::shared_ptr<QueuedSetValue> > _setValuesQueue;

    ///this flag is to avoid recursive setValue calls
    mutable QRecursiveMutex _setValueRecursionLevelMutex;

    int _setValueRecursionLevel;
};


typedef Knob<bool> KnobBoolBase;
typedef Knob<double> KnobDoubleBase;
typedef Knob<int> KnobIntBase;
typedef Knob<std::string> KnobStringBase;

typedef std::shared_ptr<KnobBoolBase> KnobBoolBasePtr;
typedef std::shared_ptr<KnobDoubleBase> KnobDoubleBasePtr;
typedef std::shared_ptr<KnobIntBase> KnobIntBasePtr;
typedef std::shared_ptr<KnobStringBase> KnobStringBasePtr;

typedef std::weak_ptr<KnobBoolBase> KnobBoolBaseWPtr;
typedef std::weak_ptr<KnobDoubleBase> KnobDoubleBaseWPtr;
typedef std::weak_ptr<KnobIntBase> KnobIntBaseWPtr;
typedef std::weak_ptr<KnobStringBase> KnobStringBaseWPtr;

class AnimatingKnobStringHelper
    : public KnobStringBase
{
public:

    AnimatingKnobStringHelper(KnobHolder* holder,
                              const std::string &label,
                              int dimension,
                              bool declaredByPlugin = true);

    virtual ~AnimatingKnobStringHelper();

    void stringToKeyFrameValue(double time, ViewSpec view, const std::string & v, double* returnValue);

    //for integration of openfx custom params
    typedef OfxStatus (*customParamInterpolationV1Entry_t)(const void*            handleRaw,
                                                           OfxPropertySetHandle inArgsRaw,
                                                           OfxPropertySetHandle outArgsRaw);


    const StringAnimationManager & getAnimation() const
    {
        return *_animation;
    }

    void loadAnimation(const std::map<int, std::string> & keyframes);

    void saveAnimation(std::map<int, std::string>* keyframes) const;

    void setCustomInterpolation(customParamInterpolationV1Entry_t func, void* ofxParamHandle);

    void stringFromInterpolatedValue(double interpolated, ViewSpec view, std::string* returnValue) const;

    std::string getStringAtTime(double time, ViewSpec view, int dimension);

protected:

    virtual void cloneExtraData(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE;
    virtual bool cloneExtraDataAndCheckIfChanged(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE;
    virtual void cloneExtraData(KnobI* other, double offset, const RangeD* range, int dimension = -1, int otherDimension = -1) OVERRIDE;
    virtual void keyframeRemoved_virtual(int dimension, double time) OVERRIDE;
    virtual void animationRemoved_virtual(int dimension) OVERRIDE;
    virtual void appendExtraContentHash(ContentHasher& h, int dimension) const OVERRIDE;

private:
    std::unique_ptr<StringAnimationManager> _animation;
};


/**
 * @brief A Knob holder is a class that stores Knobs and interact with them in some way.
 * It serves 2 purpose:
 * 1) It is a "factory" for knobs: it creates and destroys them.
 * 2) It calls a set of begin/end valueChanged whenever a knob value changed. It also
 * calls evaluate() which should then trigger an evaluation of the freshly changed value
 * (i.e force a new render).
 **/
class KnobHolder
    : public QObject
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

    friend class RecursionLevelRAII;
    friend class IsolatedJob;
    struct KnobHolderPrivate;
    std::unique_ptr<KnobHolderPrivate> _imp;

    // How many running IsolatedJobs read this holder.
    std::atomic<int> _isolatedJobReaders { 0 };

public:
    /**
     * @brief True while a running IsolatedJob reads this holder: content writes to its knobs are
     * then refused outside that job.
     **/
    bool isReadByIsolatedJob() const
    {
        return _isolatedJobReaders.load(std::memory_order_acquire) > 0;
    }

    enum MultipleParamsEditEnum
    {
        eMultipleParamsEditOff = 0, //< The knob should not use multiple edits command
        eMultipleParamsEditOnCreateNewCommand, //< The knob should use multiple edits command and create a new one that will not merge with others
        eMultipleParamsEditOn //< The knob should use multiple edits command and merge it with priors command (if any)
    };

    /**
     *@brief A holder is a class managing a bunch of knobs and interacting with an appInstance.
     * When appInstance is NULL the holder will be considered "application global" in which case
     * the knob holder will interact directly with the AppManager singleton.
     **/
    KnobHolder(const AppInstancePtr& appInstance);

    KnobHolder(const KnobHolder& other);

    virtual ~KnobHolder();

protected:
    // Clears the holder of every knob still attached to this one.
    void detachKnobs();

private:
    // Makes this the knob's holder unless it already has one, giving it the reference to pin this
    // through first.
    void attachKnob(KnobI* knob);

public:
    /**
     * @brief The reference knobs pin this holder through. Empty for a holder not owned by a shared
     * pointer, or not yet owned by one.
     **/
    virtual std::weak_ptr<KnobHolder> getLifetimeReference()
    {
        return std::weak_ptr<KnobHolder>();
    }

    /**
     * @brief Gives the knobs created before a shared pointer owned this holder the reference to pin it
     * through. Must run before another thread can reach them.
     **/
    void adoptKnobLifetimes();

    void setPanelPointer(DockablePanelI* gui);

    void discardPanelPointer();

    /**
     * @brief Wipe all user-knobs GUI and re-create it to synchronize it to the current internal state.
     * This may only be called on the main-thread. This is an expensive operation.
     **/
    void recreateUserKnobs(bool keepCurPageIndex);

    /**
     * @brief Called by recreateUserKnobs() before any settings panel is rebuilt, whether or not
     * there is one, and by a node once it has restored its user knobs, so that a holder can
     * rearrange its user knobs to match what they now are.
     **/
    virtual void onUserKnobsChanged()
    {
    }

    /**
     * @brief Called on the main thread when the menu of one of the holder's choice knobs is about
     * to open, so that a holder whose entries are not kept current can populate them first.
     **/
    virtual void refreshChoiceEntries(KnobChoice* /*knob*/)
    {
    }

    /**
     * @brief Called on the main thread when the holder's settings panel opens, or is created
     * open, so that a holder can bring up to date what its panel shows from the rest of the
     * project.
     **/
    virtual void onSettingsPanelOpened()
    {
    }

    /**
     * @brief Wipe all knobs GUI and re-create it to synchronize it to the current internal state.
     * This may only be called on the main-thread. This is an expensive operation.
     **/
    void recreateKnobs(bool keepCurPageIndex);

    /**
     * @brief Dynamically removes a knob. Can only be called on the main-thread.
     * @param knob The knob to remove
     * @param alsoDeleteGui If true, then the knob gui will be removed before returning from this function
     * In case of removing multiple knobs, it may be more efficient to set alsoDeleteGui to false and to call
     * recreateKnobs() when finished
     **/
    void deleteKnob(KnobI* knob, bool alsoDeleteGui);

    //To re-arrange user knobs only, does nothing if knob->isUserKnob() returns false
    bool moveKnobOneStepUp(KnobI* knob);
    bool moveKnobOneStepDown(KnobI* knob);


    template<typename K>
    std::shared_ptr<K> createKnob(const std::string &label, int dimension = 1) const WARN_UNUSED_RETURN;
    AppInstancePtr getApp() const WARN_UNUSED_RETURN;
    KnobIPtr getKnobByName(const std::string & name) const WARN_UNUSED_RETURN;
    KnobIPtr getOtherKnobByName(const std::string & name, const KnobI* caller) const WARN_UNUSED_RETURN;

    template <typename TYPE>
    std::shared_ptr<TYPE> getKnobByNameAndType(const std::string & name) const
    {
        // getKnobByName() locks the knob list, so this may be called from any thread.
        return std::dynamic_pointer_cast<TYPE>(getKnobByName(name));
    }

    const std::vector<KnobIPtr> & getKnobs() const WARN_UNUSED_RETURN;
    std::vector<KnobIPtr>  getKnobs_mt_safe() const WARN_UNUSED_RETURN;

    void refreshAfterTimeChange(bool isPlayback, double time);

    /**
     * @brief Same as refreshAfterTimeChange but refreshes only the knobs
     * whose function evaluateValueChangeOnTimeChange() return true so that
     * after a playback their state is correct
     **/
    void refreshAfterTimeChangeOnlyKnobsWithTimeEvaluation(double time);

    void setIsInitializingKnobs(bool b);
    bool isInitializingKnobs() const;

    void addKnobToViewerUI(const KnobIPtr& knob);
    bool isInViewerUIKnob(const KnobIPtr& knob) const;
    KnobsVec getViewerUIKnobs() const;

protected:

    virtual void refreshExtraStateAfterTimeChanged(bool /*isPlayback*/,
                                                   double /*time*/) {}

public:

    void refreshInstanceSpecificKnobsOnly(bool isPlayback, double time);
    KnobHolder::MultipleParamsEditEnum getMultipleParamsEditLevel() const;

    void setMultipleParamsEditLevel(KnobHolder::MultipleParamsEditEnum level);

    /**
     * @brief Brackets a gesture, such as an overlay drag, whose multiple-edit commands fold into one
     * undo step and never into a step made outside it (see UndoGesture). Main thread only.
     **/
    void beginUndoGesture();
    void endUndoGesture();

    // The open gesture's key, 0 when none is open.
    quint64 getUndoGestureKey() const;

    virtual bool isProject() const
    {
        return false;
    }

    /**
     * @brief If false, all knobs within this container cannot animate
     **/
    virtual bool canKnobsAnimate() const
    {
        return true;
    }

    /**
     * @brief Restore all knobs to their default values
     **/
    void restoreDefaultValues();

    /**
     * @brief When frozen is true all the knobs of this effect read-only so the user can't interact with it.
     **/
    void setKnobsFrozen(bool frozen);

    bool areKnobsFrozen() const;

    /**
     * @brief Called before an edit that could change the final image: aborts the viewer renders
     * downstream of this holder and lets them restart. Other renders never see an edit made while
     * they run, so they are left alone.
     **/
    virtual void abortViewerRendersForEdit() { }

    /**
     * @brief Aborts every render downstream of this holder without restarting it, for a change
     * that leaves nothing to render, such as deactivation.
     **/
    virtual void abortAllRendersReadingThis() { }

    /**
     * @brief Called when a value set while the holder renders is queued instead of applied.
     **/
    virtual void notifyValueQueued() { }

    /**
     * @brief abortViewerRendersForEdit() for a change being made, deferred to the end of the
     * outermost begin/endChanges bracket when the change is made inside a nested one.
     **/
    void abortViewerRendersForChange();

    /**
     * @brief Dequeues all values set in the queues for all knobs
     **/
    bool dequeueValuesSet();

    bool isDequeueingValuesSet() const;

    /**
     * @brief Returns true if a parameter can take another value at another time: it has keys
     * that differ in value or tangent, or an expression, or it is slaved to a parameter that
     * does. A single key, or keys that all hold one value flat, hold it at every frame. Computed
     * from the live parameters on every call, so the answer never depends on the edit history.
     **/
    bool getHasAnimation() const;

    //////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief The first user page that scripts and the parameter manager made, which is where the
     * Python creators put a new parameter. A user page the plug-in declares, such as one holding a
     * variables group, is not it.
     **/
    std::shared_ptr<KnobPage> getUserPageKnob() const;

    /**
     * @brief getUserPageKnob(), creating the "User" page when there is none.
     **/
    std::shared_ptr<KnobPage> getOrCreateUserPageKnob();

    /**
     * @brief These functions below are dynamic in a sense that they can be called at any time (on the main-thread)
     * to create knobs on the fly. Their gui will be properly created. In order to notify the GUI that new parameters were
     * created, you must call refreshKnobs() that will re-scan for new parameters
     **/
    std::shared_ptr<KnobInt> createIntKnob(const std::string& name, const std::string& label, int dimension, bool userKnob = true);
    std::shared_ptr<KnobDouble> createDoubleKnob(const std::string& name, const std::string& label, int dimension, bool userKnob = true);
    std::shared_ptr<KnobColor> createColorKnob(const std::string& name, const std::string& label, int dimension, bool userKnob = true);
    std::shared_ptr<KnobBool> createBoolKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobChoice> createChoiceKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobButton> createButtonKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobSeparator> createSeparatorKnob(const std::string& name, const std::string& label, bool userKnob = true);

    //Type corresponds to the Type enum defined in StringParamBase in Parameter.h
    std::shared_ptr<KnobString> createStringKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobFile> createFileKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobOutputFile> createOuptutFileKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobPath> createPathKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobChannelSet> createChannelSetKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobLayerSelect> createLayerSelectKnob(const std::string& name, const std::string& label, bool withChannelButtons, bool userKnob = true);
    std::shared_ptr<KnobChannelSelect> createChannelSelectKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobPage> createPageKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobGroup> createGroupKnob(const std::string& name, const std::string& label, bool userKnob = true);
    std::shared_ptr<KnobParametric> createParametricKnob(const std::string& name, const std::string& label, int nbCurves, bool userKnob = true);
    /**
     * @brief Returns whether the onKnobValueChanged can be called by a separate thread
     **/
    virtual bool canHandleEvaluateOnChangeInOtherThread() const { return false; }

    virtual bool isDoingInteractAction() const { return false; }

    /**
     * @brief Told that a user's edit of a dimension of knob was refused because a value override
     * gives it (see KnobI::refusesDrivenEdit()). Shows KnobHelper::getDrivenEditMessage() in the
     * status bar. Main thread.
     **/
    virtual void onDrivenEditRefused(KnobI* knob, int dimension);

    bool isEvaluationBlocked() const;

    void appendValueChange(const KnobIPtr& knob,
                           int dimension,
                           bool refreshGui,
                           double time,
                           ViewSpec view,
                           Natron::ValueChangedReasonEnum originalReason,
                           Natron::ValueChangedReasonEnum reason);

    bool isSetValueCurrentlyPossible() const;

    /**
     * @brief KnobI::getAllExpressionDependenciesRecursive() for every knob of this holder.
     **/
    void getAllExpressionDependenciesRecursive(std::set<NodePtr>& nodes,
                                               std::set<NodePtr>* metadataSources = NULL) const;

protected:

    //////////////////////////////////////////////////////////////////////////////////////////

    /**
     * @brief Can be overridden to prevent values to be set directly.
     * Instead the setValue/setValueAtTime actions are queued up
     * They will be dequeued when dequeueValuesSet will be called.
     **/
    virtual bool canSetValue() const { return true; }


    /**
     * @brief Equivalent to assert(actionsRecursionLevel == 0).
     * In release mode an exception is thrown instead.
     * This should be called in all actions except in the following recursive actions...
     *
     * kOfxActionBeginInstanceChanged
     * kOfxActionInstanceChanged
     * kOfxActionEndInstanceChanged
     * kOfxImageEffectActionGetClipPreferences
     * kOfxInteractActionDraw
     *
     * We also allow recursion in some other actions such as getRegionOfDefinition or isIdentity
     **/
    virtual void assertActionIsNotRecursive() const {}

    /**
     * @brief Should be called in the beginning of an action.
     * Right after assertActionIsNotRecursive() for non recursive actions.
     **/
    virtual void incrementRecursionLevel() {}

    /**
     * @brief Should be called at the end of an action.
     **/
    virtual void decrementRecursionLevel() {}

public:

    virtual int getRecursionLevel() const { return 0; }


    /**
     * @brief Use this to bracket setValue() calls, this will actually trigger the evaluate() and instanceChanged()
     * if needed when endChanges() is called
     **/
    void beginChanges();

    // Returns true if at least 1 knob changed handler was called
    bool endChanges(bool discardEverything = false);

    /**
     * @brief Counts an input edit as a significant change of the open begin/endChanges block, so the
     * outermost endChanges evaluates once for it together with any knob edits.
     **/
    void notifyInputsChangedDuringBlock();

    /**
     * @brief The virtual portion of notifyProjectBeginValuesChanged(). This is called by the project
     * You should NEVER CALL THIS YOURSELF as it would break the bracketing system.
     * You can overload this to prepare yourself to a lot of value changes.
     **/
    void beginKnobsValuesChanged_public(Natron::ValueChangedReasonEnum reason);

    /**
     * @brief The virtual portion of notifyProjectEndKnobsValuesChanged(). This is called by the project
     * You should NEVER CALL THIS YOURSELF as it would break the bracketing system.
     * You can overload this to finish a serie of value changes, thus limiting the amount of changes to do.
     **/
    void endKnobsValuesChanged_public(Natron::ValueChangedReasonEnum reason);


    /**
     * @brief The virtual portion of notifyProjectEvaluationRequested(). This is called by the project
     * You should NEVER CALL THIS YOURSELF as it would break the bracketing system.
     * You can overload this to do things when a value is changed. Bear in mind that you can compress
     * the change by using the begin/end[ValueChanges] to optimize the changes.
     **/
    virtual bool onKnobValueChanged_public(KnobI* k, Natron::ValueChangedReasonEnum reason, double time, ViewSpec view,
                                           bool originatedFromMainThread);


    /**
     * @brief To be called after each function that modifies actionsRecursionLevel that is not
     * onKnobChanged or begin/endKnobValueChange.
     * If actionsRecursionLevel drops to 1 and there was some evaluate requested, it
     * will call evaluate_public
     **/
    void checkIfRenderNeeded();

    /**
     * Call this if getRecursionLevel > 1 to compress overlay redraws
     **/
    void incrementRedrawNeededCounter();

    /**
     * @brief Returns true if the overlay should be redrawn. This should be called once the recursion level reaches 0
     * This will reset the overlay redraw needed counter to 0.
     **/
    bool checkIfOverlayRedrawNeeded();


    /*Add a knob to the vector. This is called by the
       Knob class. Don't call this*/
    void addKnob(const KnobIPtr& k);

    void insertKnob(int idx, const KnobIPtr& k);
    void removeKnobFromList(const KnobI* knob);

    /**
     * @brief Moves whenever the content hash of a knob owned by this holder may have changed, or
     * the knob list changed. Lets a holder-wide digest of its knobs be memoized. MT-safe.
     **/
    U64 getKnobsContentGeneration() const;

    /**
     * @brief Moves whenever a knob is added to or removed from getKnobs(), and on nothing else:
     * reordering and value changes leave it alone. MT-safe.
     **/
    U64 getKnobListGeneration() const;

    /**
     * @brief The Reverse-Flow Variables the holder declares, as RFV::refreshDeclarationSnapshot()
     * last took them; null before it first ran. Render threads read declarations here rather than
     * walk the groups' children, which the main thread edits. MT-safe.
     **/
    RFVDeclarationsConstPtr getRFVDeclarationSnapshot() const;

    /**
     * @brief Replaces the snapshot getRFVDeclarationSnapshot() returns. MT-safe.
     **/
    void setRFVDeclarationSnapshot(const RFVDeclarationsConstPtr& declarations);

    /**
     * @brief Moves the generation and calls onKnobContentChanged() with the knob that changed,
     * was added or was removed.
     **/
    void bumpKnobsContentGeneration(const KnobI* knob);

    /**
     * @brief Called after the content hash of knob may have moved: knob is owned by this holder
     * and changed, was added or was removed, or it reads (through an expression or a master link)
     * a knob that changed. Called on any thread, possibly while the knob's own locks are held, so
     * an implementation may only mark state.
     **/
    virtual void onKnobContentChanged(const KnobI* /*knob*/) { }

    void initializeKnobsPublic();

    /**
     * @brief Returns the local current time of the timeline
     **/
    virtual double getCurrentTime() const;

    /**
     * @brief Returns the local current view being rendered or 0
     **/
    virtual ViewIdx getCurrentView() const
    {
        return ViewIdx(0);
    }

    //Calls onSignificantEvaluateAboutToBeCalled + evaluate
    void incrHashAndEvaluate(bool isSignificant, bool refreshMetadata);


    /**
     * @brief Return a list of all the internal pages which were created by the user
     **/
    void getUserPages(std::list<KnobPage*>& userPages) const;
    
protected:


    /**
     * @brief Must be implemented to evaluate a value change
     * made to a knob(e.g: force a new render).
     * @param knob[in] The knob whose value changed.
     **/
    virtual void evaluate(bool /*isSignificant*/,
                          bool /*refreshMetadata*/) {}

    /**
     * @brief The virtual portion of notifyProjectBeginValuesChanged(). This is called by the project
     * You should NEVER CALL THIS YOURSELF as it would break the bracketing system.
     * You can overload this to prepare yourself to a lot of value changes.
     **/
    virtual void beginKnobsValuesChanged(Natron::ValueChangedReasonEnum reason)
    {
        Q_UNUSED(reason);
    }

    /**
     * @brief The virtual portion of notifyProjectEndKnobsValuesChanged(). This is called by the project
     * You should NEVER CALL THIS YOURSELF as it would break the bracketing system.
     * You can overload this to finish a serie of value changes, thus limiting the amount of changes to do.
     **/
    virtual void endKnobsValuesChanged(Natron::ValueChangedReasonEnum reason)
    {
        Q_UNUSED(reason);
    }

    /**
     * @brief The virtual portion of notifyProjectEvaluationRequested(). This is called by the project
     * You should NEVER CALL THIS YOURSELF as it would break the bracketing system.
     * You can overload this to do things when a value is changed. Bear in mind that you can compress
     * the change by using the begin/end[ValueChanges] to optimize the changes.
     **/
    virtual bool onKnobValueChanged(KnobI* /*k*/,
                                    Natron::ValueChangedReasonEnum /*reason*/,
                                    double /*time*/,
                                    ViewSpec /*view*/,
                                    bool /*originatedFromMainThread*/)
    {
        return false;
    }

    virtual void onSignificantEvaluateAboutToBeCalled(KnobI* /*knob*/) {}

public:
    /**
     * @brief Called when a dimension of slave is slaved to or unslaved from master, or when it
     * starts or stops reading master in its expression (isExpression).
     **/
    virtual void onKnobSlaved(const KnobIPtr& /*slave*/,
                              const KnobIPtr& /*master*/,
                              int /*dimension*/,
                              bool /*isSlave*/,
                              bool /*isExpression*/)
    {
    }

    /**
     * @brief Called on the main thread when something happened to the knobs that dimension of
     * reader, a knob of this holder, was given with KnobHelper::setReadDependencies(). Its
     * dependencies and hash are up to date by then. Called once per dimension and change, however
     * many targets it affects, and not while the project closes.
     *
     * oldName and newName are only set for a rename: the fully qualified script names, before and
     * after, of the node that holds the target or of a group around it.
     *
     * The holder may set values and call setReadDependencies() from here, except that on a
     * deletion it must not leave out the deleted targets: they are kept to be restored. A deleted
     * parameter can still be found by name during the call. The holder's own node may be deleted
     * too, when it went with the target.
     **/
    virtual void onReadDependenciesChanged(const KnobIPtr& /*reader*/,
                                           int /*dimension*/,
                                           KnobReadDependencyChangeEnum /*change*/,
                                           const std::string& /*oldName*/,
                                           const std::string& /*newName*/)
    {
    }

    /**
     * @brief Called on the main thread once a paste or a duplicate made all of pasted, this
     * holder's node among them, and restored their expressions and links. oldNewScriptNames maps
     * the script name each pasted node was copied with to the one it was given; the nodes inside a
     * pasted group are only in it when they were given another name. A holder naming nodes in plain
     * text may rewrite a name to the pasted copy's, as the expressions were.
     **/
    virtual void onNodesPasted(const std::map<std::string, std::string>& /*oldNewScriptNames*/,
                               const NodesList& /*pasted*/)
    {
    }

public Q_SLOTS:

    void onDoEndChangesOnMainThreadTriggered();

    void onDoEvaluateOnMainThread(bool significant, bool refreshMetadata);

    void onDoValueChangeOnMainThread(KnobI* knob, int reason, double time, ViewSpec view, bool originatedFromMT);

Q_SIGNALS:

    void doEndChangesOnMainThread();

    void doEvaluateOnMainThread(bool significant, bool refreshMetadata);

    void doValueChangeOnMainThread(KnobI* knob, int reason, double time, ViewSpec view, bool originatedFromMT);

private:


    /**
     * @brief Must be implemented to initialize any knob using the
     * KnobFactory.
     **/
    virtual void initializeKnobs() = 0;
};


/**
 * @brief A small class to help managing the recursion level
 * that can also that an action is not recursive.
 **/
class RecursionLevelRAII
{
    KnobHolder* effect;

public:

    RecursionLevelRAII(KnobHolder* effect,
                       bool assertNotRecursive)
        : effect(effect)
    {
        if (assertNotRecursive) {
            effect->assertActionIsNotRecursive();
        }
        effect->incrementRecursionLevel();
    }

    ~RecursionLevelRAII()
    {
        effect->decrementRecursionLevel();
    }
};

/**
 * @macro This special macro creates an object that will increment the recursion level in the constructor and decrement it in the
 * destructor.
 * @param assertNonRecursive If true then it will check that the recursion level is 0 and otherwise print a warning indicating that
 * this action was called recursively.
 **/
#define MANAGE_RECURSION(assertNonRecursive) RecursionLevelRAII actionRecursionManager(this, assertNonRecursive)

/**
 * @brief Should be called in the beginning of any action that cannot be called recursively.
 **/
#define NON_RECURSIVE_ACTION() MANAGE_RECURSION(true)

/**
 * @brief Should be called in the beginning of any action that can be called recursively
 **/
#define RECURSIVE_ACTION() MANAGE_RECURSION(false)


class InitializeKnobsFlag_RAII
{
    KnobHolder* _h;

public:

    InitializeKnobsFlag_RAII(KnobHolder* h)
        : _h(h)
    {
        h->setIsInitializingKnobs(true);
    }

    ~InitializeKnobsFlag_RAII()
    {
        _h->setIsInitializingKnobs(false);
    }
};

////Common interface for EffectInstance and backdrops
class NamedKnobHolder
    : public KnobHolder
{
public:

    NamedKnobHolder(const AppInstancePtr& instance)
        : KnobHolder(instance)
    {
    }

    NamedKnobHolder(const NamedKnobHolder& other)
    : KnobHolder(other)
    {
    }


    virtual ~NamedKnobHolder()
    {
    }

    virtual std::string getScriptName_mt_safe() const = 0;

    virtual std::string getFullyQualifiedName() const = 0;
};


template<typename K>
std::shared_ptr<K> KnobHolder::createKnob(const std::string &label,
                                            int dimension) const
{
    return AppManager::createKnob<K>(this, label, dimension);
}

/**
 * @brief Creates on holder the user knob serialization describes (or, when existingKnob is
 * given, reuses it), applies its definition, values and animation, and marks it as a user knob.
 * Adding it to a page or group is left to the caller, as are its expressions and links.
 * @returns null when the type name is not one a user knob can have, or when existingKnob is of
 * another type.
 **/
KnobIPtr createUserKnobFromSerialization(KnobHolder* holder,
                                         const Serialization::KnobSerialization& serialization,
                                         const KnobIPtr& existingKnob = KnobIPtr());

/**
 * @brief Writes the layout of a user page or user group, and the user knobs below it, to layout.
 * A knob that is not a user knob is left out.
 **/
void userKnobLayoutToSerialization(const KnobIPtr& knob,
                                   Serialization::GroupKnobSerialization* layout);

/**
 * @brief Appends the layout of every user page of holder to userPages, in the order of the pages.
 **/
void userKnobPagesToSerialization(const KnobHolder& holder,
                                  std::list<Serialization::GroupKnobSerialization>* userPages);

/**
 * @brief The names of holder's pages, in order.
 **/
std::list<std::string> getKnobPagesOrder(const KnobHolder& holder);

/**
 * @brief Moves the pages of holder named in pagesOrder to the front, in that order.
 **/
void setKnobPagesOrder(KnobHolder& holder,
                       const std::list<std::string>& pagesOrder);

/**
 * @brief Creates, or updates when it already exists, each user page of userPages on holder with
 * the user groups and knobs below it, then applies pagesOrder and calls onUserKnobsChanged().
 * Expressions and links of the knobs are left to the caller.
 * @param refusedKnob Called with the name of a user knob or group its parent group refused to
 * take; that knob is not restored.
 **/
void restoreUserKnobPages(KnobHolder& holder,
                          const std::list<Serialization::GroupKnobSerialization>& userPages,
                          const std::list<std::string>& pagesOrder,
                          const std::function<void(const std::string&)>& refusedKnob = std::function<void(const std::string&)>());

/**
 * @brief Sets serialization's extraData, useHostOverlayHandle and userProperties to the
 * type-specific properties knob has, in the form a saved user knob has them.
 * KnobI::toSerialization() writes them for a user knob only; this gives them for any knob, such
 * as a plug-in knob copied as a user knob.
 **/
void userKnobExtraToSerialization(KnobI& knob, Serialization::KnobSerialization* serialization);

/**
 * @brief The name a knob gets for the given dimension when it is created: x, y, z and w, or r, g, b
 * and a for a Color knob, and an empty name past the fourth dimension.
 **/
std::string defaultKnobDimensionName(bool isColor, int dimension);

/**
 * @brief The user page or group knob, with the user knobs and groups below it, in the form a node
 * saves its user pages.
 **/
void userKnobLayoutToSerialization(const KnobIPtr& knob, Serialization::GroupKnobSerialization* layout);

/**
 * @brief Creates a knob of the serialized type that belongs to no holder, named as saved and
 * holding the saved values, defaults, animation, secretness and enabled state (not expressions
 * nor links). Cloning from it applies the saved state to a live knob without the evaluation and
 * change notifications that setting values on that knob directly would trigger.
 * @returns null when the type name is not one a project file can create.
 **/
KnobIPtr createDetachedKnobFromSerialization(const Serialization::KnobSerialization& serialization);

/**
 * @brief serialization with the type, dimension and choice entries of liveKnob filled in when
 * it was decoded without them, as a plug-in knob read from a project file is; unchanged
 * otherwise. Needed before createDetachedKnobFromSerialization() for such a knob.
 **/
Serialization::KnobSerialization completeKnobSerializationForKnob(const KnobI& liveKnob, const Serialization::KnobSerialization& serialization);

/**
 * @brief Puts knob's dimensions back in the fold state a knob nothing has folded or unfolded
 * starts in, so that once its values are reset it saves as a fresh knob does.
 **/
void restoreDefaultDimensionsFoldState(KnobI* knob);

/**
 * @brief While one is alive on a thread, KnobI::toSerialization() on that thread saves every knob
 * as if its dimensions were in the fold state a knob nothing has folded or unfolded starts in.
 **/
class DefaultFoldStateSerializationScope {
public:
    DefaultFoldStateSerializationScope();
    ~DefaultFoldStateSerializationScope();

    DefaultFoldStateSerializationScope(const DefaultFoldStateSerializationScope&) = delete;
    DefaultFoldStateSerializationScope& operator=(const DefaultFoldStateSerializationScope&) = delete;

    static bool isActive();
};

/**
 * @brief While one is alive on a thread, KnobI::toSerialization() on that thread reports every
 * persistent knob holding a value as one to save, and Project::toSerialization() saves every
 * persistent project knob, even at their defaults. A default can depend on when the knob was made
 * (such as a viewer's In Point, from the project's frame range then), so two processes can hold
 * the same value with it the default in only one of them.
 **/
class AllKnobValuesSerializationScope {
public:
    AllKnobValuesSerializationScope();
    ~AllKnobValuesSerializationScope();

    AllKnobValuesSerializationScope(const AllKnobValuesSerializationScope&) = delete;
    AllKnobValuesSerializationScope& operator=(const AllKnobValuesSerializationScope&) = delete;

    static bool isActive();
};

/**
 * @brief expression with each reference to the knob oldKnobName of a holder renamed to
 * newKnobName: owner.oldKnobName and owner.getParam("oldKnobName") in code, owner being one of
 * ownerNames (such as the node's script name, or thisNode for an expression of the same node).
 * String literals and comments are left as they are.
 **/
std::string renameKnobInExpressionCode(const std::string& expression,
                                       const std::string& oldKnobName,
                                       const std::string& newKnobName,
                                       const std::set<std::string>& ownerNames);

/**
 * @brief Drops knob's alias master, its one-way links and the two-way links it can leave. The
 * knobs that are aliases of it stay so.
 **/
void removeKnobLinks(const KnobIPtr& knob);

NATRON_NAMESPACE_EXIT

#endif // Engine_Knob_h
