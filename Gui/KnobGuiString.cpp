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

#include "KnobGuiString.h"

#include <cfloat>
#include <algorithm> // min, max
#include <stdexcept>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QApplication>
#include <QColorDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QScrollArea>
#include <QStyle>
#include <QTimer>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItem>
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QDropEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QPointer>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
#include <QDebug>
#include <QFontComboBox>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Lut.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/Utils.h" // convertFromPlainText

#include "Gui/Button.h"
#include "Gui/ClickableLabel.h"
#include "Gui/ComboBox.h"
#include "Gui/CurveGui.h"
#include "Gui/DockablePanel.h"
#include "Gui/GeoGroupMenu.h"
#include "Gui/GroupBoxLabel.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/GuiMacros.h"
#include "Gui/KernelCodeEdit.h"
#include "Gui/KernelCodeWindow.h"
#include "Gui/KernelFindBar.h"
#include "Gui/KnobNameMenu.h"
#include "Gui/KnobUndoCommand.h"
#include "Gui/KnobWidgetDnD.h"
#include "Gui/Label.h"
#include "Gui/ModalDialogGuard.h"
#include "Gui/NewLayerDialog.h"
#include "Gui/ProjectGui.h"
#include "Gui/ScaleSliderQWidget.h"
#include "Gui/SceneGraphModel.h"
#include "Gui/ScenePrimPickerPopup.h"
#include "Gui/SceneSelectionActions.h"
#include "Gui/SpinBox.h"
#include "Gui/TabGroup.h"
#include "Gui/ThemedIcon.h"
#include "Gui/ViewerTab.h"

#include <ofxNatron.h>

NATRON_NAMESPACE_ENTER
using std::make_pair;


//=============================STRING_KNOB_GUI===================================

AnimatingTextEdit::AnimatingTextEdit(const KnobGuiPtr& knob,
                                     int dimension,
                                     QWidget* parent)
    : QTextEdit(parent)
    , animation(0)
    , readOnlyNatron(false)
    , _hasChanged(false)
    , dirty(false)
    , _dnd( KnobWidgetDnD::create(knob, dimension, this) )
{
    setTabStopDistance(20);
}

AnimatingTextEdit::~AnimatingTextEdit()
{
}

void
AnimatingTextEdit::setAnimation(int v)
{
    if (v != animation) {
        animation = v;
        // An unpolished widget gets the new state from its first polish; polishing it here too
        // would only be paid twice.
        if (testAttribute(Qt::WA_WState_Polished)) {
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }
}

void
AnimatingTextEdit::setReadOnlyNatron(bool ro)
{
    QTextEdit::setReadOnly(ro);
    if (readOnlyNatron != ro) {
        readOnlyNatron = ro;
        if (testAttribute(Qt::WA_WState_Polished)) {
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }
}

void
AnimatingTextEdit::setReadOnly(bool ro)
{
    // Should never be called since on Mac is set the WA_ShowFocusRect attribute to 1 which
    // makes the application UI redraw all its widgets for any change.
    assert(false);
    QTextEdit::setReadOnly(ro);
}

void
AnimatingTextEdit::setDirty(bool b)
{
    if (dirty != b) {
        dirty = b;
        if (testAttribute(Qt::WA_WState_Polished)) {
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }
}

void
AnimatingTextEdit::enterEvent(QEnterEvent* e)
{
    _dnd->mouseEnter(e);
    QTextEdit::enterEvent(e);
}

void
AnimatingTextEdit::leaveEvent(QEvent* e)
{
    _dnd->mouseLeave(e);
    QTextEdit::leaveEvent(e);
}

void
AnimatingTextEdit::keyPressEvent(QKeyEvent* e)
{
    _dnd->keyPress(e);
    if ( modCASIsControl(e) && (e->key() == Qt::Key_Return) ) {
        if (_hasChanged) {
            _hasChanged = false;
            Q_EMIT editingFinished();
        }
    }
    _hasChanged = true;
    QTextEdit::keyPressEvent(e);
}

void
AnimatingTextEdit::keyReleaseEvent(QKeyEvent* e)
{
    _dnd->keyRelease(e);
    QTextEdit::keyReleaseEvent(e);
}

void
AnimatingTextEdit::paintEvent(QPaintEvent* e)
{
    QPalette p = this->palette();
    QColor c(200, 200, 200, 255);

    p.setColor( QPalette::Highlight, c );
    //p.setColor( QPalette::HighlightedText, c );
    this->setPalette( p );
    QTextEdit::paintEvent(e);
}

void
AnimatingTextEdit::mousePressEvent(QMouseEvent* e)
{
    if ( !_dnd->mousePress(e) ) {
        QTextEdit::mousePressEvent(e);
    }
}

void
AnimatingTextEdit::mouseMoveEvent(QMouseEvent* e)
{
    if ( !_dnd->mouseMove(e) ) {
        QTextEdit::mouseMoveEvent(e);
    }
}

void
AnimatingTextEdit::mouseReleaseEvent(QMouseEvent* e)
{
    _dnd->mouseRelease(e);
    QTextEdit::mouseReleaseEvent(e);
}

void
AnimatingTextEdit::dragEnterEvent(QDragEnterEvent* e)
{
    if ( !_dnd->dragEnter(e) ) {
        QTextEdit::dragEnterEvent(e);
    }
}

void
AnimatingTextEdit::dragMoveEvent(QDragMoveEvent* e)
{
    if ( !_dnd->dragMove(e) ) {
        QTextEdit::dragMoveEvent(e);
    }
}

void
AnimatingTextEdit::dropEvent(QDropEvent* e)
{
    if ( !_dnd->drop(e) ) {
        QTextEdit::dropEvent(e);
    }
}

void
AnimatingTextEdit::focusInEvent(QFocusEvent* e)
{
    _dnd->focusIn();
    QTextEdit::focusInEvent(e);
}

void
AnimatingTextEdit::focusOutEvent(QFocusEvent* e)
{
    _dnd->focusOut();
    if (_hasChanged) {
        _hasChanged = false;
        Q_EMIT editingFinished();
    }
    QTextEdit::focusOutEvent(e);
}

KnobLineEdit::KnobLineEdit(const KnobGuiPtr& knob,
                           int dimension,
                           QWidget* parent)
    : LineEdit(parent)
    , _knobGui(knob)
    , _dnd(KnobWidgetDnD::create(knob, dimension, this))
{}

bool
KnobLineEdit::acceptsPrimPaths(const QMimeData* mime) const
{
    KnobGuiString* knobGui = dynamic_cast<KnobGuiString*>(_knobGui.lock().get());

    return mime && mime->hasFormat(SceneGraphModel::primPathsMimeType()) && knobGui && isEnabled() && !isReadOnly() && knobGui->acceptsPrimPaths();
}

KnobLineEdit::~KnobLineEdit()
{
}

void
KnobLineEdit::enterEvent(QEnterEvent* e)
{
    _dnd->mouseEnter(e);
    LineEdit::enterEvent(e);
}

void
KnobLineEdit::leaveEvent(QEvent* e)
{
    _dnd->mouseLeave(e);
    LineEdit::leaveEvent(e);
}

void
KnobLineEdit::keyPressEvent(QKeyEvent* e)
{
    _dnd->keyPress(e);
    LineEdit::keyPressEvent(e);
}

void
KnobLineEdit::keyReleaseEvent(QKeyEvent* e)
{
    _dnd->keyRelease(e);
    LineEdit::keyReleaseEvent(e);
}

void
KnobLineEdit::mousePressEvent(QMouseEvent* e)
{
    if ( !_dnd->mousePress(e) ) {
        LineEdit::mousePressEvent(e);
    }
}

void
KnobLineEdit::mouseMoveEvent(QMouseEvent* e)
{
    if ( !_dnd->mouseMove(e) ) {
        LineEdit::mouseMoveEvent(e);
    }
}

void
KnobLineEdit::mouseReleaseEvent(QMouseEvent* e)
{
    _dnd->mouseRelease(e);
    LineEdit::mouseReleaseEvent(e);
}

void
KnobLineEdit::dragEnterEvent(QDragEnterEvent* e)
{
    if (acceptsPrimPaths(e->mimeData())) {
        e->acceptProposedAction();

        return;
    }
    if ( !_dnd->dragEnter(e) ) {
        LineEdit::dragEnterEvent(e);
    }
}

void
KnobLineEdit::dragMoveEvent(QDragMoveEvent* e)
{
    if (acceptsPrimPaths(e->mimeData())) {
        e->acceptProposedAction();

        return;
    }
    if ( !_dnd->dragMove(e) ) {
        LineEdit::dragMoveEvent(e);
    }
}

void
KnobLineEdit::dropEvent(QDropEvent* e)
{
    if (acceptsPrimPaths(e->mimeData())) {
        const QString text = QString::fromUtf8(e->mimeData()->data(SceneGraphModel::primPathsMimeType()));
        const QStringList paths = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        KnobGuiString* knobGui = dynamic_cast<KnobGuiString*>(_knobGui.lock().get());
        if (knobGui && !paths.isEmpty()) {
            knobGui->dropPrimPaths(paths);
        }
        e->acceptProposedAction();

        return;
    }
    if ( !_dnd->drop(e) ) {
        LineEdit::dropEvent(e);
    }
}

void
KnobLineEdit::focusInEvent(QFocusEvent* e)
{
    _dnd->focusIn();
    LineEdit::focusInEvent(e);
}

void
KnobLineEdit::focusOutEvent(QFocusEvent* e)
{
    _dnd->focusOut();
    LineEdit::focusOutEvent(e);
}

KnobGuiString::KnobGuiString(KnobIPtr knob,
                             KnobGuiContainerI* container)
    : KnobGui(knob, container)
    , _lineEdit(0)
    , _pickPrimsButton(0)
    , _primToolsButton(0)
    , _primToolsMenu(0)
    , _geoGroupMenuButton(0)
    , _geoSelectButton(0)
    , _geoGroupMenu(0)
    , _nameMenuButton(0)
    , _nameMenu(0)
    , _nameMenuRequest(0)
    , _label(0)
    , _container(0)
    , _mainLayout(0)
    , _textEdit(0)
    , _kernelEdit(0)
    , _kernelHandle(0)
    , _kernelFind(0)
    , _kernelStatus(0)
    , _kernelMirrorTimer(0)
    , _richTextOptions(0)
    , _richTextOptionsLayout(0)
    , _fontCombo(0)
    , _setBoldButton(0)
    , _setItalicButton(0)
    , _fontSizeSpinBox(0)
    , _fontColorButton(0)
    , _fontSize(0)
    , _boldActivated(false)
    , _italicActivated(false)
{
    _knob = std::dynamic_pointer_cast<KnobString>(knob);
}

void
KnobGuiString::createWidget(QHBoxLayout* layout)
{
    KnobStringPtr knob = _knob.lock();

    if ( knob->isMultiLine() ) {
        _container = new QWidget( layout->parentWidget() );
        _mainLayout = new QVBoxLayout(_container);
        _mainLayout->setContentsMargins(0, 0, 0, 0);
        _mainLayout->setSpacing(0);

        bool useRichText = knob->usesRichText();
        if (knob->isKernelCode()) {
            _kernelEdit = new KernelCodeEdit(shared_from_this(), _container);
            _mainLayout->addWidget(_kernelEdit);
            QObject::connect(_kernelEdit, SIGNAL(editingFinished()), this, SLOT(onTextChanged()));
            _kernelEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            _kernelHandle = new KernelCodeResizeHandle(_kernelEdit, _container);
            _mainLayout->addWidget(_kernelHandle);
            _kernelFind = new KernelFindBar(_kernelEdit, _container);
            _mainLayout->addWidget(_kernelFind);
            _kernelStatus = new KernelCodeStatusLine(_kernelEdit, _container);
            _mainLayout->addWidget(_kernelStatus);
            if (NodePtr node = getNode()) {
                _kernelEdit->setExplicitHeight(node->getKnobGuiHeight(knob->getName()));
            }
            QObject::connect(_kernelEdit, SIGNAL(explicitHeightChanged(int)), this, SLOT(onKernelEditHeightChanged(int)));
            _kernelEdit->addExpandButton();
            QObject::connect(_kernelEdit, SIGNAL(expandRequested()), this, SLOT(onKernelExpandRequested()));
            enableRightClickMenu(_kernelEdit, 0);
            // The right-click handler reads the dimension from the object name and takes a
            // non-numeric one as 0, the only dimension a string knob has.
            _kernelEdit->setObjectName(QString::fromUtf8("kernelCodeEdit"));
        } else {
            _textEdit = new AnimatingTextEdit(shared_from_this(), 0, _container);
            _textEdit->setAcceptRichText(useRichText);

            _mainLayout->addWidget(_textEdit);

            QObject::connect(_textEdit, SIGNAL(editingFinished()), this, SLOT(onTextChanged()));
            // layout->parentWidget()->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
            _textEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
            if (knob->getPreferredRows() > 0) {
                _textEdit->setMinimumHeight(_textEdit->fontMetrics().lineSpacing() * knob->getPreferredRows() + 2 * _textEdit->frameWidth());
            }

            /// set the copy/link actions in the right click menu
            enableRightClickMenu(_textEdit, 0);

            if (knob->isCustomHTMLText()) {
                _textEdit->setReadOnlyNatron(true);
            }
        }

        if (useRichText) {
            _richTextOptions = new QWidget(_container);
            _richTextOptionsLayout = new QHBoxLayout(_richTextOptions);
            _richTextOptionsLayout->setContentsMargins(0, 0, 0, 0);
            _richTextOptionsLayout->setSpacing(8);

            _fontCombo = new QFontComboBox(_richTextOptions);
            _fontCombo->setCurrentFont( QApplication::font() );
            _fontCombo->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Font."), NATRON_NAMESPACE::WhiteSpaceNormal) );
            _richTextOptionsLayout->addWidget(_fontCombo);

            _fontSizeSpinBox = new SpinBox(_richTextOptions);
            _fontSizeSpinBox->setMinimum(1);
            _fontSizeSpinBox->setMaximum(100);
            _fontSizeSpinBox->setValue(6);
            QObject::connect( _fontSizeSpinBox, SIGNAL(valueChanged(double)), this, SLOT(onFontSizeChanged(double)) );
            _fontSizeSpinBox->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Font size."), NATRON_NAMESPACE::WhiteSpaceNormal) );
            _richTextOptionsLayout->addWidget(_fontSizeSpinBox);

            QIcon boldIcon;
            appPTR->getIcon(NATRON_PIXMAP_BOLD_CHECKED, NATRON_MEDIUM_BUTTON_ICON_SIZE, &boldIcon);
            _setBoldButton = new Button(boldIcon, QString(), _richTextOptions);
            _setBoldButton->setIconSize( QSize(NATRON_MEDIUM_BUTTON_ICON_SIZE, NATRON_MEDIUM_BUTTON_ICON_SIZE) );
            _setBoldButton->setCheckable(true);
            _setBoldButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Bold."), NATRON_NAMESPACE::WhiteSpaceNormal) );
            _setBoldButton->setMaximumSize(18, 18);
            QObject::connect( _setBoldButton, SIGNAL(clicked(bool)), this, SLOT(boldChanged(bool)) );
            _richTextOptionsLayout->addWidget(_setBoldButton);

            QIcon italicIcon;
            appPTR->getIcon(NATRON_PIXMAP_ITALIC_CHECKED, NATRON_MEDIUM_BUTTON_ICON_SIZE, &italicIcon);

            _setItalicButton = new Button(italicIcon, QString(), _richTextOptions);
            _setItalicButton->setCheckable(true);
            _setItalicButton->setIconSize( QSize(NATRON_MEDIUM_BUTTON_ICON_SIZE, NATRON_MEDIUM_BUTTON_ICON_SIZE) );
            _setItalicButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Italic."), NATRON_NAMESPACE::WhiteSpaceNormal) );
            _setItalicButton->setMaximumSize(18, 18);
            QObject::connect( _setItalicButton, SIGNAL(clicked(bool)), this, SLOT(italicChanged(bool)) );
            _richTextOptionsLayout->addWidget(_setItalicButton);

            QPixmap pixBlack(15, 15);
            pixBlack.fill(Qt::black);
            _fontColorButton = new Button(QIcon(pixBlack), QString(), _richTextOptions);
            _fontColorButton->setCheckable(false);
            _fontColorButton->setIconSize( QSize(NATRON_MEDIUM_BUTTON_ICON_SIZE, NATRON_MEDIUM_BUTTON_ICON_SIZE) );
            _fontColorButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Font color."), NATRON_NAMESPACE::WhiteSpaceNormal) );
            _fontColorButton->setMaximumSize(18, 18);
            QObject::connect( _fontColorButton, SIGNAL(clicked(bool)), this, SLOT(colorFontButtonClicked()) );
            _richTextOptionsLayout->addWidget(_fontColorButton);

            _richTextOptionsLayout->addStretch();

            _mainLayout->addWidget(_richTextOptions);

            restoreTextInfoFromString();

            ///Connect the slot after restoring
            QObject::connect( _fontCombo, SIGNAL(currentFontChanged(QFont)), this, SLOT(onCurrentFontChanged(QFont)) );
        }

        layout->addWidget(_container);
    } else if ( knob->isLabel() ) {
        const std::string& iconFilePath = knob->getIconLabel();
        if ( !iconFilePath.empty() ) {
            _label = new Label( layout->parentWidget() );

            if ( hasToolTip() ) {
                _label->setToolTip( toolTip() );
            }
            layout->addWidget(_label);
        }
    } else {
        _lineEdit = new KnobLineEdit( shared_from_this(), 0, layout->parentWidget() );

        if ( hasToolTip() ) {
            _lineEdit->setToolTip( toolTip() );
        }
        _lineEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        layout->addWidget(_lineEdit);
        QObject::connect( _lineEdit, SIGNAL(editingFinished()), this, SLOT(onLineChanged()) );

        if ( knob->isCustomKnob() ) {
            _lineEdit->setReadOnly_NoFocusRect(true);
        }

        if (knob->getPrimPathHint() != KnobString::ePrimPathHintNone) {
            _pickPrimsButton = new Button(layout->parentWidget());
            _pickPrimsButton->setObjectName(QString::fromUtf8("knobPrimPicker"));
            _pickPrimsButton->setFixedSize(NATRON_MEDIUM_BUTTON_SIZE, NATRON_MEDIUM_BUTTON_SIZE);
            _pickPrimsButton->setIconSize(QSize(TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
            _pickPrimsButton->setIcon(ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/square-mouse-pointer.svg"), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
            _pickPrimsButton->setToolTip((knob->getPrimPathHint() == KnobString::ePrimPathHintPath) ? tr("Picks the prim from the scene of the node's input, or takes the one selected in the 3D view.") : tr("Picks the prims from the scene of the node's input, or takes those selected in the 3D view."));
            _pickPrimsButton->setFocusPolicy(Qt::NoFocus); // exclude from tab focus
            QObject::connect(_pickPrimsButton, SIGNAL(clicked()), this, SLOT(onPickPrimsClicked()));
            layout->addWidget(_pickPrimsButton);

            const bool pattern = (knob->getPrimPathHint() == KnobString::ePrimPathHintPattern);
            _primToolsButton = new Button(layout->parentWidget());
            _primToolsButton->setObjectName(QString::fromUtf8("knobPrimTools"));
            _primToolsButton->setText(QString::fromUtf8("..."));
            _primToolsButton->setFixedSize(NATRON_MEDIUM_BUTTON_SIZE, NATRON_MEDIUM_BUTTON_SIZE);
            _primToolsButton->setToolTip(pattern ? tr("Replaces, adds to or removes from this pattern the prims selected in the 3D view, or selects the prims it matches. Recursion is written //, as in /World//Light.") : tr("Replaces this path with the prim selected in the 3D view, or selects the prim it names."));
            _primToolsButton->setFocusPolicy(Qt::NoFocus);
            _primToolsMenu = new QMenu(_primToolsButton);
            _primToolsMenu->setObjectName(QString::fromUtf8("knobPrimToolsMenu"));
            QAction* replaceAction = _primToolsMenu->addAction(tr("Replace with Selection"));
            replaceAction->setObjectName(QString::fromUtf8("knobPrimReplace"));
            QObject::connect(replaceAction, &QAction::triggered, this, [this]() { editPrimPaths(SceneSelectionActions::ePrimEditReplace); });
            if (pattern) {
                QAction* addAction = _primToolsMenu->addAction(tr("Add Selection"));
                addAction->setObjectName(QString::fromUtf8("knobPrimAdd"));
                QObject::connect(addAction, &QAction::triggered, this, [this]() { editPrimPaths(SceneSelectionActions::ePrimEditAdd); });
                QAction* removeAction = _primToolsMenu->addAction(tr("Remove Selection"));
                removeAction->setObjectName(QString::fromUtf8("knobPrimRemove"));
                QObject::connect(removeAction, &QAction::triggered, this, [this]() { editPrimPaths(SceneSelectionActions::ePrimEditRemove); });
            }
            _primToolsMenu->addSeparator();
            QAction* pickAction = _primToolsMenu->addAction(tr("Pick in Viewer"));
            pickAction->setObjectName(QString::fromUtf8("knobPrimPick"));
            pickAction->setToolTip(tr("Arms the viewer and the Scene Graph panel: select prims, then Enter writes them to this knob and Esc cancels."));
            QObject::connect(pickAction, &QAction::triggered, this, [this]() { armPrimPick(); });
            QAction* matchesAction = _primToolsMenu->addAction(tr("Select Matches"));
            matchesAction->setObjectName(QString::fromUtf8("knobPrimSelectMatches"));
            matchesAction->setToolTip(tr("Selects the prims this knob matches among the ones the viewer has loaded. Unloaded branches are reported, and can be loaded from there."));
            QObject::connect(matchesAction, SIGNAL(triggered()), this, SLOT(onSelectMatches()));
            QObject::connect(_primToolsButton, SIGNAL(clicked()), this, SLOT(onPrimToolsClicked()));
            QObject::connect(_primToolsMenu, &QMenu::aboutToShow, this, [this]() {
                const bool writable = acceptsPrimPaths();
                for (QAction* action : _primToolsMenu->actions()) {
                    if (action->objectName() != QLatin1String("knobPrimSelectMatches")) {
                        action->setEnabled(writable);
                    }
                }
            });
            layout->addWidget(_primToolsButton);
        }
        if (knob->hasGeoGroupHint()) {
            createGeoGroupButtons(layout);
        }
        if (knob->getNameMenuProvider()) {
            createNameMenuButton(layout);
        }

        ///set the copy/link actions in the right click menu
        enableRightClickMenu(_lineEdit, 0);
    }
} // createWidget

KnobGuiString::~KnobGuiString()
{
    if (_kernelWindow) {
        _kernelWindow->editor()->disconnect(this);
        delete _kernelWindow.data();
    }
}

void
KnobGuiString::onKernelExpandRequested()
{
    if (_kernelWindow) {
        _kernelWindow->show();
        _kernelWindow->raise();
        _kernelWindow->activateWindow();

        return;
    }
    KnobStringPtr knob = _knob.lock();
    if (!knob || !_kernelEdit) {
        return;
    }
    QWidget* panel = _container;
    while (panel && !dynamic_cast<DockablePanel*>(panel)) {
        panel = panel->parentWidget();
    }
    _kernelWindow = new KernelCodeWindow(shared_from_this(), panel, getGui());
    KernelCodeEdit* popout = _kernelWindow->editor();
    NodePtr node = getNode();
    _kernelWindow->setWindowTitle(QString::fromUtf8(node ? node->getLabel_mt_safe().c_str() : "") + QLatin1String(": ") + QString::fromUtf8(knob->getLabel().c_str()));
    popout->setCodeText(_kernelEdit->toPlainText());
    popout->copyDiagnosis(*_kernelEdit);
    syncKernelWindowState();
    if (!_kernelMirrorTimer) {
        // Copying the whole text on every keystroke would cost the length of the code per key.
        _kernelMirrorTimer = new QTimer(this);
        _kernelMirrorTimer->setSingleShot(true);
        _kernelMirrorTimer->setInterval(150);
        QObject::connect(_kernelMirrorTimer, &QTimer::timeout, this, [this]() { flushKernelMirror(); });
    }
    QObject::connect(_kernelEdit, &KernelCodeEdit::userTextChanged, popout, [this]() {
        queueKernelMirror(_kernelEdit);
    });
    QObject::connect(popout, &KernelCodeEdit::userTextChanged, this, [this, popout]() {
        queueKernelMirror(popout);
    });
    // Each editor diagnoses only what is typed in it; the other one shows the same mark.
    KernelCodeEdit::shareDiagnoses(*_kernelEdit, *popout);
    QObject::connect(_kernelEdit, &KernelCodeEdit::focusEntered, popout, [this]() { flushKernelMirror(); });
    QObject::connect(popout, &KernelCodeEdit::focusEntered, this, [this]() { flushKernelMirror(); });
    QObject::connect(popout, &KernelCodeEdit::editingFinished, this, [this, popout]() {
        flushKernelMirror();
        _kernelEdit->setCodeText(popout->toPlainText());
        onTextChanged();
    });
    _kernelWindow->show();
    _kernelWindow->raise();
    _kernelWindow->activateWindow();
}

void
KnobGuiString::queueKernelMirror(KernelCodeEdit* from)
{
    if (_kernelMirrorFrom && (_kernelMirrorFrom != from)) {
        flushKernelMirror();
    }
    _kernelMirrorFrom = from;
    _kernelMirrorTimer->start();
}

void
KnobGuiString::flushKernelMirror()
{
    if (_kernelMirrorTimer) {
        _kernelMirrorTimer->stop();
    }
    KernelCodeEdit* const from = _kernelMirrorFrom.data();
    _kernelMirrorFrom.clear();
    if (!from || !_kernelEdit || !_kernelWindow) {
        return;
    }
    KernelCodeEdit* const to = (from == _kernelEdit) ? _kernelWindow->editor() : _kernelEdit;
    to->mirrorText(*from);
}

void
KnobGuiString::syncKernelWindowState()
{
    if (_kernelEdit && _kernelWindow) {
        KernelCodeEdit* popout = _kernelWindow->editor();
        popout->setReadOnlyNatron(_kernelEdit->isReadOnlyNatron());
        popout->setAnimation(_kernelEdit->getAnimation());
        popout->setDirty(_kernelEdit->getDirty());
    }
}

NodePtr
KnobGuiString::getNode() const
{
    KnobIPtr knob = getKnob();
    EffectInstance* effect = knob ? dynamic_cast<EffectInstance*>(knob->getHolder()) : 0;

    return effect ? effect->getNode() : NodePtr();
}

void
KnobGuiString::onKernelEditHeightChanged(int height)
{
    KnobIPtr knob = getKnob();
    NodePtr node = getNode();

    if (knob && node) {
        node->setKnobGuiHeight(knob->getName(), height);
    }
}

bool
KnobGuiString::isLabelOnSameColumn() const
{
    KnobStringPtr knob = _knob.lock();
    // A label that other knobs follow on its row titles that row, so it sits in the label
    // column like any knob's label; a label alone on its row spans both columns.
    return knob && knob->isLabel() && knob->isNewLineActivated();
}

void
KnobGuiString::removeSpecificGui()
{
    if (_lineEdit) {
        _lineEdit->deleteLater();
    }
    if (_pickPrimsButton) {
        _pickPrimsButton->deleteLater();
    }
    if (_primToolsButton) {
        _primToolsButton->deleteLater();
    }
    if (_geoGroupMenuButton) {
        _geoGroupMenuButton->deleteLater();
    }
    if (_geoSelectButton) {
        _geoSelectButton->deleteLater();
    }
    if (_nameMenuButton) {
        _nameMenuButton->deleteLater();
    }
    if (_container) {
        _container->deleteLater();
    }
}

std::string
KnobGuiString::getDescriptionLabel() const
{
    KnobStringPtr k = _knob.lock();
    bool isLabel = k->isLabel();

    if (isLabel) {
        return k->getValue();
    } else {
        return k->getLabel();
    }
}

bool
KnobGuiString::acceptsPrimPaths() const
{
    KnobStringPtr knob = _knob.lock();

    return knob && (knob->getPrimPathHint() != KnobString::ePrimPathHintNone) && knob->isEnabled(0) && !knob->isSlave(0) && knob->getExpression(0).empty();
}

void
KnobGuiString::dropPrimPaths(const QStringList& paths)
{
    KnobStringPtr knob = _knob.lock();

    if (!knob || paths.isEmpty() || !acceptsPrimPaths()) {
        return;
    }
    writePrimText(SceneSelectionActions::primPathsText(knob->getPrimPathHint(), paths));
}

void
KnobGuiString::writePrimText(const std::string& newText)
{
    KnobStringPtr knob = _knob.lock();

    // An armed pick or an open popup can outlive the state that allowed it, so the knob may have
    // become expression-driven, slaved or disabled since.
    if (!knob || !acceptsPrimPaths()) {
        return;
    }
    const std::string oldText = knob->getValue(0);
    if (oldText != newText) {
        pushUndoCommand(new KnobUndoCommand<std::string>(shared_from_this(), oldText, newText));
    }
}

void
KnobGuiString::editPrimPaths(SceneSelectionActions::PrimEditEnum edit)
{
    KnobStringPtr knob = _knob.lock();

    if (!knob || !acceptsPrimPaths()) {
        return;
    }
    const QStringList paths = SceneSelectionActions::currentSelection(getGui());
    if (paths.isEmpty()) {
        SceneSelectionActions::showHint(getGui(), tr("No prims are selected."));

        return;
    }
    writePrimText(SceneSelectionActions::editPrimPathsText(knob->getPrimPathHint(), edit, knob->getValue(0), paths));
}

void
KnobGuiString::armPrimPick()
{
    KnobStringPtr knob = _knob.lock();

    if (!knob || !acceptsPrimPaths()) {
        return;
    }
    QPointer<KnobGuiString> self(this);
    const KnobString::PrimPathHintEnum hint = knob->getPrimPathHint();
    SceneSelectionActions::armPick(getGui(), knob, [self, hint](const QStringList& paths) {
        if (self) {
            self->writePrimText(SceneSelectionActions::primPathsText(hint, paths));
        }
    });
}

void
KnobGuiString::createGeoGroupButtons(QHBoxLayout* layout)
{
    _geoGroupMenuButton = new Button(layout->parentWidget());
    _geoGroupMenuButton->setObjectName(QString::fromUtf8("knobGeoGroupMenu"));
    _geoGroupMenuButton->setFixedSize(NATRON_MEDIUM_BUTTON_SIZE, NATRON_MEDIUM_BUTTON_SIZE);
    _geoGroupMenuButton->setIconSize(QSize(TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
    _geoGroupMenuButton->setIcon(ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/chevron-down.svg"), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
    _geoGroupMenuButton->setToolTip(tr("Lists the groups, and the name and path values, of the geometry the input last output. Click an entry to replace the field with it, Ctrl+click to add it."));
    _geoGroupMenuButton->setFocusPolicy(Qt::NoFocus);
    _geoGroupMenu = new GeoGroupMenu(_geoGroupMenuButton);
    QPointer<KnobGuiString> self(this);
    _geoGroupMenu->setPickFunction([self](const QString& term, bool append) {
        if (self) {
            self->pickGeoGroupTerm(term, append);
        }
    });
    QObject::connect(_geoGroupMenuButton, &QAbstractButton::clicked, this, [this]() { openGeoGroupMenu(); });
    layout->addWidget(_geoGroupMenuButton);

    _geoSelectButton = new Button(layout->parentWidget());
    _geoSelectButton->setObjectName(QString::fromUtf8("knobGeoGroupSelect"));
    _geoSelectButton->setFixedSize(NATRON_MEDIUM_BUTTON_SIZE, NATRON_MEDIUM_BUTTON_SIZE);
    _geoSelectButton->setIconSize(QSize(TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
    _geoSelectButton->setIcon(ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/square-mouse-pointer.svg"), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
    _geoSelectButton->setToolTip(tr("Select in Viewer: shows what the field selects in the 3D view. Pick there, then Enter writes the picked elements to the field and Escape cancels. ` in the 3D view repeats it for this field."));
    _geoSelectButton->setFocusPolicy(Qt::NoFocus);
    QObject::connect(_geoSelectButton, &QAbstractButton::clicked, this, [this]() { selectGeoGroupInViewer(); });
    layout->addWidget(_geoSelectButton);
}

bool
KnobGuiString::acceptsGeoGroup() const
{
    KnobStringPtr knob = _knob.lock();

    return knob && knob->hasGeoGroupHint() && knob->isEnabled(0) && !knob->isSlave(0) && knob->getExpression(0).empty();
}

void
KnobGuiString::pickGeoGroupTerm(const QString& term,
                                bool append)
{
    KnobStringPtr knob = _knob.lock();

    if (!knob || term.isEmpty() || !acceptsGeoGroup()) {
        return;
    }
    const std::string oldText = knob->getValue(0);
    std::string newText = term.toStdString();
    if (append) {
        bool present = false;
        for (std::string_view token : geoSplitPattern(oldText)) {
            if (token == newText) {
                present = true;
                break;
            }
        }
        const QString trimmed = QString::fromStdString(oldText).trimmed();
        newText = present ? oldText : (trimmed.isEmpty() ? newText : trimmed.toStdString() + " " + newText);
    }
    if (oldText != newText) {
        pushUndoCommand(new KnobUndoCommand<std::string>(shared_from_this(), oldText, newText));
    }
    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    SceneSelectionActions::rememberGroupField(effect ? effect->getNode() : NodePtr());
}

void
KnobGuiString::openGeoGroupMenu()
{
    KnobStringPtr knob = _knob.lock();

    if (!knob || !_geoGroupMenu || !_geoGroupMenuButton) {
        return;
    }
    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();
    GeoGroupMenu::Content content;
    content.classes = knob->getGeoGroupClasses();
    content.tagged = true;
    if (!knob->getGeoGroupTypeKnob().empty() && effect) {
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(effect->getKnobByName(knob->getGeoGroupTypeKnob()));
        const std::vector<ChoiceOption> options = type ? type->getEntries_mt_safe() : std::vector<ChoiceOption>();
        const int index = type ? type->getValue(0) : -1;
        const std::string id = ((index >= 0) && (std::size_t(index) < options.size())) ? options[std::size_t(index)].id : std::string();
        const unsigned picked = (id == "points") ? unsigned(eGeoGroupClassPoints)
            : (id == "primitives")               ? unsigned(eGeoGroupClassPrimitives)
            : (id == "edges")                    ? unsigned(eGeoGroupClassEdges)
                                                 : 0u;
        if (picked) {
            content.classes &= picked;
            content.tagged = false;
        } else if (!id.empty() && (id != "guess")) {
            content.classes = 0;
        }
    } else if ((content.classes == eGeoGroupClassPoints) || (content.classes == eGeoGroupClassPrimitives) || (content.classes == eGeoGroupClassEdges)) {
        content.tagged = false;
    }
    NodePtr input = node ? node->getInput(knob->getGeoGroupInput()) : NodePtr();
    if (!input) {
        content.unavailable = tr("No input connected");
    } else if (content.classes == 0) {
        content.unavailable = tr("No groups are listed for this group type");
    } else {
        content.summary = input->getLastGeometrySummary();
    }
    _geoGroupMenu->setContent(content);
    _geoGroupMenu->popup(_geoGroupMenuButton->mapToGlobal(QPoint(0, _geoGroupMenuButton->height())));
}

void
KnobGuiString::selectGeoGroupInViewer()
{
    KnobStringPtr knob = _knob.lock();
    Gui* gui = getGui();

    if (!knob || !gui || !acceptsGeoGroup()) {
        return;
    }
    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();
    ViewerTab* viewer = SceneSelectionActions::selectionViewer(gui);
    if (!node || !viewer || !viewer->reselectGroupOf(node)) {
        SceneSelectionActions::showHint(gui, tr("Select in Viewer: no viewer is open."));
    }
}

void
KnobGuiString::createNameMenuButton(QHBoxLayout* layout)
{
    _nameMenuButton = new Button(layout->parentWidget());
    _nameMenuButton->setObjectName(QString::fromUtf8("knobNameMenu"));
    _nameMenuButton->setFixedSize(NATRON_MEDIUM_BUTTON_SIZE, NATRON_MEDIUM_BUTTON_SIZE);
    _nameMenuButton->setIconSize(QSize(TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
    _nameMenuButton->setIcon(ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/chevron-down.svg"), TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE)));
    _nameMenuButton->setToolTip(tr("Lists the names known for this field. Picking one replaces the field's text; any other name can still be typed."));
    _nameMenuButton->setFocusPolicy(Qt::NoFocus);
    _nameMenu = new KnobNameMenu(_nameMenuButton);
    QPointer<KnobGuiString> self(this);
    _nameMenu->setPickFunction([self](const QString& name) {
        if (self) {
            self->pickName(name);
        }
    });
    QObject::connect(_nameMenuButton, &QAbstractButton::clicked, this, [this]() { openNameMenu(); });
    layout->addWidget(_nameMenuButton);
}

void
KnobGuiString::openNameMenu()
{
    KnobStringPtr knob = _knob.lock();

    if (!knob || !_nameMenu || !_nameMenuButton || !knob->getNameMenuProvider()) {
        return;
    }
    const int request = ++_nameMenuRequest;
    QPointer<KnobGuiString> self(this);
    _nameMenu->setListing();
    _nameMenu->popup(_nameMenuButton->mapToGlobal(QPoint(0, _nameMenuButton->height())));
    knob->getNameMenuProvider()([self, request](const std::vector<KnobString::NameMenuEntry>& entries, const std::string& unavailable) {
        if (!self || !self->_nameMenu || (self->_nameMenuRequest != request)) {
            return;
        }
        self->_nameMenu->setEntries(entries, QString::fromStdString(unavailable));
    });
}

void
KnobGuiString::pickName(const QString& name)
{
    KnobStringPtr knob = _knob.lock();

    if (!knob || name.isEmpty() || !knob->isEnabled(0) || knob->isSlave(0) || !knob->getExpression(0).empty()) {
        return;
    }
    const std::string oldText = knob->getValue(0);
    const std::string newText = name.toStdString();
    if (oldText != newText) {
        pushUndoCommand(new KnobUndoCommand<std::string>(shared_from_this(), oldText, newText));
    }
}

void
KnobGuiString::onPrimToolsClicked()
{
    if (_primToolsMenu && _primToolsButton) {
        _primToolsMenu->popup(_primToolsButton->mapToGlobal(QPoint(0, _primToolsButton->height())));
    }
}

void
KnobGuiString::onSelectMatches()
{
    SceneSelectionActions::selectMatches(getGui(), _knob.lock());
}

void
KnobGuiString::onPickPrimsClicked()
{
    KnobStringPtr knob = _knob.lock();
    Gui* gui = getGui();

    if (!knob || !gui || !acceptsPrimPaths()) {
        return;
    }
    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();
    AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    TimeLinePtr timeline = app ? app->getTimeLine() : TimeLinePtr();
    const double time = timeline ? timeline->currentFrame() : 0.;
    const bool multiple = (knob->getPrimPathHint() == KnobString::ePrimPathHintPattern);
    ScenePrimPickerPopup* popup = new ScenePrimPickerPopup(gui, node, multiple, QString::fromStdString(knob->getValue(0)), time, _pickPrimsButton->window());
    QPointer<KnobGuiString> self(this);
    QObject::connect(popup, &ScenePrimPickerPopup::primsPicked, this, [self](const QStringList& paths) {
        if (self) {
            self->dropPrimPaths(paths);
        }
    });
    popup->show();
}

void
KnobGuiString::onLineChanged()
{
    if ( !_lineEdit->isEnabled() || _lineEdit->isReadOnly() ) {
        return;
    }
    KnobStringPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    std::string oldText = knob->getValue(0);
    std::string newText = _lineEdit->text().toStdString();

    if (oldText != newText) {
        pushUndoCommand( new KnobUndoCommand<std::string>( shared_from_this(), oldText, newText) );
    }
}

QString
KnobGuiString::stripWhitespaces(const QString & str)
{
    ///QString::trimmed() doesn't do the job because it doesn't leave the last character
    ///The code is taken from QString::trimmed
    const QChar* s = str.data();

    if ( !s->isSpace() && !s[str.size() - 1].isSpace() ) {
        return str;
    }

    int start = 0;
    int end = str.size() - 2; ///< end before the last character so we don't remove it

    while ( start <= end && s[start].isSpace() ) { // skip white space from start
        ++start;
    }

    if (start <= end) {                          // only white space
        while ( end && s[end].isSpace() ) {           // skip white space from end
            --end;
        }
    }
    int l = end - start + 2;
    if (l <= 0) {
        return QString();
    }

    return QString(s + start, l);
}

void
KnobGuiString::onTextChanged()
{
    QString txt = _kernelEdit ? _kernelEdit->toPlainText() : _textEdit->toPlainText();

    //txt = stripWhitespaces(txt);
    KnobStringPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    if ( knob->usesRichText() ) {
        txt = addHtmlTags(txt);
    }
    pushUndoCommand( new KnobUndoCommand<std::string>( shared_from_this(), knob->getValue(0), txt.toStdString() ) );
}

QString
KnobGuiString::addHtmlTags(QString text) const
{
    QString fontTag = makeFontTag(_fontFamily, _fontSize, _fontColor);

    text.prepend(fontTag);
    text.append( QString::fromUtf8(kFontEndTag) );

    if (_boldActivated) {
        text.prepend( QString::fromUtf8(kBoldStartTag) );
        text.append( QString::fromUtf8(kBoldEndTag) );
    }
    if (_italicActivated) {
        text.prepend( QString::fromUtf8(kItalicStartTag) );
        text.append( QString::fromUtf8(kItalicEndTag) );
    }

    ///if the knob had custom data, set them
    KnobStringPtr knob = _knob.lock();
    if (!knob) {
        return text;
    }
    QString knobOldtext = QString::fromUtf8( knob->getValue(0).c_str() );
    QString startCustomTag( QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START) );
    int startCustomData = knobOldtext.indexOf(startCustomTag);
    if (startCustomData != -1) {
        QString customEndTag( QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END) );
        int endCustomData = knobOldtext.indexOf(customEndTag, startCustomData);
        assert(endCustomData != -1);
        startCustomData += startCustomTag.size();

        int fontStart = text.indexOf( QString::fromUtf8(kFontSizeTag) );
        assert(fontStart != -1);

        QString endFontTag( QString::fromUtf8("\">") );
        int fontTagEnd = text.indexOf(endFontTag, fontStart);
        assert(fontTagEnd != -1);
        fontTagEnd += endFontTag.size();

        QString customData = knobOldtext.mid(startCustomData, endCustomData - startCustomData);

        text.insert(fontTagEnd, startCustomTag);
        text.insert(fontTagEnd + startCustomTag.size(), customData);
        text.insert(fontTagEnd + startCustomTag.size() + customData.size(), customEndTag);
    }

    return text;
}

void
KnobGuiString::restoreTextInfoFromString()
{
    KnobStringPtr knob = _knob.lock();
    QString text = QString::fromUtf8( knob->getValue(0).c_str() );

    if ( text.isEmpty() ) {
        _fontSize = _fontSizeSpinBox->value();
        _fontColor = QColor();
        _fontFamily = _fontCombo->currentFont().family();
        _boldActivated = false;
        _italicActivated = false;
    } else {
        QString toFind = QString::fromUtf8(kItalicStartTag);
        int i = text.indexOf(toFind);
        if (i != -1) {
            _italicActivated = true;
        } else {
            _italicActivated = false;
        }

        _setItalicButton->setChecked(_italicActivated);
        _setItalicButton->setDown(_italicActivated);

        toFind = QString::fromUtf8(kBoldStartTag);
        i = text.indexOf(toFind);
        if (i != -1) {
            _boldActivated = true;
        } else {
            _boldActivated = false;
        }

        _setBoldButton->setChecked(_boldActivated);
        _setBoldButton->setDown(_boldActivated);

        int parsedSize = 0;
        QString fontColorString;
        QString parsedFamily;
        const bool foundFontTag = parseFontTagAttributes(text, &parsedSize, &fontColorString, &parsedFamily);

        if (!foundFontTag) {
            _fontSize = _fontSizeSpinBox->value();
            _fontColor = QColor();
            _fontFamily = _fontCombo->currentFont().family();
            _boldActivated = false;
            _italicActivated = false;
            QString fontTag = makeFontTag(_fontFamily, _fontSize, _fontColor);
            text.prepend(fontTag);
            text.append( QString::fromUtf8(kFontEndTag) );
            knob->setValue( text.toStdString() );
        } else {
            // A tag without a face, like a new Anchor's default label, is drawn in the application font.
            _fontFamily = parsedFamily.isEmpty() ? QApplication::font().family() : parsedFamily;
            _fontCombo->setCurrentFont( QFont(_fontFamily) );

            _fontSize = parsedSize;

            _fontSizeSpinBox->setValue(_fontSize);

            if (fontColorString.isEmpty() || isAutomaticLabelFontColorName(fontColorString)) {
                _fontColor = QColor();
            } else {
                _fontColor = QColor(fontColorString);
            }
        }


        updateFontColorIcon(_fontColor);
    }
} // restoreTextInfoFromString

// An empty label is stored without markup so that building the panel leaves the knob untouched;
// the formatting controls add the font tag when they first edit it.
QString
KnobGuiString::valueWithFontTag() const
{
    KnobStringPtr knob = _knob.lock();
    QString text = QString::fromUtf8(knob->getValue(0).c_str());

    if (text.indexOf(QString::fromUtf8(kFontSizeTag)) == -1) {
        text.prepend(makeFontTag(_fontFamily, _fontSize, _fontColor));
        text.append(QString::fromUtf8(kFontEndTag));
    }

    return text;
}

void
KnobGuiString::parseFont(const QString & label,
                         QFont *f,
                         QColor *color)
{
    int fontSize = 0;
    QString colorName;
    QString family;
    const bool found = parseFontTagAttributes(label, &fontSize, &colorName, &family);

    assert(found);
    Q_UNUSED(found);

    f->setPointSize(fontSize);
    if (!family.isEmpty()) {
        f->setFamily(family);
    }

    if (label.indexOf(QString::fromUtf8(kBoldStartTag)) != -1) {
        f->setBold(true);
    }
    if (label.indexOf(QString::fromUtf8(kItalicStartTag)) != -1) {
        f->setItalic(true);
    }
    if (!colorName.isEmpty()) {
        *color = QColor(colorName);
    }
} // KnobGuiString::parseFont

void
KnobGuiString::updateFontColorIcon(const QColor & color)
{
    QPixmap p(18, 18);

    p.fill(color.isValid() ? color : QColor(Qt::black));
    _fontColorButton->setIcon( QIcon(p) );
}

void
KnobGuiString::onCurrentFontChanged(const QFont & font)
{
    KnobStringPtr knob = _knob.lock();

    assert(_textEdit);
    QString text = QString::fromUtf8( knob->getValue(0).c_str() );
    //find the first font tag
    QString toFind = QString::fromUtf8(kFontSizeTag);
    int i = text.indexOf(toFind);
    _fontFamily = font.family();
    if (i != -1) {
        toFind = QString::fromUtf8(kFontFaceTag);
        i = text.indexOf(toFind, i);
        assert(i != -1);
        i += toFind.size();
        ///erase the current font face (family)
        QString currentFontFace;
        int j = i;
        while ( j < text.size() && text.at(j) != QLatin1Char('"') ) {
            currentFontFace.push_back( text.at(j) );
            ++j;
        }
        text.remove( i, currentFontFace.size() );
        text.insert( i != -1 ? i : 0, font.family() );
    } else {
        QString fontTag = makeFontTag(_fontFamily, _fontSize, _fontColor);
        text.prepend(fontTag);
        text.append( QString::fromUtf8(kFontEndTag) );
    }
    pushUndoCommand( new KnobUndoCommand<std::string>( shared_from_this(), knob->getValue(0), text.toStdString() ) );
}

QString
KnobGuiString::userFontColorName(const QColor& color)
{
    // The #AARRGGBB form keeps a black the user picked distinct from the automatic "#000000".
    return color.name(QColor::HexArgb);
}

bool
KnobGuiString::isAutomaticLabelFontColorName(const QString& colorName)
{
    // Older labels carry color="#000000" that Natron added on its own whether or not the user
    // picked a colour, so that exact spelling means "no colour chosen".
    return colorName.trimmed().compare(QString::fromUtf8("#000000"), Qt::CaseInsensitive) == 0;
}

QString
KnobGuiString::makeFontTag(const QString& family,
                           int fontSize,
                           const QColor& color)
{
    // An invalid colour means the user never picked one, and leaving the attribute out lets the
    // node graph choose a label colour that contrasts with the node body.
    if (!color.isValid()) {
        return QString::fromUtf8(kFontSizeTag "%1\" " kFontFaceTag "%2\">")
            .arg(fontSize)
            .arg(family);
    }

    return QString::fromUtf8(kFontSizeTag "%1\" " kFontColorTag "%2\" " kFontFaceTag "%3\">")
        .arg(fontSize)
        .arg(userFontColorName(color))
        .arg(family);
}

QString
KnobGuiString::decorateTextWithFontTag(const QString& family,
                                       int fontSize,
                                       const QColor& color,
                                       const QString& text)
{
    return makeFontTag(family, fontSize, color) + text + QString::fromUtf8(kFontEndTag);
}

void
KnobGuiString::onFontSizeChanged(double size)
{
    assert(_textEdit);
    KnobStringPtr knob = _knob.lock();;
    QString text = valueWithFontTag();
    //find the first font tag
    QString toFind = QString::fromUtf8(kFontSizeTag);
    int i = text.indexOf(toFind);
    assert(i != -1);
    i += toFind.size();
    ///erase the current font face (family)
    QString currentSize;
    int j = i;
    while ( j < text.size() && text.at(j).isDigit() ) {
        currentSize.push_back( text.at(j) );
        ++j;
    }
    text.remove( i, currentSize.size() );
    text.insert( i, QString::number(size) );
    _fontSize = size;
    KnobUndoCommand<std::string>* cmd = new KnobUndoCommand<std::string>(shared_from_this(), knob->getValue(0), text.toStdString());
    // A scroll or Alt+drag over the size box is one undo step; each typed size is its own.
    cmd->setGestureKey(_fontSizeSpinBox ? _fontSizeSpinBox->getGestureKey() : 0);
    pushUndoCommand(cmd);
}

void
KnobGuiString::boldChanged(bool toggled)
{
    assert(_textEdit);
    KnobStringPtr knob = _knob.lock();
    QString text = valueWithFontTag();
    QString toFind = QString::fromUtf8(kBoldStartTag);
    int i = text.indexOf(toFind);

    assert( (toggled && i == -1) || (!toggled && i != -1) );

    if (!toggled) {
        text.remove( i, toFind.size() );
        toFind = QString::fromUtf8(kBoldEndTag);
        i = text.lastIndexOf(toFind);
        assert (i != -1);
        text.remove( i, toFind.size() );
    } else {
        ///insert right prior to the font size
        toFind = QString::fromUtf8(kFontSizeTag);
        i = text.indexOf(toFind);
        assert(i != -1);
        text.insert( i, QString::fromUtf8(kBoldStartTag) );
        toFind = QString::fromUtf8(kFontEndTag);
        i = text.lastIndexOf(toFind);
        assert(i != -1);
        i += toFind.size();
        text.insert( i, QString::fromUtf8(kBoldEndTag) );
    }

    _boldActivated = toggled;
    pushUndoCommand( new KnobUndoCommand<std::string>( shared_from_this(), knob->getValue(0), text.toStdString() ) );
}

void
KnobGuiString::mergeFormat(const QTextCharFormat & fmt)
{
    QTextCursor cursor = _textEdit->textCursor();

    if ( cursor.hasSelection() ) {
        cursor.mergeCharFormat(fmt);
        _textEdit->mergeCurrentCharFormat(fmt);
    }
}

void
KnobGuiString::colorFontButtonClicked()
{
    assert(_textEdit);
    QColorDialog dialog(getGui());
    dialog.setOption(QColorDialog::DontUseNativeDialog);
    QObject::connect( &dialog, SIGNAL(currentColorChanged(QColor)), this, SLOT(updateFontColorIcon(QColor)) );
    dialog.setCurrentColor(_fontColor.isValid() ? _fontColor : QColor(Qt::black));
    const ModalDialogOutcomeEnum outcome = runModalWhileOwnersAlive(dialog, { this, _textEdit });
    if (outcome == eModalDialogOutcomeOwnerDestroyed) {
        return;
    }
    KnobStringPtr knob = _knob.lock();
    if ((outcome == eModalDialogOutcomeAccepted) && knob) {
        _fontColor = dialog.currentColor();

        QString text = valueWithFontTag();
        findReplaceColorName(text, _fontColor);
        pushUndoCommand( new KnobUndoCommand<std::string>( shared_from_this(), knob->getValue(0), text.toStdString() ) );
    }
    updateFontColorIcon(_fontColor);
}

// The opening tag is bounded so that a <font color> the user typed inside the label body is
// never mistaken for, or rewritten as, the label-wide colour.
static int
outerFontTagEnd(const QString& text,
                int fontTagStart)
{
    return text.indexOf(QLatin1Char('>'), fontTagStart);
}

static QString
attributeValueInTag(const QString& text,
                    const QString& attribute,
                    int tagStart,
                    int tagEnd,
                    int* valueStart)
{
    const int attrPos = text.indexOf(attribute, tagStart);
    if ((attrPos == -1) || (attrPos > tagEnd)) {
        *valueStart = -1;

        return QString();
    }
    *valueStart = attrPos + attribute.size();
    const int valueEnd = text.indexOf(QLatin1Char('"'), *valueStart);
    if ((valueEnd == -1) || (valueEnd > tagEnd)) {
        *valueStart = -1;

        return QString();
    }

    return text.mid(*valueStart, valueEnd - *valueStart);
}

bool
KnobGuiString::parseFontTagAttributes(const QString& text,
                                      int* fontSize,
                                      QString* colorName,
                                      QString* family)
{
    const QString sizeTag = QString::fromUtf8(kFontSizeTag);
    const int tagStart = text.indexOf(sizeTag);
    if (tagStart == -1) {
        return false;
    }
    const int tagEnd = outerFontTagEnd(text, tagStart);
    if (tagEnd == -1) {
        return false;
    }

    QString sizeString;
    for (int i = tagStart + sizeTag.size(); i < tagEnd && text.at(i).isDigit(); ++i) {
        sizeString.append(text.at(i));
    }
    *fontSize = sizeString.toInt();

    int valueStart;
    *colorName = attributeValueInTag(text, QString::fromUtf8(kFontColorTag), tagStart, tagEnd, &valueStart);
    *family = attributeValueInTag(text, QString::fromUtf8(kFontFaceTag), tagStart, tagEnd, &valueStart);

    return true;
}

void
KnobGuiString::findReplaceColorName(QString& text,
                                    const QColor& color)
{
    const QString sizeTag = QString::fromUtf8(kFontSizeTag);
    const int tagStart = text.indexOf(sizeTag);
    if (tagStart == -1) {
        return;
    }
    const int tagEnd = outerFontTagEnd(text, tagStart);
    if (tagEnd == -1) {
        return;
    }

    int valueStart;
    const QString currentColor = attributeValueInTag(text, QString::fromUtf8(kFontColorTag), tagStart, tagEnd, &valueStart);
    if (valueStart != -1) {
        text.replace(valueStart, currentColor.size(), userFontColorName(color));

        return;
    }

    // kFontSizeTag includes "<font ", so the colour has to follow the size attribute for the
    // tag to stay findable; this also keeps the attribute order makeFontTag() writes.
    const int sizeValueEnd = text.indexOf(QLatin1Char('"'), tagStart + sizeTag.size());
    if ((sizeValueEnd == -1) || (sizeValueEnd > tagEnd)) {
        return;
    }
    text.insert(sizeValueEnd + 1, QString::fromUtf8(" " kFontColorTag) + userFontColorName(color) + QString::fromUtf8("\""));
}

void
KnobGuiString::italicChanged(bool toggled)
{
    KnobStringPtr knob = _knob.lock();
    QString text = valueWithFontTag();
    //find the first font tag
    QString toFind = QString::fromUtf8(kFontSizeTag);
    int i = text.indexOf(toFind);

    assert(i != -1);

    ///search before i
    toFind = QString::fromUtf8(kItalicStartTag);
    int foundItalic = text.lastIndexOf(toFind, i);
    assert( (toggled && foundItalic == -1) || (!toggled && foundItalic != -1) );
    if (!toggled) {
        text.remove( foundItalic, toFind.size() );
        toFind = QString::fromUtf8(kItalicEndTag);
        foundItalic = text.lastIndexOf(toFind);
        assert(foundItalic != -1);
        text.remove( foundItalic, toFind.size() );
    } else {
        int foundBold = text.lastIndexOf(QString::fromUtf8(kBoldStartTag), i);
        assert( (foundBold == -1 && !_boldActivated) || (foundBold != -1 && _boldActivated) );

        ///if bold is activated, insert prior to bold
        if (foundBold != -1) {
            foundBold = foundBold == 0 ? 0 : foundBold - 1;
            text.insert( foundBold, QString::fromUtf8(kItalicStartTag) );
        } else {
            //there's no bold
            i = i == 0 ? 0 : i - 1;
            text.insert( i, QString::fromUtf8(kItalicStartTag) );
        }
        text.append( QString::fromUtf8(kItalicEndTag) ); //< this is always the last tag
    }
    _italicActivated = toggled;
    pushUndoCommand( new KnobUndoCommand<std::string>( shared_from_this(), knob->getValue(0), text.toStdString() ) );
}

QString
KnobGuiString::removeNatronHtmlTag(QString text)
{
    ///we also remove any custom data added by natron so the user doesn't see it
    int startCustomData = text.indexOf( QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START) );

    if (startCustomData != -1) {
        QString endTag( QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END) );
        int endCustomData = text.indexOf(endTag, startCustomData);
        assert(endCustomData != -1);
        endCustomData += endTag.size();
        text.remove(startCustomData, endCustomData - startCustomData);
    }

    return text;
}

QString
KnobGuiString::getNatronHtmlTagContent(QString text)
{
    QString label = removeAutoAddedHtmlTags(text, false);
    QString startTag = QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START);
    int startCustomData = label.indexOf(startTag);

    if (startCustomData != -1) {
        QString endTag = QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END);
        int endCustomData = label.indexOf(endTag, startCustomData);
        assert(endCustomData != -1);
        label = label.remove( endCustomData, endTag.size() );
        label = label.remove( startCustomData, startTag.size() );
    }

    return label;
}

QString
KnobGuiString::removeAutoAddedHtmlTags(QString text,
                                       bool removeNatronTag)
{
    QString toFind = QString::fromUtf8(kFontSizeTag);
    int i = text.indexOf(toFind);
    bool foundFontStart = i != -1;
    QString boldStr = QString::fromUtf8(kBoldStartTag);
    int foundBold = text.lastIndexOf(boldStr, i);

    ///Assert removed: the knob might be linked from elsewhere and the button might not have been pressed.
    //assert((foundBold == -1 && !_boldActivated) || (foundBold != -1 && _boldActivated));

    if (foundBold != -1) {
        text.remove( foundBold, boldStr.size() );
        boldStr = QString::fromUtf8(kBoldEndTag);
        foundBold = text.lastIndexOf(boldStr);
        assert(foundBold != -1);
        text.remove( foundBold, boldStr.size() );
    }

    ///refresh the index
    i = text.indexOf(toFind);

    QString italStr = QString::fromUtf8(kItalicStartTag);
    int foundItal = text.lastIndexOf(italStr, i);

    //Assert removed: the knob might be linked from elsewhere and the button might not have been pressed.
    // assert((_italicActivated && foundItal != -1) || (!_italicActivated && foundItal == -1));

    if (foundItal != -1) {
        text.remove( foundItal, italStr.size() );
        italStr = QString::fromUtf8(kItalicEndTag);
        foundItal = text.lastIndexOf(italStr);
        assert(foundItal != -1);
        text.remove( foundItal, italStr.size() );
    }

    ///refresh the index
    i = text.indexOf(toFind);

    QString endTag = QString::fromUtf8("\">");
    int foundEndTag = text.indexOf(endTag, i);
    foundEndTag += endTag.size();
    if (foundFontStart) {
        ///remove the whole font tag
        text.remove(i, foundEndTag - i);
    }

    endTag = QString::fromUtf8(kFontEndTag);
    foundEndTag = text.lastIndexOf(endTag);
    assert( (foundEndTag != -1 && foundFontStart) || !foundFontStart );
    if (foundEndTag != -1) {
        text.remove( foundEndTag, endTag.size() );
    }

    ///we also remove any custom data added by natron so the user doesn't see it
    if (removeNatronTag) {
        return removeNatronHtmlTag(text);
    } else {
        return text;
    }
} // removeAutoAddedHtmlTags

void
KnobGuiString::updateGUI(int /*dimension*/)
{
    KnobStringPtr knob = _knob.lock();
    std::string value = knob->getValue(0);

    if (_kernelEdit) {
        if (_kernelMirrorTimer) {
            _kernelMirrorTimer->stop();
        }
        _kernelMirrorFrom.clear();
        _kernelEdit->setCodeText(QString::fromUtf8(value.c_str()));
        if (_kernelWindow) {
            _kernelWindow->editor()->setCodeText(_kernelEdit->toPlainText());
        }
    } else if (knob->isMultiLine()) {
        assert(_textEdit);
        _textEdit->blockSignals(true);
        QTextCursor cursor = _textEdit->textCursor();
        int pos = cursor.position();
        int selectionStart = cursor.selectionStart();
        int selectionEnd = cursor.selectionEnd();
        QString txt = QString::fromUtf8( value.c_str() );
        if ( knob->usesRichText() ) {
            txt = removeAutoAddedHtmlTags(txt);
        }

        if ( knob->isCustomHTMLText() ) {
            _textEdit->setHtml(txt);
        } else {
            _textEdit->setPlainText(txt);
        }

        if ( pos < txt.size() ) {
            cursor.setPosition(pos);
        } else {
            cursor.movePosition(QTextCursor::End);
        }

        ///restore selection
        cursor.setPosition(selectionStart);
        cursor.setPosition(selectionEnd, QTextCursor::KeepAnchor);

        _textEdit->setTextCursor(cursor);
        _textEdit->blockSignals(false);
    } else if (knob->isLabel()) {
        onLabelChanged();

        // If the knob has a label as an icon, set the content of the knob into a label
        const std::string& iconFilePath = knob->getIconLabel();
        if ( _label && !iconFilePath.empty() ) {
            QString txt = QString::fromUtf8( knob->getValue().c_str() );
            txt.replace( QLatin1String("\n"), QLatin1String("<br>") );
            _label->setText(txt);
        }
    } else {
        assert(_lineEdit);
        _lineEdit->setText( QString::fromUtf8( value.c_str() ) );
    }
} // KnobGuiString::updateGUI

void
KnobGuiString::_hide()
{
    KnobStringPtr knob = _knob.lock();

    if (_kernelEdit) {
        _kernelEdit->hide();
        _kernelFind->hide();
        _kernelHandle->hide();
        _kernelStatus->hide();
    } else if (knob->isMultiLine()) {
        assert(_textEdit);
        _textEdit->hide();
    } else if (knob->isLabel()) {
        if (_label) {
            _label->hide();
        }
    } else {
        assert(_lineEdit);
        _lineEdit->hide();
        if (_pickPrimsButton) {
            _pickPrimsButton->hide();
        }
        if (_primToolsButton) {
            _primToolsButton->hide();
        }
        if (_geoGroupMenuButton) {
            _geoGroupMenuButton->hide();
        }
        if (_geoSelectButton) {
            _geoSelectButton->hide();
        }
    }
}

void
KnobGuiString::_show()
{
    KnobStringPtr knob = _knob.lock();

    if (_kernelEdit) {
        KnobGui::showWidget(_kernelEdit);
        KnobGui::showWidget(_kernelHandle);
        KnobGui::showWidget(_kernelStatus);
    } else if (knob->isMultiLine()) {
        assert(_textEdit);
        KnobGui::showWidget(_textEdit);
    } else if (knob->isLabel()) {
        if (_label) {
            KnobGui::showWidget(_label);
        }
    } else {
        assert(_lineEdit);
        KnobGui::showWidget(_lineEdit);
        if (_pickPrimsButton) {
            KnobGui::showWidget(_pickPrimsButton);
        }
        if (_primToolsButton) {
            _primToolsButton->show();
        }
        if (_geoGroupMenuButton) {
            _geoGroupMenuButton->show();
        }
        if (_geoSelectButton) {
            _geoSelectButton->show();
        }
    }
}

void
KnobGuiString::setEnabled()
{
    KnobStringPtr knob = _knob.lock();
    bool b = knob->isEnabled(0)  &&  knob->getExpression(0).empty();

    if (_kernelEdit) {
        _kernelEdit->setReadOnlyNatron(!b);
        syncKernelWindowState();
    } else if (knob->isMultiLine()) {
        assert(_textEdit);
        //_textEdit->setEnabled(b);
        //_textEdit->setReadOnly(!b);
        if ( !knob->isCustomHTMLText() ) {
            _textEdit->setReadOnlyNatron(!b);
        }
    } else if (knob->isLabel()) {
        if (_label) {
            _label->setEnabled(b);
        }
    } else {
        assert(_lineEdit);
        //_lineEdit->setEnabled(b);
        if ( !knob->isCustomKnob() ) {
            _lineEdit->setReadOnly_NoFocusRect(!b);
        }
        if (_pickPrimsButton) {
            _pickPrimsButton->setEnabled(b && !knob->isSlave(0));
        }
        if (_geoGroupMenuButton) {
            _geoGroupMenuButton->setEnabled(b && !knob->isSlave(0));
        }
        if (_geoSelectButton) {
            _geoSelectButton->setEnabled(b && !knob->isSlave(0));
        }
    }
}

void
KnobGuiString::reflectAnimationLevel(int /*dimension*/,
                                     AnimationLevelEnum level)
{
    KnobStringPtr knob = _knob.lock();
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

    if (_kernelEdit) {
        _kernelEdit->setAnimation(value);
        syncKernelWindowState();
    } else if (knob->isMultiLine()) {
        assert(_textEdit);
        _textEdit->setAnimation(value);
    } else if (knob->isLabel()) {
        //assert(_label);
    } else {
        assert(_lineEdit);
        _lineEdit->setAnimation(value);
    }
}

void
KnobGuiString::setReadOnly(bool readOnly,
                           int /*dimension*/)
{
    KnobStringPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    if (_kernelEdit) {
        _kernelEdit->setReadOnlyNatron(readOnly);
        syncKernelWindowState();
    } else if (_textEdit) {
        if ( !knob->isCustomHTMLText() ) {
            _textEdit->setReadOnlyNatron(readOnly);
        }
    } else if (_lineEdit) {
        if ( !knob->isCustomKnob() ) {
            _lineEdit->setReadOnly_NoFocusRect(readOnly);
        }
    }
}

void
KnobGuiString::setDirty(bool dirty)
{
    if (_kernelEdit) {
        _kernelEdit->setDirty(dirty);
        syncKernelWindowState();
    } else if (_textEdit) {
        _textEdit->setDirty(dirty);
    } else if (_lineEdit) {
        _lineEdit->setDirty(dirty);
    }
}

KnobIPtr
KnobGuiString::getKnob() const
{
    return _knob.lock();
}

void
KnobGuiString::reflectExpressionState(int /*dimension*/,
                                      bool hasExpr)
{
    KnobStringPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    bool isEnabled = knob->isEnabled(0);

    if (_kernelEdit) {
        _kernelEdit->setAnimation(3);
        _kernelEdit->setReadOnlyNatron(hasExpr || !isEnabled);
        syncKernelWindowState();
    } else if (_textEdit) {
        _textEdit->setAnimation(3);
        if ( !knob->isCustomHTMLText() ) {
            _textEdit->setReadOnlyNatron(hasExpr || !isEnabled);
        }
    } else if (_lineEdit) {
        _lineEdit->setAnimation(3);
        _lineEdit->setReadOnly_NoFocusRect(hasExpr || !isEnabled);
    }
}

void
KnobGuiString::updateToolTip()
{
    if ( hasToolTip() ) {
        QString tt = toolTip();
        if (_kernelEdit) {
            QKeySequence seq(Qt::CTRL | Qt::Key_Return);
            tt += tr("Use %1 to validate changes made to the text.").arg(seq.toString(QKeySequence::NativeText));
            _kernelEdit->setToolTip(tt);
        } else if (_textEdit) {
            KnobStringPtr knob = _knob.lock();
            if (!knob) {
                return;
            }
            bool useRichText = knob->usesRichText();
            if (useRichText) {
                tt += tr("This text area supports html encoding. "
                         "Please check <a href=http://qt-project.org/doc/qt-5/richtext-html-subset.html>Qt website</a> for more info.");
            }
            QKeySequence seq(Qt::CTRL | Qt::Key_Return);
            tt += tr("Use %1 to validate changes made to the text.").arg( seq.toString(QKeySequence::NativeText) );
            _textEdit->setToolTip(tt);
        } else if (_lineEdit) {
            _lineEdit->setToolTip(tt);
        } else if (_label) {
            _label->setToolTip(tt);
        }
    }
}

void
KnobGuiString::reflectModificationsState()
{
    KnobStringPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    bool hasModif = knob->hasModifications();

    if (_lineEdit) {
        _lineEdit->setAltered(!hasModif);
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KnobGuiString.cpp"
