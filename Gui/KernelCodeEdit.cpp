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
#include <algorithm>

#include <QApplication>
#include <QFont>
#include <QFontDatabase>
#include <QFuture>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHeaderView>
#include <QHelpEvent>
#include <QIcon>
#include <QKeyEvent>
#include <QList>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QWheelEvent>
#include <QtConcurrent/QtConcurrentRun>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EffectInstance.h"
#include "Engine/Kernel/KernelCatalogue.h"
#include "Engine/Kernel/KernelDiagnostics.h"
#include "Engine/KnobTypes.h"
#include "Engine/Settings.h"

#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiMacros.h"
#include "Gui/KernelCompletion.h"
#include "Gui/KernelSignaturePopup.h"
#include "Gui/KernelSyntaxHighlighter.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobWidgetDnD.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kIndentWidth = 4;
const int kMinAutoLines = 8;
const int kMaxAutoLines = 25;
const int kMinDraggedLines = 3;
const int kHandleHeight = 9;
const int kGripDots = 6;
const int kGripDotPitch = 5;
const int kStatusPadding = 2;
const int kMinFontSize = 6;
const int kMaxFontSize = 48;
const int kCompletionRows = 10;
const int kCompletionDetailWidth = 480;
const int kCompletionColumnPadding = 16;

QList<KernelCodeEdit*>&
liveEditors()
{
    static QList<KernelCodeEdit*> editors;

    return editors;
}

enum CharClass {
    eCharCode,
    eCharString,
    eCharComment
};

// One line as completion lexes it; startsInComment says the line opens inside a block comment.
QVector<char>
classifyLine(const QString& text,
             bool startsInComment)
{
    QVector<char> classes(text.size(), eCharCode);
    kernelLex(std::size_t(text.size()), [&text](std::size_t i) { return text.at(int(i)).unicode(); }, startsInComment, [&classes](std::size_t i, KernelCharClass c) { classes[int(i)] = c == KernelCharClass::eCode ? eCharCode : c == KernelCharClass::eComment ? eCharComment
                                                                                                                                                                                                                                                                 : eCharString; });

    return classes;
}

bool
startsInComment(const QTextBlock& block)
{
    return KernelSyntaxHighlighter::endsInComment(block.previous());
}

QVector<char>
classifyBlock(const QTextBlock& block)
{
    return classifyLine(block.text(), startsInComment(block));
}

QChar
partnerOf(QChar c)
{
    switch (c.unicode()) {
    case '(':
        return QLatin1Char(')');
    case '[':
        return QLatin1Char(']');
    case '{':
        return QLatin1Char('}');
    case ')':
        return QLatin1Char('(');
    case ']':
        return QLatin1Char('[');
    case '}':
        return QLatin1Char('{');
    default:
        return QChar();
    }
}

bool
isOpener(QChar c)
{
    return c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{');
}

bool
isCloser(QChar c)
{
    return c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}');
}

bool
isWordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_');
}

// The position of the bracket matching the one at pos, or -1. Only the lines between the two are
// classified, so the cost follows the distance to the partner, not the document.
int
findPartner(const QTextDocument* doc,
            int pos)
{
    QTextBlock block = doc->findBlock(pos);
    const QChar bracket = doc->characterAt(pos);
    const QChar partner = partnerOf(bracket);
    const int step = isOpener(bracket) ? 1 : -1;
    int depth = 0;
    int column = pos - block.position();

    while (block.isValid()) {
        const QString text = block.text();
        const QVector<char> classes = classifyBlock(block);
        for (int i = column; i >= 0 && i < text.size(); i += step) {
            if (classes.at(i) != eCharCode) {
                continue;
            }
            if (text.at(i) == bracket) {
                ++depth;
            } else if (text.at(i) == partner && --depth == 0) {
                return block.position() + i;
            }
        }
        block = step > 0 ? block.next() : block.previous();
        column = step > 0 ? 0 : block.length() - 2;
    }

    return -1;
}

QString
completionKindTag(KernelCompletionKind kind)
{
    switch (kind) {
    case KernelCompletionKind::eFunction:
        return KernelCodeEdit::tr("function");
    case KernelCompletionKind::eKeyword:
        return KernelCodeEdit::tr("keyword");
    case KernelCompletionKind::eType:
        return KernelCodeEdit::tr("type");
    case KernelCompletionKind::eVariable:
        return KernelCodeEdit::tr("variable");
    case KernelCompletionKind::eAttribute:
        return KernelCodeEdit::tr("attribute");
    case KernelCompletionKind::eParameter:
        return KernelCodeEdit::tr("parameter");
    }

    return QString();
}

// Whether a point of w is on screen, not clipped away by w or by a widget around it, such as a
// panel scrolled to show something else.
bool
pointShown(const QWidget* w,
           QPoint p)
{
    for (; w; w = w->parentWidget()) {
        if (!w->rect().contains(p)) {
            return false;
        }
        if (w->isWindow()) {
            break;
        }
        p = w->mapToParent(p);
    }

    return true;
}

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
    , _mirroring(false)
    , _explicitHeight(0)
    , _notifiedHeight(0)
    , _fillsHeight(false)
    , _expandButton(0)
    , _matchedBracket(-1)
    , _matchedPartner(-1)
    , _dnd(KnobWidgetDnD::create(knob, 0, this))
    , _diagnosisTimer(new QTimer(this))
    , _diagnosisGeneration(0)
    , _hasDiagnosedText(false)
    , _diagnosticLine(0)
    , _diagnosticColumn(0)
    , _findCaseSensitive(false)
    , _findBarShown(false)
    , _completionPopup(0)
    , _completionSources(new KernelCompletionSources)
    , _completionExplicit(false)
    , _completionBegin(0)
    , _completionEnd(0)
    , _signaturePopup(0)
    , _signatureSuspended(false)
    , _handlingKey(false)
    , _highlighter(0)
{
    setObjectName(QString::fromUtf8("kernelCodeEdit"));
    setLineWrapMode(QPlainTextEdit::NoWrap);
    applyEditorFont();
    const KnobStringPtr stringKnob = knob ? std::dynamic_pointer_cast<KnobString>(knob->getKnob()) : KnobStringPtr();
    _kernelContext = stringKnob ? stringKnob->getKernelContext() : std::string();
    _highlighter = new KernelSyntaxHighlighter(document(), _kernelContext);
    // A tool-tip window, like the node-name completer's list, shows without taking focus from the
    // editor, so typing keeps reaching the editor while the list is up.
    _completionPopup = new QTreeWidget(this);
    _completionPopup->setObjectName(QString::fromUtf8("kernelCompletionPopup"));
    _completionPopup->setWindowFlags(Qt::ToolTip);
    _completionPopup->setAttribute(Qt::WA_ShowWithoutActivating);
    _completionPopup->setFocusPolicy(Qt::NoFocus);
    _completionPopup->setColumnCount(3);
    _completionPopup->setHeaderHidden(true);
    _completionPopup->setRootIsDecorated(false);
    _completionPopup->setUniformRowHeights(true);
    _completionPopup->setAllColumnsShowFocus(true);
    _completionPopup->setSelectionMode(QAbstractItemView::SingleSelection);
    _completionPopup->setEditTriggers(QAbstractItemView::NoEditTriggers);
    _completionPopup->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _completionPopup->setTextElideMode(Qt::ElideRight);
    _completionPopup->header()->setStretchLastSection(true);
    QObject::connect(verticalScrollBar(), &QScrollBar::valueChanged, this, &KernelCodeEdit::followCompletionAnchor);
    QObject::connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, &KernelCodeEdit::followCompletionAnchor);
    _signaturePopup = new KernelSignaturePopup(this);
    QObject::connect(verticalScrollBar(), &QScrollBar::valueChanged, this, &KernelCodeEdit::followSignatureAnchor);
    QObject::connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, &KernelCodeEdit::followSignatureAnchor);
    QObject::connect(_completionPopup, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        _completionPopup->setCurrentItem(item);
        acceptCompletion();
    });
    QObject::connect(this, &QPlainTextEdit::textChanged, this, [this]() {
        if (!_settingText) {
            _hasChanged = true;
            Q_EMIT userTextChanged();
        }
        // A diagnosis still running was started for the text before this change.
        ++_diagnosisGeneration;
        if (_mirroring) {
            _diagnosisTimer->stop();
        } else {
            startDiagnosisTimer();
        }
    });
    _diagnosisTimer->setSingleShot(true);
    _diagnosisTimer->setInterval(300);
    QObject::connect(_diagnosisTimer, &QTimer::timeout, this, [this]() {
        runDiagnosis();
    });
    if (knob) {
        if (KnobIPtr k = knob->getKnob()) {
            EffectInstance* effect = dynamic_cast<EffectInstance*>(k->getHolder());
            if (const KernelSourceDiagnoser* diagnoser = dynamic_cast<const KernelSourceDiagnoser*>(effect)) {
                _diagnoser = std::shared_ptr<const KernelSourceDiagnoser>(effect->shared_from_this(), diagnoser);
            }
        }
    }
    QObject::connect(this, &QPlainTextEdit::blockCountChanged, this, [this]() {
        updateHeight();
    });
    QObject::connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this]() {
        updateBracketMatch();
        if (!_findPattern.isEmpty()) {
            Q_EMIT findStateChanged();
        }
        if (!_handlingKey) {
            refreshSignatureHelp(eSignatureFollow);
        }
    });
    QObject::connect(this, &QPlainTextEdit::textChanged, this, [this]() {
        if (!_findPattern.isEmpty()) {
            recomputeFindMatches();
        }
    });
    liveEditors().append(this);
    updateHeight();
    refreshCompletionSources();
}

KernelCodeEdit::~KernelCodeEdit()
{
    liveEditors().removeAll(this);
}

int
KernelCodeEdit::sharedFontSize()
{
    QSettings settings(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));

    return settings.value(QString::fromUtf8("KernelCodeEdit/fontSize"), 0).toInt();
}

void
KernelCodeEdit::setSharedFontSize(int size)
{
    QSettings settings(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
    const QString key = QString::fromUtf8("KernelCodeEdit/fontSize");

    if (size <= 0) {
        settings.remove(key);
    } else {
        settings.setValue(key, qBound(kMinFontSize, size, kMaxFontSize));
    }
    const QList<KernelCodeEdit*> editors = liveEditors();
    for (KernelCodeEdit* editor : editors) {
        editor->applyEditorFont();
    }
}

void
KernelCodeEdit::zoomFont(int step)
{
    hideSignatureHelp();
    setSharedFontSize(qBound(kMinFontSize, font().pointSize() + step, kMaxFontSize));
}

void
KernelCodeEdit::wheelEvent(QWheelEvent* e)
{
    hideCompletion();
    if ((e->modifiers() & Qt::ControlModifier) && e->angleDelta().y() != 0) {
        zoomFont(e->angleDelta().y() > 0 ? 1 : -1);
        e->accept();

        return;
    }
    LineNumberedPlainTextEdit::wheelEvent(e);
}

void
KernelCodeEdit::updateBracketMatch()
{
    QList<QTextEdit::ExtraSelection> selections = extraSelections();
    const QTextCursor cursor = textCursor();
    const QTextBlock block = cursor.block();
    const QString blockText = block.text();
    const int column = cursor.positionInBlock();

    _matchedBracket = -1;
    _matchedPartner = -1;
    if (!cursor.hasSelection() && !blockText.isEmpty()) {
        const QVector<char> classes = classifyBlock(block);
        const int candidates[2] = { column - 1, column };
        for (int candidate : candidates) {
            if (candidate < 0 || candidate >= blockText.size() || classes.at(candidate) != eCharCode) {
                continue;
            }
            const QChar c = blockText.at(candidate);
            if (!isOpener(c) && !isCloser(c)) {
                continue;
            }
            const int partner = findPartner(document(), block.position() + candidate);
            if (partner >= 0) {
                _matchedBracket = block.position() + candidate;
                _matchedPartner = partner;
                break;
            }
        }
    }
    for (int start : _findMatches) {
        QTextEdit::ExtraSelection selection;
        selection.format.setBackground(QColor(150, 120, 40));
        selection.cursor = textCursor();
        selection.cursor.setPosition(start);
        selection.cursor.setPosition(start + _findPattern.size(), QTextCursor::KeepAnchor);
        selections.append(selection);
    }
    if (_errorRange.hasSelection()) {
        QTextEdit::ExtraSelection selection;
        selection.format.setUnderlineStyle(QTextCharFormat::WaveUnderline);
        selection.format.setUnderlineColor(QColor(235, 60, 60));
        selection.cursor = _errorRange;
        selections.append(selection);
    }
    if (_matchedBracket >= 0) {
        const int positions[2] = { _matchedBracket, _matchedPartner };
        for (int p : positions) {
            QTextEdit::ExtraSelection selection;
            selection.format.setBackground(QColor(70, 110, 160));
            selection.format.setFontWeight(QFont::Bold);
            selection.cursor = textCursor();
            selection.cursor.setPosition(p);
            selection.cursor.setPosition(p + 1, QTextCursor::KeepAnchor);
            selections.append(selection);
        }
    }
    setExtraSelections(selections);
}

void
KernelCodeEdit::recomputeFindMatches()
{
    _findMatches.clear();
    if (!_findPattern.isEmpty()) {
        const QString text = toPlainText();
        const Qt::CaseSensitivity cs = _findCaseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
        int from = 0;
        while ((from = text.indexOf(_findPattern, from, cs)) >= 0) {
            _findMatches.append(from);
            from += _findPattern.size();
        }
    }
    highlightCurrentLine();
    updateBracketMatch();
    Q_EMIT findStateChanged();
}

void
KernelCodeEdit::setFindPattern(const QString& pattern,
                               bool caseSensitive)
{
    _findPattern = pattern;
    _findCaseSensitive = caseSensitive;
    recomputeFindMatches();
}

int
KernelCodeEdit::findCurrentIndex() const
{
    const QTextCursor cursor = textCursor();

    if (!cursor.hasSelection() || cursor.selectionEnd() - cursor.selectionStart() != _findPattern.size()) {
        return 0;
    }
    const int idx = _findMatches.indexOf(cursor.selectionStart());

    return idx + 1;
}

bool
KernelCodeEdit::findNext(bool forward)
{
    if (_findMatches.isEmpty()) {
        return false;
    }
    const QTextCursor current = textCursor();
    int target = -1;
    if (forward) {
        for (int start : _findMatches) {
            if (start >= current.selectionEnd()) {
                target = start;
                break;
            }
        }
        if (target < 0) {
            target = _findMatches.first();
        }
    } else {
        for (int i = _findMatches.size() - 1; i >= 0; --i) {
            if (_findMatches.at(i) + _findPattern.size() <= current.selectionStart()) {
                target = _findMatches.at(i);
                break;
            }
        }
        if (target < 0) {
            target = _findMatches.last();
        }
    }
    QTextCursor cursor = current;
    cursor.setPosition(target);
    cursor.setPosition(target + _findPattern.size(), QTextCursor::KeepAnchor);
    setTextCursor(cursor);
    ensureCursorVisible();

    return true;
}

bool
KernelCodeEdit::replaceCurrent(const QString& replacement)
{
    if (isReadOnly()) {
        return false;
    }
    bool replaced = false;
    if (findCurrentIndex() > 0) {
        QTextCursor cursor = textCursor();
        cursor.insertText(replacement);
        setTextCursor(cursor);
        replaced = true;
    }
    findNext(true);

    return replaced;
}

int
KernelCodeEdit::replaceAll(const QString& replacement)
{
    if (isReadOnly() || _findMatches.isEmpty()) {
        return 0;
    }
    const QVector<int> matches = _findMatches;
    const int length = _findPattern.size();
    QTextCursor cursor(document());
    cursor.beginEditBlock();
    for (int i = matches.size() - 1; i >= 0; --i) {
        cursor.setPosition(matches.at(i));
        cursor.setPosition(matches.at(i) + length, QTextCursor::KeepAnchor);
        cursor.insertText(replacement);
    }
    cursor.endEditBlock();

    return matches.size();
}

bool
KernelCodeEdit::isFindKey(const QKeyEvent* e) const
{
    if (modCASIsControl(e) && (e->key() == Qt::Key_F || e->key() == Qt::Key_H)) {
        return true;
    }

    return _findBarShown && e->key() == Qt::Key_Escape && e->modifiers() == Qt::NoModifier;
}

int
KernelCodeEdit::findStepOfKey(const QKeyEvent* e)
{
    if (e->key() == Qt::Key_F3) {
        if (modCASIsNone(e)) {
            return 1;
        }
        if (modCASIsShift(e)) {
            return -1;
        }
    } else if (e->key() == Qt::Key_G) {
        if (modCASIsControl(e)) {
            return 1;
        }
        if (modCASIsControlShift(e)) {
            return -1;
        }
    }

    return 0;
}

bool
KernelCodeEdit::event(QEvent* e)
{
    // Without accepting the override the application-level shortcuts for these keys fire instead.
    if (e->type() == QEvent::ShortcutOverride) {
        const QKeyEvent* key = static_cast<QKeyEvent*>(e);
        const bool completionKey = (modCASIsControl(key) && key->key() == Qt::Key_Space)
            || (_completionPopup->isVisible() && (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier
                && (key->key() == Qt::Key_Escape || key->key() == Qt::Key_Tab
                    || key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter
                    || key->key() == Qt::Key_Up || key->key() == Qt::Key_Down
                    || key->key() == Qt::Key_PageUp || key->key() == Qt::Key_PageDown));
        const bool signatureKey = (modCASIsControlShift(key) && key->key() == Qt::Key_Space)
            || (_signaturePopup->isVisible() && !_completionPopup->isVisible()
                && (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier
                && (key->key() == Qt::Key_Escape
                    || ((key->key() == Qt::Key_Up || key->key() == Qt::Key_Down) && _signaturePopup->overloadCount() > 1)));
        if (completionKey || signatureKey || isFindKey(key) || findStepOfKey(key) != 0) {
            e->accept();

            return true;
        }
    }

    return LineNumberedPlainTextEdit::event(e);
}

bool
KernelCodeEdit::eventFilter(QObject* watched,
                            QEvent* e)
{
    for (const QPointer<QWidget>& ancestor : _watchedAncestors) {
        if (ancestor.data() != watched) {
            continue;
        }
        if (e->type() == QEvent::ParentChange || (ancestor->isWindow() && (e->type() == QEvent::Move || e->type() == QEvent::Resize))) {
            hideCompletion();
            hideSignatureHelp();
        } else if (e->type() == QEvent::Move) {
            followCompletionAnchor();
            followSignatureAnchor();
        }
        break;
    }

    return LineNumberedPlainTextEdit::eventFilter(watched, e);
}

void
KernelCodeEdit::watchPopupAncestors()
{
    if (!_watchedAncestors.isEmpty()) {
        return;
    }
    for (QWidget* w = this; w; w = w->parentWidget()) {
        w->installEventFilter(this);
        _watchedAncestors.append(QPointer<QWidget>(w));
        if (w->isWindow()) {
            break;
        }
    }
}

void
KernelCodeEdit::releasePopupAncestors()
{
    if ((_completionPopup && _completionPopup->isVisible()) || (_signaturePopup && _signaturePopup->isVisible())) {
        return;
    }
    for (const QPointer<QWidget>& ancestor : _watchedAncestors) {
        if (ancestor) {
            ancestor->removeEventFilter(this);
        }
    }
    _watchedAncestors.clear();
}

void
KernelCodeEdit::followCompletionAnchor()
{
    if (!_completionPopup->isVisible()) {
        return;
    }
    QTextCursor anchor = textCursor();
    anchor.setPosition(qBound(0, _completionBegin, document()->characterCount() - 1));
    if (pointShown(viewport(), cursorRect(anchor).bottomLeft())) {
        placeCompletionPopup();
    } else {
        hideCompletion();
    }
}

void
KernelCodeEdit::followSignatureAnchor()
{
    if (!_signaturePopup->isVisible()) {
        return;
    }
    if (pointShown(viewport(), cursorRect(_signatureAnchor).topLeft())) {
        placeSignaturePopup();
    } else {
        hideSignatureHelp();
    }
}

bool
KernelCodeEdit::autoCloseOnKey(const QString& typed)
{
    if (isReadOnly() || typed.size() != 1) {
        return false;
    }
    const QChar c = typed.at(0);
    QTextCursor cursor = textCursor();
    const QString blockText = cursor.block().text();
    const int column = cursor.positionInBlock();
    const QChar next = column < blockText.size() ? blockText.at(column) : QChar();
    const QChar prev = column > 0 ? blockText.at(column - 1) : QChar();

    if (isCloser(c) && !cursor.hasSelection() && next == c) {
        cursor.movePosition(QTextCursor::Right);
        setTextCursor(cursor);

        return true;
    }
    if (cursor.hasSelection()) {
        return false;
    }
    const QVector<char> classes = classifyLine(blockText, startsInComment(cursor.block()));
    const bool inComment = column > 0 ? classes.at(column - 1) == eCharComment : startsInComment(cursor.block());
    if (inComment) {
        return false;
    }
    if (c == QLatin1Char('"')) {
        int quotes = 0;
        for (int i = 0; i < column; ++i) {
            if (blockText.at(i) == QLatin1Char('\\')) {
                ++i;
            } else if (blockText.at(i) == QLatin1Char('"')) {
                ++quotes;
            }
        }
        const bool insideString = (quotes % 2) == 1;
        if (insideString) {
            if (next == c) {
                cursor.movePosition(QTextCursor::Right);
                setTextCursor(cursor);

                return true;
            }

            return false;
        }
        if (isWordChar(prev) || isWordChar(next) || prev == c) {
            return false;
        }
    } else if (isOpener(c)) {
        if (!next.isNull() && !next.isSpace() && !isCloser(next) && next != QLatin1Char(';') && next != QLatin1Char(',')) {
            return false;
        }
        if (column > 0 && classes.at(column - 1) == eCharString) {
            return false;
        }
    } else {
        return false;
    }
    const QString closer = c == QLatin1Char('"') ? typed : QString(partnerOf(c));
    cursor.beginEditBlock();
    cursor.insertText(typed + closer);
    cursor.movePosition(QTextCursor::Left);
    cursor.endEditBlock();
    setTextCursor(cursor);

    return true;
}

bool
KernelCodeEdit::deleteEmptyPair()
{
    QTextCursor cursor = textCursor();
    if (isReadOnly() || cursor.hasSelection()) {
        return false;
    }
    const QString blockText = cursor.block().text();
    const int column = cursor.positionInBlock();
    if (column == 0 || column >= blockText.size()) {
        return false;
    }
    const QChar open = blockText.at(column - 1);
    const QChar close = blockText.at(column);
    const bool pair = (isOpener(open) && partnerOf(open) == close) || (open == QLatin1Char('"') && close == open);
    if (!pair) {
        return false;
    }
    cursor.beginEditBlock();
    cursor.deleteChar();
    cursor.deletePreviousChar();
    cursor.endEditBlock();
    setTextCursor(cursor);

    return true;
}

void
KernelCodeEdit::toggleLineComment()
{
    if (isReadOnly()) {
        return;
    }
    QTextCursor cursor = textCursor();
    QTextBlock first = document()->findBlock(cursor.selectionStart());
    QTextBlock last = document()->findBlock(cursor.selectionEnd());
    // A selection that ends at the very start of a line does not take that line.
    if (cursor.hasSelection() && last != first && cursor.selectionEnd() == last.position()) {
        last = last.previous();
    }
    const QString marker = QString::fromUtf8("//");
    bool anyUncommented = false;
    int minIndent = -1;
    for (QTextBlock b = first; b.isValid(); b = b.next()) {
        const QString t = b.text();
        if (!t.trimmed().isEmpty()) {
            const int indent = leadingWhitespace(t).size();
            if (!t.mid(indent).startsWith(marker)) {
                anyUncommented = true;
            }
            minIndent = minIndent < 0 ? indent : qMin(minIndent, indent);
        }
        if (b == last) {
            break;
        }
    }
    if (minIndent < 0) {
        return;
    }
    const int firstPos = first.position();
    int lastEnd = 0;
    cursor.beginEditBlock();
    for (QTextBlock b = first; b.isValid(); b = b.next()) {
        const QString t = b.text();
        if (!t.trimmed().isEmpty()) {
            QTextCursor edit(b);
            if (anyUncommented) {
                edit.setPosition(b.position() + minIndent);
                edit.insertText(QString::fromUtf8("// "));
            } else {
                const int indent = leadingWhitespace(t).size();
                const int remove = t.mid(indent).startsWith(QString::fromUtf8("// ")) ? 3 : 2;
                edit.setPosition(b.position() + indent);
                edit.setPosition(b.position() + indent + remove, QTextCursor::KeepAnchor);
                edit.removeSelectedText();
            }
        }
        if (b == last) {
            lastEnd = b.position() + b.length() - 1;
            break;
        }
    }
    cursor.endEditBlock();
    QTextCursor selection = textCursor();
    selection.setPosition(firstPos);
    selection.setPosition(lastEnd, QTextCursor::KeepAnchor);
    setTextCursor(selection);
}

void
KernelCodeEdit::applyEditorFont()
{
    Settings* s = appPTR->getCurrentSettings().get();
    const int shared = sharedFontSize();
    const int pointSize = shared > 0 ? shared : s->getSEFontSize();
    QFont font(QString::fromUtf8(s->getSEFontFamily().c_str()), pointSize);

    font.setStyleHint(QFont::Monospace);
    if (!font.exactMatch()) {
        // The system fixed font carries its own size, which would discard the zoom level.
        font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setPointSize(pointSize);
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
KernelCodeEdit::setFillsHeight(bool fills)
{
    if (fills == _fillsHeight) {
        return;
    }
    _fillsHeight = fills;
    setSizePolicy(QSizePolicy::Expanding, fills ? QSizePolicy::Expanding : QSizePolicy::Fixed);
    updateHeight();
}

void
KernelCodeEdit::updateHeight()
{
    if (_fillsHeight) {
        setMinimumHeight(kMinDraggedLines * fontMetrics().lineSpacing() + 2 * frameWidth());
        setMaximumHeight(QWIDGETSIZE_MAX);

        return;
    }
    int height = autoHeight();

    if (_explicitHeight > 0) {
        height = qMax(_explicitHeight, kMinDraggedLines * fontMetrics().lineSpacing() + 2 * frameWidth());
    }
    setFixedHeight(height);
}

void
KernelCodeEdit::setExplicitHeight(int height)
{
    previewExplicitHeight(height);
    if (_explicitHeight != _notifiedHeight) {
        _notifiedHeight = _explicitHeight;
        Q_EMIT explicitHeightChanged(_explicitHeight);
    }
}

void
KernelCodeEdit::previewExplicitHeight(int height)
{
    height = qMax(height, 0);
    if (height == _explicitHeight) {
        return;
    }
    _explicitHeight = height;
    updateHeight();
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
        if (ro) {
            hideCompletion();
            hideSignatureHelp();
            _diagnosisTimer->stop();
            ++_diagnosisGeneration;
            _hasDiagnosedText = false;
            clearDiagnosis();
        } else {
            startDiagnosisTimer();
        }
        highlightCurrentLine();
        updateBracketMatch();
        update();
    }
}

void
KernelCodeEdit::runDiagnosis()
{
    if (isReadOnly()) {
        return;
    }
    if (_diagnoser.expired()) {
        return;
    }
    const quint64 generation = ++_diagnosisGeneration;
    const QString text = toPlainText();
    const std::string source = text.toStdString();
    struct Result {
        bool clean;
        KernelCompileError error;
    };
    QFutureWatcher<Result>* watcher = new QFutureWatcher<Result>(this);
    QObject::connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, generation, text]() {
        const Result result = watcher->result();
        watcher->deleteLater();
        if (generation == _diagnosisGeneration) {
            _diagnosedText = text;
            _hasDiagnosedText = true;
            applyDiagnosis(!result.clean, result.error.line, result.error.column, QString::fromStdString(result.error.message));
            Q_EMIT diagnosisComputed();
        }
    });
    const std::weak_ptr<const KernelSourceDiagnoser> weak = _diagnoser;
    watcher->setFuture(QtConcurrent::run([weak, source]() {
        Result result;
        result.clean = true;
        if (const std::shared_ptr<const KernelSourceDiagnoser> diagnoser = weak.lock()) {
            result.clean = diagnoser->diagnoseKernelSource(source, result.error);
        }
        return result;
    }));
}

void
KernelCodeEdit::clearDiagnosis()
{
    const bool changed = _errorRange.hasSelection() || !_diagnosticStatus.isEmpty();
    _errorRange = QTextCursor();
    _diagnosticMessage.clear();
    _diagnosticStatus.clear();
    if (changed) {
        highlightCurrentLine();
        updateBracketMatch();
        updateLineNumberGutter();
        Q_EMIT diagnosticStatusChanged(_diagnosticStatus);
    }
}

void
KernelCodeEdit::applyDiagnosis(bool hasError,
                               int line,
                               int column,
                               const QString& message)
{
    if (!hasError) {
        clearDiagnosis();

        return;
    }
    const QString previousStatus = _diagnosticStatus;
    _diagnosticLine = line;
    _diagnosticColumn = column;
    QTextDocument* doc = document();
    const QTextBlock block = doc->findBlockByNumber(std::max(line, 1) - 1);
    const QTextBlock target = block.isValid() ? block : doc->lastBlock();
    const int lineLength = target.length() - 1;
    int start = std::min(std::max(column, 1) - 1, lineLength);
    if (start >= lineLength && lineLength > 0) {
        start = lineLength - 1;
    }
    int end = start;
    const QString lineText = target.text();
    auto isWord = [](QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('@'); };
    if (start < lineLength) {
        end = start + 1;
        if (isWord(lineText.at(start))) {
            while (end < lineLength && isWord(lineText.at(end))) {
                ++end;
            }
        }
    }
    _errorRange = QTextCursor(doc);
    _errorRange.setPosition(target.position() + start);
    if (end > start) {
        _errorRange.setPosition(target.position() + end, QTextCursor::KeepAnchor);
    }
    _diagnosticMessage = message;
    _diagnosticStatus = tr("Line %1, column %2: %3").arg(target.blockNumber() + 1).arg(start + 1).arg(message);
    highlightCurrentLine();
    updateBracketMatch();
    updateLineNumberGutter();
    if (_diagnosticStatus != previousStatus) {
        Q_EMIT diagnosticStatusChanged(_diagnosticStatus);
    }
}

void
KernelCodeEdit::startDiagnosisTimer()
{
    if (!_diagnoser.expired() && !isReadOnly()) {
        _diagnosisTimer->start();
    }
}

void
KernelCodeEdit::setDiagnoser(const std::shared_ptr<const KernelSourceDiagnoser>& diagnoser)
{
    _diagnoser = diagnoser;
    startDiagnosisTimer();
}

void
KernelCodeEdit::paintLineNumberDecoration(QPainter& painter,
                                          const QTextBlock& block,
                                          int top,
                                          int height,
                                          int /*areaWidth*/)
{
    if (_errorRange.hasSelection() && _errorRange.block() == block) {
        painter.fillRect(QRect(0, top, 3, height), QColor(235, 60, 60));
    }
}

bool
KernelCodeEdit::viewportEvent(QEvent* e)
{
    if (e->type() == QEvent::ToolTip && _errorRange.hasSelection()) {
        QHelpEvent* help = static_cast<QHelpEvent*>(e);
        const int hit = cursorForPosition(help->pos()).position();
        if (hit >= _errorRange.selectionStart() && hit <= _errorRange.selectionEnd()) {
            QToolTip::showText(help->globalPos(), _diagnosticMessage, this);

            return true;
        }
    }
    if (e->type() == QEvent::ToolTip) {
        QHelpEvent* help = static_cast<QHelpEvent*>(e);
        QRect wordRect;
        const QString tip = hoverDocumentation(help->pos(), &wordRect);
        if (tip.isEmpty()) {
            // Accepted so the event does not reach the parent, whose tool tip is the knob's.
            QToolTip::hideText();
            e->accept();
        } else {
            QToolTip::showText(help->globalPos(), tip, viewport(), wordRect);
        }

        return true;
    }

    return LineNumberedPlainTextEdit::viewportEvent(e);
}

QString
KernelCodeEdit::hoverDocumentation(const QPoint& pos,
                                   QRect* wordRect)
{
    // cursorForPosition gives the nearest gap between characters; the character hovered is the one
    // whose box holds pos.
    const QTextCursor nearest = cursorForPosition(pos);
    int hit = nearest.position();
    if (cursorRect(nearest).left() > pos.x()) {
        --hit;
    }
    const int last = document()->characterCount() - 1;
    if (hit < 0 || hit >= last) {
        return QString();
    }
    QTextCursor left(document());
    left.setPosition(hit);
    QTextCursor right(document());
    right.setPosition(hit + 1);
    const QRect leftRect = cursorRect(left);
    if (right.block() != left.block() || pos.x() < leftRect.left() || pos.x() >= cursorRect(right).left()
        || pos.y() < leftRect.top() || pos.y() > leftRect.bottom()) {
        return QString();
    }

    // The last cook's tables are what the completion list reads too; while it is open it keeps them.
    if (!_completionPopup->isVisible()) {
        refreshCompletionSources();
    }
    const KernelCompletionSources& sources = *_completionSources;
    const QString text = toPlainText();
    const QByteArray utf8 = text.toUtf8();
    const std::string source(utf8.constData(), std::size_t(utf8.size()));
    const KernelHoverTarget target = hoverTarget(source, std::size_t(text.left(hit).toUtf8().size()), sources);
    if (target.kind == KernelHoverKind::eNone) {
        return QString();
    }
    const KernelCatalogue& catalogue = KernelCatalogue::instance();
    const QString word = QString::fromStdString(target.word).toHtmlEscaped();
    const auto html = [](const std::string& s) {
        return QString::fromStdString(s).toHtmlEscaped();
    };
    const QString pre = QString::fromUtf8("<p style=\"margin:0; white-space:pre\">");
    const QString para = QString::fromUtf8("<p style=\"margin:0\">");
    const QString end = QString::fromUtf8("</p>");
    QString tip;

    switch (target.kind) {
    case KernelHoverKind::eNone:
        break;
    case KernelHoverKind::eFunction: {
        const KernelCatalogueFunction* function = catalogue.function(target.word);
        const std::vector<const KernelCatalogueOverload*> overloads = catalogue.overloadsFor(target.word, _kernelContext);
        if (!function || overloads.empty()) {
            break;
        }
        tip = pre + KernelSignaturePopup::signatureHtml(*function, *overloads.front(), -1) + end;
        if (!function->summary.empty()) {
            tip += para + html(function->summary) + end;
        }
        tip += para + QString::fromUtf8("<i>") + tr("see Help for all overloads").toHtmlEscaped() + QString::fromUtf8("</i>") + end;
        break;
    }
    case KernelHoverKind::eVariable: {
        for (const KernelInputAttribute& a : sources.input0) {
            if (a.attributeClass == KernelAttributeClass::eVariable && a.name == target.word) {
                tip = pre + html(kernelTypeName(a.type)) + QLatin1Char(' ') + word + end
                    + para + tr("Variable carried by the input").toHtmlEscaped() + end;
                break;
            }
        }
        break;
    }
    case KernelHoverKind::eAttribute: {
        const bool secondInput = target.prefix.find("opinput1_") != std::string::npos;
        const std::vector<KernelInputAttribute>& input = secondInput ? sources.input1 : sources.input0;
        const QString name = html(target.prefix) + word;
        // A builtin such as @Frame wins over an input attribute of the same name, as in the parser.
        if (!secondInput) {
            for (const KernelCatalogueVariable& v : catalogue.variablesFor(_kernelContext)) {
                if (v.name == target.word) {
                    tip = pre + html(kernelTypeName(v.type)) + QLatin1Char(' ') + name + end;
                    if (!v.description.empty()) {
                        tip += para + html(v.description) + end;
                    }
                    break;
                }
            }
            if (!tip.isEmpty()) {
                break;
            }
        }
        for (const KernelInputAttribute& a : input) {
            if (a.name == target.word) {
                tip = pre + name + end + para
                    + tr("%1, %2 attribute of input %3")
                          .arg(QString::fromStdString(kernelTypeName(a.type)))
                          .arg(QString::fromStdString(kernelAttributeClassName(a.attributeClass)))
                          .arg(secondInput ? 1 : 0)
                          .toHtmlEscaped()
                    + end;
                break;
            }
        }
        for (const KernelCatalogueAttribute& a : catalogue.attributes()) {
            if (a.name == target.word) {
                if (tip.isEmpty()) {
                    tip = pre + name + end + para + tr("%1, standard attribute").arg(QString::fromStdString(kernelTypeName(a.type))).toHtmlEscaped() + end;
                }
                if (!a.description.empty()) {
                    tip += para + html(a.description) + end;
                }
                break;
            }
        }
        break;
    }
    case KernelHoverKind::eKeyword:
    case KernelHoverKind::eType: {
        const std::vector<KernelCatalogueWord>& words = target.kind == KernelHoverKind::eKeyword ? catalogue.keywords() : catalogue.types();
        for (const KernelCatalogueWord& w : words) {
            if (w.name == target.word) {
                tip = para + QString::fromUtf8("<b>") + word + QString::fromUtf8("</b>");
                if (!w.description.empty()) {
                    tip += QString::fromUtf8(": ") + html(w.description);
                }
                tip += end;
                break;
            }
        }
        break;
    }
    }
    if (!tip.isEmpty() && wordRect) {
        QTextCursor begin(document());
        begin.setPosition(QString::fromUtf8(utf8.constData(), int(target.begin)).size());
        QTextCursor finish(document());
        finish.setPosition(QString::fromUtf8(utf8.constData(), int(target.end)).size());
        *wordRect = cursorRect(begin).united(cursorRect(finish));
    }

    return tip;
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
    hideCompletion();
    hideSignatureHelp();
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
KernelCodeEdit::mirrorText(const KernelCodeEdit& source)
{
    _mirroring = true;
    setCodeText(source.toPlainText());
    _mirroring = false;
    copyDiagnosis(source);
}

void
KernelCodeEdit::copyDiagnosis(const KernelCodeEdit& source)
{
    // A mark made for any other text would land on the wrong characters.
    if (!source._hasDiagnosedText || (source._diagnosedText != toPlainText())) {
        return;
    }
    _diagnosedText = source._diagnosedText;
    _hasDiagnosedText = true;
    if (source._diagnosticStatus.isEmpty()) {
        clearDiagnosis();
    } else {
        applyDiagnosis(true, source._diagnosticLine, source._diagnosticColumn, source._diagnosticMessage);
    }
}

void
KernelCodeEdit::shareDiagnoses(KernelCodeEdit& first,
                               KernelCodeEdit& second)
{
    KernelCodeEdit* const a = &first;
    KernelCodeEdit* const b = &second;
    QObject::connect(a, &KernelCodeEdit::diagnosisComputed, b, [a, b]() { b->copyDiagnosis(*a); });
    QObject::connect(b, &KernelCodeEdit::diagnosisComputed, a, [a, b]() { a->copyDiagnosis(*b); });
}

void
KernelCodeEdit::addExpandButton()
{
    if (_expandButton) {
        return;
    }
    _expandButton = new QToolButton(this);
    _expandButton->setObjectName(QString::fromUtf8("kernelCodeExpand"));
    _expandButton->setToolTip(tr("Open the editor in its own window."));
    _expandButton->setAutoRaise(true);
    _expandButton->setFocusPolicy(Qt::NoFocus);
    _expandButton->setCursor(Qt::ArrowCursor);
    const int size = 14;
    const qreal ratio = devicePixelRatioF();
    QPixmap pixmap(QSize(size, size) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    {
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        QPen pen(palette().color(QPalette::Text), 1.4);
        painter.setPen(pen);
        painter.drawLine(QPointF(size - 2, 2), QPointF(size - 6, 2));
        painter.drawLine(QPointF(size - 2, 2), QPointF(size - 2, 6));
        painter.drawLine(QPointF(size - 2, 2), QPointF(6, size - 6));
        painter.drawLine(QPointF(2, size - 2), QPointF(2, size - 6));
        painter.drawLine(QPointF(2, size - 2), QPointF(6, size - 2));
    }
    _expandButton->setIcon(QIcon(pixmap));
    _expandButton->setIconSize(QSize(size, size));
    QObject::connect(_expandButton, &QToolButton::clicked, this, &KernelCodeEdit::expandRequested);
    _expandButton->show();
    positionExpandButton();
}

void
KernelCodeEdit::positionExpandButton()
{
    if (_expandButton) {
        const int scrollBar = verticalScrollBar()->isVisible() ? verticalScrollBar()->width() : 0;
        _expandButton->move(width() - _expandButton->sizeHint().width() - scrollBar - frameWidth() - 2, frameWidth() + 2);
        _expandButton->raise();
    }
}

void
KernelCodeEdit::resizeEvent(QResizeEvent* e)
{
    LineNumberedPlainTextEdit::resizeEvent(e);
    positionExpandButton();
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

bool
KernelCodeEdit::indentOnTab(bool unindent)
{
    if (isReadOnly()) {
        return false;
    }
    QTextDocument* doc = document();
    QTextCursor cursor = textCursor();
    QTextBlock first = doc->findBlock(cursor.selectionStart());
    QTextBlock last = doc->findBlock(cursor.selectionEnd());
    const bool lines = cursor.hasSelection() && first != last;
    if (!unindent && !lines) {
        const int column = cursor.selectionStart() - first.position();
        cursor.insertText(QString(kIndentWidth - column % kIndentWidth, QLatin1Char(' ')));
        setTextCursor(cursor);
        ensureCursorVisible();

        return true;
    }
    // A selection that ends at the very start of a line does not take that line.
    if (lines && cursor.selectionEnd() == last.position()) {
        last = last.previous();
    }
    cursor.beginEditBlock();
    for (QTextBlock b = first; b.isValid(); b = b.next()) {
        const QString t = b.text();
        QTextCursor edit(b);
        if (unindent) {
            int remove = 0;
            if (t.startsWith(QLatin1Char('\t'))) {
                remove = 1;
            } else {
                while (remove < kIndentWidth && remove < t.size() && t.at(remove) == QLatin1Char(' ')) {
                    ++remove;
                }
            }
            if (remove > 0) {
                edit.setPosition(b.position() + remove, QTextCursor::KeepAnchor);
                edit.removeSelectedText();
            }
        } else if (!t.trimmed().isEmpty()) {
            edit.insertText(QString(kIndentWidth, QLatin1Char(' ')));
        }
        if (b == last) {
            break;
        }
    }
    cursor.endEditBlock();
    if (lines) {
        QTextCursor selection = textCursor();
        selection.setPosition(first.position());
        selection.setPosition(last.position() + last.length() - 1, QTextCursor::KeepAnchor);
        setTextCursor(selection);
    }

    return true;
}

void
KernelCodeEdit::keyPressEvent(QKeyEvent* e)
{
    _dnd->keyPress(e);
    if (handleCompletionKey(e) || handleSignatureKey(e)) {
        e->accept();

        return;
    }
    const bool wasShown = _completionPopup->isVisible();
    _handlingKey = true;
    handleEditorKey(e);
    updateCompletionAfterKey(e, wasShown);
    _handlingKey = false;
    const bool typedParen = e->text() == QString::fromUtf8("(")
        && (e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) == Qt::NoModifier;
    refreshSignatureHelp(typedParen ? eSignatureTypedParen : eSignatureFollow);
}

bool
KernelCodeEdit::handleCompletionKey(QKeyEvent* e)
{
    if (modCASIsControl(e) && e->key() == Qt::Key_Space) {
        requestCompletion(true);

        return true;
    }
    if (!_completionPopup->isVisible() || (e->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier) {
        return false;
    }
    const int count = _completionPopup->topLevelItemCount();
    const int current = _completionPopup->indexOfTopLevelItem(_completionPopup->currentItem());
    int target = -1;
    switch (e->key()) {
    case Qt::Key_Tab:
    case Qt::Key_Return:
    case Qt::Key_Enter:
        acceptCompletion();

        return true;
    case Qt::Key_Escape:
        hideCompletion();

        return true;
    case Qt::Key_Up:
        target = current <= 0 ? count - 1 : current - 1;
        break;
    case Qt::Key_Down:
        target = current + 1 >= count ? 0 : current + 1;
        break;
    case Qt::Key_PageUp:
        target = qMax(current - kCompletionRows, 0);
        break;
    case Qt::Key_PageDown:
        target = qMin(current + kCompletionRows, count - 1);
        break;
    default:
        return false;
    }
    if (target >= 0 && target < count) {
        _completionPopup->setCurrentItem(_completionPopup->topLevelItem(target));
        _completionPopup->scrollToItem(_completionPopup->currentItem());
    }

    return true;
}

void
KernelCodeEdit::updateCompletionAfterKey(const QKeyEvent* e,
                                         bool wasShown)
{
    switch (e->key()) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Alt:
    case Qt::Key_Meta:
    case Qt::Key_AltGr:
        return;
    default:
        break;
    }
    const Qt::KeyboardModifiers typing = e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    const QString text = e->text();
    if (typing == Qt::NoModifier && !text.isEmpty() && text.at(text.size() - 1).isPrint()) {
        // An explicit list keeps showing every match while the name grows; any other character
        // falls back to the automatic rules, which close the list where nothing is completed.
        const bool keepExplicit = wasShown && _completionExplicit && isWordChar(text.at(text.size() - 1));
        requestCompletion(keepExplicit);

        return;
    }
    if (wasShown && typing == Qt::NoModifier && (e->key() == Qt::Key_Backspace || e->key() == Qt::Key_Delete)) {
        requestCompletion(_completionExplicit);

        return;
    }
    hideCompletion();
}

void
KernelCodeEdit::refreshCompletionSources()
{
    KernelCompletionSources& sources = *_completionSources;
    sources.catalogue = &KernelCatalogue::instance();
    sources.contextId = _kernelContext;
    sources.input0.clear();
    sources.input1.clear();
    sources.parameters.clear();
    if (const std::shared_ptr<const KernelSourceDiagnoser> diagnoser = _diagnoser.lock()) {
        sources.input0 = diagnoser->kernelInputAttributes(0);
        sources.input1 = diagnoser->kernelInputAttributes(1);
        sources.parameters = diagnoser->kernelParameterNames();
    }
    QSet<QString> variables;
    for (const KernelInputAttribute& a : sources.input0) {
        if (a.attributeClass == KernelAttributeClass::eVariable) {
            variables.insert(QString::fromStdString(a.name));
        }
    }
    _highlighter->setVariables(variables);
}

void
KernelCodeEdit::requestCompletion(bool explicitRequest)
{
    if (isReadOnly() || textCursor().hasSelection()) {
        hideCompletion();

        return;
    }
    // The last cook's tables are read once per opening; the list then filters what it read.
    if (!_completionPopup->isVisible()) {
        refreshCompletionSources();
    }
    const QString text = toPlainText();
    const int cursor = qBound(0, textCursor().position(), text.size());
    const QByteArray utf8 = text.toUtf8();
    const std::size_t cursorByte = std::size_t(text.left(cursor).toUtf8().size());
    const KernelCompletionResult result = kernelComplete(std::string(utf8.constData(), std::size_t(utf8.size())),
                                                         cursorByte, *_completionSources, explicitRequest);
    if (result.candidates.empty()) {
        hideCompletion();

        return;
    }
    _completionExplicit = explicitRequest;
    _completionBegin = QString::fromUtf8(utf8.constData(), int(result.prefixBegin)).size();
    _completionEnd = QString::fromUtf8(utf8.constData(), int(result.prefixEnd)).size();

    _completionPopup->setUpdatesEnabled(false);
    _completionPopup->clear();
    _completionPopup->setFont(font());
    const QFontMetrics metrics(font());
    const QColor dim = palette().color(QPalette::Disabled, QPalette::Text);
    int widths[3] = { 0, 0, 0 };
    QList<QTreeWidgetItem*> items;
    items.reserve(int(result.candidates.size()));
    for (const KernelCompletionCandidate& candidate : result.candidates) {
        QTreeWidgetItem* item = new QTreeWidgetItem;
        const QString name = QString::fromStdString(candidate.name);
        const QString tag = completionKindTag(candidate.kind);
        const QString detail = QString::fromStdString(candidate.detail);
        item->setText(0, name);
        item->setText(1, tag);
        item->setText(2, detail);
        item->setForeground(1, dim);
        item->setForeground(2, dim);
        item->setToolTip(2, detail);
        item->setData(0, Qt::UserRole, QString::fromStdString(candidate.insertText));
        widths[0] = qMax(widths[0], metrics.horizontalAdvance(name));
        widths[1] = qMax(widths[1], metrics.horizontalAdvance(tag));
        widths[2] = qMax(widths[2], metrics.horizontalAdvance(detail));
        items.append(item);
    }
    _completionPopup->addTopLevelItems(items);
    widths[2] = qMin(widths[2], kCompletionDetailWidth);
    int total = 0;
    for (int c = 0; c < 3; ++c) {
        widths[c] += kCompletionColumnPadding;
        _completionPopup->setColumnWidth(c, widths[c]);
        total += widths[c];
    }
    _completionPopup->setCurrentItem(_completionPopup->topLevelItem(0));
    _completionPopup->scrollToTop();
    const int rows = qMin(_completionPopup->topLevelItemCount(), kCompletionRows);
    const int rowHeight = qMax(_completionPopup->sizeHintForRow(0), metrics.height());
    const int frame = 2 * _completionPopup->frameWidth();
    const bool scrolls = _completionPopup->topLevelItemCount() > kCompletionRows;
    const int scrollBar = scrolls ? _completionPopup->style()->pixelMetric(QStyle::PM_ScrollBarExtent) : 0;
    _completionPopup->setFixedSize(total + frame + scrollBar, rows * rowHeight + frame);
    _completionPopup->setUpdatesEnabled(true);
    placeCompletionPopup();
    watchPopupAncestors();
    _completionPopup->show();
    _completionPopup->raise();
    if (_signaturePopup->isVisible()) {
        placeSignaturePopup();
    }
}

void
KernelCodeEdit::placeCompletionPopup()
{
    QTextCursor anchor = textCursor();
    anchor.setPosition(qBound(0, _completionBegin, document()->characterCount() - 1));
    const QRect rect = cursorRect(anchor);
    QPoint below = viewport()->mapToGlobal(rect.bottomLeft());
    const QSize size = _completionPopup->size();
    QScreen* screen = QGuiApplication::screenAt(below);
    if (!screen) {
        screen = this->screen();
    }
    QPoint pos = below;
    if (screen) {
        const QRect area = screen->availableGeometry();
        if (pos.y() + size.height() > area.bottom()) {
            pos.setY(viewport()->mapToGlobal(rect.topLeft()).y() - size.height());
        }
        pos.setX(qBound(area.left(), pos.x(), qMax(area.left(), area.right() - size.width())));
    }
    _completionPopup->move(pos);
}

void
KernelCodeEdit::acceptCompletion()
{
    QTreeWidgetItem* item = _completionPopup->currentItem();
    if (!item || isReadOnly()) {
        hideCompletion();

        return;
    }
    QString insert = item->data(0, Qt::UserRole).toString();
    const bool isCall = insert.endsWith(QLatin1Char('('));
    if (isCall) {
        insert.chop(1);
    }
    const int last = document()->characterCount() - 1;
    hideCompletion();
    QTextCursor cursor = textCursor();
    cursor.beginEditBlock();
    cursor.setPosition(qBound(0, _completionBegin, last));
    cursor.setPosition(qBound(0, _completionEnd, last), QTextCursor::KeepAnchor);
    cursor.insertText(insert);
    cursor.endEditBlock();
    setTextCursor(cursor);
    if (isCall) {
        const QString blockText = cursor.block().text();
        const int column = cursor.positionInBlock();
        if (column < blockText.size() && blockText.at(column) == QLatin1Char('(')) {
            cursor.movePosition(QTextCursor::Right);
            setTextCursor(cursor);
        } else if (!autoCloseOnKey(QStringLiteral("("))) {
            cursor.insertText(QStringLiteral("("));
            setTextCursor(cursor);
        }
    }
    ensureCursorVisible();
    if (isCall) {
        refreshSignatureHelp(eSignatureTypedParen);
    }
}

void
KernelCodeEdit::hideCompletion()
{
    if (_completionPopup && _completionPopup->isVisible()) {
        _completionPopup->hide();
        if (_signaturePopup && _signaturePopup->isVisible()) {
            placeSignaturePopup();
        }
    }
    _completionExplicit = false;
    releasePopupAncestors();
}

bool
KernelCodeEdit::handleSignatureKey(QKeyEvent* e)
{
    if (modCASIsControlShift(e) && e->key() == Qt::Key_Space) {
        refreshSignatureHelp(eSignatureExplicit);

        return true;
    }
    if (!_signaturePopup->isVisible() || _completionPopup->isVisible()
        || (e->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier) {
        return false;
    }
    if (e->key() == Qt::Key_Escape) {
        hideSignatureHelp();

        return true;
    }
    if ((e->key() == Qt::Key_Up || e->key() == Qt::Key_Down) && _signaturePopup->overloadCount() > 1) {
        _signaturePopup->cycle(e->key() == Qt::Key_Up ? -1 : 1);
        placeSignaturePopup();

        return true;
    }

    return false;
}

void
KernelCodeEdit::refreshSignatureHelp(SignatureTrigger trigger)
{
    if (!_signaturePopup) {
        return;
    }
    const bool wasShown = _signaturePopup->isVisible();
    const bool wasSuspended = _signatureSuspended;
    if (trigger == eSignatureFollow && !wasShown && !wasSuspended) {
        return;
    }
    if (isReadOnly() || textCursor().hasSelection()) {
        hideSignatureHelp();

        return;
    }
    const QString text = toPlainText();
    const QByteArray utf8 = text.toUtf8();
    const std::string source(utf8.constData(), std::size_t(utf8.size()));
    const int cursor = qBound(0, textCursor().position(), text.size());
    const std::size_t cursorByte = std::size_t(text.left(cursor).toUtf8().size());
    const KernelCatalogue& catalogue = KernelCatalogue::instance();

    const std::vector<KernelCallSite> enclosing = findCallSites(source, cursorByte);
    const KernelCallSite shown = signatureCallSite(enclosing, catalogue, _kernelContext);
    if (trigger == eSignatureTypedParen && (shown.name.empty() || shown.openParen + 1 != cursorByte)) {
        // A grouping parenthesis or an unknown call opens nothing, but an open popup follows it.
        if (!wasShown && !wasSuspended) {
            return;
        }
        trigger = eSignatureFollow;
    }

    const int anchor = _signatureAnchor.isNull() ? -1 : _signatureAnchor.position();
    const bool anchorValid = anchor >= 0 && anchor < text.size() && text.at(anchor) == QLatin1Char('(');
    const std::size_t anchorByte = anchorValid ? std::size_t(text.left(anchor).toUtf8().size()) : 0;
    const bool anchorEncloses = anchorValid && std::any_of(enclosing.begin(), enclosing.end(), [anchorByte](const KernelCallSite& site) {
                                    return site.openParen == anchorByte;
                                });

    if (shown.name.empty()) {
        if (trigger == eSignatureFollow && anchorEncloses) {
            // The popup steps aside inside an unknown nested call and returns once it closes.
            if (wasShown) {
                _signaturePopup->hide();
            }
            _signatureSuspended = true;

            return;
        }
        hideSignatureHelp();

        return;
    }
    if (trigger == eSignatureFollow) {
        // Moving into a call nested in the one shown, or back out to one around it, keeps the
        // popup; any other call is one the cursor left for.
        bool related = anchorEncloses;
        if (anchorValid && !related) {
            const std::vector<KernelCallSite> aroundAnchor = findCallSites(source, anchorByte);
            related = std::any_of(aroundAnchor.begin(), aroundAnchor.end(), [&shown](const KernelCallSite& site) {
                return site.openParen == shown.openParen;
            });
        }
        if (!related) {
            hideSignatureHelp();

            return;
        }
    }

    const KernelCatalogueFunction* function = catalogue.function(shown.name);
    const std::vector<const KernelCatalogueOverload*> valid = catalogue.overloadsFor(shown.name, _kernelContext);
    std::vector<const KernelCatalogueOverload*> ranked;
    if (function) {
        for (const KernelCatalogueOverload* o : rankOverloads(*function, callArity(shown))) {
            if (std::find(valid.begin(), valid.end(), o) != valid.end()) {
                ranked.push_back(o);
            }
        }
    }
    if (ranked.empty()) {
        hideSignatureHelp();

        return;
    }
    if (!wasShown && !wasSuspended) {
        _signaturePopup->reset();
    }
    _signatureSuspended = false;
    _signatureAnchor = QTextCursor(document());
    _signatureAnchor.setPosition(QString::fromUtf8(utf8.constData(), int(shown.openParen)).size());
    _signaturePopup->setCall(*function, ranked, shown.argIndex);
    placeSignaturePopup();
    if (!wasShown) {
        watchPopupAncestors();
        _signaturePopup->show();
        _signaturePopup->raise();
    }
}

void
KernelCodeEdit::hideSignatureHelp()
{
    if (!_signaturePopup) {
        return;
    }
    if (_signaturePopup->isVisible()) {
        _signaturePopup->hide();
    }
    _signatureSuspended = false;
    _signaturePopup->reset();
    releasePopupAncestors();
}

void
KernelCodeEdit::placeSignaturePopup()
{
    const QRect rect = cursorRect(_signatureAnchor);
    const QSize size = _signaturePopup->size();
    const QPoint top = viewport()->mapToGlobal(rect.topLeft());
    QPoint pos(top.x(), top.y() - size.height());
    QScreen* screen = QGuiApplication::screenAt(top);
    if (!screen) {
        screen = this->screen();
    }
    if (screen) {
        const QRect area = screen->availableGeometry();
        if (pos.y() < area.top()) {
            pos.setY(viewport()->mapToGlobal(rect.bottomLeft()).y());
        }
        pos.setX(qBound(area.left(), pos.x(), qMax(area.left(), area.right() - size.width())));
    }
    if (_completionPopup->isVisible()) {
        // Both popups flip near a screen edge, so they can land on the same side of the line.
        const QRect list = _completionPopup->geometry();
        if (QRect(pos, size).intersects(list)) {
            pos.setY(list.top() < top.y() ? list.top() - size.height() : list.bottom() + 1);
        }
    }
    _signaturePopup->move(pos);
}

void
KernelCodeEdit::hideEvent(QHideEvent* e)
{
    hideCompletion();
    hideSignatureHelp();
    LineNumberedPlainTextEdit::hideEvent(e);
}

void
KernelCodeEdit::handleEditorKey(QKeyEvent* e)
{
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
    if (isFindKey(e)) {
        if (e->key() == Qt::Key_Escape) {
            Q_EMIT findCloseRequested();
        } else {
            Q_EMIT findRequested(e->key() == Qt::Key_H);
        }
        e->accept();

        return;
    }
    if (const int step = findStepOfKey(e)) {
        Q_EMIT findStepRequested(step > 0);
        e->accept();

        return;
    }
    if (modCASIsControl(e)) {
        if (e->key() == Qt::Key_Slash) {
            toggleLineComment();
            e->accept();

            return;
        }
        if (e->key() == Qt::Key_Equal || e->key() == Qt::Key_Plus) {
            zoomFont(1);
            e->accept();

            return;
        }
        if (e->key() == Qt::Key_Minus) {
            zoomFont(-1);
            e->accept();

            return;
        }
    }
    const Qt::KeyboardModifiers typing = e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    const bool isTab = (e->key() == Qt::Key_Tab) || (e->key() == Qt::Key_Backtab);
    if (isTab && (typing == Qt::NoModifier)
        && indentOnTab((e->key() == Qt::Key_Backtab) || (e->modifiers() & Qt::ShiftModifier))) {
        e->accept();

        return;
    }
    if (typing == Qt::NoModifier) {
        if (e->key() == Qt::Key_Backspace && deleteEmptyPair()) {
            e->accept();

            return;
        }
        if (!e->text().isEmpty() && autoCloseOnKey(e->text())) {
            e->accept();

            return;
        }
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
    Q_EMIT focusEntered();
}

void
KernelCodeEdit::setFindBar(QWidget* bar)
{
    _findBar = bar;
}

void
KernelCodeEdit::focusOutEvent(QFocusEvent* e)
{
    _dnd->focusOut();
    hideCompletion();
    hideSignatureHelp();
    // The new focus widget is already set here. The find bar commits once focus leaves it for
    // somewhere other than this editor, so searching never commits half-written code.
    QWidget* next = QApplication::focusWidget();
    if (!next || !_findBar || !_findBar->isAncestorOf(next)) {
        commitIfChanged();
    }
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
    // The knob drops a focus taken without a click when the mouse leaves, but typing is input
    // too: dropping it then would commit the code being written and end the typing.
    if (!_hasChanged) {
        _dnd->mouseLeave(e);
    }
    QPlainTextEdit::leaveEvent(e);
}

void
KernelCodeEdit::mousePressEvent(QMouseEvent* e)
{
    hideCompletion();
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
    const bool hot = _dragging || underMouse();
    const QColor bar = palette().color(QPalette::Button);
    // Mid all but vanishes against the dark panel, so the dots use the text colour, dimmed at rest.
    QColor dots = palette().color(QPalette::WindowText);

    dots.setAlpha(hot ? 230 : 140);
    p.fillRect(rect().adjusted(0, 1, 0, -1), hot ? bar.lighter(130) : bar);
    p.setPen(Qt::NoPen);
    p.setBrush(dots);
    const int cx = width() / 2;
    const int cy = height() / 2;
    for (int i = -kGripDots / 2; i <= kGripDots / 2; ++i) {
        p.drawRect(cx + i * kGripDotPitch - 1, cy - 2, 2, 2);
        p.drawRect(cx + i * kGripDotPitch - 1, cy + 1, 2, 2);
    }
}

void
KernelCodeResizeHandle::enterEvent(QEnterEvent* e)
{
    update();
    QFrame::enterEvent(e);
}

void
KernelCodeResizeHandle::leaveEvent(QEvent* e)
{
    update();
    QFrame::leaveEvent(e);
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
    update();
    e->accept();
}

void
KernelCodeResizeHandle::mouseMoveEvent(QMouseEvent* e)
{
    if (!_dragging) {
        QFrame::mouseMoveEvent(e);

        return;
    }
    _editor->previewExplicitHeight(_pressHeight + e->globalPosition().toPoint().y() - _pressGlobalY);
    e->accept();
}

void
KernelCodeResizeHandle::mouseReleaseEvent(QMouseEvent* e)
{
    if (_dragging) {
        _dragging = false;
        _editor->setExplicitHeight(_editor->explicitHeight());
        update();
    }
    QFrame::mouseReleaseEvent(e);
}

void
KernelCodeResizeHandle::mouseDoubleClickEvent(QMouseEvent* e)
{
    _editor->setExplicitHeight(0);
    e->accept();
}

KernelCodeStatusLine::KernelCodeStatusLine(KernelCodeEdit* editor,
                                           QWidget* parent)
    : QLabel(parent)
{
    setObjectName(QString::fromUtf8("kernelCodeStatus"));
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    if (editor) {
        QObject::connect(editor, &KernelCodeEdit::diagnosticStatusChanged, this, [this](const QString& status) {
            setStatus(status);
        });
    }
}

KernelCodeStatusLine::~KernelCodeStatusLine()
{
}

void
KernelCodeStatusLine::setStatus(const QString& status)
{
    setText(status);
    setToolTip(status);
    update();
}

QSize
KernelCodeStatusLine::sizeHint() const
{
    return QSize(0, fontMetrics().height() + 2 * kStatusPadding);
}

QSize
KernelCodeStatusLine::minimumSizeHint() const
{
    return sizeHint();
}

void
KernelCodeStatusLine::paintEvent(QPaintEvent* /*e*/)
{
    if (text().isEmpty()) {
        return;
    }
    QPainter p(this);
    QString flat = text();

    flat.replace(QLatin1Char('\n'), QLatin1Char(' '));
    const QRect area = contentsRect().adjusted(kStatusPadding, 0, -kStatusPadding, 0);
    p.setPen(QColor(235, 60, 60));
    p.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(flat, Qt::ElideRight, area.width()));
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KernelCodeEdit.cpp"
