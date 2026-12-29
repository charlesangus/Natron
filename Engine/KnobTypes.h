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

#ifndef NATRON_ENGINE_KNOBTYPES_H
#define NATRON_ENGINE_KNOBTYPES_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
#include <QCoreApplication>
#include <QObject>
CLANG_DIAG_ON(deprecated)
GCC_ONLY_DIAG_OFF(class-memaccess)
#include <QVector>
GCC_ONLY_DIAG_ON(class-memaccess)
#include <QMutex>
#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/ColorWheelMath.h"
#include "Engine/EngineFwd.h"
#include "Engine/Knob.h"
#include "Engine/ViewIdx.h"
#include "Global/GlobalDefines.h"

#define kFontSizeTag "<font size=\""
#define kFontColorTag "color=\""
#define kFontFaceTag "face=\""
#define kFontEndTag "</font>"
#define kBoldStartTag "<b>"
#define kBoldEndTag "</b>"
#define kItalicStartTag "<i>"
#define kItalicEndTag "</i>"

NATRON_NAMESPACE_ENTER

namespace Optics {
struct LensDiagramData;
}

/**
 * @brief What a numeric knob's value stands for, which picks how Edit Mode drags it.
 **/
enum ValueRoleEnum {
    eValueRoleNone,
    eValueRoleTranslate,
    eValueRoleRotate,
    eValueRoleScale,
    eValueRoleSize,
    eValueRoleSkew
};

/**
 * @brief The value role shared by KnobDouble and KnobInt. It is a property of the node's
 * definition, set when the knob is created, so it is never serialized.
 **/
class KnobValueRoleHolder {
public:
    KnobValueRoleHolder();

    void setValueRole(ValueRoleEnum role);

    ValueRoleEnum getValueRole() const;

    /**
     * @brief For eValueRoleRotate, whether a positive angle turns the image clockwise on
     * screen rather than counter-clockwise. Off by default.
     **/
    void setValueRoleClockwise(bool clockwise);

    bool isValueRoleClockwise() const;

private:
    ValueRoleEnum _valueRole;
    bool _valueRoleClockwise;
};

/******************************KnobInt**************************************/

class KnobInt
    : public QObject,
      public KnobIntBase,
      public KnobValueRoleHolder {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobInt(holder, label, dimension, declaredByPlugin);
    }

    KnobInt(KnobHolder* holder,
            const std::string &label,
            int dimension,
            bool declaredByPlugin);

    KnobInt(KnobHolder* holder,
            const QString &label,
            int dimension,
            bool declaredByPlugin);

    void disableSlider();

    bool isSliderDisabled() const;

    bool isAutoFoldDimensionsEnabled() const { return false; };

    static const std::string & typeNameStatic();

    void setAsRectangle()
    {
        if (getDimension() == 4) {
            _isRectangle = true;
            disableSlider();
        }
    }

    bool isRectangle() const
    {
        return _isRectangle;
    }

public:

    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    void setIncrement(int incr, int index = 0);

    void setIncrement(const std::vector<int> &incr);

    const std::vector<int> &getIncrements() const;


Q_SIGNALS:


    void incrementChanged(double incr, int index = 0);

private:


    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;

private:

    std::vector<int> _increments;
    bool _disableSlider;
    bool _isRectangle;
    static const std::string _typeNameStr;
};

/******************************KnobBool**************************************/

class KnobBool
    :  public KnobBoolBase
{
public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobBool(holder, label, dimension, declaredByPlugin);
    }

    KnobBool(KnobHolder* holder,
             const std::string &label,
             int dimension,
             bool declaredByPlugin);

    KnobBool(KnobHolder* holder,
             const QString &label,
             int dimension,
             bool declaredByPlugin);

    /// Can this type be animated?
    /// BooleanParam animation may not be quite perfect yet,
    /// @see Curve::getValueAt() for the animation code.
    static bool canAnimateStatic()
    {
        return true;
    }

    static const std::string & typeNameStatic();
    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

private:

    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;

private:
    static const std::string _typeNameStr;
};

/******************************KnobDouble**************************************/

class KnobDouble
    : public QObject,
      public KnobDoubleBase,
      public KnobValueRoleHolder {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:


    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobDouble(holder, label, dimension, declaredByPlugin);
    }

    KnobDouble(KnobHolder* holder,
               const std::string &label,
               int dimension,
               bool declaredByPlugin );

    KnobDouble(KnobHolder* holder,
               const QString &label,
               int dimension,
               bool declaredByPlugin );

    virtual ~KnobDouble();

    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    void disableSlider();

    bool isSliderDisabled() const;

    void setCanAutoFoldDimensions(bool v) { _autoFoldEnabled = v; }

    bool isAutoFoldDimensionsEnabled() const { return _autoFoldEnabled; };

    const std::vector<double> &getIncrements() const;
    const std::vector<int> &getDecimals() const;

    void setIncrement(double incr, int index = 0);

    void setDecimals(int decis, int index = 0);

    void setIncrement(const std::vector<double> &incr);

    void setDecimals(const std::vector<int> &decis);

    static const std::string & typeNameStatic();

    Natron::ValueIsNormalizedEnum getValueIsNormalized(int dimension) const
    {
        return _valueIsNormalized[dimension];
    }

    void setValueIsNormalized(int dimension,
                              Natron::ValueIsNormalizedEnum state)
    {
        _valueIsNormalized[dimension] = state;
    }

    void setSpatial(bool spatial)
    {
        _spatial = spatial;
    }

    bool getIsSpatial() const
    {
        return _spatial;
    }

    /**
     * @brief Normalize the default values, set the _defaultValuesAreNormalized to true and
     * calls setDefaultValue with the good parameters.
     * Later when restoring the default values, this flag will be used to know whether we need
     * to denormalize the default stored values to the set the "live" values.
     * Hence this SHOULD NOT bet set for old deprecated < OpenFX 1.2 normalized parameters otherwise
     * they would be denormalized before being passed to the plug-in.
     *
     * If *all* the following conditions hold:
     * - this is a double value
     * - this is a non normalised spatial double parameter, i.e. kOfxParamPropDoubleType is set to one of
     *   - kOfxParamDoubleTypeX
     *   - kOfxParamDoubleTypeXAbsolute
     *   - kOfxParamDoubleTypeY
     *   - kOfxParamDoubleTypeYAbsolute
     *   - kOfxParamDoubleTypeXY
     *   - kOfxParamDoubleTypeXYAbsolute
     * - kOfxParamPropDefaultCoordinateSystem is set to kOfxParamCoordinatesNormalised
     * Knob<T>::resetToDefaultValue should denormalize
     * the default value, using the input size.
     * Input size be defined as the first available of:
     * - the RoD of the "Source" clip
     * - the RoD of the first non-mask non-optional input clip (in case there is no "Source" clip) (note that if these clips are not connected, you get the current project window, which is the default value for GetRegionOfDefinition)

     * see http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxParamPropDefaultCoordinateSystem
     * and http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#APIChanges_1_2_SpatialParameters
     **/
    void setDefaultValuesAreNormalized(bool normalized)
    {
        _defaultValuesAreNormalized = normalized;
    }

    /**
     * @brief Returns whether the default values are stored normalized or not.
     **/
    bool getDefaultValuesAreNormalized() const
    {
        return _defaultValuesAreNormalized;
    }

    /**
     * @brief Denormalize the given value according to the RoD of the attached effect's input's RoD.
     * WARNING: Can only be called once setValueIsNormalized has been called!
     **/
    double denormalize(int dimension, double time, double value) const;

    /**
     * @brief Normalize the given value according to the RoD of the attached effect's input's RoD.
     * WARNING: Can only be called once setValueIsNormalized has been called!
     **/
    double normalize(int dimension, double time, double value) const;

    void setHasHostOverlayHandle(bool handle);

    bool getHasHostOverlayHandle() const;

    virtual bool useHostOverlayHandle() const OVERRIDE { return getHasHostOverlayHandle(); }

    /**
     * @brief Gives a two-dimensional knob a viewer picker button: while it is on, a point pick in a
     * viewer sets the knob to the canonical position picked, as a user edit. Call before the knob's
     * GUI is created.
     **/
    void setPositionPicker(bool picker)
    {
        _positionPicker = picker;
    }

    bool isPositionPicker() const
    {
        return _positionPicker;
    }

    /**
     * @brief Turns the knob's viewer picker button on or off in its GUI.
     **/
    void setPositionPickingEnabled(bool enabled)
    {
        Q_EMIT positionPickingEnabled(enabled);
    }

    void setAsRectangle()
    {
        if (getDimension() == 4) {
            _isRectangle = true;
        }
    }

    bool isRectangle() const
    {
        return _isRectangle;
    }

    /**
     * @brief Shows the knob as a grid of plain numeric fields, rows x columns, with dimension
     * (row * columns + column) at row, column, a header label over each column and beside each
     * row, and no slider. Does nothing unless rows * columns is the knob's dimension and both
     * label lists have the matching length. Call before the knob's GUI is created.
     **/
    void setMatrixDisplay(int rows,
                          int columns,
                          const std::vector<std::string>& rowLabels,
                          const std::vector<std::string>& columnLabels);

    bool isMatrixDisplay() const
    {
        return _matrixRows > 0;
    }

    int getMatrixRows() const
    {
        return _matrixRows;
    }

    int getMatrixColumns() const
    {
        return _matrixColumns;
    }

    const std::vector<std::string>& getMatrixRowLabels() const
    {
        return _matrixRowLabels;
    }

    const std::vector<std::string>& getMatrixColumnLabels() const
    {
        return _matrixColumnLabels;
    }

    /**
     * @brief Shows only the matrix's top-left rows x columns block; the other fields and their
     * headers are hidden but keep their values. Clamped to the matrix's size.
     **/
    void setMatrixVisibleExtent(int rows,
                                int columns);

    int getMatrixVisibleRows() const
    {
        return _matrixVisibleRows;
    }

    int getMatrixVisibleColumns() const
    {
        return _matrixVisibleColumns;
    }

    /**
     * @brief The component a range widget's trapezoid lies over.
     **/
    enum RangeWidgetRoleEnum {
        eRangeWidgetRoleNone = 0,
        eRangeWidgetRoleHue,
        eRangeWidgetRoleSaturation,
        eRangeWidgetRoleLuma
    };

    /**
     * @brief The dimensions of a range-widget knob: four offsets around the centre, the low ones
     * below it and the high ones above. The plateau is centre - inner low to centre + inner high;
     * each outer offset is measured from its inner edge, so the feet are
     * centre - inner low - outer low and centre + inner high + outer high, and an outer offset
     * of 0 is a hard edge.
     **/
    enum RangeWidgetDimensionEnum {
        eRangeWidgetDimensionOuterLow = 0,
        eRangeWidgetDimensionInnerLow,
        eRangeWidgetDimensionCentre,
        eRangeWidgetDimensionInnerHigh,
        eRangeWidgetDimensionOuterHigh,
        eRangeWidgetDimensionCount
    };

    /**
     * @brief The four offsets of a range as they key: none below 0. offsets holds outer low,
     * inner low, inner high and outer high.
     **/
    static void sanitizeRangeOffsets(double* offsets);

    /**
     * @brief The four offsets of values, a range knob's eRangeWidgetDimensionCount values, in the
     * order sanitizeRangeOffsets() takes, sanitized.
     **/
    static void rangeOffsetsOf(const double* values,
                               double* offsets);

    /**
     * @brief Shows the knob as a trapezoid over a colour strip, the dimensions being those of
     * RangeWidgetDimensionEnum, with the numeric fields kept and no slider. The strip draws the
     * role's component in the colour model that modelKnob's index selects
     * (ColorMath::KeyModelEnum), its saturation strip tinted with sourceColourKnob's hue, and
     * redraws when either changes. A hue range is in turns and wraps around its centre. While
     * enableKnob is off the whole row is greyed out. smoothKnob, when given, is shown as a toggle
     * on the row, and while it is on the strip draws the falloffs as smoothsteps. Does nothing
     * unless the knob has eRangeWidgetDimensionCount dimensions and role is not
     * eRangeWidgetRoleNone. Call before the knob's GUI is created.
     **/
    void setRangeWidget(RangeWidgetRoleEnum role,
                        const KnobColorPtr& sourceColourKnob,
                        const KnobChoicePtr& modelKnob,
                        const KnobBoolPtr& enableKnob,
                        const KnobBoolPtr& smoothKnob = KnobBoolPtr());

    bool isRangeWidget() const
    {
        return _rangeWidgetRole != eRangeWidgetRoleNone;
    }

    RangeWidgetRoleEnum getRangeWidgetRole() const
    {
        return _rangeWidgetRole;
    }

    KnobColorPtr getRangeWidgetSourceColour() const
    {
        return _rangeWidgetSourceColour.lock();
    }

    KnobChoicePtr getRangeWidgetModel() const
    {
        return _rangeWidgetModel.lock();
    }

    KnobBoolPtr getRangeWidgetEnable() const
    {
        return _rangeWidgetEnable.lock();
    }

    KnobBoolPtr getRangeWidgetSmooth() const
    {
        return _rangeWidgetSmooth.lock();
    }

Q_SIGNALS:

    void incrementChanged(double incr, int index = 0);

    void decimalsChanged(int deci, int index = 0);

    void matrixVisibleExtentChanged();

    void positionPickingEnabled(bool);

private:

    virtual bool computeValuesHaveModifications(int dimension,
                                                const double& value,
                                                const double& defaultValue) const OVERRIDE FINAL;
    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;

private:

    bool _spatial;
    bool _isRectangle;
    std::vector<double>  _increments;
    std::vector<int> _decimals;
    bool _disableSlider;
    bool _autoFoldEnabled;
    int _matrixRows;
    int _matrixColumns;
    std::vector<std::string> _matrixRowLabels;
    std::vector<std::string> _matrixColumnLabels;
    // Written from knobChanged handlers and read by the GUI on the main thread.
    std::atomic<int> _matrixVisibleRows;
    std::atomic<int> _matrixVisibleColumns;
    RangeWidgetRoleEnum _rangeWidgetRole;
    KnobColorWPtr _rangeWidgetSourceColour;
    KnobChoiceWPtr _rangeWidgetModel;
    KnobBoolWPtr _rangeWidgetEnable;
    KnobBoolWPtr _rangeWidgetSmooth;

    /// to support ofx deprecated normalizd params:
    /// the first and second dimensions of the double param( hence a pair ) have a normalized state.
    /// BY default they have eValueIsNormalizedNone
    /// if the double type is one of
    /// - kOfxParamDoubleTypeNormalisedX - normalised size wrt to the project's X dimension (1D only),
    /// - kOfxParamDoubleTypeNormalisedXAbsolute - normalised absolute position on the X axis (1D only)
    /// - kOfxParamDoubleTypeNormalisedY - normalised size wrt to the project's Y dimension(1D only),
    /// - kOfxParamDoubleTypeNormalisedYAbsolute - normalised absolute position on the Y axis (1D only)
    /// - kOfxParamDoubleTypeNormalisedXY - normalised to the project's X and Y size (2D only),
    /// - kOfxParamDoubleTypeNormalisedXYAbsolute - normalised to the projects X and Y size, and is an absolute position on the image plane,
    std::vector<Natron::ValueIsNormalizedEnum> _valueIsNormalized;

    ///For double params respecting the kOfxParamCoordinatesNormalised
    ///This tells us that only the default value is stored normalized.
    ///This SHOULD NOT bet set for old deprecated < OpenFX 1.2 normalized parameters.
    bool _defaultValuesAreNormalized;
    bool _hasHostOverlayHandle;
    bool _positionPicker;
    static const std::string _typeNameStr;
};

/******************************KnobButton**************************************/

class KnobButton
    : public KnobBoolBase
{
public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobButton(holder, label, dimension, declaredByPlugin);
    }

    KnobButton(KnobHolder* holder,
               const std::string &label,
               int dimension,
               bool declaredByPlugin);

    KnobButton(KnobHolder* holder,
               const QString &label,
               int dimension,
               bool declaredByPlugin);
    static const std::string & typeNameStatic();

    void setAsRenderButton()
    {
        _renderButton = true;
    }

    bool isRenderButton() const
    {
        return _renderButton;
    }

    // Trigger the knobChanged handler for this knob
    // Returns true if the knobChanged handler was caught and an action was done
    bool trigger();

    // Like trigger(), but the host skips its own action for the button (a render button's
    // render), for a caller that performs that action itself; the plug-in's and the user's
    // Python knobChanged callbacks still run.
    bool triggerCallbacksOnly();

    bool isTriggeringCallbacksOnly() const
    {
        return _triggeringCallbacksOnly;
    }

    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    void setCheckable(bool b)
    {
        _checkable = b;
        invalidateContentHash();
    }

    bool getIsCheckable() const
    {
        return _checkable;
    }

    void setAsToolButtonAction(bool b)
    {
        _isToolButtonAction = b;
    }

    bool getIsToolButtonAction() const
    {
        return _isToolButtonAction;
    }

    /**
     * @brief The Python script a user button runs when pressed, before the node's onParamChanged
     * callback. Empty for none.
     **/
    void setScript(const std::string& script);

    std::string getScript() const;

    /**
     * @brief Runs the script with thisNode, thisParam, thisGroup and app declared. A Python error
     * goes to the Script Editor and the log. Returns false on error.
     **/
    bool runScript();

private:


    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;
    virtual bool isContentHashed() const OVERRIDE FINAL
    {
        return _checkable;
    }

private:
    static const std::string _typeNameStr;
    bool _renderButton;
    bool _triggeringCallbacksOnly;
    bool _checkable;
    bool _isToolButtonAction;
    mutable QMutex _scriptMutex;
    std::string _script;
};

/******************************KnobChoice**************************************/

class KnobChoice
    : public QObject, public KnobIntBase
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:


    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobChoice(holder, label, dimension, declaredByPlugin);
    }

    KnobChoice(KnobHolder* holder,
               const std::string &label,
               int dimension,
               bool declaredByPlugin);

    KnobChoice(KnobHolder* holder,
               const QString &label,
               int dimension,
               bool declaredByPlugin);

    virtual ~KnobChoice();

    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief Also true while the active entry is one the menu lacks, which only its saved id keeps.
     **/
    virtual bool hasModificationsForSerialization() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Fills-up the menu with the given entries and optionnally their tooltip.
     * @param entriesHelp Can either be empty, meaning no-tooltip or must be of the size of the entries.
     * @param mergingFunctor If not set, the internal menu will be completely reset and replaced with the given entries.
     * Otherwise the internal menu entries will be merged with the given entries according to this equality functor.
     * @param mergingData Can be passed when mergingFunctor is not null to speed up the comparisons.
     *
     * @param notifyIfUnchanged Emit populated() even if the entries are the same as the current ones. A right-click
     * menu knob needs this, since populated() is what opens its menu.
     *
     * @returns true if something changed, false otherwise.
     **/
    bool populateChoices(const std::vector<ChoiceOption>& entries, bool notifyIfUnchanged = false);

    void resetChoices();

    void appendChoice( const ChoiceOption& entry);

    bool isActiveEntryPresentInEntries() const;

    /**
     * @brief True when the active entry is one that loading could not match back to any entry of the menu.
     **/
    bool isActiveEntryUnmatchedByEntries() const;

    std::vector<ChoiceOption> getEntries_mt_safe() const;
    ChoiceOption getEntry(int v) const;
    ChoiceOption getActiveEntry();
    void setActiveEntry(const ChoiceOption& opt);

    /**
     * @brief Makes \p opt the active entry, one of the menu's or one it lacks, and reports a value
     * change in which knobChanged and listeners already read it. For an entry the index cannot
     * select, which a value change would otherwise replace with the entry at the index.
     **/
    void setActiveEntryAndNotify(const ChoiceOption& opt, ValueChangedReasonEnum reason);

    /**
     * @brief When set, a name matches an entry only by an identical ID, without the looser
     * matching restoring a choice otherwise allows, so a name the menu lacks stays the unlisted
     * active entry. For menus of external names, such as OpenColorIO displays, where a similar
     * name is another one.
     **/
    void setMatchesExactID(bool exact)
    {
        _matchesExactID = exact;
    }

    /**
     * @brief The index of the entry \p choice names, by the rule of setMatchesExactID(), or -1.
     **/
    int findEntry(const std::string& choice, ChoiceOption* matchedEntry) const;

    int getNumEntries() const;

    // Whether entry index is a disabled option, which the GUI shows but never lets the user pick.
    bool isEntryDisabled(int index) const;

    /// Can this type be animated?
    /// ChoiceParam animation may not be quite perfect yet,
    /// @see Curve::getValueAt() for the animation code.
    static bool canAnimateStatic()
    {
        return true;
    }

    static const std::string & typeNameStatic();
    std::string getHintToolTipFull() const;

    static int choiceMatch(const std::string& choice, const std::vector<ChoiceOption>& entries, ChoiceOption* matchedEntry);
    
    int choiceRestorationId(KnobChoice* knob, const std::string& optionID);
    void choiceRestoration(KnobChoice* knob, const std::string& optionID, int id);

    /**
     * @brief When set the menu will have a "New" entry which the user can select to create a new entry on its own.
     **/
    void setHostCanAddOptions(bool add);

    bool getHostCanAddOptions() const;

    void setCascading(bool cascading)
    {
        _isCascading = cascading;
    }

    bool isCascading() const
    {
        return _isCascading;
    }

    /**
     * @brief When set, the user changes the selection only by picking an entry in the menu: the
     * mouse wheel and the arrow keys leave it alone, for a menu whose entries act when picked.
     **/
    void setMenuOnlySelection(bool menuOnly)
    {
        _menuOnlySelection = menuOnly;
    }

    bool isMenuOnlySelection() const
    {
        return _menuOnlySelection;
    }

    /**
     * @brief When set, the user picking the entry that is already selected still calls
     * knobChanged, as a user edit. For a menu that stands for state it does not hold itself,
     * such as whether the user chose its value at all.
     **/
    void setNotifiesOnReselect(bool notifies)
    {
        _notifiesOnReselect = notifies;
    }

    bool getNotifiesOnReselect() const
    {
        return _notifiesOnReselect;
    }

    /// set the KnobChoice value from the label
    ValueChangedReturnCodeEnum setValueFromID(const std::string & value,
                                                 int dimension,
                                                 bool turnOffAutoKeying = false);

    /// set the KnobChoice default value from the label
    void setDefaultValueFromID(const std::string & value, int dimension = 0);
    void setDefaultValueFromIDWithoutApplying(const std::string & value, int dimension = 0);

public Q_SLOTS:

    void onOriginalKnobPopulated();
    void onOriginalKnobEntriesReset();
    void onOriginalKnobEntryAppend();

Q_SIGNALS:

    void populated();
    void entriesReset();
    void entryAppended();

private:

    virtual void onKnobAboutToAlias(const KnobIPtr& slave) OVERRIDE FINAL;

    void findAndSetOldChoice();

    // choiceMatch(), or an identical ID under setMatchesExactID(). The caller holds _entriesMutex when entries is _entries.
    int matchEntry(const std::string& choice, const std::vector<ChoiceOption>& entries, ChoiceOption* matchedEntry) const;

    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;
    virtual void handleSignalSlotsForAliasLink(const KnobIPtr& alias, bool connect) OVERRIDE FINAL;
    virtual void onInternalValueChanged(int dimension, double time, ViewSpec view) OVERRIDE FINAL;
    virtual void cloneExtraData(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual bool cloneExtraDataAndCheckIfChanged(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual void cloneExtraData(KnobI* other, double offset, const RangeD* range, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual void appendExtraContentHash(ContentHasher& h, int dimension) const OVERRIDE FINAL;
    // A disabled entry names nothing to choose.
    virtual bool refusesValue(const int& v, int dimension) const OVERRIDE FINAL;

private:

    mutable QMutex _entriesMutex;
    std::vector<ChoiceOption> _entries;
    ChoiceOption _currentEntry; // protected by _entriesMutex
    bool _addNewChoice;
    static const std::string _typeNameStr;
    bool _isCascading;
    bool _menuOnlySelection;
    bool _notifiesOnReselect;
    bool _matchesExactID;
    bool _keepActiveEntryOnValueChange; // protected by _entriesMutex
};

/******************************KnobSeparator**************************************/

class KnobSeparator
    : public KnobBoolBase
{
public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobSeparator(holder, label, dimension, declaredByPlugin);
    }

    KnobSeparator(KnobHolder* holder,
                  const std::string &label,
                  int dimension,
                  bool declaredByPlugin);

    KnobSeparator(KnobHolder* holder,
                  const QString &label,
                  int dimension,
                  bool declaredByPlugin);
    static const std::string & typeNameStatic();
    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief The working-space RGB a colour wheel shows at hueDegrees (0 on the right,
     * counter-clockwise) and chroma.
     **/
    typedef std::function<void(double hueDegrees, double chroma, double rgb[3])> ColorWheelColour;

    /**
     * @brief One wheel of a colour wheel grid: its title, its 1-dimensional hue (degrees, the
     * angle), chroma (the radius, the rim starting at its display maximum) and luminance (the
     * slider beneath) knobs, and its colours.
     **/
    struct ColorWheelSpec {
        std::string label;
        KnobDoubleWPtr hue;
        KnobDoubleWPtr chroma;
        KnobDoubleWPtr luminance;
        ColorWheelColour colour;
    };

    /**
     * @brief Shows wheels, two to a row, in a grid below this separator. The wheels edit the
     * knobs, which keep their own rows elsewhere for typed values. Call before the GUI is created.
     **/
    void setColorWheelGrid(const std::vector<ColorWheelSpec>& wheels)
    {
        _colorWheels = wheels;
    }

    const std::vector<ColorWheelSpec>& getColorWheelGrid() const
    {
        return _colorWheels;
    }

private:


    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;
    virtual bool isContentHashed() const OVERRIDE FINAL
    {
        return false;
    }

private:
    static const std::string _typeNameStr;
    std::vector<ColorWheelSpec> _colorWheels;
};

/******************************LensDiagram**************************************/

/**
 * @brief A knob with no value, never saved, whose GUI draws a cross-section of the holder's lens
 * with ray fans traced through it. The holder supplies what to draw through setDataProvider() and
 * calls requestRefresh() whenever it may have changed; the GUI reads the provider and traces on a
 * worker thread.
 **/
class KnobLensDiagram
    : public KnobBoolBase {
public:
    // Called on a worker thread with the time to draw. It reads knobs as a render does, and must
    // never wait on the main thread, which may be waiting for it in clearDataProvider().
    typedef std::function<Optics::LensDiagramData(double time)> DataProvider;

    /**
     * @brief The provider as readers off the main thread hold it. A worker keeps it past the knob's
     * GUI; a read holds the provider until it returns, and set() waits for that read.
     **/
    class DataSource {
    public:
        Optics::LensDiagramData read(double time) const;
        void set(const DataProvider& provider);
        bool has() const;

    private:
        mutable std::mutex _mutex;
        DataProvider _provider;
    };

    typedef std::shared_ptr<DataSource> DataSourcePtr;

    static KnobHelper* BuildKnob(KnobHolder* holder,
                                 const std::string& label,
                                 int dimension,
                                 bool declaredByPlugin = true)
    {
        return new KnobLensDiagram(holder, label, dimension, declaredByPlugin);
    }

    KnobLensDiagram(KnobHolder* holder,
                    const std::string& label,
                    int dimension,
                    bool declaredByPlugin);

    virtual ~KnobLensDiagram();

    static const std::string& typeNameStatic();

    // Does not refresh the GUI by itself. Waits for a read in progress, so the holder clears the
    // provider before the members it reads are destroyed.
    void setDataProvider(const DataProvider& provider);
    bool hasDataProvider() const;

    // Any thread. Invalid data without a provider.
    Optics::LensDiagramData getData(double time) const;

    const DataSourcePtr& getDataSource() const
    {
        return _source;
    }

    // Any thread; each listener runs on the calling thread.
    void requestRefresh();

    // Returns the id removeRefreshListener() takes. A removal waits for a call of that listener in
    // progress on another thread.
    int addRefreshListener(const std::function<void()>& listener);
    void removeRefreshListener(int id);

private:
    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string& typeName() const OVERRIDE FINAL;
    virtual bool supportsExpressions() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool isContentHashed() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool hasModificationsForSerialization() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    static const std::string _typeNameStr;
    const DataSourcePtr _source;
    // Recursive so that a listener may remove itself, or another, from inside its call.
    std::recursive_mutex _listenersMutex;
    std::map<int, std::function<void()>> _listeners;
    int _nextListener;
};

typedef std::shared_ptr<KnobLensDiagram> KnobLensDiagramPtr;
typedef std::weak_ptr<KnobLensDiagram> KnobLensDiagramWPtr;

/******************************RGBA_KNOB**************************************/

/**
 * @brief A color knob with of variable dimension. Each color is a double ranging in [0. , 1.]
 * In dimension 1 the knob will have a single channel being a gray-scale
 * In dimension 3 the knob will have 3 channel R,G,B
 * In dimension 4 the knob will have R,G,B and A channels.
 **/
class KnobColor
    :  public QObject, public KnobDoubleBase
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobColor(holder, label, dimension, declaredByPlugin);
    }

    KnobColor(KnobHolder* holder,
              const std::string &label,
              int dimension,
              bool declaredByPlugin);

    KnobColor(KnobHolder* holder,
              const QString &label,
              int dimension,
              bool declaredByPlugin);
    static const std::string & typeNameStatic();

    bool areAllDimensionsEnabled() const;

    void activateAllDimensions()
    {
        Q_EMIT mustActivateAllDimensions();
    }

    void setPickingEnabled(bool enabled)
    {
        Q_EMIT pickingEnabled(enabled);
    }

    /**
     * @brief When simplified, the GUI of the knob should not have any spinbox and sliders but just a label to click and openup a color dialog
     **/
    void setSimplified(bool simp);
    bool isSimplified() const;

    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief The native Grade/ColorCorrect declarations call this with an explicit role.
     * GUI-only metadata: never serialised, never hashed, and not reachable from Python.
     **/
    void setColorRole(ColorKnobRoleEnum role)
    {
        _colorRole = role;
    }

    /**
     * @brief Resolves eColorKnobRoleAuto (the default for every knob that setColorRole was
     * never called on, i.e. every OFX, Python and keyer colour knob) through inferColorRole,
     * read fresh each time rather than cached, since nothing currently changes a knob's
     * defaults, display minimum or script name after construction.
     **/
    ColorKnobRoleEnum getColorRole() const;

public Q_SLOTS:

    void onDimensionSwitchToggled(bool b);

Q_SIGNALS:

    void pickingEnabled(bool);

    void minMaxChanged(double mini, double maxi, int index = 0);

    void displayMinMaxChanged(double mini, double maxi, int index = 0);

    void mustActivateAllDimensions();

private:


    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;

private:
    bool _allDimensionsEnabled;
    bool _simplifiedMode;
    ColorKnobRoleEnum _colorRole;
    static const std::string _typeNameStr;
};

/******************************KnobString**************************************/


class KnobString
    : public AnimatingKnobStringHelper
{
public:


    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobString(holder, label, dimension, declaredByPlugin);
    }

    KnobString(KnobHolder* holder,
               const std::string &label,
               int dimension,
               bool declaredByPlugin);

    KnobString(KnobHolder* holder,
               const QString &label,
               int dimension,
               bool declaredByPlugin);

    virtual ~KnobString();

    /// Can this type be animated?
    /// String animation consists in setting constant strings at
    /// each keyframe, which are valid until the next keyframe.
    /// It can be useful for titling/subtitling.
    static bool canAnimateStatic()
    {
        return true;
    }

    static const std::string & typeNameStatic();

    void setAsMultiLine(bool multiLine = true)
    {
        _multiLine = multiLine;
    }

    /**
     * @brief Marks the field as kernel source compiled against the catalogue context contextId, so the GUI
     * can highlight it. Implies multi-line.
     **/
    void setAsKernelCode(const std::string& contextId)
    {
        _multiLine = true;
        _kernelContext = contextId;
        _isKernelCode = true;
    }

    bool isKernelCode() const
    {
        return _isKernelCode;
    }

    const std::string& getKernelContext() const
    {
        return _kernelContext;
    }

    /**
     * @brief Asks a multi-line field to be at least this many text lines tall in the GUI.
     * 0, the default, leaves the height to the layout.
     **/
    void setPreferredRows(int rows)
    {
        _preferredRows = rows;
    }

    int getPreferredRows() const
    {
        return _preferredRows;
    }

    void setUsesRichText(bool useRichText)
    {
        _richText = useRichText;
    }

    bool isMultiLine() const
    {
        return _multiLine;
    }

    bool usesRichText() const
    {
        return _richText;
    }

    void setAsCustomHTMLText(bool custom)
    {
        _customHtmlText = custom;
    }

    bool isCustomHTMLText() const
    {
        return _customHtmlText;
    }

    void setAsLabel(bool isLabel = true);

    bool isLabel() const
    {
        return _isLabel;
    }

    void setAsCustom()
    {
        _isCustom = true;
    }

    bool isCustomKnob() const
    {
        return _isCustom;
    }

    // What dropping scene prims on the knob's field puts in it.
    enum PrimPathHintEnum {
        // Prims are not dropped on it.
        ePrimPathHintNone = 0,
        // The first prim's path.
        ePrimPathHintPath,
        // Every prim's path, separated by spaces.
        ePrimPathHintPattern
    };

    void setPrimPathHint(PrimPathHintEnum hint)
    {
        _primPathHint = hint;
    }

    PrimPathHintEnum getPrimPathHint() const
    {
        return _primPathHint;
    }

    // The field holds a geometry group pattern read against the detail on input geoGroupInput;
    // geoGroupTypeKnob, when set, names the choice knob whose option id picks the element class.
    void setGeoGroupHint(const std::string& geoGroupTypeKnob,
                         int geoGroupInput,
                         unsigned int geoGroupClasses)
    {
        _geoGroupHint = true;
        _geoGroupTypeKnob = geoGroupTypeKnob;
        _geoGroupInput = geoGroupInput;
        _geoGroupClasses = geoGroupClasses;
    }

    bool hasGeoGroupHint() const
    {
        return _geoGroupHint;
    }

    const std::string& getGeoGroupTypeKnob() const
    {
        return _geoGroupTypeKnob;
    }

    int getGeoGroupInput() const
    {
        return _geoGroupInput;
    }

    unsigned int getGeoGroupClasses() const
    {
        return _geoGroupClasses;
    }

    // What GeoGroupKnobs resolves the field with, for code that sees only the knob: the
    // GeoSelectionClassEnum values it reads the group in, in Group Type order, the one a group
    // naming no class reads as, and the choice knob outside the group knobs (an attribute class
    // menu) whose option id fixes the class, or empty. Plain ints keep the geometry headers out.
    void setGeoGroupRules(const std::vector<int>& classes,
                          int fallback)
    {
        _geoGroupRuleClasses = classes;
        _geoGroupRuleFallback = fallback;
    }

    const std::vector<int>& getGeoGroupRuleClasses() const
    {
        return _geoGroupRuleClasses;
    }

    int getGeoGroupRuleFallback() const
    {
        return _geoGroupRuleFallback;
    }

    void setGeoGroupClassKnob(const std::string& classKnob)
    {
        _geoGroupClassKnob = classKnob;
    }

    const std::string& getGeoGroupClassKnob() const
    {
        return _geoGroupClassKnob;
    }

    virtual bool supportsInViewerContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return !_multiLine;
    }

    /**
     * @brief Relevant for multi-lines with rich text enables. It tells if
     * the string has content without the html tags
     **/
    bool hasContentWithoutHtmlTags();

private:

    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;

private:
    static const std::string _typeNameStr;
    bool _multiLine;
    bool _isKernelCode = false;
    std::string _kernelContext;
    int _preferredRows;
    bool _richText;
    bool _customHtmlText;
    bool _isLabel;
    bool _isCustom;
    PrimPathHintEnum _primPathHint = ePrimPathHintNone;
    bool _geoGroupHint = false;
    std::string _geoGroupTypeKnob;
    int _geoGroupInput = 0;
    unsigned int _geoGroupClasses = 0;
    std::vector<int> _geoGroupRuleClasses;
    int _geoGroupRuleFallback = 0;
    std::string _geoGroupClassKnob;
};

/******************************KnobGroup**************************************/
class KnobGroup
    :  public QObject, public KnobBoolBase
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

    std::vector<KnobIWPtr> _children;
    bool _isTab;
    bool _isToolButton;
    bool _isDialog;
    bool _isRFVGroup;

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobGroup(holder, label, dimension, declaredByPlugin);
    }

    KnobGroup(KnobHolder* holder,
              const std::string &label,
              int dimension,
              bool declaredByPlugin);

    KnobGroup(KnobHolder* holder,
              const QString &label,
              int dimension,
              bool declaredByPlugin);

    /**
     * @brief Adds a child. Returns false, leaving the knob untouched, when the child is refused: a
     * user knob under a non-user group, or a child an RFV group does not admit (see
     * RFV::isAdmittedInRFVGroup()). Returns true when the knob is a child.
     **/
    bool addKnob(const KnobIPtr& k);
    void removeKnob(KnobI* k);

    bool moveOneStepUp(KnobI* k);
    bool moveOneStepDown(KnobI* k);

    bool insertKnob(int index, const KnobIPtr& k);

    std::vector<KnobIPtr> getChildren() const;

    void setAsTab(bool isTab = true);

    bool isTab() const;

    /**
     * @brief Flags the group as a Reverse-Flow Variable group: each of its direct children declares
     * one variable, except a plug-in control. Flagging is refused, and false returned, while the
     * group would not admit a child (see RFV::isAdmittedInRFVGroup()).
     **/
    bool setAsRFVGroup(bool rfv);
    bool isRFVGroup() const;

    void setAsToolButton(bool b);
    bool getIsToolButton() const;

    void setAsDialog(bool b);
    bool getIsDialog() const;

    static const std::string & typeNameStatic();

private:

    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;
    virtual bool isContentHashed() const OVERRIDE FINAL
    {
        return false;
    }

private:

    static const std::string _typeNameStr;
};


/******************************PAGE_KNOB**************************************/

class KnobPage
    :  public QObject, public KnobBoolBase
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobPage(holder, label, dimension, declaredByPlugin);
    }

    KnobPage(KnobHolder* holder,
             const std::string &label,
             int dimension,
             bool declaredByPlugin);

    KnobPage(KnobHolder* holder,
             const QString &label,
             int dimension,
             bool declaredByPlugin);

    void addKnob(const KnobIPtr& k);

    void setAsToolBar(bool b)
    {
        _isToolBar = b;
    }

    bool getIsToolBar() const
    {
        return _isToolBar;
    }

    bool moveOneStepUp(KnobI* k);
    bool moveOneStepDown(KnobI* k);

    void removeKnob(KnobI* k);

    void insertKnob(int index, const KnobIPtr& k);

    std::vector<KnobIPtr>  getChildren() const;
    static const std::string & typeNameStatic();

private:
    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;
    virtual bool isContentHashed() const OVERRIDE FINAL
    {
        return false;
    }

private:

    bool _isToolBar;
    std::vector<KnobIWPtr> _children;
    static const std::string _typeNameStr;
};


/******************************KnobParametric**************************************/

/**
 * @brief A vertex of a parametric background, in curve space, with a straight-alpha colour.
 **/
struct ParametricBackgroundVertex {
    double x;
    double y;
    float r;
    float g;
    float b;
    float a;

    ParametricBackgroundVertex()
        : x(0.)
        , y(0.)
        , r(0.f)
        , g(0.f)
        , b(0.f)
        , a(1.f)
    {
    }

    ParametricBackgroundVertex(double x_,
                               double y_,
                               float r_,
                               float g_,
                               float b_,
                               float a_ = 1.f)
        : x(x_)
        , y(y_)
        , r(r_)
        , g(g_)
        , b(b_)
        , a(a_)
    {
    }
};

/**
 * @brief Four vertices in order around the quad; colours interpolate between them.
 **/
struct ParametricBackgroundQuad {
    ParametricBackgroundVertex v[4];
};

struct ParametricBackgroundPolyline {
    std::vector<ParametricBackgroundVertex> points;
    double lineWidth;

    ParametricBackgroundPolyline()
        : points()
        , lineWidth(1.)
    {
    }
};

/**
 * @brief What a KnobParametric background painter returns, drawn behind the curves in this order:
 * `quads` replacing what is under them, `additiveQuads` added to it (so overlapping quads sum),
 * then `polylines`.
 **/
struct ParametricBackground {
    std::vector<ParametricBackgroundQuad> quads;
    std::vector<ParametricBackgroundQuad> additiveQuads;
    std::vector<ParametricBackgroundPolyline> polylines;
};

/**
 * @brief The view a background painter is asked to cover: the visible rectangle in curve space and
 * the size of a screen pixel in curve units, so it can choose how finely to slice.
 **/
struct ParametricBackgroundContext {
    double xMin;
    double xMax;
    double yMin;
    double yMax;
    double pixelScaleX;
    double pixelScaleY;

    ParametricBackgroundContext()
        : xMin(0.)
        , xMax(1.)
        , yMin(0.)
        , yMax(1.)
        , pixelScaleX(0.)
        , pixelScaleY(0.)
    {
    }
};

typedef std::function<ParametricBackground(const ParametricBackgroundContext&)> ParametricBackgroundPainter;

class KnobParametric
    :  public QObject, public KnobDoubleBase
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

    mutable QMutex _curvesMutex;
    std::vector<CurvePtr> _curves, _defaultCurves;
    std::vector<RGBAColourD> _curvesColor;
    mutable QMutex _backgroundMutex;
    ParametricBackgroundPainter _backgroundPainter;

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobParametric(holder, label, dimension, declaredByPlugin);
    }

    KnobParametric(KnobHolder* holder,
                   const std::string &label,
                   int dimension,
                   bool declaredByPlugin );

    KnobParametric(KnobHolder* holder,
                   const QString &label,
                   int dimension,
                   bool declaredByPlugin );

    void setPeriodic(bool periodic);
    void setCurveColor(int dimension, double r, double g, double b);

    void getCurveColor(int dimension, double* r, double* g, double* b);

    void setParametricRange(double min, double max);

    void setDefaultCurvesFromCurves();

    std::pair<double, double> getParametricRange() const WARN_UNUSED_RETURN;
    CurvePtr getParametricCurve(int dimension) const;
    CurvePtr getDefaultParametricCurve(int dimension) const;
    Natron::StatusEnum addControlPoint(Natron::ValueChangedReasonEnum reason, int dimension, double key, double value, Natron::KeyframeTypeEnum interpolation = Natron::KeyframeTypeEnum::eKeyframeTypeSmooth) WARN_UNUSED_RETURN;
    Natron::StatusEnum addControlPoint(Natron::ValueChangedReasonEnum reason, int dimension, double key, double value, double leftDerivative, double rightDerivative, Natron::KeyframeTypeEnum interpolation = Natron::KeyframeTypeEnum::eKeyframeTypeSmooth) WARN_UNUSED_RETURN;
    Natron::StatusEnum addControlPoint(Natron::ValueChangedReasonEnum reason, int dimension, double key, double value, const KeyTangents& tangents, Natron::KeyframeTypeEnum interpolation) WARN_UNUSED_RETURN;
    Natron::StatusEnum getValue(int dimension, double parametricPosition, double *returnValue) const WARN_UNUSED_RETURN;
    Natron::StatusEnum getNControlPoints(int dimension, int *returnValue) const WARN_UNUSED_RETURN;
    Natron::StatusEnum getNthControlPoint(int dimension,
                                  int nthCtl,
                                  double *key,
                                  double *value) const WARN_UNUSED_RETURN;
    Natron::StatusEnum getNthControlPoint(int dimension,
                                  int nthCtl,
                                  double *key,
                                  double *value,
                                  double *leftDerivative,
                                  double *rightDerivative) const WARN_UNUSED_RETURN;
    Natron::StatusEnum getNthControlPoint(int dimension,
                                          int nthCtl,
                                          double* key,
                                          double* value,
                                          KeyTangents* tangents) const WARN_UNUSED_RETURN;

    Natron::StatusEnum setNthControlPointInterpolation(Natron::ValueChangedReasonEnum reason,
                                               int dimension,
                                               int nThCtl,
                                               Natron::KeyframeTypeEnum interpolation) WARN_UNUSED_RETURN;

    Natron::StatusEnum setNthControlPoint(Natron::ValueChangedReasonEnum reason,
                                  int dimension,
                                  int nthCtl,
                                  double key,
                                  double value) WARN_UNUSED_RETURN;

    Natron::StatusEnum setNthControlPoint(Natron::ValueChangedReasonEnum reason,
                                  int dimension,
                                  int nthCtl,
                                  double key,
                                  double value,
                                  double leftDerivative,
                                  double rightDerivative) WARN_UNUSED_RETURN;

    Natron::StatusEnum setNthControlPoint(Natron::ValueChangedReasonEnum reason,
                                          int dimension,
                                          int nthCtl,
                                          double key,
                                          double value,
                                          const KeyTangents& tangents) WARN_UNUSED_RETURN;

    Natron::StatusEnum deleteControlPoint(Natron::ValueChangedReasonEnum reason, int dimension, int nthCtl) WARN_UNUSED_RETURN;
    Natron::StatusEnum deleteAllControlPoints(Natron::ValueChangedReasonEnum reason, int dimension) WARN_UNUSED_RETURN;
    static const std::string & typeNameStatic() WARN_UNUSED_RETURN;

    /**
     * @brief Installs the painter the curve editor calls to draw behind the curves when the knob has
     * no OpenFX custom interact. It is engine-side and GL-free, and called on the GUI thread, so it
     * must only read state it keeps alive itself. An empty function removes it.
     **/
    void setBackgroundPainter(const ParametricBackgroundPainter& painter);

    ParametricBackgroundPainter getBackgroundPainter() const WARN_UNUSED_RETURN;

    /**
     * @brief Asks the GUI to repaint the background after the data its painter reads changed.
     **/
    void notifyBackgroundChanged();

    void saveParametricCurves(std::list<Curve >* curves) const;

    void loadParametricCurves(const std::list<Curve > & curves);

Q_SIGNALS:


    ///emitted when the state of a curve changed at the indicated dimension
    void curveChanged(int);

    void curveColorChanged(int);

    void backgroundChanged();

private:

    virtual void onKnobAboutToAlias(const KnobIPtr& slave) OVERRIDE FINAL;
    virtual void resetExtraToDefaultValue(int dimension) OVERRIDE FINAL;
    virtual bool hasModificationsVirtual(int dimension) const OVERRIDE FINAL;
    virtual bool canAnimate() const OVERRIDE FINAL;
    virtual const std::string & typeName() const OVERRIDE FINAL;
    virtual void cloneExtraData(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual bool cloneExtraDataAndCheckIfChanged(KnobI* other, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual void cloneExtraData(KnobI* other, double offset, const RangeD* range, int dimension = -1, int otherDimension = -1) OVERRIDE FINAL;
    virtual void appendExtraContentHash(ContentHasher& h, int dimension) const OVERRIDE FINAL;
    static const std::string _typeNameStr;
};

/**
 * @brief A Table containing strings. The number of columns is static.
 **/
class KnobTable
    : public QObject, public KnobStringBase
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    KnobTable(KnobHolder* holder,
              const std::string &description,
              int dimension,
              bool declaredByPlugin);

    KnobTable(KnobHolder* holder,
              const QString &description,
              int dimension,
              bool declaredByPlugin);

    virtual ~KnobTable();

    void getTable(std::list<std::vector<std::string> >* table);
    void getTableSingleCol(std::list<std::string>* table);

    void decodeFromKnobTableFormat(const std::string& value, std::list<std::vector<std::string> >* table);
    std::string encodeToKnobTableFormat(const std::list<std::vector<std::string> >& table);
    std::string encodeToKnobTableFormatSingleCol(const std::list<std::string>& table);

    void setTable(const std::list<std::vector<std::string> >& table);
    void setTableSingleCol(const std::list<std::string>& table);
    void appendRow(const std::vector<std::string>& row);
    void appendRowSingleCol(const std::string& row);
    void insertRow(int index, const std::vector<std::string>& row);
    void insertRowSingleCol(int index, const std::string& row);
    void removeRow(int index);

    virtual int getColumnsCount() const = 0;
    virtual std::string getColumnLabel(int col) const = 0;

    /**
     * @brief The XML tag used to persist column "col". Unlike getColumnLabel(), which may be
     * translated for display, this must be a stable ASCII literal: it is part of the .ntpz
     * on-disk format read by decodeFromKnobTableFormat()/written by encodeToKnobTableFormat().
     **/
    virtual std::string getColumnTag(int col) const
    {
        return getColumnLabel(col);
    }

    virtual bool isCellEnabled(int row, int col, const QStringList& values) const = 0;
    virtual bool isCellBracketDecorated(int /*row*/,
                                        int /*col*/) const
    {
        return false;
    }

    virtual bool isColumnEditable(int /*col*/)
    {
        return true;
    }

    /**
     * @brief The values a cell of column "col" may hold, edited with a menu. The id is the value
     * the table stores, the label what the GUI shows. Empty means the cell is free text.
     **/
    virtual std::vector<ChoiceOption> getColumnChoices(int /*col*/) const
    {
        return std::vector<ChoiceOption>();
    }

    virtual bool useEditButton() const
    {
        return true;
    }

private:


    virtual bool canAnimate() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool supportsExpressions() const OVERRIDE FINAL
    {
        return false;
    }
};

class KnobLayers
    : public KnobTable
{
    Q_DECLARE_TR_FUNCTIONS(KnobLayers)

public:

    static KnobHelper * BuildKnob(KnobHolder* holder,
                                  const std::string &label,
                                  int dimension,
                                  bool declaredByPlugin = true)
    {
        return new KnobLayers(holder, label, dimension, declaredByPlugin);
    }

    KnobLayers(KnobHolder* holder,
               const std::string &description,
               int dimension,
               bool declaredByPlugin)
        : KnobTable(holder, description, dimension, declaredByPlugin)
    {
    }

    virtual ~KnobLayers()
    {
    }

    virtual int getColumnsCount() const OVERRIDE FINAL
    {
        return 3;
    }

    virtual std::string getColumnLabel(int col) const OVERRIDE FINAL
    {
        if (col == 0) {
            return tr("Layer").toStdString();
        } else if (col == 1) {
            return tr("Channels").toStdString();
        } else if (col == 2) {
            return tr("Used by").toStdString();
        } else {
            return std::string();
        }
    }

    virtual std::string getColumnTag(int col) const OVERRIDE FINAL
    {
        if (col == 0) {
            return "Name";
        } else if (col == 1) {
            return "Channels";
        } else if (col == 2) {
            return "UsedBy";
        } else {
            return std::string();
        }
    }

    virtual bool isCellEnabled(int /*row*/,
                               int /*col*/,
                               const QStringList& /*values*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool isColumnEditable(int /*col*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool useEditButton() const OVERRIDE FINAL
    {
        return false;
    }

    static std::vector<std::string> makeRow(const ImageLayerDesc& layer, int usersCount);

    static const std::string & typeNameStatic() WARN_UNUSED_RETURN;

private:

    virtual const std::string & typeName() const OVERRIDE FINAL
    {
        return typeNameStatic();
    }

    static const std::string _typeNameStr;
};

/**
 * @brief A table of strings whose columns the holder sets right after creating the knob: each
 * column has a label, a stable tag persisted in the table value, and the text a new row starts
 * with. A column with choices is edited with a menu of them, the others in place. In a column
 * of unique values a new row gets a numbered default when the default is taken.
 **/
class KnobRowTable
    : public KnobTable {
public:
    struct Column {
        Column(const std::string& label_,
               const std::string& tag_,
               const std::string& defaultValue_,
               const std::vector<ChoiceOption>& choices_ = std::vector<ChoiceOption>(),
               bool uniqueValues_ = false)
            : label(label_)
            , tag(tag_)
            , defaultValue(defaultValue_)
            , choices(choices_)
            , uniqueValues(uniqueValues_)
        {
        }

        std::string label;
        std::string tag;
        std::string defaultValue;
        std::vector<ChoiceOption> choices;
        bool uniqueValues;
    };

    static KnobHelper* BuildKnob(KnobHolder* holder,
                                 const std::string& label,
                                 int dimension,
                                 bool declaredByPlugin = true)
    {
        return new KnobRowTable(holder, label, dimension, declaredByPlugin);
    }

    KnobRowTable(KnobHolder* holder,
                 const std::string& description,
                 int dimension,
                 bool declaredByPlugin)
        : KnobTable(holder, description, dimension, declaredByPlugin)
    {
    }

    virtual ~KnobRowTable()
    {
    }

    void setColumns(const std::vector<Column>& columns)
    {
        _columns = columns;
    }

    const std::vector<Column>& getColumns() const
    {
        return _columns;
    }

    virtual int getColumnsCount() const OVERRIDE FINAL
    {
        return (int)_columns.size();
    }

    virtual std::string getColumnLabel(int col) const OVERRIDE FINAL
    {
        return ((col >= 0) && (col < (int)_columns.size())) ? _columns[col].label : std::string();
    }

    virtual std::string getColumnTag(int col) const OVERRIDE FINAL
    {
        return ((col >= 0) && (col < (int)_columns.size())) ? _columns[col].tag : std::string();
    }

    virtual bool isCellEnabled(int /*row*/,
                               int /*col*/,
                               const QStringList& /*values*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual std::vector<ChoiceOption> getColumnChoices(int col) const OVERRIDE FINAL
    {
        return ((col >= 0) && (col < (int)_columns.size())) ? _columns[col].choices : std::vector<ChoiceOption>();
    }

    virtual bool useEditButton() const OVERRIDE FINAL
    {
        return false;
    }

    /**
     * @brief The row the GUI's Add button appends to the current table: each column's default,
     * numbered from 1 in a column of unique values until no row holds it.
     **/
    std::vector<std::string> makeNewRow();

    static const std::string& typeNameStatic() WARN_UNUSED_RETURN;

private:
    virtual const std::string& typeName() const OVERRIDE FINAL
    {
        return typeNameStatic();
    }

    std::vector<Column> _columns;
    static const std::string _typeNameStr;
};

/**
 * @brief Rows of RenderVars to author: a source name, its source type (raw, primvar or lpe; empty
 * is raw), an optional data type and an optional layer name. Every cell is edited in place.
 **/
class KnobRenderVars
    : public KnobTable {
    Q_DECLARE_TR_FUNCTIONS(KnobRenderVars)

public:
    enum ColumnEnum {
        eColumnName = 0,
        eColumnSourceType,
        eColumnDataType,
        eColumnLayer,
        eColumnCount
    };

    static KnobHelper* BuildKnob(KnobHolder* holder,
                                 const std::string& label,
                                 int dimension,
                                 bool declaredByPlugin = true)
    {
        return new KnobRenderVars(holder, label, dimension, declaredByPlugin);
    }

    KnobRenderVars(KnobHolder* holder,
                   const std::string& description,
                   int dimension,
                   bool declaredByPlugin)
        : KnobTable(holder, description, dimension, declaredByPlugin)
    {
    }

    virtual ~KnobRenderVars()
    {
    }

    virtual int getColumnsCount() const OVERRIDE FINAL
    {
        return eColumnCount;
    }

    virtual std::string getColumnLabel(int col) const OVERRIDE FINAL;
    virtual std::string getColumnTag(int col) const OVERRIDE FINAL;

    virtual bool isCellEnabled(int /*row*/,
                               int /*col*/,
                               const QStringList& /*values*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool isColumnEditable(int /*col*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool useEditButton() const OVERRIDE FINAL
    {
        return false;
    }

    static const std::string& typeNameStatic() WARN_UNUSED_RETURN;

private:
    virtual const std::string& typeName() const OVERRIDE FINAL
    {
        return typeNameStatic();
    }

    static const std::string _typeNameStr;
};

/**
 * @brief Ordered rules choosing attributes by name and how each is applied: an enabled flag
 * ("on" or "off"), a name pattern, the class the attributes go to (points, vertices or
 * primitives) and the method (copy, multiply, add, subtract or nothing). Every cell but the
 * pattern is picked from getColumnChoices().
 **/
class KnobAttributeRules
    : public KnobTable {
    Q_DECLARE_TR_FUNCTIONS(KnobAttributeRules)

public:
    enum ColumnEnum {
        eColumnEnabled = 0,
        eColumnAttributes,
        eColumnApplyTo,
        eColumnApplyMethod,
        eColumnCount
    };

    static KnobHelper* BuildKnob(KnobHolder* holder,
                                 const std::string& label,
                                 int dimension,
                                 bool declaredByPlugin = true)
    {
        return new KnobAttributeRules(holder, label, dimension, declaredByPlugin);
    }

    KnobAttributeRules(KnobHolder* holder,
                       const std::string& description,
                       int dimension,
                       bool declaredByPlugin)
        : KnobTable(holder, description, dimension, declaredByPlugin)
    {
    }

    virtual ~KnobAttributeRules()
    {
    }

    virtual int getColumnsCount() const OVERRIDE FINAL
    {
        return eColumnCount;
    }

    virtual std::string getColumnLabel(int col) const OVERRIDE FINAL;
    virtual std::string getColumnTag(int col) const OVERRIDE FINAL;
    virtual std::vector<ChoiceOption> getColumnChoices(int col) const OVERRIDE FINAL;

    virtual bool isCellEnabled(int /*row*/,
                               int /*col*/,
                               const QStringList& /*values*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool isColumnEditable(int /*col*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool useEditButton() const OVERRIDE FINAL
    {
        return false;
    }

    /** @brief The row a new rule starts as: enabled, no attribute selected, points, copy. */
    static std::vector<std::string> defaultRow();

    static const std::string& typeNameStatic() WARN_UNUSED_RETURN;

private:
    virtual const std::string& typeName() const OVERRIDE FINAL
    {
        return typeNameStatic();
    }

    static const std::string _typeNameStr;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_KNOBTYPES_H
