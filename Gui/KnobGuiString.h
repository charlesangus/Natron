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

#ifndef Gui_KnobGuiString_h
#define Gui_KnobGuiString_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector> // KnobGuiInt
#include <list>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QMimeData>
#include <QObject>
#include <QPointer>
#include <QStyledItemDelegate>
#include <QTextEdit>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/GlobalDefines.h"
#include "Global/QtCompat.h"

#include "Engine/EngineFwd.h"
#include "Engine/Knob.h"
#include "Engine/Singleton.h"

#include "Gui/AnimatedCheckBox.h"
#include "Gui/CurveSelection.h"
#include "Gui/GuiFwd.h"
#include "Gui/KnobGui.h"
#include "Gui/Label.h"
#include "Gui/LineEdit.h"
#include "Gui/SceneSelectionActions.h"

class QLabel;
class QTimer;

NATRON_NAMESPACE_ENTER

class KernelCodeEdit;
class KernelCodeWindow;
class KernelCodeResizeHandle;
class KernelCodeStatusLine;
class KernelFindBar;

class AnimatingTextEdit
    : public QTextEdit
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON
    // properties
    Q_PROPERTY(int animation READ getAnimation WRITE setAnimation)
    Q_PROPERTY(bool readOnlyNatron READ isReadOnlyNatron WRITE setReadOnlyNatron)
    Q_PROPERTY(bool dirty READ getDirty WRITE setDirty)

public:

    AnimatingTextEdit(const KnobGuiPtr& knob,
                      int dimension,
                      QWidget* parent = 0);

    virtual ~AnimatingTextEdit();

    int getAnimation() const
    {
        return animation;
    }

    void setAnimation(int v);

    bool isReadOnlyNatron() const
    {
        return readOnlyNatron;
    }

    void setReadOnlyNatron(bool ro);

    void setReadOnly(bool ro);

    bool getDirty() const
    {
        return dirty;
    }

    void setDirty(bool b);

Q_SIGNALS:

    void editingFinished();

private:

    virtual void focusOutEvent(QFocusEvent* e) OVERRIDE;
    virtual void focusInEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE;
    virtual void paintEvent(QPaintEvent* e) OVERRIDE;
    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void dragEnterEvent(QDragEnterEvent* e) OVERRIDE FINAL;
    virtual void dragMoveEvent(QDragMoveEvent* e) OVERRIDE FINAL;
    virtual void dropEvent(QDropEvent* e) OVERRIDE FINAL;

private:
    int animation;
    bool readOnlyNatron; //< to bypass the readonly property of Qt that is bugged
    bool _hasChanged;
    bool dirty;
    KnobWidgetDnDPtr _dnd;
};

class KnobLineEdit
    : public LineEdit
{
public:
    KnobLineEdit(const KnobGuiPtr& knob,
                 int dimension,
                 QWidget* parent = 0);

    virtual ~KnobLineEdit();

private:

    virtual void focusInEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void focusOutEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void dragEnterEvent(QDragEnterEvent* e) OVERRIDE FINAL;
    virtual void dragMoveEvent(QDragMoveEvent* e) OVERRIDE FINAL;
    virtual void dropEvent(QDropEvent* e) OVERRIDE FINAL;

private:
    // Whether mime carries prims the knob takes.
    bool acceptsPrimPaths(const QMimeData* mime) const;

    KnobGuiWPtr _knobGui;
    KnobWidgetDnDPtr _dnd;
};

/*****************************/
class KnobGuiString
    : public KnobGui
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static KnobGui * BuildKnobGui(KnobIPtr knob,
                                  KnobGuiContainerI *container)
    {
        return new KnobGuiString(knob, container);
    }

    KnobGuiString(KnobIPtr knob,
                  KnobGuiContainerI *container);

    virtual ~KnobGuiString() OVERRIDE;

    bool isLabelOnSameColumn() const OVERRIDE FINAL;

    virtual void removeSpecificGui() OVERRIDE FINAL;

    virtual KnobIPtr getKnob() const OVERRIDE FINAL;

    virtual std::string getDescriptionLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Whether the knob takes scene prims dropped on its field.
    bool acceptsPrimPaths() const;

    // Sets the knob to the dropped prims as its prim path hint says, in one undo step.
    void dropPrimPaths(const QStringList& paths);

    // Writes the viewer's selected prims into the knob as edit says, in one undo step.
    void editPrimPaths(SceneSelectionActions::PrimEditEnum edit);

    // Arms the viewer pick for this knob; Enter there writes the selection as dropPrimPaths() does.
    void armPrimPick();

    // Whether the knob holds a geometry group pattern the group helpers may write.
    bool acceptsGeoGroup() const;

    // Replaces the field with term, or appends it when append and the field lacks it, in one undo step.
    void pickGeoGroupTerm(const QString& term, bool append);

private:
    // Sets the knob to newText in one undo step when it differs.
    void writePrimText(const std::string& newText);

    void createGeoGroupButtons(QHBoxLayout* layout);

    // Opens the menu of the groups of the geometry the knob's input last output.
    void openGeoGroupMenu();

    // Reselects the knob's group in the 3D view.
    void selectGeoGroupInViewer();

    void createNameMenuButton(QHBoxLayout* layout);

    // Opens the menu of the names the knob's provider lists, filled when its reply comes.
    void openNameMenu();

    // Replaces the field with name in one undo step.
    void pickName(const QString& name);

public:
public Q_SLOTS:

    ///if the knob is not multiline
    void onLineChanged();

    ///if the knob is multiline
    void onTextChanged();

    void onKernelEditHeightChanged(int height);

    void onKernelExpandRequested();

    ///if the knob is multiline
    void onCurrentFontChanged(const QFont & font);

    ///if the knob is multiline
    void onFontSizeChanged(double size);

    ///is bold activated
    void boldChanged(bool toggled);

    ///is italic activated
    void italicChanged(bool toggled);

    void colorFontButtonClicked();

    // Opens the prim picker over the node's input scene.
    void onPickPrimsClicked();

    // Opens the menu of selection actions.
    void onPrimToolsClicked();

    // Selects the prims the knob's value matches in the viewer and the Scene Graph panel.
    void onSelectMatches();

    void updateFontColorIcon(const QColor & color);

    ///this is a big hack: the html parser builtin QGraphicsTextItem should do this for us...but it doesn't seem to take care
    ///of the font size.
    static void parseFont(const QString & s, QFont* f, QColor* color);
    static void findReplaceColorName(QString& text, const QColor& color);

    // Reads the attributes of the first <font size=...> tag only; returns false if there is none.
    static bool parseFontTagAttributes(const QString& text, int* fontSize, QString* colorName, QString* family);
    static QString userFontColorName(const QColor& color);
    static bool isAutomaticLabelFontColorName(const QString& colorName);
    static QString makeFontTag(const QString& family, int fontSize, const QColor& color);
    static QString decorateTextWithFontTag(const QString& family, int fontSize, const QColor& color, const QString& text);
    static QString removeNatronHtmlTag(QString text);
    static QString getNatronHtmlTagContent(QString text);

    /**
     * @brief The goal here is to remove all the tags added automatically by Natron (like font color,size family etc...)
     * so the user does not see them in the user interface. Those tags are  present in the internal value held by the knob.
     **/
    static QString removeAutoAddedHtmlTags(QString text, bool removeNatronTag = true);

private:

    virtual bool shouldAddStretch() const OVERRIDE { return false; }

    void syncKernelWindowState();
    void queueKernelMirror(KernelCodeEdit* from);
    void flushKernelMirror();

    virtual void createWidget(QHBoxLayout* layout) OVERRIDE FINAL;
    virtual void _hide() OVERRIDE FINAL;
    virtual void _show() OVERRIDE FINAL;
    virtual void setEnabled() OVERRIDE FINAL;
    virtual void updateGUI(int dimension) OVERRIDE FINAL;
    virtual void setDirty(bool dirty) OVERRIDE FINAL;
    virtual void reflectAnimationLevel(int dimension, AnimationLevelEnum level) OVERRIDE FINAL;
    virtual void setReadOnly(bool readOnly, int dimension) OVERRIDE FINAL;
    virtual void reflectExpressionState(int dimension, bool hasExpr) OVERRIDE FINAL;
    virtual void updateToolTip() OVERRIDE FINAL;
    virtual void reflectModificationsState() OVERRIDE FINAL;

    void mergeFormat(const QTextCharFormat & fmt);

    void restoreTextInfoFromString();

    QString valueWithFontTag() const;

    QString addHtmlTags(QString text) const;

    /**
     * @brief Removes the prepending and appending '\n' and ' ' from str except for the last character.
     **/
    static QString stripWhitespaces(const QString & str);

    NodePtr getNode() const;

private:
    KnobLineEdit *_lineEdit; //< if single line
    Button* _pickPrimsButton; //< if single line with a prim path hint
    Button* _primToolsButton; //< if single line with a prim path hint
    QMenu* _primToolsMenu;
    Button* _geoGroupMenuButton; //< if single line with a geometry group hint
    Button* _geoSelectButton; //< if single line with a geometry group hint
    GeoGroupMenu* _geoGroupMenu;
    Button* _nameMenuButton; //< if single line with a name menu provider
    KnobNameMenu* _nameMenu;
    // Tells the reply of the latest opening of the name menu from those of earlier ones.
    int _nameMenuRequest;
    Label* _label; // if label and the actual label is an icon
    QWidget* _container; //< only used when multiline is on
    QVBoxLayout* _mainLayout; //< only used when multiline is on
    AnimatingTextEdit* _textEdit; //< if multiline and not kernel code
    KernelCodeEdit* _kernelEdit; //< if kernel code
    KernelCodeResizeHandle* _kernelHandle; //< under _kernelEdit
    KernelFindBar* _kernelFind; //< between _kernelHandle and _kernelStatus
    QPointer<KernelCodeWindow> _kernelWindow; //< the pop-out of _kernelEdit while open
    KernelCodeStatusLine* _kernelStatus; //< the error line under _kernelFind
    QTimer* _kernelMirrorTimer; //< copies the edited text to the other editor after a pause
    QPointer<KernelCodeEdit> _kernelMirrorFrom; //< the editor whose text the timer copies
    QWidget* _richTextOptions;
    QHBoxLayout* _richTextOptionsLayout;
    QFontComboBox* _fontCombo;
    Button* _setBoldButton;
    Button* _setItalicButton;
    SpinBox* _fontSizeSpinBox;
    Button* _fontColorButton;
    int _fontSize;
    bool _boldActivated;
    bool _italicActivated;
    QString _fontFamily;
    QColor _fontColor;
    KnobStringWPtr _knob;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KnobGuiString_h
