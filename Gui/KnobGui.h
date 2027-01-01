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

#ifndef NATRON_GUI_KNOBGUI_H
#define NATRON_GUI_KNOBGUI_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <limits>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QObject>
#include <QDialog>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/GlobalDefines.h"
#include "Global/Enums.h"
#include "Engine/Knob.h"
#include "Engine/Curve.h"
#include "Engine/KnobGuiI.h"
#include "Engine/ViewIdx.h"
#include "Engine/EngineFwd.h"
#include "Engine/Markdown.h"

#include "Gui/KnobGuiContainerI.h"
#include "Gui/GuiFwd.h"


#define SLIDER_MAX_RANGE 100000

//Define this if you want the spinbox to clamp to the plugin defined range
//#define SPINBOX_TAKE_PLUGIN_RANGE_INTO_ACCOUNT

NATRON_NAMESPACE_ENTER

struct KnobGuiPrivate;

class KnobGui
    : public QObject
    , public KnobGuiI
    , public std::enable_shared_from_this<KnobGui>
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum KnobWarningEnum {
        eKnobWarningExpressionInvalid = 0,
        eKnobWarningChoiceMenuOutOfDate,
        eKnobWarningLoopDriverStale
    };

public:
    // TODO: enable_shared_from_this
    // constructors should be privatized in any class that derives from std::enable_shared_from_this<>

    KnobGui(const KnobIPtr& knob,
            KnobGuiContainerI* container);

public:
    virtual ~KnobGui() OVERRIDE;

    void initialize();

    KnobGuiContainerI* getContainer();

    void removeGui();

    void setGuiRemoved();

protected:
    /**
     * @brief Override this to delete all user interface created for this knob
     **/
    virtual void removeSpecificGui() = 0;

public:

    /**
     * @brief This function must return a pointer to the internal knob.
     * This is virtual as it is easier to hold the knob in the derived class
     * avoiding many dynamic_cast in the deriving class.
     **/
    virtual KnobIPtr getKnob() const = 0;

    bool isViewerUIKnob() const;

    /**
     * @brief Highlights the knob's label as the one Edit Mode is aimed at.
     **/
    void setEditModeSelected(bool selected);

    bool isEditModeSelected() const;

    bool triggerNewLine() const;

    void turnOffNewLine();

    /*Set the spacing between items in the layout*/
    void setSpacingBetweenItems(int spacing);

    int getSpacingBetweenItems() const;

    bool hasWidgetBeenCreated() const;

    /**
     * @brief Leaves the row unbuilt until it is first shown, on a page that has been shown: build then makes
     * its widgets in the grid rows kept for it from firstRow.
     **/
    void setDeferredRow(const KnobPageGuiPtr& page, int firstRow, const std::function<void()>& build);

    bool isRowDeferred() const;

    /**
     * @brief Builds an unbuilt row that should now be visible, and shows it.
     **/
    void buildDeferredRowIfShown();

    /**
     * @brief Builds an unbuilt row whose page has been shown, leaving it shown or hidden as an eagerly
     * built row would be. Does nothing for a built row or one on a page not yet shown.
     **/
    void ensureRowBuilt();

    /**
     * @brief Records the row before this one in its page's focus order. Only the first call counts, so the
     * rows link back to rows linked before them and never form a cycle.
     **/
    void setPreviousFocusRow(const KnobGuiPtr& previous);

    /**
     * @brief Records the last widget of this row that takes focus, or null if it has none.
     **/
    void setLastFocusable(QWidget* w);

    /**
     * @brief Returns the last widget that takes focus of this row or, failing that, of the nearest row before
     * it in its page's focus order; null if no row there has one. A widget built for the row later goes after it.
     **/
    QWidget* getFocusChainAnchor() const;

    /**
     * @brief Shows w unless it is a child of a hidden widget that has never been shown or hidden explicitly:
     * such a child appears with its parent, and an explicit show() would polish it now for nothing.
     **/
    static void showWidget(QWidget* w);

    void createGUI(QWidget* fieldContainer,
                   QWidget* labelContainer,
                   KnobClickableLabel* label,
                   int warningIconSize,
                   QHBoxLayout* layout,
                   bool isOnNewLine,
                   int lastKnobSpacing,
                   const std::vector<KnobIPtr>& knobsOnSameLine);

    virtual bool shouldAddStretch() const { return true; }

    /**
     * @brief True when the knob's own widgets take the row's spare width, ending at the row's
     * right edge, so the knobs after it on the line sit flush right.
     **/
    virtual bool fillsRowWidth() const { return false; }

    /**
     * @brief Records cmd in the undo history and runs it, or only runs it for an edit that
     * isUndoableEdit() rejects.
     **/
    void pushUndoCommand(QUndoCommand* cmd);
    const QUndoCommand* getLastUndoCommand() const;

    /**
     * @brief Whether a user edit of the knob belongs in the undo history: it is undoable and
     * either triggers a render or is saved with the project. Buttons are actions, not saved
     * state, so they count only when they trigger a render.
     **/
    static bool isUndoableEdit(const KnobIPtr& knob);

    /**
     * @brief The knob's settings-panel GUI, or null when there is none or it has been removed.
     * Undo commands address the knob itself, because a panel rebuild replaces its KnobGui, and
     * use this only to refresh whatever GUI is current when they run.
     **/
    static KnobGuiPtr getLiveGui(const KnobIPtr& knob);

    /**
     * @brief The main window of the knob's project, or null without one.
     **/
    static Gui* getGuiForKnob(const KnobIPtr& knob);

    // Keyframe edits made by undo commands: the knob changes and the timeline and current GUI
    // follow.
    static void setKnobKeyframe(const KnobIPtr& knob, double time, int dimension, ViewSpec view);
    static void setKnobKeyframe(const KnobIPtr& knob, double time, const KeyFrame& key, int dimension, ViewSpec view);
    static void removeKnobKeyframe(const KnobIPtr& knob, double time, int dimension, ViewSpec view);
    static void setKnobKeyframes(const KnobIPtr& knob, const std::vector<KeyFrame>& keys, int dimension, ViewSpec view);
    static void removeKnobKeyframes(const KnobIPtr& knob, const std::vector<KeyFrame>& keys, int dimension, ViewSpec view);

    QString getScriptNameHtml() const;

    QString toolTip() const;

    bool hasToolTip() const;

    Gui* getGui() const;

    void enableRightClickMenu(QWidget* widget, int dimension);

    virtual bool shouldCreateLabel() const;

    /**
     * @brief For a knob with no label (shouldCreateLabel() false): whether its row starts in the
     * field column, lined up with the other knobs' fields, rather than spanning the empty label
     * column too.
     **/
    virtual bool startsInFieldColumn() const { return false; }
    virtual bool isLabelOnSameColumn() const;
    virtual bool isLabelBold() const;

    /**
     * @brief True when the row's label should sit at the top of its cell instead of
     * centred, so it does not drift as a below-row widget (see KnobGuiValue::createBelowRowWidget)
     * opens or closes under the row.
     **/
    virtual bool wantsTopAlignedLabel() const;

    /**
     * @brief A widget the page gives a grid row of its own, directly below the knob's row and
     * spanning both the label and field columns, or null for none. Read once, right after the
     * knob's GUI is created; the knob owns its contents and visibility.
     **/
    virtual QWidget* getFullWidthRowWidget() const { return nullptr; }

    virtual std::string getDescriptionLabel() const;
    QWidget* getFieldContainer() const;
    QWidget* getLabelContainer() const;

    /**
     * @brief Returns the row index of the knob in the layout.
     * The knob MUST be in the layout for this function to work,
     * that is, it must be visible.
     **/
    int getActualIndexInLayout() const;

    bool isOnNewLine() const;

    ////calls setReadOnly and also set the label black
    void setReadOnly_(bool readOnly, int dimension);

    /**
     * @brief Whether dimension takes its value from a value override, a curve network's export
     * (see KnobHelper::setValueOverride()): its fields are read-only and drawn in the driven colour.
     **/
    static bool isDimensionDriven(const KnobIPtr& knob, int dimension);

    /**
     * @brief Whether dimension is driven and its edits are refused: a replacing override. An
     * additive one keeps the driven colour but leaves the knob's own value editable.
     **/
    static bool isDimensionLockedByDriver(const KnobIPtr& knob, int dimension);

    /**
     * @brief The node whose export drives dimension, or null. Main thread.
     **/
    static NodePtr getDimensionDriver(const KnobIPtr& knob, int dimension);

    /**
     * @brief The path of a driving node as curveNet() reads it, "<network>/<node>".
     **/
    static QString getDriverPath(const NodePtr& driver);

    /**
     * @brief Shows the node driving dimension: selects it inside its curve network, opens the
     * network's graph and the node's settings panel. Returns the node, or null when dimension is
     * not driven by one. Without a Gui only the node is returned.
     **/
    NodePtr goToCurveNetwork(int dimension);

    /**
     * @brief Appends the "Go To Curve Network" action of dimension to menu and returns it, or
     * returns null and leaves menu alone when no curve network's export drives dimension.
     **/
    QAction* addGoToCurveNetworkAction(QMenu* menu, int dimension);

    /**
     * @brief Fills menu with the right-click actions of dimension (-1 for all), clearing it first.
     **/
    void createAnimationMenu(QMenu* menu, int dimension);

    int getKnobsCountOnSameLine() const;

    /**
     * @brief Refreshes the widgets of the knob's live GUI, if it has any. dimension -1 is all.
     **/
    static void refreshLiveGui(const KnobIPtr& knob, int dimension);

    /*Used by KnobUndoCommand. Calling this in a onInternalValueChanged/valueChanged
       signal/slot sequence can cause an infinite loop.*/
    template <typename T>
    static int setKnobValue(const KnobIPtr& knobI,
                            int dimension,
                            const T& v,
                            KeyFrame* newKey,
                            bool refreshGui,
                            ValueChangedReasonEnum reason)
    {
        KnobHelper::ValueChangedReturnCodeEnum ret = KnobHelper::eValueChangedReturnCodeNothingChanged;

        Knob<T>* knob = dynamic_cast<Knob<T>*>(knobI.get());
        assert(knob);
        if (knob) {
            ret = knob->setValue(v, ViewSpec::current(), dimension, reason, newKey);
        }
        if ((ret > 0) && (ret != KnobHelper::eValueChangedReturnCodeNothingChanged) && (reason == eValueChangedReasonUserEdited)) {
            KnobGuiPtr gui = getLiveGui(knobI);
            if (gui) {
                Q_EMIT gui->keyFrameSet();
            }
        }
        if (refreshGui) {
            refreshLiveGui(knobI, dimension);
        }

        return (int)ret;
    }

    /*Used by KnobUndoCommand. Calling this in a onInternalValueChanged/valueChanged
       signal/slot sequence can cause an infinite loop.*/
    template <typename T>
    static bool setKnobValueAtTime(const KnobIPtr& knobI,
                                   int dimension,
                                   const T& v,
                                   double time,
                                   ViewSpec view,
                                   KeyFrame* newKey,
                                   bool refreshGui,
                                   ValueChangedReasonEnum reason)
    {
        Knob<T>* knob = dynamic_cast<Knob<T>*>(knobI.get());
        assert(knob);
        KnobHelper::ValueChangedReturnCodeEnum addedKey = KnobHelper::eValueChangedReturnCodeNothingChanged;
        if (knob) {
            addedKey = knob->setValueAtTime(time, v, view, dimension, reason, newKey);
        }
        if (refreshGui) {
            refreshLiveGui(knobI, dimension);
        }

        return ( (addedKey != KnobHelper::eValueChangedReturnCodeNoKeyframeAdded) &&
                 (addedKey != KnobHelper::eValueChangedReturnCodeNothingChanged) );
    }

    virtual RectD getViewportRect() const OVERRIDE FINAL;
    virtual void getCursorPosition(double& x, double& y) const OVERRIDE FINAL;
    /**
     * @brief Converts the given (x,y) coordinates which are in OpenGL canonical coordinates to widget coordinates.
     **/
    virtual void toWidgetCoordinates(double *x, double *y) const OVERRIDE FINAL;

    /**
     * @brief Converts the given (x,y) coordinates which are in widget coordinates to OpenGL canonical coordinates
     **/
    virtual void toCanonicalCoordinates(double *x, double *y) const OVERRIDE FINAL;


    /**
     * @brief Returns the font height, i.e: the height of the highest letter for this font
     **/
    virtual int getWidgetFontHeight() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Returns for a string the estimated pixel size it would take on the widget
     **/
    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void swapOpenGLBuffers() OVERRIDE;
    virtual void redraw() OVERRIDE;
    virtual void getViewportSize(double &width, double &height) const OVERRIDE;
    virtual void getPixelScale(double & xScale, double & yScale) const OVERRIDE;
#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const OVERRIDE;
#endif
   virtual void getBackgroundColour(double &r, double &g, double &b) const OVERRIDE;
    virtual void saveOpenGLContext() OVERRIDE;
    virtual void restoreOpenGLContext() OVERRIDE;

    ///Should set to the underlying knob the gui ptr
    virtual void setKnobGuiPointer() OVERRIDE FINAL;
    virtual bool isGuiFrozenForPlayback() const OVERRIDE FINAL;
    virtual void copyAnimationToClipboard(int dimension = -1) const OVERRIDE FINAL;
    virtual void copyValuesToClipboard(int dimension = -1) const OVERRIDE FINAL;
    virtual void copyLinkToClipboard(int dimension = -1) const OVERRIDE FINAL;
    virtual CurvePtr getCurve(ViewSpec view, int dimension) const OVERRIDE FINAL;

    /**
     * @brief Check if the knob is secret by also checking the parent group visibility
     **/
    bool isSecretRecursive() const;

    KnobIPtr createDuplicateOnNode(EffectInstance* effect,
                                   const KnobPagePtr& page,
                                   const KnobGroupPtr& group,
                                   int indexInParent);

    static bool shouldSliderBeVisible(int sliderMin,
                                      int sliderMax)
    {
        return (sliderMax > sliderMin) && ( (sliderMax - sliderMin) < SLIDER_MAX_RANGE ) && (sliderMax < std::numeric_limits<int>::max()) && (sliderMin > std::numeric_limits<int>::min());
    }

    static bool shouldSliderBeVisible(double sliderMin,
                                      double sliderMax)
    {
        return (sliderMax > sliderMin) && ( (sliderMax - sliderMin) < SLIDER_MAX_RANGE ) && (sliderMax < std::numeric_limits<double>::max()) && (sliderMin > std::numeric_limits<double>::lowest());
    }

    virtual bool getAllDimensionsVisible() const OVERRIDE { return true; }

    /**
     * @brief Whether the knob is in a link group that is not an alias link and has another member on an
     * active node, linked or not: its menu then offers Unlink or Re-link.
     **/
    bool hasLinkPartners() const;

    /**
     * @brief Whether a dimension of the knob is linked to another member of a link group that is not an
     * alias link: its name then takes the link colour.
     **/
    bool isLinkedToPartners() const;

    void setWarningValue(KnobWarningEnum warn, const QString& value);

    /**
     * @brief Hides the knob's own widgets while a loop driver stands in for them, and shows them
     * again once it is removed.
     **/
    void reflectDriverState(bool driven);

public Q_SLOTS:

    void onUnlinkActionTriggered();

    void onUnlinkFromGroupsActionTriggered();

    void onRelinkToGroupsActionTriggered();

    /**
     * @brief Called when the knob's link groups change, or the node's links do: refreshes the link colour
     * of the knob's name and its tool tip.
     **/
    void onLinkStateChanged();

    void onRedrawGuiCurve(int reason, ViewSpec view, int dimension);

    void onDimensionNameChanged(int dimension);

    /**
     * @brief Called when the internal value held by the knob is changed. It calls updateGUI().
     **/
    void onInternalValueChanged(ViewSpec view, int dimension, int reason);

    void onInternalKeySet(double time, ViewSpec view, int dimension, int reason, bool added);

    void onInternalKeyRemoved(double time, ViewSpec view, int dimension, int reason);

    void onMultipleKeySet(const std::list<double>& keys, ViewSpec view, int dimension, int reason);

    void onMultipleKeyRemoved(const std::list<double>& keys, ViewSpec view, int dimension, int reason);

    void onInternalAnimationRemoved();

    void setSecret();

    void onViewerContextSecretChanged();

    void onRightClickClicked(const QPoint & pos);

    void showRightClickMenuForDimension(const QPoint & pos, int dimension);

    void setEnabledSlot();

    void hide();

    ///if index is != -1 then it will reinsert the knob at this index in the layout
    void show(int index = -1);

    void onSetKeyActionTriggered();

    void onRemoveKeyActionTriggered();

    void onShowInCurveEditorActionTriggered();

    void onRemoveAnimationActionTriggered();

    void onConstantInterpActionTriggered();

    void onLinearInterpActionTriggered();

    void onSmoothInterpActionTriggered();

    void onCatmullromInterpActionTriggered();

    void onCubicInterpActionTriggered();

    void onHorizontalInterpActionTriggered();

    void onCopyValuesActionTriggered();

    void onCopyAnimationActionTriggered();

    void onCopyLinksActionTriggered();

    void onPasteActionTriggered();

    void onResetDefaultValuesActionTriggered();

    ///Actually restores all dimensions, the parameter is disregarded.
    void resetDefault(int dimension);

    void onKnobSlavedChanged(int dimension, bool b);

    void onSetValueUsingUndoStack(const Variant & v, ViewSpec view, int dim);

    void onSetDirty(bool d);

    void onAnimationLevelChanged(ViewSpec view, int dim);

    void onAppendParamEditChanged(int reason, const Variant & v, ViewSpec view, int dim, double time, bool createNewCommand, bool setKeyFrame);

    void onFrozenChanged(bool frozen);

    void updateCurveEditorKeyframes();

    void onSetExprActionTriggered();

    void onClearExprActionTriggered();

    void onEditExprDialogFinished();

    void onExprChanged(int dimension);

    void onValueOverrideChanged(int dimension);

    void onGoToCurveNetworkActionTriggered();

    void onHelpChanged();

    void onHasModificationsChanged();

    void onLabelChanged();

    void onCreateAliasOnGroupActionTriggered();

    // Copies the knob, a variable of a node, into the project's variables.
    void onPromoteToProjectActionTriggered();

    void onDriveFromLoopActionTriggered();

    void onRemoveLoopDriverActionTriggered();

Q_SIGNALS:

    void knobUndoneChange();

    void knobRedoneChange();

    void refreshCurveEditor();

    void refreshDopeSheet();

    void expressionChanged();

    /**
     *@brief Emitted whenever a keyframe is set by the user or by the plugin.
     **/
    void keyFrameSet();

    /**
     *@brief Emitted whenever a keyframe is removed by the user or by the plugin.
     **/
    void keyFrameRemoved();

    /**
     *@brief Emitted whenever a keyframe's interpolation method is changed by the user or by the plugin.
     **/
    void keyInterpolationChanged();

    /**
     *@brief Emitted when a multi-dimensional knob's dimensions are folded to a single value (true)
     * or expanded back to one value per dimension (false).
     **/
    void dimensionsFoldedChanged(bool folded);

    ///emitted when the description label is clicked
    void labelClicked(bool);

protected:

    /**
     * @brief Called when the internal value held by the knob is changed, you must implement
     * it to update the interface to reflect the new value. You can query the new value
     * by calling knob->getValue()
     * The dimension is either -1 indicating that all dimensions should be updated or the dimension index.
     **/
    virtual void updateGUI(int dimension) = 0;
    virtual void addRightClickMenuEntries(QMenu* /*menu*/) {}

    virtual void reflectModificationsState() {}

private:

    void refreshKnobWarningIndicatorVisibility();

    void refreshDrivenLabel();

    void updateGuiInternal(int dimension);

    void copyToClipBoard(KnobClipBoardType type, int dimension) const;

    void pasteClipBoard(int targetDimension);

    virtual void _hide() = 0;
    virtual void _show() = 0;
    virtual void setEnabled() = 0;
    virtual void setReadOnly(bool readOnly, int dimension) = 0;
    virtual void setDirty(bool dirty) = 0;
    virtual void onLabelChangedInternal() {}

    virtual void refreshDimensionName(int /*dim*/) {}

    /**
     * @brief Must fill the horizontal layout with all the widgets composing the knob.
     **/
    virtual void createWidget(QHBoxLayout* layout) = 0;


    /*Called right away after updateGUI(). Depending in the animation level
       the widget for the knob could display its gui a bit differently.
     */
    virtual void reflectAnimationLevel(int /*dimension*/,
                                       AnimationLevelEnum /*level*/)
    {
    }

    virtual void reflectExpressionState(int /*dimension*/,
                                        bool /*hasExpr*/) {}

    virtual void updateToolTip() {}

    Menu* createInterpolationMenu(QMenu* menu, int dimension, bool isEnabled);

    void setInterpolationForDimensions(QAction* action, KeyframeTypeEnum interp);

    void createNetworkPortButton(QHBoxLayout* layout,
                                 QWidget* parent);

    void refreshNetworkPortButton();

    void toggleNetworkPort();

private:

    std::unique_ptr<KnobGuiPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_KNOBGUI_H
