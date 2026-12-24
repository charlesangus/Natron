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

#include "KernelCodeEdit.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QFont>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/KnobTypes.h"
#include "Engine/Settings.h"

#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiMacros.h"
#include "Gui/KernelSyntaxHighlighter.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobWidgetDnD.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kIndentWidth = 4;
const int kMinAutoLines = 8;
const int kMaxAutoLines = 25;
const int kMinDraggedLines = 3;
const int kHandleHeight = 8;

QString
leadingWhitespace(const QString& s)
{
    int n = 0;
    while (n < s.size() && (s.at(n) == QLatin1Char(' ') || s.at(n) == QLatin1Char('\t'))) {
        ++n;
    }

    return s.left(n);
}
}

KernelCodeEdit::KernelCodeEdit(const KnobGuiPtr& knob,
                               QWidget* parent)
    : LineNumberedPlainTextEdit(parent)
    , _animation(0)
    , _readOnlyNatron(false)
    , _dirty(false)
    , _hasChanged(false)
    , _settingText(false)
    , _explicitHeight(0)
    , _dnd(KnobWidgetDnD::create(knob, 0, this))
{
    setObjectName(QString::fromUtf8("kernelCodeEdit"));
    setLineWrapMode(QPlainTextEdit::NoWrap);
    applyEditorFont();
    const KnobStringPtr stringKnob = std::dynamic_pointer_cast<KnobString>(knob->getKnob());
    new KernelSyntaxHighlighter(document(), stringKnob ? stringKnob->getKernelContext() : std::string());
    QObject::connect(this, &QPlainTextEdit::textChanged, this, [this]() {
        if (!_settingText) {
            _hasChanged = true;
        }
    });
    QObject::connect(this, &QPlainTextEdit::blockCountChanged, this, [this]() {
        updateHeight();
    });
    updateHeight();
}

KernelCodeEdit::~KernelCodeEdit()
{
}

void
KernelCodeEdit::applyEditorFont()
{
    Settings* s = appPTR->getCurrentSettings().get();
    QFont font(QString::fromUtf8(s->getSEFontFamily().c_str()), s->getSEFontSize());

    font.setStyleHint(QFont::Monospace);
    if (!font.exactMatch()) {
        font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    }
    setFont(font);
    setTabStopDistance(kIndentWidth * fontMetrics().horizontalAdvance(QLatin1Char(' ')));
    updateHeight();
}

int
KernelCodeEdit::minimumAutoLines()
{
    return kMinAutoLines;
}

int
KernelCodeEdit::maximumAutoLines()
{
    return kMaxAutoLines;
}

int
KernelCodeEdit::autoHeight() const
{
    const int lines = qBound(kMinAutoLines, blockCount(), kMaxAutoLines);

    // The scroll bar extent is always counted so the height does not jump when a long line makes
    // the horizontal bar appear.
    return lines * fontMetrics().lineSpacing() + qRound(2 * document()->documentMargin()) + 2 * frameWidth() + style()->pixelMetric(QStyle::PM_ScrollBarExtent);
}

void
KernelCodeEdit::updateHeight()
{
    int height = autoHeight();

    if (_explicitHeight > 0) {
        height = qMax(_explicitHeight, kMinDraggedLines * fontMetrics().lineSpacing() + 2 * frameWidth());
    }
    setFixedHeight(height);
}

void
KernelCodeEdit::setExplicitHeight(int height)
{
    height = qMax(height, 0);
    if (height == _explicitHeight) {
        return;
    }
    _explicitHeight = height;
    updateHeight();
    Q_EMIT explicitHeightChanged(_explicitHeight);
}

void
KernelCodeEdit::changeEvent(QEvent* e)
{
    LineNumberedPlainTextEdit::changeEvent(e);
    if (e->type() == QEvent::FontChange) {
        updateHeight();
    }
}

void
KernelCodeEdit::setAnimation(int v)
{
    if (v != _animation) {
        _animation = v;
        // An unpolished widget gets the new state from its first polish.
        if (testAttribute(Qt::WA_WState_Polished)) {
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }
}

void
KernelCodeEdit::setReadOnlyNatron(bool ro)
{
    QPlainTextEdit::setReadOnly(ro);
    if (_readOnlyNatron != ro) {
        _readOnlyNatron = ro;
        if (testAttribute(Qt::WA_WState_Polished)) {
            style()->unpolish(this);
            style()->polish(this);
        }
        highlightCurrentLine();
        update();
    }
}

void
KernelCodeEdit::setDirty(bool b)
{
    if (_dirty != b) {
        _dirty = b;
        if (testAttribute(Qt::WA_WState_Polished)) {
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }
}

void
KernelCodeEdit::setCodeText(const QString& text)
{
    if (text == toPlainText()) {
        return;
    }
    QTextCursor cursor = textCursor();
    const int selectionStart = cursor.selectionStart();
    const int selectionEnd = cursor.selectionEnd();
    const int scroll = verticalScrollBar()->value();

    _settingText = true;
    setPlainText(text);
    _settingText = false;
    _hasChanged = false;

    const int size = text.size();
    cursor = textCursor();
    cursor.setPosition(qMin(selectionStart, size));
    cursor.setPosition(qMin(selectionEnd, size), QTextCursor::KeepAnchor);
    setTextCursor(cursor);
    verticalScrollBar()->setValue(scroll);
}

void
KernelCodeEdit::commitIfChanged()
{
    if (_hasChanged) {
        _hasChanged = false;
        Q_EMIT editingFinished();
    }
}

bool
KernelCodeEdit::autoIndentOnReturn()
{
    if (isReadOnly()) {
        return false;
    }
    QTextCursor cursor = textCursor();
    QTextCursor start(cursor);
    start.setPosition(cursor.selectionStart());
    const QString blockText = start.block().text();
    const int column = start.positionInBlock();
    const QString before = blockText.left(column);
    const QString indent = leadingWhitespace(blockText);
    const bool opensBlock = before.trimmed().endsWith(QLatin1Char('{'));

    QTextCursor end(cursor);
    end.setPosition(cursor.selectionEnd());
    const QString after = end.block().text().mid(end.positionInBlock());
    const bool closesBlock = opensBlock && after.trimmed().startsWith(QLatin1Char('}'));

    cursor.beginEditBlock();
    cursor.insertText(QLatin1Char('\n') + indent + (opensBlock ? QString(kIndentWidth, QLatin1Char(' ')) : QString()));
    if (closesBlock) {
        const int caret = cursor.position();
        cursor.insertText(QLatin1Char('\n') + indent);
        cursor.setPosition(caret);
    }
    cursor.endEditBlock();
    setTextCursor(cursor);
    ensureCursorVisible();

    return true;
}

void
KernelCodeEdit::keyPressEvent(QKeyEvent* e)
{
    _dnd->keyPress(e);
    const bool isReturn = (e->key() == Qt::Key_Return) || (e->key() == Qt::Key_Enter);
    if (isReturn && modCASIsControl(e)) {
        commitIfChanged();
        e->accept();

        return;
    }
    if (isReturn && ((e->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) && autoIndentOnReturn()) {
        e->accept();

        return;
    }
    QPlainTextEdit::keyPressEvent(e);
}

void
KernelCodeEdit::keyReleaseEvent(QKeyEvent* e)
{
    _dnd->keyRelease(e);
    QPlainTextEdit::keyReleaseEvent(e);
}

void
KernelCodeEdit::focusInEvent(QFocusEvent* e)
{
    _dnd->focusIn();
    QPlainTextEdit::focusInEvent(e);
}

void
KernelCodeEdit::focusOutEvent(QFocusEvent* e)
{
    _dnd->focusOut();
    commitIfChanged();
    QPlainTextEdit::focusOutEvent(e);
}

void
KernelCodeEdit::enterEvent(QEnterEvent* e)
{
    _dnd->mouseEnter(e);
    QPlainTextEdit::enterEvent(e);
}

void
KernelCodeEdit::leaveEvent(QEvent* e)
{
    _dnd->mouseLeave(e);
    QPlainTextEdit::leaveEvent(e);
}

void
KernelCodeEdit::mousePressEvent(QMouseEvent* e)
{
    if (!_dnd->mousePress(e)) {
        QPlainTextEdit::mousePressEvent(e);
    }
}

void
KernelCodeEdit::mouseMoveEvent(QMouseEvent* e)
{
    if (!_dnd->mouseMove(e)) {
        QPlainTextEdit::mouseMoveEvent(e);
    }
}

void
KernelCodeEdit::mouseReleaseEvent(QMouseEvent* e)
{
    _dnd->mouseRelease(e);
    QPlainTextEdit::mouseReleaseEvent(e);
}

void
KernelCodeEdit::dragEnterEvent(QDragEnterEvent* e)
{
    if (!_dnd->dragEnter(e)) {
        QPlainTextEdit::dragEnterEvent(e);
    }
}

void
KernelCodeEdit::dragMoveEvent(QDragMoveEvent* e)
{
    if (!_dnd->dragMove(e)) {
        QPlainTextEdit::dragMoveEvent(e);
    }
}

void
KernelCodeEdit::dropEvent(QDropEvent* e)
{
    if (!_dnd->drop(e)) {
        QPlainTextEdit::dropEvent(e);
    }
}

KernelCodeResizeHandle::KernelCodeResizeHandle(KernelCodeEdit* editor,
                                               QWidget* parent)
    : QFrame(parent)
    , _editor(editor)
    , _dragging(false)
    , _pressGlobalY(0)
    , _pressHeight(0)
{
    setObjectName(QString::fromUtf8("kernelCodeResizeHandle"));
    setCursor(Qt::SizeVerCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(tr("Drag to resize the editor. Double-click to size it to its code."));
}

KernelCodeResizeHandle::~KernelCodeResizeHandle()
{
}

int
KernelCodeResizeHandle::editorHeight() const
{
    return _editor->height();
}

void
KernelCodeResizeHandle::setEditorHeight(int height)
{
    _editor->setExplicitHeight(height);
}

QSize
KernelCodeResizeHandle::sizeHint() const
{
    return QSize(0, kHandleHeight);
}

void
KernelCodeResizeHandle::paintEvent(QPaintEvent* /*e*/)
{
    QPainter p(this);
    const QColor grip = palette().color(QPalette::Mid);
    const int cx = width() / 2;
    const int cy = height() / 2;

    p.setPen(grip);
    p.drawLine(cx - 12, cy - 1, cx + 12, cy - 1);
    p.drawLine(cx - 12, cy + 1, cx + 12, cy + 1);
}

void
KernelCodeResizeHandle::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        QFrame::mousePressEvent(e);

        return;
    }
    _dragging = true;
    _pressGlobalY = e->globalPosition().toPoint().y();
    _pressHeight = _editor->height();
    e->accept();
}

void
KernelCodeResizeHandle::mouseMoveEvent(QMouseEvent* e)
{
    if (!_dragging) {
        QFrame::mouseMoveEvent(e);

        return;
    }
    _editor->setExplicitHeight(_pressHeight + e->globalPosition().toPoint().y() - _pressGlobalY);
    e->accept();
}

void
KernelCodeResizeHandle::mouseReleaseEvent(QMouseEvent* e)
{
    _dragging = false;
    QFrame::mouseReleaseEvent(e);
}

void
KernelCodeResizeHandle::mouseDoubleClickEvent(QMouseEvent* e)
{
    _editor->setExplicitHeight(0);
    e->accept();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KernelCodeEdit.cpp"
