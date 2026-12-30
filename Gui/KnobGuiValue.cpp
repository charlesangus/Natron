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

#include "KnobGuiValue.h"

#include <algorithm> // min, max
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QColorDialog>
#include <QEvent>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QPointer>
#include <QScrollArea>
#include <QStyle>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QVariant>
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QKeyEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
#include <QDebug>
#include <QFontComboBox>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EditModeKind.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Lut.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewIdx.h"

#include "Gui/Button.h"
#include "Gui/ClickableLabel.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/ComboBox.h"
#include "Gui/CurveGui.h"
#include "Gui/DockablePanel.h"
#include "Gui/FocusChain.h"
#include "Gui/GroupBoxLabel.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/GuiMacros.h"
#include "Gui/KnobUndoCommand.h"
#include "Gui/Label.h"
#include "Gui/NewLayerDialog.h"
#include "Gui/ProjectGui.h"
#include "Gui/ScaleSliderQWidget.h"
#include "Gui/SpinBox.h"
#include "Gui/SpinBoxValidator.h"
#include "Gui/TabGroup.h"

#include <ofxNatron.h>

NATRON_NAMESPACE_ENTER

namespace {
// Runs a callback whenever the watched widget is shown or hidden on its own account, which is
// all the full-width holder needs to follow it.
class ExplicitVisibilityWatcher
    : public QObject {
public:
    ExplicitVisibilityWatcher(QObject* parent,
                              const std::function<void()>& onChange)
        : QObject(parent)
        , _onChange(onChange)
    {
    }

    virtual bool eventFilter(QObject* watched,
                             QEvent* e) OVERRIDE FINAL
    {
        if ((e->type() == QEvent::ShowToParent) || (e->type() == QEvent::HideToParent)) {
            _onChange();
        }

        return QObject::eventFilter(watched, e);
    }

private:
    std::function<void()> _onChange;
};

// Tags cmd with the gesture of the widget that made the edit (0 for a typed commit), so the
// steps of one drag or scroll fold into one undo step while separate edits stay separate.
template <typename T>
KnobUndoCommand<T>*
inGesture(KnobUndoCommand<T>* cmd,
          quint64 gestureKey)
{
    cmd->setGestureKey(gestureKey);

    return cmd;
}
} // namespace

struct KnobGuiValuePrivate
{
    KnobIWPtr knob;
    KnobIntBaseWPtr intKnob;
    KnobDoubleBaseWPtr doubleKnob;
    // A folded row builds dimension 0's spinbox and label only; the others stay null until the row is
    // first unfolded (ensureDimensionWidgets()).
    std::vector<std::pair<SpinBox *, ClickableLabel *> > spinBoxes;
    // While the other dimensions are unbuilt, what their widgets would have been set to, so they start
    // exactly as if they had been there all along.
    struct PendingDimensionState {
        std::optional<double> value;
        std::optional<int> animation;
        std::optional<bool> readOnly;
        std::optional<bool> dirty;
        std::optional<bool> altered;
        std::optional<QString> toolTip;
        std::optional<bool> labelReadOnly;
        std::optional<bool> labelAltered;
    };
    bool dimensionWidgetsPending;
    std::vector<PendingDimensionState> pendingDimensions;
    // The row keeps each unbuilt dimension's empty, zero-width field container: the row's spacing
    // around it, and so the look, stays what it is with the fields built and hidden.
    std::vector<QWidget*> pendingBoxContainers;
    int dimensionLabelSlotWidth;
    QWidget *container;
    QWidget* belowRowColumn; // non-null only when createBelowRowWidget() supplied a widget; owns "container" as a child
    QPointer<QWidget> belowRowWidget;
    QPointer<QObject> belowRowWidgetWatcher; // reaches back into this struct, so it goes first
    QWidget* fullWidthRow; // the below-row widget's holder when it has a row of its own; null with no below-row widget
    bool belowRowWidgetFullWidth;
    bool knobHidden;
    ScaleSliderQWidget *slider;
    Button* rectangleFormatButton;
    Button *dimensionSwitchButton;
    // A sliderless knob's fold only offers one field for all its values; unfolded is its usual
    // look, not dimensions the user split apart.
    bool dimensionSwitchFoldsSlider;
    // A knob whose slider is disabled still gets one in its rows, where each dimension has its own.
    bool sliderOnlyInRows;
    // Set on knobs that offer rows: a row slider needs a finite range even when the knob has none.
    bool rowsFallbackRange;
    // The row's own stretch keeps the fields packed left and the trailing buttons flush right, so
    // the page adds none after it.
    bool packsOwnRow;
    // Null unless the unfolded dimensions can also be shown one per row (see setDimensionsInRows()).
    Button* dimensionRowsButton;
    bool dimensionsInRows;
    // With a rows button, each dimension's field container in the row, which gets its label and
    // spinbox back when the dimensions leave their rows.
    std::vector<QWidget*> rowBoxContainers;
    bool rectangleFormatIsWidthHeight;
    QWidget* dimensionLines;
    QGridLayout* dimensionLinesLayout;
    std::vector<ScaleSliderQWidget*> dimensionSliders; // indexed by dimension; entry 0 stays null, the row's slider drives it
    // Most rows are never unfolded, so the lines' sliders are made when the lines are first shown;
    // until then each dimension's display range waits here.
    std::vector<std::pair<double, double>> pendingDimensionSliderRanges;
    bool foldStateHeld;
    bool dimensionsFolded;
    // Matrix display only: the grid, each field's container by dimension and the header labels.
    QWidget* matrixGrid;
    std::vector<QWidget*> matrixFields;
    std::vector<Label*> matrixRowHeaders;
    std::vector<Label*> matrixColumnHeaders;

    KnobGuiValuePrivate(KnobIPtr knob)
        : knob(knob)
        , intKnob(std::dynamic_pointer_cast<KnobIntBase>(knob))
        , doubleKnob(std::dynamic_pointer_cast<KnobDoubleBase>(knob))
        , spinBoxes()
        , dimensionWidgetsPending(false)
        , pendingDimensions()
        , pendingBoxContainers()
        , dimensionLabelSlotWidth(0)
        , container(0)
        , belowRowColumn(0)
        , belowRowWidget()
        , belowRowWidgetWatcher()
        , fullWidthRow(0)
        , belowRowWidgetFullWidth(false)
        , knobHidden(false)
        , slider(0)
        , rectangleFormatButton(0)
        , dimensionSwitchButton(0)
        , dimensionSwitchFoldsSlider(false)
        , sliderOnlyInRows(false)
        , rowsFallbackRange(false)
        , packsOwnRow(false)
        , dimensionRowsButton(0)
        , dimensionsInRows(false)
        , rowBoxContainers()
        , rectangleFormatIsWidthHeight(true)
        , dimensionLines(0)
        , dimensionLinesLayout(0)
        , dimensionSliders()
        , pendingDimensionSliderRanges()
        , foldStateHeld(false)
        , dimensionsFolded(false)
        , matrixGrid(0)
        , matrixFields()
        , matrixRowHeaders()
        , matrixColumnHeaders()
    {
    }

    KnobIntBasePtr getKnobAsInt() const
    {
        return intKnob.lock();
    }

    // When shown, the row's slider drives dimension 0 alone and each line's slider its own dimension.
    bool areDimensionLinesShown() const
    {
        return dimensionLines && dimensionSwitchButton && dimensionSwitchButton->isChecked() && (!dimensionRowsButton || dimensionsInRows);
    }

    // Whether the row's slider belongs on screen in the current layout, its range aside.
    bool isRowSliderInLayout() const
    {
        if (!slider || knobHidden) {
            return false;
        }
        if (!dimensionSwitchButton) {
            return !sliderOnlyInRows && (spinBoxes.size() == 1);
        }
        if (!dimensionSwitchButton->isChecked()) {
            return !sliderOnlyInRows;
        }

        return areDimensionLinesShown();
    }

    // Null when dimension's widgets are built, or were never deferred.
    PendingDimensionState* pendingFor(std::size_t dimension)
    {
        if ((dimension >= spinBoxes.size()) || spinBoxes[dimension].first || (dimension >= pendingDimensions.size())) {
            return 0;
        }

        return &pendingDimensions[dimension];
    }

    void setBoxValue(std::size_t dimension, double value)
    {
        if (SpinBox* box = spinBoxes[dimension].first) {
            box->setValue(value);
        } else if (PendingDimensionState* pending = pendingFor(dimension)) {
            pending->value = value;
        }
    }

    void setBoxAnimation(std::size_t dimension, int animation)
    {
        if (SpinBox* box = spinBoxes[dimension].first) {
            if (animation != box->getAnimation()) {
                box->setAnimation(animation);
            }
        } else if (PendingDimensionState* pending = pendingFor(dimension)) {
            pending->animation = animation;
        }
    }

    void setBoxReadOnly(std::size_t dimension, bool readOnly)
    {
        if (SpinBox* box = spinBoxes[dimension].first) {
            box->setReadOnly_NoFocusRect(readOnly);
        } else if (PendingDimensionState* pending = pendingFor(dimension)) {
            pending->readOnly = readOnly;
        }
    }

    void refreshFullWidthRowVisibility()
    {
        if (!fullWidthRow) {
            return;
        }
        fullWidthRow->setVisible(belowRowWidgetFullWidth && !knobHidden && belowRowWidget && !belowRowWidget->isHidden());
    }

    KnobDoubleBasePtr getKnobAsDouble() const
    {
        return doubleKnob.lock();
    }

    KnobIPtr getKnob() const
    {
        return knob.lock();
    }

    double getKnobValue(int dimension) const
    {
        double value;
        KnobDoubleBasePtr k = getKnobAsDouble();
        KnobIntBasePtr i = getKnobAsInt();

        if (k) {
            value = k->getValue(dimension);
        } else if (i) {
            value = (double)i->getValue(dimension);
        } else {
            value = 0;
        }

        return value;
    }
};


/*
   FROM THE OFX SPEC:

 * kOfxParamCoordinatesNormalised is OFX > 1.2 and is used ONLY for setting defaults

   These new parameter types can set their defaults in one of two coordinate systems, the property kOfxParamPropDefaultCoordinateSystem. Specifies the coordinate system the default value is being specified in.

 * kOfxParamDoubleTypeNormalized* is OFX < 1.2 and is used ONLY for displaying the value: get/set should always return the normalized value:

   To flag to the host that a parameter as normalised, we use the kOfxParamPropDoubleType property. Parameters that are so flagged have values set and retrieved by an effect in normalized coordinates. However a host can choose to represent them to the user in whatever space it chooses.

   Both properties can be easily supported:
   - the first one is used ONLY when setting the *DEFAULT* value
   - the second is used ONLY by the GUI
 */
double
KnobGuiValue::valueAccordingToType(const bool doNormalize,
                                   const int dimension,
                                   const double value)
{
    if ( (dimension != 0) && (dimension != 1) ) {
        return value;
    }

    ValueIsNormalizedEnum state = getNormalizationPolicy(dimension);

    if (state != eValueIsNormalizedNone) {
        KnobIPtr knob = _imp->getKnob();
        if (knob) {
            SequenceTime time = knob->getCurrentTime();
            if (doNormalize) {
                return normalize(dimension, time, value);
            } else {
                return denormalize(dimension, time, value);
            }
        }
    }

    return value;
}

bool
KnobGuiValue::shouldAddStretch() const
{
    return isSliderDisabled() && !_imp->packsOwnRow;
}

bool
KnobGuiValue::fillsRowWidth() const
{
    return _imp->packsOwnRow;
}

KnobGuiValue::KnobGuiValue(KnobIPtr knob,
                           KnobGuiContainerI *container)
    : KnobGui(knob, container)
    , _imp( new KnobGuiValuePrivate(knob) )
{
    KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();

    if (handler) {
#ifdef SPINBOX_TAKE_PLUGIN_RANGE_INTO_ACCOUNT
        QObject::connect( handler.get(), SIGNAL(minMaxChanged(double,double,int)), this, SLOT(onMinMaxChanged(double,double,int)) );
#endif
        QObject::connect( handler.get(), SIGNAL(displayMinMaxChanged(double,double,int)), this, SLOT(onDisplayMinMaxChanged(double,double,int)) );
    }
}

KnobGuiValue::~KnobGuiValue()
{
    delete _imp->belowRowWidgetWatcher.data();
}

void
KnobGuiValue::removeSpecificGui()
{
    removeExtraGui();
    // The column, when there is one, owns "container" as a child, so deleting it is enough.
    if (_imp->belowRowColumn) {
        _imp->belowRowColumn->deleteLater();
    } else {
        _imp->container->deleteLater();
    }
    delete _imp->belowRowWidgetWatcher.data();
    if (_imp->fullWidthRow) {
        _imp->fullWidthRow->deleteLater();
        _imp->fullWidthRow = 0;
    }
    _imp->belowRowWidgetFullWidth = false;
    _imp->spinBoxes.clear();
    _imp->dimensionWidgetsPending = false;
    _imp->pendingDimensions.clear();
    _imp->pendingBoxContainers.clear();
    _imp->dimensionLines = 0;
    _imp->dimensionLinesLayout = 0;
    _imp->dimensionRowsButton = 0;
    _imp->rowBoxContainers.clear();
    _imp->dimensionSliders.clear();
    _imp->pendingDimensionSliderRanges.clear();
    _imp->matrixGrid = 0;
    _imp->matrixFields.clear();
    _imp->matrixRowHeaders.clear();
    _imp->matrixColumnHeaders.clear();
}

QWidget*
KnobGuiValue::getEditModeRowWidget() const
{
    return _imp->container;
}

void
KnobGuiValue::createWidget(QHBoxLayout* layout)
{
    connectKnobSignalSlots();

    _imp->container = new QWidget( layout->parentWidget() );
    _imp->container->setProperty(editModeKnobTouchTagPropertyName(), QVariant::fromValue(QPointer<KnobGui>(this)));
    QHBoxLayout* containerLayout = new QHBoxLayout(_imp->container);

    containerLayout->setContentsMargins(0, 0, 0, 0);
    containerLayout->setSpacing(3);

    if (getKnobsCountOnSameLine() > 1) {
        disableSlider();
    }

    KnobIPtr knob = _imp->getKnob();
    const int nDims = knob->getDimension();
    std::vector<double> increments, displayMins, displayMaxs, mins, maxs;
    std::vector<int> decimals;
    KnobDoubleBasePtr doubleKnob = _imp->getKnobAsDouble();
    KnobIntBasePtr intKnob = _imp->getKnobAsInt();
    if (doubleKnob) {
        displayMins = doubleKnob->getDisplayMinimums();
        displayMaxs = doubleKnob->getDisplayMaximums();
        mins = doubleKnob->getMinimums();
        maxs = doubleKnob->getMaximums();
    } else {
        const std::vector<int>& intDmins = intKnob->getDisplayMinimums();
        const std::vector<int>& intDMaxs = intKnob->getDisplayMaximums();
        const std::vector<int>& intMins = intKnob->getMinimums();
        const std::vector<int>& intMaxs = intKnob->getMaximums();
        assert( intDMaxs.size() == intDmins.size() && intDmins.size() == intMins.size() && intMins.size() == intMaxs.size() );
        displayMins.resize( intDmins.size() );
        displayMaxs.resize( intDmins.size() );
        mins.resize( intDmins.size() );
        maxs.resize( intDmins.size() );

        for (std::size_t i = 0; i < intMins.size(); ++i) {
            displayMins[i] = intDmins[i];
            displayMaxs[i] = intDMaxs[i];
            mins[i] = intMins[i];
            maxs[i] = intMaxs[i];
        }
    }

    getIncrements(&increments);
    getDecimals(&decimals);

    std::vector<std::string> dimensionLabels(nDims);
    bool isRectangleParam = isRectangleType();
    // This is a rectangle parameter
    if (isRectangleParam) {
        dimensionLabels[0] = "x";
        dimensionLabels[1] = "y";
        dimensionLabels[2] = "w";
        dimensionLabels[3] = "h";
    } else {
        for (int i = 0; i < nDims; ++i) {
            dimensionLabels[i] = knob->getDimensionName(i);
        }
    }

    KnobDoublePtr matrixKnob = std::dynamic_pointer_cast<KnobDouble>(knob);
    if (matrixKnob && !matrixKnob->isMatrixDisplay()) {
        matrixKnob.reset();
    }

    int nItemsPerRow = nDims;
    if (matrixKnob) {
        nItemsPerRow = matrixKnob->getMatrixColumns();
    } else {
        if (std::floor(nDims / 3. + 0.5) == nDims / 3.) {
            nItemsPerRow = 3;
        }
        if (std::floor(nDims / 4. + 0.5) == nDims / 4.) {
            nItemsPerRow = 4;
        }
    }

    int nbRows = nDims / nItemsPerRow;
    assert(nbRows >= 1);
    // A matrix's first grid row and column hold its headers.
    const int gridOffset = matrixKnob ? 1 : 0;
    QWidget* allSpinBoxesContainer = 0;
    QGridLayout* spinBoxesGrid = 0;
    if ((nbRows == 1) && !matrixKnob) {
        allSpinBoxesContainer = _imp->container;
    } else {
        allSpinBoxesContainer = new QWidget(_imp->container);
        spinBoxesGrid = new QGridLayout(allSpinBoxesContainer);
        spinBoxesGrid->setContentsMargins(0, 0, 0, 0);
        spinBoxesGrid->setVerticalSpacing( TO_DPIY(1) );
        spinBoxesGrid->setHorizontalSpacing( TO_DPIX(1) );
    }
    if (matrixKnob) {
        allSpinBoxesContainer->setObjectName(QString::fromUtf8("KnobMatrixGrid"));
        _imp->matrixGrid = allSpinBoxesContainer;
        const std::vector<std::string>& rowLabels = matrixKnob->getMatrixRowLabels();
        const std::vector<std::string>& columnLabels = matrixKnob->getMatrixColumnLabels();
        for (std::size_t c = 0; c < columnLabels.size(); ++c) {
            Label* header = new Label(QString::fromUtf8(columnLabels[c].c_str()), allSpinBoxesContainer);
            header->setAlignment(Qt::AlignCenter);
            spinBoxesGrid->addWidget(header, 0, (int)c + gridOffset);
            _imp->matrixColumnHeaders.push_back(header);
        }
        for (std::size_t r = 0; r < rowLabels.size(); ++r) {
            Label* header = new Label(QString::fromUtf8(rowLabels[r].c_str()), allSpinBoxesContainer);
            header->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            spinBoxesGrid->addWidget(header, (int)r + gridOffset, 0);
            _imp->matrixRowHeaders.push_back(header);
        }
    }

    _imp->spinBoxes.resize(nDims);

    // Dimension 0's display range, as the row's slider shows it.
    double dispmin = 0., dispmax = 0., dispminGui = 0., dispmaxGui = 0.;
    const bool hasSlider = !isSliderDisabled() && !isRectangleParam;
    const bool aloneOnLine = (getKnobsCountOnSameLine() <= 1);
    KnobColorPtr colorKnob = std::dynamic_pointer_cast<KnobColor>(knob);
    // Every 2 or 3 dimension float knob and every multi-channel colour can show one row per
    // dimension, each with its own slider, whether or not it shows a slider while folded.
    const bool floatRows = aloneOnLine && !isViewerUIKnob() && !isRectangleParam && !matrixKnob && !spinBoxesGrid && ((colorKnob && !colorKnob->isSimplified() && (nDims > 1)) || (std::dynamic_pointer_cast<KnobDouble>(knob) && (nDims >= 2) && (nDims <= 3)));
    _imp->rowsFallbackRange = floatRows;
    if (hasSlider || floatRows) {
        dispmin = displayMins[0];
        dispmax = displayMaxs[0];
        getSliderRange(0, dispmin, dispmax, &dispminGui, &dispmaxGui);
    }
    const bool sliderVisible = hasSlider && shouldSliderBeVisible(dispminGui, dispmaxGui);
    // Folding would break a matrix's grid, and the values of a sliderless 4+ dimension knob, such
    // as a trapezoid's corners, are not meant to share one field.
    const bool hasDimensionSwitch = (nDims > 1) && !isRectangleParam && !matrixKnob && (sliderVisible || (!spinBoxesGrid && (nDims < 4)));
    _imp->dimensionSwitchFoldsSlider = hasDimensionSwitch && sliderVisible;

    // Rows that share a line with other knobs have no single field column to grow,
    // so they never get a below-row widget.
    QWidget* belowRowWidget = aloneOnLine ? createBelowRowWidget(layout->parentWidget()) : 0;
    // Rows of dimensions need a slider to give each row, and a single field column to stack in.
    const bool hasRowsSwitch = hasDimensionSwitch && !spinBoxesGrid && (floatRows ? shouldSliderBeVisible(dispminGui, dispmaxGui) : sliderVisible);
    _imp->sliderOnlyInRows = hasRowsSwitch && !hasSlider;

    if (belowRowWidget || hasRowsSwitch) {
        _imp->belowRowColumn = new QWidget(layout->parentWidget());
        QVBoxLayout* columnLayout = new QVBoxLayout(_imp->belowRowColumn);
        columnLayout->setContentsMargins(0, 0, 0, 0);
        columnLayout->setSpacing(0);
        columnLayout->addWidget(_imp->container);
        layout->addWidget(_imp->belowRowColumn);
    }
    if (belowRowWidget) {
        belowRowWidget->setParent(_imp->belowRowColumn);
        belowRowWidget->hide();
        qobject_cast<QVBoxLayout*>(_imp->belowRowColumn->layout())->addWidget(belowRowWidget);
        _imp->belowRowWidget = belowRowWidget;

        // The page re-parents the holder into its grid; until the widget moves in it stays empty
        // and hidden, so its row takes no space.
        _imp->fullWidthRow = new QWidget(layout->parentWidget());
        QVBoxLayout* holderLayout = new QVBoxLayout(_imp->fullWidthRow);
        holderLayout->setContentsMargins(0, 0, 0, 0);
        holderLayout->setSpacing(0);
        _imp->fullWidthRow->hide();

        KnobGuiValuePrivate* imp = _imp.get();
        _imp->belowRowWidgetWatcher = new ExplicitVisibilityWatcher(belowRowWidget, [imp]() {
            imp->refreshFullWidthRowVisibility();
        });
        belowRowWidget->installEventFilter(_imp->belowRowWidgetWatcher.data());
    } else if (!_imp->belowRowColumn) {
        layout->addWidget(_imp->container);
    }

    if (!isSliderDisabled() || _imp->belowRowColumn) {
        // A row with a below-row widget must be able to grow when that widget is shown,
        // so its fixed height only applies to rows that cannot have one.
        if (_imp->belowRowColumn) {
            layout->parentWidget()->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        } else {
            layout->parentWidget()->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        }
    }

    bool unfolded = true;
    if (hasDimensionSwitch) {
        bool showSlider = true;
        double firstDimensionValue = 0.;
        SequenceTime time = 0;
        if (knob->getHolder() && knob->getHolder()->getApp()) {
            time = knob->getHolder()->getApp()->getTimeLine()->currentFrame();
        }
        for (int i = 0; i < nDims; ++i) {
            double v = _imp->getKnobValue(i);
            if (getNormalizationPolicy(i) != eValueIsNormalizedNone) {
                v = denormalize(i, time, v);
            }
            if (i == 0) {
                firstDimensionValue = v;
            } else if (v != firstDimensionValue) {
                showSlider = false;
                break;
            }
        }
        if (knob->hasDimensionsFoldState()) {
            // A fold state set by hand or by a loaded project is kept, unless the dimensions
            // have come to differ since, which a folded knob would hide.
            unfolded = knob->getDimensionsUnfoldedInGui() || !areAllDimensionsEqual();
        } else {
            unfolded = !showSlider || !isAutoFoldDimensionsEnabled() || !areAllDimensionCurvesEqual();
        }
    }

    // A folded row shows only dimension 0's field, and most rows are never unfolded, so the other
    // fields are built on first unfold. Grid and matrix rows have no fold, and a rectangle row has
    // no switch.
    _imp->dimensionsInRows = hasRowsSwitch && unfolded && knob->getDimensionsInRowsInGui();

    const bool deferDimensions = hasDimensionSwitch && !unfolded && !spinBoxesGrid && !matrixKnob;
    _imp->dimensionWidgetsPending = deferDimensions;
    _imp->pendingDimensions.assign(deferDimensions ? nDims : 0, KnobGuiValuePrivate::PendingDimensionState());
    _imp->pendingBoxContainers.assign(deferDimensions ? nDims : 0, (QWidget*)0);

    int dimensionLabelSlotWidth = 0;
    if (wantsFixedDimensionLabelSlot() || hasRowsSwitch) {
        QFontMetrics fm(QApplication::font());
        for (int i = 0; i < nDims; ++i) {
            dimensionLabelSlotWidth = std::max(dimensionLabelSlotWidth, fm.horizontalAdvance(QString::fromUtf8(dimensionLabels[i].c_str())));
        }
    }
    _imp->dimensionLabelSlotWidth = dimensionLabelSlotWidth;

    std::vector<QWidget*> boxContainers(nDims, (QWidget*)0);
    int rowIndex = 0;
    int columnIndex = 0;
    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        QWidget *boxContainer = new QWidget(allSpinBoxesContainer);
        boxContainers[i] = boxContainer;
        boxContainer->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

        QHBoxLayout *boxContainerLayout = 0;
        boxContainerLayout = new QHBoxLayout(boxContainer);
        boxContainerLayout->setContentsMargins(0, 0, 0, 0);
        boxContainerLayout->setSpacing(3);

        if (deferDimensions && (i > 0)) {
            if (!spinBoxesGrid) {
                containerLayout->addWidget(boxContainer);
            }
            _imp->pendingBoxContainers[i] = boxContainer;
            _imp->spinBoxes[i] = std::make_pair((SpinBox*)0, (ClickableLabel*)0);
            ++columnIndex;
            continue;
        }

        ClickableLabel *subDesc = 0;
        if ((nDims != 1) && (nbRows == 1) && !matrixKnob) {
            subDesc = new ClickableLabel(QString::fromUtf8( dimensionLabels[i].c_str() ), boxContainer);
            if ((i == 0) && wantsFixedDimensionLabelSlot()) {
                subDesc->setFixedWidth(dimensionLabelSlotWidth);
            }
            boxContainerLayout->addWidget(subDesc);
        }

        SpinBox* box = createDimensionSpinBox((int)i, boxContainer, increments, decimals);
        boxContainerLayout->addWidget(box);
        if (!spinBoxesGrid) {
            containerLayout->addWidget(boxContainer);
        } else {
            spinBoxesGrid->addWidget(boxContainer, rowIndex + gridOffset, columnIndex + gridOffset);
        }
        _imp->spinBoxes[i] = std::make_pair(box, subDesc);
        if (matrixKnob) {
            _imp->matrixFields.push_back(boxContainer);
        }

        ++columnIndex;
        if (columnIndex >= nItemsPerRow) {
            columnIndex = 0;
            ++rowIndex;
        }
    }

    if (hasRowsSwitch) {
        _imp->rowBoxContainers = boxContainers;
    }
    if (spinBoxesGrid) {
        containerLayout->addWidget(allSpinBoxesContainer);
    }
    if (matrixKnob) {
        applyMatrixVisibleExtent();
    }

    if (hasSlider || _imp->sliderOnlyInRows) {
        double value0 = _imp->getKnobValue(0);
        ScaleSliderQWidget::DataTypeEnum sliderType;
        if (doubleKnob) {
            sliderType = ScaleSliderQWidget::eDataTypeDouble;
        } else {
            sliderType = ScaleSliderQWidget::eDataTypeInt;
        }

        _imp->slider = new ScaleSliderQWidget(dispminGui, dispmaxGui, value0, knob->getEvaluateOnChange(),
                                              sliderType, getGui(), eScaleTypeLinear, allSpinBoxesContainer);

        _imp->slider->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        if ( hasToolTip() ) {
            _imp->slider->setToolTip( toolTip() );
        }
        QObject::connect( _imp->slider, SIGNAL(resetToDefaultRequested()), this, SLOT(onResetToDefaultRequested()) );
        QObject::connect( _imp->slider, SIGNAL(positionChanged(double)), this, SLOT(onSliderValueChanged(double)) );
        QObject::connect( _imp->slider, SIGNAL(editingFinished(bool)), this, SLOT(onSliderEditingFinished(bool)) );
        if (spinBoxesGrid) {
            spinBoxesGrid->addWidget(_imp->slider, rowIndex, columnIndex);
            // Lets the slider's column claim extra width over a trailing stretch item added
            // by addExtraWidgets(), instead of splitting it with that item.
            spinBoxesGrid->setColumnStretch(columnIndex, 1);
            containerLayout->setStretchFactor(allSpinBoxesContainer, 1);
        } else {
            containerLayout->addWidget(_imp->slider, 1);
        }

        // onDisplayMinMaxChanged takes original (maybe normalized) values
        onDisplayMinMaxChanged(dispmin, dispmax);
    }

    QSize medSize( TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_SIZE) );
    QSize medIconSize( TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_ICON_SIZE) );

    if (isRectangleParam) {
        _imp->rectangleFormatButton = new Button(QIcon(), QString::fromUtf8("wh"), _imp->container);
        _imp->rectangleFormatButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Switch between width/height and right/top notation"), NATRON_NAMESPACE::WhiteSpaceNormal) );
        _imp->rectangleFormatButton->setFixedSize(medSize);
        _imp->rectangleFormatButton->setIconSize(medIconSize);
        _imp->rectangleFormatButton->setFocusPolicy(Qt::NoFocus);
        _imp->rectangleFormatButton->setCheckable(true);
        _imp->rectangleFormatButton->setChecked(_imp->rectangleFormatIsWidthHeight);
        _imp->rectangleFormatButton->setDown(_imp->rectangleFormatIsWidthHeight);
        QObject::connect( _imp->rectangleFormatButton, SIGNAL(clicked(bool)), this, SLOT(onRectangleFormatButtonClicked()) );
        containerLayout->addWidget(_imp->rectangleFormatButton);
    }

    // The fields pack left and the trailing buttons sit at the row's right end, whatever shows
    // in between: a shown slider's stretch factor outweighs this one's.
    const bool rowStretch = hasDimensionSwitch || (aloneOnLine && !spinBoxesGrid);
    if (rowStretch) {
        containerLayout->addStretch(0);
    }
    _imp->packsOwnRow = rowStretch && aloneOnLine;

    if (hasDimensionSwitch) {
        _imp->dimensionSwitchButton = new Button(QIcon(), QString::number(nDims), _imp->container);
        _imp->dimensionSwitchButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Switch between a single value for all dimensions and multiple values."), NATRON_NAMESPACE::WhiteSpaceNormal) );
        _imp->dimensionSwitchButton->setFixedSize(medSize);
        _imp->dimensionSwitchButton->setIconSize(medIconSize);
        _imp->dimensionSwitchButton->setFocusPolicy(Qt::NoFocus);
        _imp->dimensionSwitchButton->setCheckable(true);

        if (hasRowsSwitch) {
            QIcon rowsIcon;
            appPTR->getIcon(NATRON_PIXMAP_GROUPBOX_UNFOLDED, NATRON_MEDIUM_BUTTON_ICON_SIZE, &rowsIcon);
            _imp->dimensionRowsButton = new Button(rowsIcon, QString(), _imp->container);
            _imp->dimensionRowsButton->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Show each dimension on a row of its own, with its own slider."), NATRON_NAMESPACE::WhiteSpaceNormal));
            _imp->dimensionRowsButton->setFixedSize(medSize);
            _imp->dimensionRowsButton->setIconSize(medIconSize);
            _imp->dimensionRowsButton->setFocusPolicy(Qt::NoFocus);
            _imp->dimensionRowsButton->setCheckable(true);
            createDimensionLines(containerLayout->spacing(), displayMins, displayMaxs, mins, maxs);
            QObject::connect(_imp->dimensionRowsButton, SIGNAL(clicked(bool)), this, SLOT(onDimensionRowsClicked(bool)));
        }

        knob->setDimensionsUnfoldedInGui(unfolded);
        if (unfolded) {
            knob->setDimensionsInRowsInGui(_imp->dimensionsInRows);
            if (_imp->dimensionLines) {
                expandAllDimensions();
            } else {
                if (_imp->slider) {
                    _imp->slider->hide();
                }
                _imp->dimensionSwitchButton->setChecked(true);
            }
        } else {
            foldAllDimensions();
        }

        QObject::connect( _imp->dimensionSwitchButton, SIGNAL(clicked(bool)), this, SLOT(onDimensionSwitchClicked(bool)) );
        KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();
        if (handler) {
            QObject::connect(handler.get(), SIGNAL(dimensionsFoldStateRestored()), this, SLOT(onDimensionsFoldStateRestored()));
        }
    } else {
        if (_imp->slider) {
            _imp->slider->hide();
        }
    }

    addExtraWidgets(containerLayout);

    // Last in the row, so the switch sits at the same place on every knob that has one.
    if (_imp->dimensionRowsButton) {
        containerLayout->addWidget(_imp->dimensionRowsButton);
    }
    if (_imp->dimensionSwitchButton) {
        containerLayout->addWidget(_imp->dimensionSwitchButton);
    }

    if (_imp->dimensionLines) {
        setDimensionLinesRightInset(containerLayout);
    }
} // createWidget

void
KnobGuiValue::createDimensionLines(int horizontalSpacing,
                                   const std::vector<double>& displayMins,
                                   const std::vector<double>& displayMaxs,
                                   const std::vector<double>& mins,
                                   const std::vector<double>& maxs)
{
    QVBoxLayout* columnLayout = qobject_cast<QVBoxLayout*>(_imp->belowRowColumn->layout());
    if (!columnLayout) {
        return;
    }

    const int nDims = (int)_imp->spinBoxes.size();

    _imp->dimensionLines = new QWidget(_imp->belowRowColumn);
    _imp->dimensionLinesLayout = new QGridLayout(_imp->dimensionLines);
    _imp->dimensionLinesLayout->setContentsMargins(0, 0, 0, 0);
    // Matches the row's own spacing so each line's spinbox and slider start at the same x as
    // spinbox 0 and the row's slider.
    _imp->dimensionLinesLayout->setHorizontalSpacing(horizontalSpacing);
    _imp->dimensionLinesLayout->setVerticalSpacing(TO_DPIY(1));
    _imp->dimensionLinesLayout->setColumnStretch(2, 1);
    _imp->dimensionSliders.assign(nDims, (ScaleSliderQWidget*)0);
    _imp->pendingDimensionSliderRanges.assign(nDims, std::make_pair(0., 0.));

    for (int i = 1; i < nDims; ++i) {
        double dispmin = displayMins[i];
        double dispmax = displayMaxs[i];
        if (dispmin == std::numeric_limits<double>::lowest()) {
            dispmin = mins[i];
        }
        if (dispmax == std::numeric_limits<double>::max()) {
            dispmax = maxs[i];
        }

        _imp->pendingDimensionSliderRanges[i] = std::make_pair(dispmin, dispmax);
    }

    _imp->dimensionLines->hide();
    // After the row and before the subclass's below-row widget.
    columnLayout->insertWidget(1, _imp->dimensionLines);
} // KnobGuiValue::createDimensionLines

SpinBox*
KnobGuiValue::createDimensionSpinBox(int dimension,
                                     QWidget* parent,
                                     const std::vector<double>& increments,
                                     const std::vector<int>& decimals)
{
    KnobGuiPtr thisShared = shared_from_this();
    const SpinBox::SpinBoxTypeEnum type = _imp->getKnobAsDouble() ? SpinBox::eSpinBoxTypeDouble : SpinBox::eSpinBoxTypeInt;
    SpinBox* box = new KnobSpinBox(parent, type, thisShared, dimension);
    NumericKnobValidator* validator = new NumericKnobValidator(box, thisShared);
    box->setValidator(validator);
    QObject::connect(box, SIGNAL(valueChanged(double)), this, SLOT(onSpinBoxValueChanged()));

    // Set the copy/link actions in the right click menu of the SpinBox
    enableRightClickMenu(box, dimension);

#ifdef SPINBOX_TAKE_PLUGIN_RANGE_INTO_ACCOUNT
    double mini, maxi;
    if (KnobDoubleBasePtr doubleKnob = _imp->getKnobAsDouble()) {
        mini = doubleKnob->getMinimums()[dimension];
        maxi = doubleKnob->getMaximums()[dimension];
    } else {
        mini = _imp->getKnobAsInt()->getMinimums()[dimension];
        maxi = _imp->getKnobAsInt()->getMaximums()[dimension];
    }
    box->setMaximum(valueAccordingToType(false, dimension, maxi));
    box->setMinimum(valueAccordingToType(false, dimension, mini));
#endif

    if (type == SpinBox::eSpinBoxTypeDouble) {
        // Set the number of digits after the decimal point
        if (dimension < (int)decimals.size()) {
            box->decimals(decimals[dimension]);
        }
    }

    if (dimension < (int)increments.size()) {
        box->setIncrement(valueAccordingToType(false, dimension, increments[dimension]));
    }

    return box;
}

void
KnobGuiValue::ensureDimensionWidgets()
{
    if (!_imp->dimensionWidgetsPending) {
        return;
    }
    _imp->dimensionWidgetsPending = false;

    KnobIPtr knob = _imp->getKnob();
    SpinBox* box0 = _imp->spinBoxes.empty() ? 0 : _imp->spinBoxes[0].first;
    if (!knob || !box0) {
        return;
    }

    std::vector<double> increments;
    std::vector<int> decimals;
    getIncrements(&increments);
    getDecimals(&decimals);

    // Qt appends new widgets to the end of the window's focus chain; Tab must still go from
    // field 0 to field 1, as it does when every field is built with the row.
    QWidget* focusScope = _imp->belowRowColumn ? _imp->belowRowColumn : _imp->container;
    QPointer<QWidget> focusMark = FocusChain::end(box0);
    const bool box0EndsRow = (getFocusChainAnchor() == box0);

    for (std::size_t i = 1; i < _imp->spinBoxes.size(); ++i) {
        if (_imp->spinBoxes[i].first) {
            continue;
        }
        const QString name = QString::fromUtf8(knob->getDimensionName((int)i).c_str());
        QWidget* boxContainer = (i < _imp->pendingBoxContainers.size()) ? _imp->pendingBoxContainers[i] : 0;
        QHBoxLayout* boxContainerLayout = boxContainer ? qobject_cast<QHBoxLayout*>(boxContainer->layout()) : 0;
        if (!boxContainerLayout) {
            continue;
        }
        ClickableLabel* label = new ClickableLabel(name, boxContainer);
        boxContainerLayout->addWidget(label);
        SpinBox* box = createDimensionSpinBox((int)i, boxContainer, increments, decimals);
        boxContainerLayout->addWidget(box);
        // Built hidden, as a folded row's fields are; the unfold that asked for them shows them.
        label->hide();
        box->hide();
        _imp->spinBoxes[i] = std::make_pair(box, label);

        const KnobGuiValuePrivate::PendingDimensionState& pending = _imp->pendingDimensions[i];
        if (pending.value) {
            box->setValue(*pending.value);
        }
        if (pending.animation) {
            box->setAnimation(*pending.animation);
        }
        if (pending.readOnly) {
            box->setReadOnly_NoFocusRect(*pending.readOnly);
        }
        if (pending.dirty) {
            box->setDirty(*pending.dirty);
        }
        if (pending.altered) {
            box->setAltered(*pending.altered);
        }
        if (pending.toolTip) {
            box->setToolTip(*pending.toolTip);
        }
        if (pending.labelReadOnly) {
            label->setReadOnly(*pending.labelReadOnly);
        }
        if (pending.labelAltered) {
            label->setAltered(*pending.labelAltered);
        }
    }
    _imp->pendingDimensions.clear();
    _imp->pendingBoxContainers.clear();

    QWidget* last = FocusChain::placeAfter(box0, focusMark.data(), focusScope);
    if (last && box0EndsRow) {
        setLastFocusable(last);
    }
} // KnobGuiValue::ensureDimensionWidgets

void
KnobGuiValue::ensureDimensionSliders()
{
    if (!_imp->dimensionLines || _imp->pendingDimensionSliderRanges.empty()) {
        return;
    }
    std::vector<std::pair<double, double>> ranges;
    ranges.swap(_imp->pendingDimensionSliderRanges);

    KnobIPtr knob = _imp->getKnob();
    const int nDims = (int)_imp->dimensionSliders.size();
    const ScaleSliderQWidget::DataTypeEnum sliderType = _imp->getKnobAsDouble() ? ScaleSliderQWidget::eDataTypeDouble : ScaleSliderQWidget::eDataTypeInt;
    const bool hasModif = knob->hasModifications();

    for (int i = 1; i < nDims && i < (int)ranges.size(); ++i) {
        ScaleSliderQWidget* slider = new ScaleSliderQWidget(0., 1., _imp->getKnobValue(i), knob->getEvaluateOnChange(),
                                                            sliderType, getGui(), eScaleTypeLinear, _imp->dimensionLines);
        slider->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        if (hasToolTip()) {
            slider->setToolTip(toolTip());
        }
        QObject::connect(slider, &ScaleSliderQWidget::positionChanged, this, [this, i](double v) {
            onDimensionSliderValueChanged(i, v);
        });
        QObject::connect(slider, &ScaleSliderQWidget::editingFinished, this, [this, i](bool hasMovedOnce) {
            onDimensionSliderEditingFinished(i, hasMovedOnce);
        });
        QObject::connect(slider, &ScaleSliderQWidget::resetToDefaultRequested, this, [this, i]() {
            onDimensionSliderResetRequested(i);
        });
        _imp->dimensionLinesLayout->addWidget(slider, i - 1, 2);
        _imp->dimensionSliders[i] = slider;

        onDisplayMinMaxChanged(ranges[i].first, ranges[i].second, i);
        slider->seekScalePosition(valueAccordingToType(false, i, _imp->getKnobValue(i)));
        // Every path that locks a dimension's spinbox locks its slider too, and an expression
        // locks the slider alone.
        slider->setReadOnly(_imp->spinBoxes[i].first->isReadOnly() || !knob->getExpression(i).empty());
        slider->setAltered(!hasModif);
    }
} // KnobGuiValue::ensureDimensionSliders

void
KnobGuiValue::setDimensionLinesRightInset(QHBoxLayout* containerLayout)
{
    const int sliderIndex = containerLayout->indexOf(_imp->slider);
    if ((sliderIndex < 0) || !_imp->dimensionLinesLayout) {
        return;
    }

    // Everything right of the row's slider has a fixed width, so insetting the lines by the
    // same amount ends every channel slider at the row slider's right edge. QBoxLayout puts
    // its spacing only between widget items; spacer items contribute just their own width.
    int inset = 0;
    for (int i = sliderIndex + 1; i < containerLayout->count(); ++i) {
        QLayoutItem* item = containerLayout->itemAt(i);
        if (!item) {
            continue;
        }
        if (item->widget()) {
            inset += containerLayout->spacing();
        }
        inset += item->sizeHint().width();
    }
    _imp->dimensionLinesLayout->setContentsMargins(0, 0, inset, 0);
}

ScaleSliderQWidget*
KnobGuiValue::getDimensionSlider(int dimension) const
{
    if (!_imp->dimensionLines || (dimension < 0) || (dimension >= (int)_imp->dimensionSliders.size())) {
        return 0;
    }
    if (dimension == 0) {
        return _imp->slider;
    }

    return _imp->dimensionSliders[dimension];
}

QWidget*
KnobGuiValue::getDimensionLinesWidget() const
{
    return _imp->dimensionLines;
}

QVBoxLayout*
KnobGuiValue::getBelowRowColumnLayout() const
{
    return _imp->belowRowColumn ? qobject_cast<QVBoxLayout*>(_imp->belowRowColumn->layout()) : 0;
}

QWidget*
KnobGuiValue::getFullWidthRowWidget() const
{
    return _imp->fullWidthRow;
}

bool
KnobGuiValue::isBelowRowWidgetFullWidth() const
{
    return _imp->belowRowWidgetFullWidth;
}

void
KnobGuiValue::setBelowRowWidgetFullWidth(bool fullWidth)
{
    QWidget* widget = _imp->belowRowWidget.data();
    QVBoxLayout* columnLayout = getBelowRowColumnLayout();
    QVBoxLayout* holderLayout = _imp->fullWidthRow ? qobject_cast<QVBoxLayout*>(_imp->fullWidthRow->layout()) : 0;

    if (!widget || !columnLayout || !holderLayout || (fullWidth == _imp->belowRowWidgetFullWidth)) {
        return;
    }

    QVBoxLayout* from = fullWidth ? columnLayout : holderLayout;
    QVBoxLayout* to = fullWidth ? holderLayout : columnLayout;

    // setParent() hides a widget; its own shown state is what the caller left it in.
    const bool wasHidden = widget->isHidden();

    _imp->belowRowWidgetFullWidth = fullWidth;
    from->removeWidget(widget);
    widget->setParent(to->parentWidget());
    to->addWidget(widget);
    widget->setVisible(!wasHidden);
    _imp->refreshFullWidthRowVisibility();
}

void
KnobGuiValue::setFoldStateHeld(bool held)
{
    _imp->foldStateHeld = held;
}

void
KnobGuiValue::onDimensionsFoldStateRestored()
{
    KnobIPtr knob = _imp->getKnob();
    if (!knob) {
        return;
    }
    setDimensionsFolded(!knob->getDimensionsUnfoldedInGui() && areAllDimensionsEqual());
}

bool
KnobGuiValue::areAllDimensionsEqual() const
{
    KnobIPtr knob = _imp->getKnob();
    const int nDims = (int)_imp->spinBoxes.size();
    if (!knob || (nDims < 2)) {
        return true;
    }

    const double ref = _imp->getKnobValue(0);
    const std::string refExpression = knob->getExpression(0);
    for (int i = 1; i < nDims; ++i) {
        if ((_imp->getKnobValue(i) != ref) || (knob->getExpression(i) != refExpression)) {
            return false;
        }
    }

    return areAllDimensionCurvesEqual();
}

bool
KnobGuiValue::areAllDimensionCurvesEqual() const
{
    KnobIPtr knob = _imp->getKnob();
    if (!knob || (knob->getDimension() < 2)) {
        return true;
    }

    CurvePtr refCurve = knob->getCurve(ViewIdx(0), 0, true);
    const KeyFrameSet refKeys = refCurve ? refCurve->getKeyFrames_mt_safe() : KeyFrameSet();
    for (int i = 1; i < knob->getDimension(); ++i) {
        CurvePtr curve = knob->getCurve(ViewIdx(0), i, true);
        const KeyFrameSet keys = curve ? curve->getKeyFrames_mt_safe() : KeyFrameSet();
        if (keys != refKeys) {
            return false;
        }
    }

    return true;
}

void
KnobGuiValue::setDimensionsFolded(bool folded)
{
    if (!_imp->dimensionSwitchButton) {
        return;
    }
    KnobIPtr knob = _imp->getKnob();
    if (knob) {
        knob->setDimensionsUnfoldedInGui(!folded);
    }
    _imp->dimensionsInRows = !folded && _imp->dimensionRowsButton && knob && knob->getDimensionsInRowsInGui();
    if (folded) {
        foldAllDimensions();
    } else {
        expandAllDimensions();
    }
}

void
KnobGuiValue::setDimensionsInRows(bool inRows)
{
    if (!_imp->dimensionSwitchButton || !_imp->dimensionRowsButton) {
        return;
    }
    KnobIPtr knob = _imp->getKnob();
    if (knob) {
        knob->setDimensionsInRowsInGui(inRows);
    }
    _imp->dimensionsInRows = inRows;
    if (!inRows && !_imp->dimensionSwitchButton->isChecked()) {
        foldAllDimensions();
    } else {
        expandAllDimensions();
    }
}

void
KnobGuiValue::placeDimensionWidgetsInRows(bool inRows)
{
    if (!_imp->dimensionRowsButton || !_imp->dimensionLinesLayout) {
        return;
    }
    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        SpinBox* box = _imp->spinBoxes[i].first;
        ClickableLabel* label = _imp->spinBoxes[i].second;
        if (label) {
            // In rows the labels share one width, so every field starts at the same x.
            if (inRows || ((i == 0) && wantsFixedDimensionLabelSlot())) {
                label->setFixedWidth(_imp->dimensionLabelSlotWidth);
            } else {
                label->setMinimumWidth(0);
                label->setMaximumWidth(QWIDGETSIZE_MAX);
            }
        }
        if (i == 0) {
            continue;
        }
        QWidget* boxContainer = (i < _imp->rowBoxContainers.size()) ? _imp->rowBoxContainers[i] : 0;
        QHBoxLayout* boxLayout = boxContainer ? qobject_cast<QHBoxLayout*>(boxContainer->layout()) : 0;
        if (!box || !label || !boxLayout) {
            continue;
        }
        const bool inLines = (box->parentWidget() == _imp->dimensionLines);
        if (inLines == inRows) {
            continue;
        }
        if (inRows) {
            boxLayout->removeWidget(label);
            boxLayout->removeWidget(box);
            _imp->dimensionLinesLayout->addWidget(label, (int)i - 1, 0);
            _imp->dimensionLinesLayout->addWidget(box, (int)i - 1, 1);
        } else {
            _imp->dimensionLinesLayout->removeWidget(label);
            _imp->dimensionLinesLayout->removeWidget(box);
            boxLayout->addWidget(label);
            boxLayout->addWidget(box);
        }
        boxContainer->setVisible(!inRows);
    }
}

namespace {

class FoldStateHoldGuard {
public:
    explicit FoldStateHoldGuard(bool& held)
        : _held(held)
        , _wasHeld(held)
    {
        _held = true;
    }

    ~FoldStateHoldGuard()
    {
        _held = _wasHeld;
    }

private:
    FoldStateHoldGuard(const FoldStateHoldGuard&) = delete;
    FoldStateHoldGuard& operator=(const FoldStateHoldGuard&) = delete;

    bool& _held;
    const bool _wasHeld;
};

} // namespace

void
KnobGuiValue::copyDimensionZeroValueToOthers()
{
    KnobIPtr knob = _imp->getKnob();
    KnobDoubleBasePtr doubleKnob = _imp->getKnobAsDouble();
    KnobIntBasePtr intKnob = _imp->getKnobAsInt();
    if (!knob || _imp->spinBoxes.empty()) {
        return;
    }
    const int nDims = knob->getDimension();
    if (nDims <= 1) {
        return;
    }
    SequenceTime time = knob->getCurrentTime();
    double firstDimensionValue = _imp->spinBoxes[0].first->value();
    if (getNormalizationPolicy(0) != eValueIsNormalizedNone) {
        firstDimensionValue = denormalize(0, time, firstDimensionValue);
    }
    // Each dimension's value change refreshes the GUI at once, while the dimensions after it still
    // differ, which would otherwise record the knob as unfolded.
    FoldStateHoldGuard holdFoldState(_imp->foldStateHeld);
    knob->beginChanges();
    for (int i = 1; i < nDims; ++i) {
        double v = firstDimensionValue;
        if (getNormalizationPolicy(i) != eValueIsNormalizedNone) {
            v = normalize(i, time, v);
        }
        if (doubleKnob) {
            doubleKnob->setValue(v, ViewSpec::all(), i);
        } else {
            assert(intKnob);
            intKnob->setValue(v, ViewSpec::all(), i);
        }
    }
    knob->endChanges();
}

void
KnobGuiValue::seekDimensionSlidersToSpinBoxes()
{
    for (std::size_t i = 1; i < _imp->dimensionSliders.size(); ++i) {
        if (_imp->dimensionSliders[i] && _imp->spinBoxes[i].first) {
            _imp->dimensionSliders[i]->seekScalePosition(_imp->spinBoxes[i].first->value());
        }
    }
}

void
KnobGuiValue::onDimensionSliderValueChanged(int dimension,
                                            double d)
{
    if (appPTR->getCurrentSettings()->getRenderOnEditingFinishedOnly()) {
        return;
    }
    dimensionSliderEditingEnd(dimension, d);
}

void
KnobGuiValue::onDimensionSliderEditingFinished(int dimension,
                                               bool hasMovedOnce)
{
    ScaleSliderQWidget* slider = getDimensionSlider(dimension);
    if (!slider) {
        return;
    }
    SettingsPtr settings = appPTR->getCurrentSettings();
    if (settings->getRenderOnEditingFinishedOnly()) {
        dimensionSliderEditingEnd(dimension, slider->getPosition());
    } else if (settings->isAutoProxyEnabled() && hasMovedOnce && getGui()) {
        getGui()->renderAllViewers(true);
    }
}

void
KnobGuiValue::onDimensionSliderResetRequested(int dimension)
{
    std::list<KnobIPtr> knobsList;

    knobsList.push_back(_imp->knob.lock());
    pushUndoCommand(new RestoreDefaultsCommand(false, knobsList, dimension));
}

void
KnobGuiValue::dimensionSliderEditingEnd(int dimension,
                                        double d)
{
    ScaleSliderQWidget* slider = getDimensionSlider(dimension);
    if (!slider || (dimension >= (int)_imp->spinBoxes.size())) {
        return;
    }

    KnobDoubleBasePtr doubleKnob = _imp->getKnobAsDouble();
    KnobIntBasePtr intKnob = _imp->getKnobAsInt();

    if (doubleKnob) {
        int digits = std::max(0, (int)-std::floor(std::log10(slider->increment())));
        QString str;
        str.setNum(d, 'f', digits);
        d = str.toDouble();
    }
    _imp->setBoxValue(dimension, d);
    d = valueAccordingToType(true, dimension, d);
    const quint64 gestureKey = slider->getGestureKey();
    if (doubleKnob) {
        pushUndoCommand(inGesture(new KnobUndoCommand<double>(shared_from_this(), doubleKnob->getValue(dimension), d, dimension, false), gestureKey));
    } else {
        assert(intKnob);
        pushUndoCommand(inGesture(new KnobUndoCommand<int>(shared_from_this(), intKnob->getValue(dimension), (int)d, dimension, false), gestureKey));
    }

    std::vector<double> values(_imp->spinBoxes.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        values[i] = ((int)i == dimension) ? d : _imp->getKnobValue(i);
    }
    updateExtraGui(values);
}

void
KnobGuiValue::onResetToDefaultRequested()
{
    KnobIPtr knob = _imp->knob.lock();
    std::list<KnobIPtr> knobsList;

    knobsList.push_back(knob);
    const bool rowSliderDrivesDimensionZero = _imp->areDimensionLinesShown();
    pushUndoCommand(new RestoreDefaultsCommand(false, knobsList, rowSliderDrivesDimensionZero ? 0 : -1));
}

void
KnobGuiValue::getSpinBox(int dim,
                         SpinBox** spinbox,
                         Label** label) const
{
    assert( dim >= 0 && dim < (int)_imp->spinBoxes.size() );
    if (spinbox) {
        *spinbox = _imp->spinBoxes[dim].first;
    }
    if (label) {
        *label = _imp->spinBoxes[dim].second;
    }
}

bool
KnobGuiValue::getAllDimensionsVisible() const
{
    return !_imp->dimensionSwitchButton || _imp->dimensionSwitchButton->isChecked();
}

bool
KnobGuiValue::areDimensionsBroken() const
{
    return _imp->dimensionSwitchFoldsSlider && _imp->dimensionSwitchButton && _imp->dimensionSwitchButton->isChecked();
}

int
KnobGuiValue::getDimensionForSpinBox(const SpinBox* spinbox) const
{
    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        if (_imp->spinBoxes[i].first == spinbox) {
            return (int)i;
        }
    }

    return -1;
}

void
KnobGuiValue::onRectangleFormatButtonClicked()
{
    if (!_imp->rectangleFormatButton) {
        return;
    }
    _imp->rectangleFormatIsWidthHeight = !_imp->rectangleFormatIsWidthHeight;
    _imp->rectangleFormatButton->setDown(_imp->rectangleFormatIsWidthHeight);
    if (_imp->rectangleFormatIsWidthHeight) {
        if (_imp->spinBoxes[2].second) {
            _imp->spinBoxes[2].second->setText( QString::fromUtf8("w") );
        }
        if (_imp->spinBoxes[3].second) {
            _imp->spinBoxes[3].second->setText( QString::fromUtf8("h") );
        }
    } else {
        if (_imp->spinBoxes[2].second) {
            _imp->spinBoxes[2].second->setText( QString::fromUtf8("r") );
        }
        if (_imp->spinBoxes[3].second) {
            _imp->spinBoxes[3].second->setText( QString::fromUtf8("t") );
        }
    }
    updateGUI(2);
    updateGUI(3);
}

namespace {

class DimensionsFoldCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(DimensionsFoldCommand)

public:
    DimensionsFoldCommand(const KnobGuiPtr& knobGui,
                          bool fold)
        : QUndoCommand()
        , _knob(knobGui->getKnob())
        , _fold(fold)
        , _wasInRows(false)
        , _knobBeforeFold()
    {
        KnobIPtr knob = knobGui->getKnob();
        _wasInRows = knob && knob->getDimensionsInRowsInGui();
        // Folding writes dimension 0's value into the others, which undo has to put back.
        if (_fold && knob) {
            _knobBeforeFold = MultipleKnobEditsUndoCommand::createCopyForKnob(knob);
        }
        const QString label = knob ? QString::fromUtf8(knob->getLabel().c_str()) : QString();
        setText(_fold ? tr("Fold %1").arg(label) : tr("Expand %1").arg(label));
    }

    virtual ~DimensionsFoldCommand() OVERRIDE
    {
    }

    virtual void undo() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        if (!knob) {
            setObsolete(true);

            return;
        }
        if (_knobBeforeFold) {
            knob->cloneAndUpdateGui(_knobBeforeFold.get());
        }
        KnobGuiValue* isValue = dynamic_cast<KnobGuiValue*>(KnobGui::getLiveGui(knob).get());
        if (isValue && _fold && _wasInRows) {
            isValue->setDimensionsInRows(true);
        } else if (isValue) {
            isValue->setDimensionsFolded(!_fold);
        } else {
            knob->restoreDimensionsUnfoldedInGui(_fold, _fold && _wasInRows);
        }
    }

    virtual void redo() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        if (!knob) {
            setObsolete(true);

            return;
        }
        // The knob's current GUI may be a rebuild of the one the command was made in.
        KnobGuiValue* isValue = dynamic_cast<KnobGuiValue*>(KnobGui::getLiveGui(knob).get());
        if (isValue) {
            if (_fold) {
                isValue->copyDimensionZeroValueToOthers();
            }
            isValue->setDimensionsFolded(_fold);

            return;
        }
        // Without a GUI the raw value is copied: the per-dimension normalization the spin
        // boxes apply only exists in the GUI.
        if (_fold) {
            copyDimensionZeroRawValue(knob);
        }
        knob->restoreDimensionsUnfoldedInGui(!_fold, false);
    }

private:
    static void copyDimensionZeroRawValue(const KnobIPtr& knob)
    {
        KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knob.get());
        KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knob.get());
        if (!isDouble && !isInt) {
            return;
        }
        knob->beginChanges();
        for (int i = 1; i < knob->getDimension(); ++i) {
            if (isDouble) {
                isDouble->setValue(isDouble->getValue(0), ViewSpec::all(), i);
            } else {
                isInt->setValue(isInt->getValue(0), ViewSpec::all(), i);
            }
        }
        knob->endChanges();
    }

    UndoKnobRef _knob;
    bool _fold;
    bool _wasInRows;
    KnobIPtr _knobBeforeFold;
};

class DimensionsRowsCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(DimensionsRowsCommand)

public:
    DimensionsRowsCommand(const KnobGuiPtr& knobGui,
                          bool inRows)
        : QUndoCommand()
        , _knob(knobGui->getKnob())
        , _inRows(inRows)
        , _wasUnfolded(false)
        , _wasInRows(false)
    {
        KnobIPtr knob = knobGui->getKnob();
        if (knob) {
            _wasUnfolded = knob->getDimensionsUnfoldedInGui();
            _wasInRows = knob->getDimensionsInRowsInGui();
        }
        const QString label = knob ? QString::fromUtf8(knob->getLabel().c_str()) : QString();
        setText(_inRows ? tr("Show %1 in Rows").arg(label) : tr("Show %1 on One Row").arg(label));
    }

    virtual ~DimensionsRowsCommand() OVERRIDE
    {
    }

    virtual void undo() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        if (!knob) {
            setObsolete(true);

            return;
        }
        KnobGuiValue* isValue = dynamic_cast<KnobGuiValue*>(KnobGui::getLiveGui(knob).get());
        if (!isValue) {
            knob->restoreDimensionsUnfoldedInGui(_wasUnfolded, _wasInRows);
        } else if (_wasUnfolded) {
            isValue->setDimensionsInRows(_wasInRows);
        } else {
            isValue->setDimensionsFolded(true);
        }
    }

    virtual void redo() OVERRIDE FINAL
    {
        KnobIPtr knob = _knob.lock();
        if (!knob) {
            setObsolete(true);

            return;
        }
        KnobGuiValue* isValue = dynamic_cast<KnobGuiValue*>(KnobGui::getLiveGui(knob).get());
        if (isValue) {
            isValue->setDimensionsInRows(_inRows);
        } else {
            knob->restoreDimensionsUnfoldedInGui(_inRows || _wasUnfolded, _inRows);
        }
    }

private:
    UndoKnobRef _knob;
    bool _inRows;
    bool _wasUnfolded;
    bool _wasInRows;
};

} // namespace

void
KnobGuiValue::onDimensionSwitchClicked(bool clicked)
{
    if (!_imp->dimensionSwitchButton) {
        if (_imp->slider) {
            _imp->slider->hide();
        }

        return;
    }
    pushUndoCommand(new DimensionsFoldCommand(shared_from_this(), !clicked));
}

void
KnobGuiValue::onDimensionRowsClicked(bool clicked)
{
    if (!_imp->dimensionRowsButton) {
        return;
    }
    pushUndoCommand(new DimensionsRowsCommand(shared_from_this(), clicked));
}

void
KnobGuiValue::expandAllDimensions()
{
    if (!_imp->dimensionSwitchButton) {
        return;
    }

    ensureDimensionWidgets();
    placeDimensionWidgetsInRows(_imp->dimensionsInRows);
    _imp->dimensionSwitchButton->setChecked(true);
    _imp->dimensionSwitchButton->setDown(true);
    if (_imp->dimensionRowsButton) {
        _imp->dimensionRowsButton->setChecked(_imp->dimensionsInRows);
        _imp->dimensionRowsButton->setDown(_imp->dimensionsInRows);
    }
    const bool linesShown = _imp->areDimensionLinesShown();
    if (_imp->slider) {
        _imp->slider->setVisible(_imp->isRowSliderInLayout() && shouldSliderBeVisible(_imp->slider->minimum(), _imp->slider->maximum()));
    }
    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        if ((i > 0) && _imp->spinBoxes[i].first) {
            _imp->spinBoxes[i].first->show();
        }
        setDimensionLabelVisible(i, true);
    }
    if (linesShown) {
        ensureDimensionSliders();
        seekDimensionSlidersToSpinBoxes();
        _imp->dimensionLines->show();
    } else if (_imp->dimensionLines) {
        _imp->dimensionLines->hide();
    }
    onDimensionsExpanded();
    if (_imp->dimensionsFolded) {
        _imp->dimensionsFolded = false;
        Q_EMIT dimensionsFoldedChanged(false);
    }
}

void
KnobGuiValue::foldAllDimensions()
{
    if (!_imp->dimensionSwitchButton) {
        return;
    }

    _imp->dimensionsInRows = false;
    placeDimensionWidgetsInRows(false);
    _imp->dimensionSwitchButton->setChecked(false);
    _imp->dimensionSwitchButton->setDown(false);
    if (_imp->dimensionRowsButton) {
        _imp->dimensionRowsButton->setChecked(false);
        _imp->dimensionRowsButton->setDown(false);
    }
    if (_imp->slider) {
        _imp->slider->setVisible(_imp->isRowSliderInLayout() && shouldSliderBeVisible(_imp->slider->minimum(), _imp->slider->maximum()));
    }
    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        if ((i > 0) && _imp->spinBoxes[i].first) {
            _imp->spinBoxes[i].first->hide();
        }
        setDimensionLabelVisible(i, false);
    }
    if (_imp->dimensionLines) {
        _imp->dimensionLines->hide();
    }
    onDimensionsFolded();
    if (!_imp->dimensionsFolded) {
        _imp->dimensionsFolded = true;
        Q_EMIT dimensionsFoldedChanged(true);
    }
}

void
KnobGuiValue::setDimensionLabelVisible(std::size_t index,
                                       bool visible)
{
    if (index >= _imp->spinBoxes.size()) {
        return;
    }
    ClickableLabel* label = _imp->spinBoxes[index].second;
    if (!label) {
        return;
    }
    if ((index == 0) && wantsFixedDimensionLabelSlot()) {
        // The slot has a fixed width, so blanking its text rather than hiding it keeps
        // spinbox 0 and the slider at the same x whether the knob is folded or not.
        if (visible) {
            KnobIPtr knob = _imp->getKnob();
            label->setText(QString::fromUtf8(knob->getDimensionName((int)index).c_str()));
        } else {
            label->setText(QString());
        }
        label->show();
    } else {
        label->setVisible(visible);
    }
}

void
KnobGuiValue::onMinMaxChanged(const double mini,
                              const double maxi,
                              const int index)
{
#ifdef SPINBOX_TAKE_PLUGIN_RANGE_INTO_ACCOUNT
    assert( _imp->spinBoxes.size() > std::size_t(index) );
    if (_imp->spinBoxes[index].first) {
        _imp->spinBoxes[index].first->setMinimum(valueAccordingToType(false, index, mini));
        _imp->spinBoxes[index].first->setMaximum(valueAccordingToType(false, index, maxi));
    }
#else
    (void)mini;
    (void)maxi;
    (void)index;
#endif
}

namespace {

/**
 * @brief The slider range a knob without a usable display range shows in its rows, picked from
 * what its value stands for. Typing any value still works; only the slider is bounded.
 **/
void
fallbackSliderRange(const KnobIPtr& knob,
                    bool spatial,
                    double* sliderMin,
                    double* sliderMax)
{
    double width = 0.;
    KnobHolder* holder = knob ? knob->getHolder() : 0;
    if (spatial && holder && holder->getApp() && holder->getApp()->getProject()) {
        Format f;
        holder->getApp()->getProject()->getProjectDefaultFormat(&f);
        width = f.width();
    }
    const bool inPixels = spatial && (width > 0.);
    KnobDoublePtr doubleKnob = std::dynamic_pointer_cast<KnobDouble>(knob);
    ValueRoleEnum role = doubleKnob ? doubleKnob->getValueRole() : eValueRoleNone;
    if (doubleKnob && (role == eValueRoleNone)) {
        role = valueRoleFromName(knob->getName(), knob->getLabel());
    }

    switch (role) {
    case eValueRoleTranslate:
        *sliderMin = inPixels ? -width : -10.;
        *sliderMax = inPixels ? width : 10.;
        break;
    case eValueRoleRotate:
        *sliderMin = -180.;
        *sliderMax = 180.;
        break;
    case eValueRoleScale:
        *sliderMin = 0.;
        *sliderMax = 4.;
        break;
    case eValueRoleSize:
        *sliderMin = 0.;
        *sliderMax = inPixels ? width : 10.;
        break;
    case eValueRoleSkew:
        *sliderMin = -1.;
        *sliderMax = 1.;
        break;
    case eValueRoleNone:
    default:
        *sliderMin = inPixels ? -width : 0.;
        *sliderMax = inPixels ? width : 1.;
        break;
    }
}

} // anonymous namespace

void
KnobGuiValue::getSliderRange(int dimension,
                             double mini,
                             double maxi,
                             double* sliderMin,
                             double* sliderMax)
{
    double hardMin, hardMax;
    if (KnobDoubleBasePtr doubleKnob = _imp->getKnobAsDouble()) {
        hardMin = doubleKnob->getMinimum(dimension);
        hardMax = doubleKnob->getMaximum(dimension);
    } else {
        KnobIntBasePtr intKnob = _imp->getKnobAsInt();
        assert(intKnob);
        hardMin = intKnob->getMinimum(dimension);
        hardMax = intKnob->getMaximum(dimension);
    }
    if (mini == std::numeric_limits<double>::lowest()) {
        mini = hardMin;
    }
    if (maxi == std::numeric_limits<double>::max()) {
        maxi = hardMax;
    }
    hardMin = valueAccordingToType(false, dimension, hardMin);
    hardMax = valueAccordingToType(false, dimension, hardMax);
    *sliderMin = valueAccordingToType(false, dimension, mini);
    *sliderMax = valueAccordingToType(false, dimension, maxi);
    if ((*sliderMax - *sliderMin) >= SLIDER_MAX_RANGE) {
        // Use min max for slider if dispmin/dispmax was not set
        if ((hardMax - hardMin) < SLIDER_MAX_RANGE) {
            *sliderMin = hardMin;
            *sliderMax = hardMax;
        }
    }

    const bool spatial = isSpatialType();
    double width = 0.;
    if (spatial) {
        KnobHolder* holder = getKnob()->getHolder();
        if (holder && holder->getApp() && holder->getApp()->getProject()) {
            Format f;
            holder->getApp()->getProject()->getProjectDefaultFormat(&f);
            width = f.width();
        }
    }
    if (*sliderMin < -SLIDER_MAX_RANGE) {
        *sliderMin = spatial ? -width : -SLIDER_MAX_RANGE;
    }
    if (*sliderMax > SLIDER_MAX_RANGE) {
        *sliderMax = spatial ? width : SLIDER_MAX_RANGE;
    }

    if (!_imp->rowsFallbackRange || shouldSliderBeVisible(*sliderMin, *sliderMax)) {
        return;
    }
    double lo, hi;
    fallbackSliderRange(getKnob(), spatial, &lo, &hi);
    const double span = hi - lo;
    // Kept inside the value's own bounds, which may be finite on one side only.
    lo = std::max(lo, hardMin);
    hi = std::min(hi, hardMax);
    if (hi <= lo) {
        if (hardMin > -SLIDER_MAX_RANGE) {
            lo = hardMin;
            hi = hardMin + span;
        } else {
            hi = hardMax;
            lo = hardMax - span;
        }
    }
    *sliderMin = lo;
    *sliderMax = hi;
} // KnobGuiValue::getSliderRange

void
KnobGuiValue::onDisplayMinMaxChanged(const double mini,
                                     const double maxi,
                                     int index)
{
    if ((index > 0) && (index < (int)_imp->pendingDimensionSliderRanges.size())) {
        _imp->pendingDimensionSliderRanges[index] = std::make_pair(mini, maxi);

        return;
    }
    ScaleSliderQWidget* targetSlider = _imp->slider;
    if ((index > 0) && (index < (int)_imp->dimensionSliders.size()) && _imp->dimensionSliders[index]) {
        targetSlider = _imp->dimensionSliders[index];
    }
    if (targetSlider) {
        double sliderMin, sliderMax;
        getSliderRange(index, mini, maxi, &sliderMin, &sliderMax);
        if (targetSlider == _imp->slider) {
            _imp->slider->setVisible(_imp->isRowSliderInLayout() && shouldSliderBeVisible(sliderMin, sliderMax));
        }
        if (sliderMax > sliderMin) {
            targetSlider->setMinimumAndMaximum(sliderMin, sliderMax);
        }
    }
} // KnobGuiValue::onDisplayMinMaxChanged

void
KnobGuiValue::onIncrementChanged(const double incr,
                                 const int index)
{
    assert(_imp->spinBoxes.size() > (std::size_t)index);
    // An unbuilt field reads the knob's increment when it is built.
    if (_imp->spinBoxes[index].first) {
        _imp->spinBoxes[index].first->setIncrement(valueAccordingToType(false, index, incr));
    }
}

void
KnobGuiValue::onDecimalsChanged(const int deci,
                                const int index)
{
    assert(_imp->spinBoxes.size() > (std::size_t)index);
    if (_imp->spinBoxes[index].first) {
        _imp->spinBoxes[index].first->decimals(deci);
    }
}

void
KnobGuiValue::updateGUI(const int dimension)
{
    KnobIPtr knob = _imp->getKnob();
    const int knobDim = (int)_imp->spinBoxes.size();

    if ( (knobDim < 1) || (dimension >= knobDim) ) {
        return;
    }
    assert(1 <= knobDim);
    assert( dimension == -1 || (dimension >= 0 && dimension < knobDim) );
    std::vector<double> values(knobDim);
    double refValue = 0.;
    std::vector<std::string> expressions(knobDim);
    std::string refExpresion;
    SequenceTime time = 0;
    if ( knob->getHolder() && knob->getHolder()->getApp() ) {
        time = knob->getCurrentTime();
    }

    for (int i = 0; i < knobDim; ++i) {
        double v = _imp->getKnobValue(i);
        if (getNormalizationPolicy(i) != eValueIsNormalizedNone) {
            v = denormalize(i, time, v);
        }

        // For rectangle in top/right mode, convert values
        if ( (knobDim == 4) && !_imp->rectangleFormatIsWidthHeight ) {
            if (i == 2) {
                v = values[0] + v;
            } else if (i == 3) {
                v = values[1] + v;
            }
        }
        values[i] = v;
        expressions[i] = knob->getExpression(i);
    }

    if (dimension == -1) {
        refValue = values[0];
        refExpresion = expressions[0];
    } else {
        refValue = values[dimension];
        refExpresion = expressions[dimension];
    }
    bool allValuesNotEqual = false;
    for (int i = 0; i < knobDim; ++i) {
        if ( (values[i] != refValue) || (expressions[i] != refExpresion) ) {
            allValuesNotEqual = true;
        }
    }
    if (!_imp->foldStateHeld && _imp->dimensionSwitchButton) {
        if (allValuesNotEqual) {
            knob->setDimensionsUnfoldedInGui(true);
        }
        if (knob->getDimensionsUnfoldedInGui() && !_imp->dimensionSwitchButton->isChecked()) {
            expandAllDimensions();
        }
    }

    if (dimension != -1) {
        switch (dimension) {
        case 0:
            assert(knobDim >= 1);
            if (_imp->slider) {
                _imp->slider->seekScalePosition(values[0]);
            }
            _imp->setBoxValue(dimension, values[dimension]);
            if ( _imp->dimensionSwitchButton && !_imp->dimensionSwitchButton->isChecked() ) {
                for (int i = 1; i < knobDim; ++i) {
                    _imp->setBoxValue(i, values[dimension]);
                }
            }
            break;
        default:
            _imp->setBoxValue(dimension, values[dimension]);
            if ((dimension < (int)_imp->dimensionSliders.size()) && _imp->dimensionSliders[dimension]) {
                _imp->dimensionSliders[dimension]->seekScalePosition(values[dimension]);
            }
            break;
        }
    } else {
        if (_imp->slider) {
            _imp->slider->seekScalePosition(values[0]);
        }
        if ( _imp->dimensionSwitchButton && !_imp->dimensionSwitchButton->isChecked() ) {
            for (int i = 0; i < knobDim; ++i) {
                _imp->setBoxValue(i, values[0]);
            }
        } else {
            for (int i = 0; i < knobDim; ++i) {
                _imp->setBoxValue(i, values[i]);
            }
        }
        for (int i = 1; i < (int)_imp->dimensionSliders.size(); ++i) {
            if (_imp->dimensionSliders[i]) {
                _imp->dimensionSliders[i]->seekScalePosition(values[i]);
            }
        }
    }

    updateExtraGui(values);
} // KnobGuiValue::updateGUI

void
KnobGuiValue::reflectAnimationLevel(int dimension,
                                    AnimationLevelEnum level)
{
    int value;

    switch (level) {
    case eAnimationLevelNone:
        value = 0;
        break;
    case eAnimationLevelInterpolatedValue:
        value = 1;
        break;
    case eAnimationLevelOnKeyframe:
        value = 2;
        break;
    default:
        value = 0;
        break;
    }
    if (isDimensionDriven(_imp->getKnob(), dimension)) {
        value = 4;
    }
    _imp->setBoxAnimation(dimension, value);
}

void
KnobGuiValue::onSliderValueChanged(const double d)
{
    assert( _imp->knob.lock()->isEnabled(0) );
    bool penUpOnly = appPTR->getCurrentSettings()->getRenderOnEditingFinishedOnly();

    if (penUpOnly) {
        return;
    }
    sliderEditingEnd(d);
}

void
KnobGuiValue::onSliderEditingFinished(bool hasMovedOnce)
{
    assert( _imp->knob.lock()->isEnabled(0) );
    SettingsPtr settings = appPTR->getCurrentSettings();
    bool onEditingFinishedOnly = settings->getRenderOnEditingFinishedOnly();
    bool autoProxyEnabled = settings->isAutoProxyEnabled();
    if (onEditingFinishedOnly) {
        double v = _imp->slider->getPosition();
        sliderEditingEnd(v);
    } else if (autoProxyEnabled && hasMovedOnce && getGui()) {
        getGui()->renderAllViewers(true);
    }
}

void
KnobGuiValue::sliderEditingEnd(double d)
{
    if (_imp->areDimensionLinesShown()) {
        dimensionSliderEditingEnd(0, d);

        return;
    }

    KnobDoubleBasePtr doubleKnob = _imp->getKnobAsDouble();
    KnobIntBasePtr intKnob = _imp->getKnobAsInt();

    if (doubleKnob) {
        int digits = std::max( 0, (int)-std::floor( std::log10( _imp->slider->increment() ) ) );
        QString str;
        str.setNum(d, 'f', digits);
        d = str.toDouble();
    }
    std::vector<double> newValuesVec;
    const quint64 gestureKey = _imp->slider ? _imp->slider->getGestureKey() : 0;
    if (_imp->dimensionSwitchButton) {
        // The folded slider stands for every dimension, but one driven by an expression or a
        // link keeps its driver's value. Driven trailing dimensions are left out of the undo
        // command altogether, so it never writes them; one between two free ones is rewritten
        // with the value it already shows.
        KnobIPtr knob = _imp->getKnob();
        std::vector<bool> driven(_imp->spinBoxes.size(), false);
        int written = 1;

        for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
            driven[i] = knob && (!knob->getExpression((int)i).empty() || knob->isSlave((int)i) || isDimensionLockedByDriver(knob, (int)i));
            if (!driven[i]) {
                _imp->setBoxValue(i, d);
                written = (int)i + 1;
            }
        }
        d = valueAccordingToType(true, 0, d);

        if (doubleKnob) {
            std::list<double> oldValues, newValues;
            for (int i = 0; i < written; ++i) {
                const double old = doubleKnob->getValue(i);

                oldValues.push_back(old);
                newValues.push_back(driven[i] ? old : d);
                newValuesVec.push_back(driven[i] ? old : d);
            }
            pushUndoCommand(new KnobUndoCommand<double>(shared_from_this(), oldValues, newValues, false, gestureKey));
        } else {
            assert(intKnob);
            std::list<int> oldValues, newValues;
            for (int i = 0; i < written; ++i) {
                const int old = intKnob->getValue(i);

                oldValues.push_back(old);
                newValues.push_back(driven[i] ? old : (int)d);
                newValuesVec.push_back(driven[i] ? old : d);
            }
            pushUndoCommand(new KnobUndoCommand<int>(shared_from_this(), oldValues, newValues, false, gestureKey));
        }
        for (int i = written; i < (int)_imp->spinBoxes.size(); ++i) {
            newValuesVec.push_back(doubleKnob ? doubleKnob->getValue(i) : (double)intKnob->getValue(i));
        }
    } else {
        _imp->spinBoxes[0].first->setValue(d);
        d = valueAccordingToType(true, 0, d);
        if (doubleKnob) {
            pushUndoCommand(inGesture(new KnobUndoCommand<double>(shared_from_this(), doubleKnob->getValue(0), d, 0, false), gestureKey));
        } else {
            assert(intKnob);
            pushUndoCommand(inGesture(new KnobUndoCommand<int>(shared_from_this(), intKnob->getValue(0), (int)d, 0, false), gestureKey));
        }
        newValuesVec.push_back(d);
    }
    updateExtraGui(newValuesVec);
}

void
KnobGuiValue::onSpinBoxValueChanged()
{
    SpinBox* changedBox = qobject_cast<SpinBox*>( sender() );
    KnobDoubleBasePtr doubleKnob = _imp->getKnobAsDouble();
    KnobIntBasePtr intKnob = _imp->getKnobAsInt();
    int spinBoxDim = -1;
    std::vector<double> oldValue( _imp->spinBoxes.size() );
    std::vector<double> newValue( _imp->spinBoxes.size() );

    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        // An unbuilt field belongs to a folded row, which takes dimension 0's value below.
        newValue[i] = _imp->spinBoxes[i].first ? valueAccordingToType(true, i, _imp->spinBoxes[i].first->value()) : 0.;
        if ( (_imp->spinBoxes.size() == 4) && !_imp->rectangleFormatIsWidthHeight ) {
            if (i == 2) {
                newValue[i] = _imp->spinBoxes[0].first->value();
            } else if (i == 3) {
                newValue[i] = _imp->spinBoxes[1].first->value();
            }
        }
        oldValue[i] = _imp->getKnobValue(i);
        if ( (_imp->spinBoxes[i].first == changedBox) && changedBox ) {
            spinBoxDim = i;
        }
    }

    if ( _imp->dimensionSwitchButton && !_imp->dimensionSwitchButton->isChecked() ) {
        // use the value of the first dimension only, and set all spinboxes
        for (std::size_t i = 1; i < _imp->spinBoxes.size(); ++i) {
            if (_imp->spinBoxes[i].first != changedBox) {
                _imp->setBoxValue(i, newValue[0]);
            }
        }

        for (std::size_t i = 1; i < _imp->spinBoxes.size(); ++i) {
            newValue[i] = newValue[0];
        }
        spinBoxDim = -1;
    }

    const quint64 gestureKey = changedBox ? changedBox->getGestureKey() : 0;
    if (spinBoxDim != -1) {
        if (doubleKnob) {
            pushUndoCommand(inGesture(new KnobUndoCommand<double>(shared_from_this(), oldValue[spinBoxDim], newValue[spinBoxDim], spinBoxDim, false), gestureKey));
        } else {
            pushUndoCommand(inGesture(new KnobUndoCommand<int>(shared_from_this(), (int)oldValue[spinBoxDim], (int)newValue[spinBoxDim], spinBoxDim, false), gestureKey));
        }
    } else {
        if (doubleKnob) {
            std::list<double> oldValues, newValues;
            for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
                newValues.push_back(newValue[i]);
                oldValues.push_back(oldValue[i]);
            }
            pushUndoCommand(new KnobUndoCommand<double>(shared_from_this(), oldValues, newValues, false, gestureKey));
        } else {
            std::list<int> oldValues, newValues;
            for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
                newValues.push_back( (int)newValue[i] );
                oldValues.push_back( (int)oldValue[i] );
            }
            pushUndoCommand(new KnobUndoCommand<int>(shared_from_this(), oldValues, newValues, false, gestureKey));
        }
    }

    updateExtraGui(newValue);

    if (_imp->slider) {
        _imp->slider->seekScalePosition(newValue[0]);
    }
    seekDimensionSlidersToSpinBoxes();
} // KnobGuiValue::onSpinBoxValueChanged

void
KnobGuiValue::_hide()
{
    _imp->knobHidden = true;
    _imp->refreshFullWidthRowVisibility();
    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        if (!_imp->spinBoxes[i].first) {
            continue;
        }
        _imp->spinBoxes[i].first->hide();
        if (_imp->spinBoxes[i].second) {
            _imp->spinBoxes[i].second->hide();
        }
    }
    if (_imp->slider) {
        _imp->slider->hide();
    }
    if (_imp->dimensionSwitchButton) {
        _imp->dimensionSwitchButton->hide();
    }
    if (_imp->dimensionRowsButton) {
        _imp->dimensionRowsButton->hide();
    }
    if (_imp->rectangleFormatButton) {
        _imp->rectangleFormatButton->hide();
    }
    if (_imp->dimensionLines) {
        _imp->dimensionLines->hide();
    }
    if (_imp->matrixGrid) {
        _imp->matrixGrid->hide();
    }
}

void
KnobGuiValue::_show()
{
    _imp->knobHidden = false;
    _imp->refreshFullWidthRowVisibility();
    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        if (!_imp->spinBoxes[i].first) {
            continue;
        }
        if ( !_imp->dimensionSwitchButton || ( (i > 0) && _imp->dimensionSwitchButton->isChecked() ) || (i == 0) ) {
            KnobGui::showWidget(_imp->spinBoxes[i].first);
        }
        if ( !_imp->dimensionSwitchButton || _imp->dimensionSwitchButton->isChecked() ) {
            if (_imp->spinBoxes[i].second) {
                KnobGui::showWidget(_imp->spinBoxes[i].second);
            }
        } else if ((i == 0) && wantsFixedDimensionLabelSlot()) {
            setDimensionLabelVisible(0, false);
        }
    }
    if (_imp->isRowSliderInLayout()) {
        double sliderMax = _imp->slider->maximum();
        double sliderMin = _imp->slider->minimum();
        if ( (sliderMax > sliderMin) && ( (sliderMax - sliderMin) < SLIDER_MAX_RANGE ) && (sliderMax < std::numeric_limits<int>::max()) && (sliderMin > std::numeric_limits<int>::min()) ) {
            KnobGui::showWidget(_imp->slider);
        }
    }
    if (_imp->dimensionSwitchButton) {
        KnobGui::showWidget(_imp->dimensionSwitchButton);
    }
    if (_imp->dimensionRowsButton) {
        KnobGui::showWidget(_imp->dimensionRowsButton);
    }
    if (_imp->rectangleFormatButton) {
        KnobGui::showWidget(_imp->rectangleFormatButton);
    }
    if (_imp->matrixGrid) {
        KnobGui::showWidget(_imp->matrixGrid);
    }
    if (_imp->areDimensionLinesShown()) {
        KnobGui::showWidget(_imp->dimensionLines);
    }
}

void
KnobGuiValue::applyMatrixVisibleExtent()
{
    KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(_imp->getKnob());
    if (!_imp->matrixGrid || !knob || !knob->isMatrixDisplay()) {
        return;
    }
    const int columns = knob->getMatrixColumns();
    const int visibleRows = knob->getMatrixVisibleRows();
    const int visibleColumns = knob->getMatrixVisibleColumns();
    for (std::size_t i = 0; i < _imp->matrixFields.size(); ++i) {
        const int row = (int)i / columns;
        const int column = (int)i % columns;
        _imp->matrixFields[i]->setVisible((row < visibleRows) && (column < visibleColumns));
    }
    for (std::size_t r = 0; r < _imp->matrixRowHeaders.size(); ++r) {
        _imp->matrixRowHeaders[r]->setVisible((int)r < visibleRows);
    }
    for (std::size_t c = 0; c < _imp->matrixColumnHeaders.size(); ++c) {
        _imp->matrixColumnHeaders[c]->setVisible((int)c < visibleColumns);
    }
}

void
KnobGuiValue::onMatrixVisibleExtentChanged()
{
    applyMatrixVisibleExtent();
}

bool
KnobGuiValue::wantsTopAlignedLabel() const
{
    KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(_imp->getKnob());
    if (knob && knob->isMatrixDisplay()) {
        return true;
    }

    return KnobGui::wantsTopAlignedLabel();
}

void
KnobGuiValue::setEnabled()
{
    KnobIPtr knob = _imp->getKnob();
    bool enabled0 = knob->isEnabled(0) && !knob->isSlave(0) && knob->getExpression(0).empty() && !isDimensionLockedByDriver(knob, 0);

    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        bool b = knob->isEnabled(i) && !knob->isSlave(i) && !isDimensionLockedByDriver(knob, (int)i);
        if (KnobGuiValuePrivate::PendingDimensionState* pending = _imp->pendingFor(i)) {
            pending->readOnly = !b;
            pending->labelReadOnly = !b;
            continue;
        }
        if (!_imp->spinBoxes[i].first) {
            continue;
        }
        _imp->spinBoxes[i].first->setReadOnly_NoFocusRect(!b);
        if (_imp->spinBoxes[i].second) {
            _imp->spinBoxes[i].second->setReadOnly(!b);
        }
    }
    if (_imp->slider) {
        _imp->slider->setReadOnly( !enabled0 );
    }
    for (std::size_t i = 1; i < _imp->dimensionSliders.size(); ++i) {
        if (_imp->dimensionSliders[i]) {
            bool enabled = knob->isEnabled(i) && !knob->isSlave(i) && knob->getExpression(i).empty() && !isDimensionLockedByDriver(knob, (int)i);
            _imp->dimensionSliders[i]->setReadOnly(!enabled);
        }
    }

    setEnabledExtraGui(enabled0);
}

void
KnobGuiValue::setReadOnly(bool readOnly,
                          int dimension)
{
    assert( dimension < (int)_imp->spinBoxes.size() );
    _imp->setBoxReadOnly(dimension, readOnly);
    if ( _imp->slider && (dimension == 0) ) {
        _imp->slider->setReadOnly(readOnly);
    }
    if ((dimension > 0) && (dimension < (int)_imp->dimensionSliders.size()) && _imp->dimensionSliders[dimension]) {
        _imp->dimensionSliders[dimension]->setReadOnly(readOnly);
    }
}

void
KnobGuiValue::setDirty(bool dirty)
{
    for (U32 i = 0; i < _imp->spinBoxes.size(); ++i) {
        if (KnobGuiValuePrivate::PendingDimensionState* pending = _imp->pendingFor(i)) {
            pending->dirty = dirty;
        } else if (_imp->spinBoxes[i].first) {
            _imp->spinBoxes[i].first->setDirty(dirty);
        }
    }
}

KnobIPtr
KnobGuiValue::getKnob() const
{
    return _imp->getKnob();
}

void
KnobGuiValue::reflectExpressionState(int dimension,
                                     bool hasExpr)
{
    KnobIPtr knob = _imp->getKnob();

    if (isDimensionLockedByDriver(knob, dimension)) {
        _imp->setBoxAnimation(dimension, 4);
        _imp->setBoxReadOnly(dimension, true);
        if (_imp->slider && ((dimension == 0) || !_imp->dimensionLines)) {
            _imp->slider->setReadOnly(true);
        }
        if ((dimension > 0) && (dimension < (int)_imp->dimensionSliders.size()) && _imp->dimensionSliders[dimension]) {
            _imp->dimensionSliders[dimension]->setReadOnly(true);
        }
    } else if (hasExpr) {
        _imp->setBoxAnimation(dimension, 3);
        //_spinBoxes[dimension].first->setReadOnly_NoFocusRect(true);
        // With per-dimension lines the row's slider only ever drives dimension 0 once another
        // dimension differs, so an expression elsewhere leaves it editable.
        if (_imp->slider && ((dimension == 0) || !_imp->dimensionLines)) {
            _imp->slider->setReadOnly(true);
        }
        if ((dimension > 0) && (dimension < (int)_imp->dimensionSliders.size()) && _imp->dimensionSliders[dimension]) {
            _imp->dimensionSliders[dimension]->setReadOnly(true);
        }
    } else {
        AnimationLevelEnum lvl = knob->getAnimationLevel(dimension);
        _imp->setBoxAnimation(dimension, (int)lvl);
        bool isEnabled = knob->isEnabled(dimension);
        _imp->setBoxReadOnly(dimension, !isEnabled);
        if (_imp->slider) {
            bool isEnabled0 = knob->isEnabled(0);
            _imp->slider->setReadOnly(!isEnabled0);
        }
        if ((dimension > 0) && (dimension < (int)_imp->dimensionSliders.size()) && _imp->dimensionSliders[dimension]) {
            _imp->dimensionSliders[dimension]->setReadOnly(!isEnabled || knob->isSlave(dimension));
        }
    }
    if (isDimensionDriven(knob, dimension) && !isDimensionLockedByDriver(knob, dimension)) {
        _imp->setBoxAnimation(dimension, 4);
    }
}

void
KnobGuiValue::updateToolTip()
{
    if ( hasToolTip() ) {
        QString tt = toolTip();
        for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
            if (KnobGuiValuePrivate::PendingDimensionState* pending = _imp->pendingFor(i)) {
                pending->toolTip = tt;
            } else if (_imp->spinBoxes[i].first) {
                _imp->spinBoxes[i].first->setToolTip(tt);
            }
        }
        if (_imp->slider) {
            _imp->slider->setToolTip(tt);
        }
        for (std::size_t i = 1; i < _imp->dimensionSliders.size(); ++i) {
            if (_imp->dimensionSliders[i]) {
                _imp->dimensionSliders[i]->setToolTip(tt);
            }
        }
    }
}

void
KnobGuiValue::reflectModificationsState()
{
    bool hasModif = _imp->getKnob()->hasModifications();

    for (std::size_t i = 0; i < _imp->spinBoxes.size(); ++i) {
        if (KnobGuiValuePrivate::PendingDimensionState* pending = _imp->pendingFor(i)) {
            pending->altered = !hasModif;
            pending->labelAltered = !hasModif;
            continue;
        }
        if (!_imp->spinBoxes[i].first) {
            continue;
        }
        _imp->spinBoxes[i].first->setAltered(!hasModif);
        if (_imp->spinBoxes[i].second) {
            _imp->spinBoxes[i].second->setAltered(!hasModif);
        }
    }
    if (_imp->slider) {
        _imp->slider->setAltered(!hasModif);
    }
    for (std::size_t i = 1; i < _imp->dimensionSliders.size(); ++i) {
        if (_imp->dimensionSliders[i]) {
            _imp->dimensionSliders[i]->setAltered(!hasModif);
        }
    }
}

void
KnobGuiValue::refreshDimensionName(int dim)
{
    if ( (dim < 0) || ( dim >= (int)_imp->spinBoxes.size() ) ) {
        return;
    }
    KnobIPtr knob = _imp->getKnob();
    if (_imp->spinBoxes[dim].second) {
        _imp->spinBoxes[dim].second->setText( QString::fromUtf8( knob->getDimensionName(dim).c_str() ) );;
    }
}

KnobGuiDouble::KnobGuiDouble(KnobIPtr knob,
                             KnobGuiContainerI* container)
    : KnobGuiValue(knob, container)
    , _knob(std::dynamic_pointer_cast<KnobDouble>(knob))
    , _positionPickerButton(NULL)
{
}

bool
KnobGuiDouble::isSliderDisabled() const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return false;
    }
    return knob->isSliderDisabled();
}

bool
KnobGuiDouble::isAutoFoldDimensionsEnabled() const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return false;
    }
    return knob->isAutoFoldDimensionsEnabled();
}

bool
KnobGuiDouble::isRectangleType() const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return false;
    }
    return knob->isRectangle();
}

bool
KnobGuiDouble::isSpatialType() const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return false;
    }
    return knob->getIsSpatial();
}

ValueIsNormalizedEnum
KnobGuiDouble::getNormalizationPolicy(int dimension) const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return eValueIsNormalizedNone;
    }
    return knob->getValueIsNormalized(dimension);
}

double
KnobGuiDouble::denormalize(int dimension,
                           double time,
                           double value) const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return value;
    }
    return knob->denormalize(dimension, time, value);
}

double
KnobGuiDouble::normalize(int dimension,
                         double time,
                         double value) const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return value;
    }
    return knob->normalize(dimension, time, value);
}

void
KnobGuiDouble::connectKnobSignalSlots()
{
    KnobDoublePtr knob = _knob.lock();
    QObject::connect( knob.get(), SIGNAL(incrementChanged(double,int)), this, SLOT(onIncrementChanged(double,int)) );
    QObject::connect( knob.get(), SIGNAL(decimalsChanged(int,int)), this, SLOT(onDecimalsChanged(int,int)) );
    QObject::connect(knob.get(), SIGNAL(matrixVisibleExtentChanged()), this, SLOT(onMatrixVisibleExtentChanged()));
    if (knob->isPositionPicker()) {
        QObject::connect(knob.get(), &KnobDouble::positionPickingEnabled, this, [this](bool enabled) {
            onPositionPickingEnabled(enabled);
        });
    }
}

void
KnobGuiDouble::addExtraWidgets(QHBoxLayout* containerLayout)
{
    KnobDoublePtr knob = _knob.lock();

    if (!knob || !knob->isPositionPicker()) {
        return;
    }
    QSize medSize(TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_SIZE));
    QSize medIconSize(TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_ICON_SIZE));
    QIcon pickerIcon;
    appPTR->getIcon(NATRON_PIXMAP_COLOR_PICKER, NATRON_MEDIUM_BUTTON_ICON_SIZE, &pickerIcon);

    _positionPickerButton = new Button(pickerIcon, QString(), containerLayout->widget());
    _positionPickerButton->setFocusPolicy(Qt::NoFocus);
    _positionPickerButton->setCheckable(true);
    _positionPickerButton->setFixedSize(medSize);
    _positionPickerButton->setIconSize(medIconSize);
    _positionPickerButton->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("To pick on a viewer, click this and then press control + left click on any viewer.\n"
                                                                                "To deselect the picker left click anywhere."),
                                                                             NATRON_NAMESPACE::WhiteSpaceNormal));
    QObject::connect(_positionPickerButton, &QAbstractButton::toggled, this, [this](bool checked) {
        onPositionPickerToggled(checked);
    });
    containerLayout->addWidget(_positionPickerButton);
}

void
KnobGuiDouble::setEnabledExtraGui(bool enabled)
{
    if (_positionPickerButton) {
        _positionPickerButton->setEnabled(enabled);
    }
    if (!enabled) {
        releasePositionPicker();
    }
}

void
KnobGuiDouble::removeExtraGui()
{
    releasePositionPicker();
    _positionPickerButton = NULL;
}

void
KnobGuiDouble::releasePositionPicker()
{
    if (!_positionPickerButton || !_positionPickerButton->isChecked()) {
        return;
    }
    bool wasBlocked = _positionPickerButton->blockSignals(true);
    _positionPickerButton->setChecked(false);
    _positionPickerButton->blockSignals(wasBlocked);

    KnobDoublePtr knob = _knob.lock();
    Gui* gui = getGui();
    if (knob && gui) {
        gui->removePositionPicker(knob);
    }
}

void
KnobGuiDouble::onPositionPickerToggled(bool checked)
{
    KnobDoublePtr knob = _knob.lock();
    Gui* gui = getGui();

    if (!knob || !gui) {
        return;
    }
    if (checked) {
        gui->registerNewPositionPicker(knob);
    } else {
        gui->removePositionPicker(knob);
    }
}

void
KnobGuiDouble::onPositionPickingEnabled(bool enabled)
{
    if (!_positionPickerButton) {
        return;
    }
    // Blocked so that turning the button off from the registry does not call back into it.
    bool wasBlocked = _positionPickerButton->blockSignals(true);
    _positionPickerButton->setChecked(enabled);
    _positionPickerButton->blockSignals(wasBlocked);
}

void
KnobGuiDouble::disableSlider()
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    return knob->disableSlider();
}

void
KnobGuiDouble::getIncrements(std::vector<double>* increments) const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    *increments = knob->getIncrements();
}

void
KnobGuiDouble::getDecimals(std::vector<int>* decimals) const
{
    KnobDoublePtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    *decimals = knob->getDecimals();
}

KnobGuiInt::KnobGuiInt(KnobIPtr knob,
                       KnobGuiContainerI *container)
    : KnobGuiValue(knob, container)
    , _knob( std::dynamic_pointer_cast<KnobInt>(knob) )
{
}

bool
KnobGuiInt::isSliderDisabled() const
{
    KnobIntPtr knob = _knob.lock();
    if (!knob) {
        return false;
    }
    return knob->isSliderDisabled();
}

bool
KnobGuiInt::isAutoFoldDimensionsEnabled() const
{
    KnobIntPtr knob = _knob.lock();
    if (!knob) {
        return false;
    }
    return knob->isAutoFoldDimensionsEnabled();
}

bool
KnobGuiInt::isRectangleType() const
{
    KnobIntPtr knob = _knob.lock();
    if (!knob) {
        return false;
    }
    return knob->isRectangle();
}

void
KnobGuiInt::connectKnobSignalSlots()
{
    KnobIntPtr knob = _knob.lock();
    QObject::connect( knob.get(), SIGNAL(incrementChanged(double,int)), this, SLOT(onIncrementChanged(double,int)) );
}

void
KnobGuiInt::disableSlider()
{
    KnobIntPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    return knob->disableSlider();
}

void
KnobGuiInt::getIncrements(std::vector<double>* increments) const
{
    KnobIntPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    const std::vector<int>& incr = knob->getIncrements();

    increments->resize( incr.size() );
    for (std::size_t i = 0; i < incr.size(); ++i) {
        (*increments)[i] = (double)incr[i];
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KnobGuiValue.cpp"
